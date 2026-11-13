#include "world.hpp"

void World::create(const WorldData& data, const OctreeClipmapGenerateSettings& settings)
{
    m_data = data;
    m_settings = settings;
    TerrainNoise::init();

    aabb3d bounds;
    bounds.min = {0, 0, 0};
    bounds.max = {data.world_size(), data.world_size(), data.world_size()};

    m_edits.init(bounds, 20, 3);

    m_world_buffer.Create();
    m_world_buffer.AllocateStorage(data.world_vram, nullptr,
                                   GL_DYNAMIC_STORAGE_BIT | GL_MAP_WRITE_BIT |
                                       GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT);
    m_world_buffer_mapping = m_world_buffer.Map();

    m_chunk_aabbs_buffer.Create();
    m_chunk_draw_cmds_buffer.Create();

    m_world_buffer_manager.create(data.world_vram);
    m_world_buffer_manager.free(0, data.world_vram);

    {
        int w, h, ch;
        stbi_set_flip_vertically_on_load(true);
        void* atlas_data = stbi_load("resources/textures/atlas.png", &w, &h, &ch, 4);
        if (!atlas_data)
        {
            LOG("ERROR: texture failed to load");
            return;
        }

        glCreateTextures(GL_TEXTURE_2D, 1, &texture_atlas);
        glTextureStorage2D(texture_atlas, 1, GL_RGBA8, 256, 256);
        glTextureParameteri(texture_atlas, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTextureParameteri(texture_atlas, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTextureParameteri(texture_atlas, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTextureParameteri(texture_atlas, GL_TEXTURE_WRAP_T, GL_REPEAT);
        glTextureSubImage2D(texture_atlas, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, atlas_data);

        stbi_image_free(atlas_data);
    }

    glCreateVertexArrays(1, &m_dummy_vao);

    Shader vert;
    Shader frag;
    vert.createShader("shaders/default.vert", GL_VERTEX_SHADER);
    frag.createShader("shaders/default.frag", GL_FRAGMENT_SHADER);
    m_sp.createProgram(vert, frag);
    vert.cleanup();
    frag.cleanup();
    m_clipmap.origin = glm::vec3(0.f);
    m_clipmap.world_scale = data.world_size();
    m_last_update_pos = glm::vec3(0.f);
}

bool World::erase_chunk(const ChunkKey& key)
{
    DrawArraysIndirectCommand* cmd = m_chunk_draw_cmds.get(key.raw);
    if (!cmd)
        return false;

    offset_t offset_bytes = (cmd->first * sizeof(GreedyFace)) / VERTICES_PER_FACE;
    size_t size_bytes = (cmd->count * sizeof(GreedyFace)) / VERTICES_PER_FACE;

    m_deferred_frees.push({offset_bytes, size_bytes, m_current_frame});

    m_chunk_aabbs.remove(key.raw);
    m_chunk_draw_cmds.remove(key.raw);

    return true;
    /*
    DrawArraysIndirectCommand* cmd = m_chunk_draw_cmds.get(key.raw);
    if (!cmd)
        return false;

    offset_t offset_bytes = (cmd->first * sizeof(GreedyFace)) / VERTICES_PER_FACE;
    size_t size_bytes = (cmd->count * sizeof(GreedyFace)) / VERTICES_PER_FACE;

    m_world_buffer_manager.free(offset_bytes, size_bytes);

    m_chunk_aabbs.remove(key.raw);
    m_chunk_draw_cmds.remove(key.raw);

    return true;*/
}

void World::submit_tasks(OctreeClipmap::LeavesVector* chunks,
                         OctreeClipmap::LeavesVector* chunks_removed,
                         const OctreeClipmap::DeltasVector* deltas, bool remesh,
                         std::atomic_uint32_t* counter)
{
    uint32_t batch_size = std::thread::hardware_concurrency() * 4;
    uint32_t batch_count = (chunks->size() + batch_size - 1) / batch_size;

    size_t map_count = m_terrain_storage.get_total_maps();
    size_t kilobyte_size = map_count * sizeof(HeightMapData) / 1024;
    LOG("heightmap before: {}kB", kilobyte_size);

    if (kilobyte_size > 64)
    {
        size_t target_total_maps = (64 * 1024) / sizeof(HeightMapData);
        size_t excess_maps = map_count - target_total_maps;
        size_t excess_maps_per_region = excess_maps / TerrainStorage::NUM_REGIONS;
        m_terrain_storage.free_memory(excess_maps_per_region);
    }
    LOG("heightmap after: {}kB", kilobyte_size);

    if (batch_count > 0)
    {
        UpdateGreedyMeshTask task;
        task.gpu_buffer_mapping = &m_world_buffer_mapping;
        task.chunks = chunks;
        task.chunks_removed = chunks_removed;
        task.manager = &m_world_buffer_manager;
        task.voxels_per_axis = m_data.voxels_per_chunk_axis;
        task.world_data = &m_data;
        task.edits = &m_edits;
        task.tasks_counter = counter;
        task.chunks_to_commit = &m_chunks_to_commit;
        task.chunks_to_commit_vec = &m_chunks_to_commit_vec;
        task.remesh = remesh;
        task.deltas = deltas;
        task.deltas_to_commit = &m_deltas_to_commit;
        task.terrain_storage = &m_terrain_storage;

        task.debug_ctx = &m_debug_context;

        m_debug_context.aabbs.clear();

        m_delta_chunks_remaining.resize(deltas->size());
        m_chunk_to_delta.resize(chunks->size());

        for (size_t d = 0; d < deltas->size(); d++)
        {
            const ChunkDelta& delta = (*deltas)[d];

            for (size_t c = delta.created.begin; c < delta.created.end; c++)
            {
                m_chunk_to_delta[c] = d;
            }
            m_delta_chunks_remaining[d] = delta.created.size();
        }

        task.chunk_to_delta = &m_chunk_to_delta;
        task.delta_chunks_remaining = &m_delta_chunks_remaining;

        TaskGen generator;

        m_chunks_to_commit_vec.resize(chunks->size());
        generator.task = task;
        generator.data_count = chunks->size();
        generator.batch_size = batch_size;

        if (batch_count > 0)
        {
            m_total_chunks_count = 0;
            m_total_chunks_time_s = 0;
            m_empty_chunks_count = 0;
            m_nonempty_chunks_count = 0;
        }

        is_dispatched = true;

        m_chunks_start_time = std::chrono::high_resolution_clock::now();
        m_tasks.submit_batch(*m_data.thread_pool, batch_count, counter, generator);
    }
}

void World::update(const glm::vec3& player_position, float fov)
{
    if (m_pause_update)
        return;
    // m_clipmap.for_each_chunk_removed([this](const ChunkKey& key) { erase_chunk(key); });

    // ChunkMesherTaskData data;
    // while (m_chunks_to_commit.TryDequeue(data))
    // {
    //     if (data.remesh)
    //         erase_chunk(data.key);
    //     if (data.cmd.count > 0)
    //     {
    //         m_chunk_aabbs.insert(data.key, data.aabb);
    //         m_chunk_draw_cmds.insert(data.key, data.cmd);
    //     }
    // }
    while (!m_deferred_frees.empty() && m_deferred_frees.front().timestamp <= m_current_frame - 3)
    {
        auto& item = m_deferred_frees.front();
        m_world_buffer_manager.free(item.offset_bytes, item.size_bytes);
        m_deferred_frees.pop();
        m_chunks_dirty = true;
    }
    ChunkMesherDeltaTaskData data;
    while (m_deltas_to_commit.TryDequeue(data))
    {
        auto& chunks = *data.chunks;
        auto& chunks_removed = *data.chunks_removed;
        for (int i = data.delta.removed.begin; i < data.delta.removed.end; i++)
        {
            erase_chunk(chunks_removed[i]);
            m_chunks_dirty = true;
        }
        for (int i = data.delta.created.begin; i < data.delta.created.end; i++)
        {
            ChunkMesherTaskData chunk = m_chunks_to_commit_vec[i];
            ChunkKey key = chunk.key;
            if (chunk.cmd.count > 0)
            {
                m_nonempty_chunks_count++;
                m_chunk_aabbs.insert(key, chunk.aabb);
                m_chunk_draw_cmds.insert(key, chunk.cmd);
                m_chunks_dirty = true;
            }
            else
                m_empty_chunks_count++;
        }
    }
    m_current_frame++;
    if (!m_tasks.all_tasks_completed(&m_chunks_to_remesh_counter))
        return;

    if (!m_tasks.all_tasks_completed(&m_chunks_to_mesh_counter))
        return; // cant use m_edits while this is running

    if (is_dispatched)
    {
        m_chunks_end_time = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration<double>(m_chunks_end_time - m_chunks_start_time);
        m_total_chunks_time_s += duration.count();
        m_total_chunks_count = m_empty_chunks_count + m_nonempty_chunks_count;
        is_dispatched = false;
    }

    if (m_deltas_to_commit.Size() > 0)
        return;

    if (!m_placed_instances.empty())
    {
        WorldInstance instance = m_placed_instances.front();
        m_placed_instances.pop();

        OctreeStructure* structure = m_edits.get_structure(instance.structure_idx);
        if (!structure)
            return;

        m_edits.place_structure(instance.structure_idx, instance.position);

        aabb3d bounds;
        structure->get_bounds(&bounds.min, &bounds.max);
        bounds.min += instance.position;
        bounds.max += instance.position;

        m_chunks_to_remesh.clear();
        m_chunk_deltas.clear();

        m_clipmap.for_each_chunk_in_area(bounds,
                                         [this](const ChunkKey& key)
                                         {
                                             ChunkDelta delta;
                                             delta.created.begin = m_chunks_to_remesh.size();
                                             delta.removed.begin = m_chunks_to_remesh.size();

                                             m_chunks_to_remesh.push_back(key);

                                             delta.created.end = m_chunks_to_remesh.size();
                                             delta.removed.end = m_chunks_to_remesh.size();
                                             m_chunk_deltas.push_back(delta);
                                         });

        submit_tasks(&m_chunks_to_remesh, &m_chunks_to_remesh, &m_chunk_deltas, true,
                     &m_chunks_to_remesh_counter);
        return;
    }

    {
        bool past_range = glm::distance(player_position, m_last_update_pos) >
                          m_data.update_distance;
        if (past_range)
        {
            m_last_update_pos = player_position;
            double t0 = glfwGetTime();
            m_clipmap.generate_by_perspective(m_settings.min_depth, m_settings.max_depth,
                                              player_position, fov, m_settings.radius);
            double t1 = glfwGetTime();
            // LOG("clipmap time {}ms", 1000 * (t1 - t0));
            submit_tasks(&m_clipmap.get_leaves_created(), &m_clipmap.get_leaves_removed(),
                         &m_clipmap.get_chunk_deltas(), false, &m_chunks_to_mesh_counter);
        }
    };
}

void draw_aabb(const ChunkKey& key, packed_aabb64 packed_aabb, const WorldData& m_data,
               ShaderProgram& sp)
{
    float chunk_size = m_data.chunk_size(key.lod);
    float voxel_size = m_data.voxel_size(key.lod);

    glm::vec3 aabb_origin;
    aabb_origin = key.coord;
    aabb_origin *= chunk_size;

    glm::ivec3 min, max;
    unpack_aabb64(packed_aabb, &min, &max);

    sp.uniform3f("u_cube_min", aabb_origin + glm::vec3(min) * voxel_size);
    sp.uniform3f("u_cube_size", voxel_size * glm::vec3(max - min));
    glDrawArrays(GL_LINES, 0, 24);
}

void World::render(const glm::vec3& world_origin, const FirstPersonCamera& camera,
                   const glm::ivec3& camera_chunk_coord, float camera_chunk_size)
{
    if (m_chunk_draw_cmds.get_keys().size() > 0)
    {
        m_sp.bind();
        m_sp.uniform1ui("u_offset", 0u);
        m_sp.uniformMat4("u_view_matrix", camera.GetViewMatrix());
        m_sp.uniformMat4("u_proj_matrix", camera.GetProjectionMatrix());

        glBindVertexArray(m_dummy_vao);

        m_sp.uniform1f("u_world_size", m_data.world_size());
        m_sp.uniform3f("u_world_origin", world_origin);

        m_sp.uniform1ui("u_render_cube", 0u);
        m_sp.uniform1ui("u_voxel_count", m_data.voxels_per_chunk_axis);
        m_sp.uniformTex2D("u_texture_atlas", texture_atlas, 0);
        m_sp.uniform3i("u_camera_chunk_coord", camera_chunk_coord);
        m_sp.uniform1f("u_camera_chunk_size", camera_chunk_size);

        if (m_chunks_dirty)
        {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_chunk_aabbs_buffer.Handle());
            glBufferData(GL_SHADER_STORAGE_BUFFER,
                         m_chunk_draw_cmds.get_keys().size() * sizeof(ChunkKey),
                         m_chunk_draw_cmds.get_keys().data(), GL_STREAM_DRAW);

            glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_chunk_draw_cmds_buffer.Handle());
            glBufferData(GL_SHADER_STORAGE_BUFFER,
                         m_chunk_draw_cmds.get_values().size() * sizeof(DrawArraysIndirectCommand),
                         m_chunk_draw_cmds.get_values().data(), GL_STREAM_DRAW);
            m_chunks_dirty = false;
        }

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m_world_buffer.Handle());
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, m_chunk_aabbs_buffer.Handle());
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, m_chunk_draw_cmds_buffer.Handle());

        glMultiDrawArraysIndirect(GL_TRIANGLES, 0, m_chunk_draw_cmds.get_values().size(),
                                  sizeof(DrawArraysIndirectCommand));

        m_sp.uniform1ui("u_render_cube", 1u);
        if (display_chunks)
        {

            for (int i = 0; i < m_chunk_aabbs.get_keys().size(); i++)
            {
                ChunkKey key = m_chunk_aabbs.get_keys()[i];
                packed_aabb64 packed_aabb = m_chunk_aabbs.get_values()[i];
                draw_aabb(key, packed_aabb, m_data, m_sp);
            }
        }

        if (display_chunks_diff)
        {

            for (int i = 0; i < m_debug_context.aabbs.size(); i++)
            {
                ChunkKey key = m_debug_context.aabbs[i];
                packed_aabb64 packed_aabb = make_aabb_64({0, 0, 0}, {63, 63, 63});
                draw_aabb(key, packed_aabb, m_data, m_sp);
            }
        }
        m_sp.unbind();
    }
}

