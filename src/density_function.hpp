#pragma once

#include "terrain_gen.hpp"
#include <glm/glm.hpp>

class IDensityFunction
{
public:
	static bool is_homogeneous( glm::vec2 minmax ) { return glm::sign( minmax.x ) == glm::sign( minmax.y ); }
	virtual float get( const glm::vec2& p ) = 0;
	virtual glm::vec2 get_minmax( const glm::vec2& p, const glm::vec2& b ) = 0;
};

glm::vec2 nonzero_sign( glm::vec2 p ) { return glm::vec2( p.x >= 0.0f ? 1.0f : -1.0f, p.y >= 0.0f ? 1.0f : -1.0f ); }

float sd_box_nearest( glm::vec2 p, glm::vec2 b )
{
	glm::vec2 d = glm::abs( p ) - b;
	return glm::min( glm::max( d.x, d.y ), 0.f ) + glm::length( glm::max( d, 0.f ) );
}
float sd_box_furthest( glm::vec2 p, glm::vec2 b ) { return glm::length( b * nonzero_sign( p ) + p ); }

class CircleDensityFunction : public IDensityFunction
{
public:
	CircleDensityFunction( glm::vec2 p, float r )
	{
		origin = p;
		radius = r;
	}

	float get( const glm::vec2& p ) override { return glm::distance( p, origin ) - radius; }
	glm::vec2 get_minmax( const glm::vec2& p, const glm::vec2& b ) override
	{
		glm::vec2 minmax;
		minmax.x = sd_box_nearest( origin - p, b );
		minmax.y = sd_box_furthest( origin - p, b );
		return minmax - radius;
	}
	glm::vec2 origin;
	float radius;
};

class NoiseDensityFunction : public IDensityFunction
{
public:
	float get( const glm::vec2& p ) override { return TerrainGen::map( { p.x, p.y, 0 } ); }
	glm::vec2 get_minmax( const glm::vec2& p, const glm::vec2& b ) override
	{
		return TerrainGen::minmax_map( { p.x, p.y, 0 }, { b.x, b.y, 0 } );
	}
};