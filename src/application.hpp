#pragma once
#include "engine.h"

#include "world.hpp"

class Application
{
public:
    Application(int width, int height);
    ~Application();

    void init();
    void run();
    void cleanup();

    int width, height;
    Engine engine;
    ThreadPool thread_pool;
    InputState input;

    World world;
    OctreeClipmapGenerateSettings clipmap_settings;

    Entity player;
    FirstPersonCameraSettings camera_settings;
    FirstPersonCamera camera;

    glm::ivec3 camera_chunk_coord = {220, 600, 300};
    float camera_chunk_size = 8.f;
    float camera_speed = 512.f;

    uint32_t texture_atlas;
    uint32_t dummy_vao;

    uint64_t frame_index = 0;
    float sphere_radius = 128.f;

    struct DisplaySettings
    {
        bool chunk_aabb = false;
        bool ui = true;
    } display_settings;

    enum Structure : int
    {
        Structure_VOX,
        Structure_SPHERE,
        Structure_SPHERE_REMOVE,
        Structure_MESH,
        Structure_NONE
    };

    int selected_structure = Structure_SPHERE;

private:
    glm::vec3 camera_world_pos() const;
    void handle_input();

    int frame_update();
    int frame_render();
    int frame_render_ui();

    static int update_trampoline(void* user_data);
    static int render_trampoline(void* user_data);
    static int render_ui_trampoline(void* user_data);
};