void World::destroy() { m_edits.cleanup(); }

structure_id World::create_structure(OctreeStructure* structure)
{
    return m_edits.create_structure(structure);
}

void World::place_structure(structure_id handle, const glm::vec3& position)
{
    WorldInstance instance = {handle, position};
    m_placed_instances.push(instance);
}

void World::update_settings(const OctreeClipmapGenerateSettings& settings)
{
    m_settings = settings;
}

void World::regenerate_chunks(const glm::vec3& player_position) {}

void World::get_loaded_chunks_in_area(std::vector<ChunkKey>* out_chunks, const aabb3d& bounds)
{
    for (size_t i = 0; i < m_chunk_aabbs.get_keys().size(); i++)
    {
        ChunkKey key = m_chunk_aabbs.get_keys()[i];

        aabb3d aabb;
        aabb.min = m_data.chunk_origin(key);
        aabb.max = aabb.min + m_data.chunk_size(key.lod);

        if (aabb.intersects(bounds))
            out_chunks->push_back(key);
    }
}

void World::get_chunks_in_area(std::vector<ChunkKey>* out_chunks, const aabb3d& bounds)
{
    m_clipmap.for_each_chunk_in_area(bounds, [out_chunks](const ChunkKey& key)
                                     { out_chunks->push_back(key); });
}
