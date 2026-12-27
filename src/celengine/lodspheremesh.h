// lodspheremesh.h
//
// Copyright (C) 2001-present, Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include <Eigen/Core>

#include <celrender/device.h>
#include <celrender/sampledtexture.h>
#include <celrender/vertexobject.h>

class Texture;

namespace celestia::math
{
class Frustum;
}

class CelestiaGLProgram;

class LODSphereMesh
{
public:
    static constexpr std::size_t MAX_SPHERE_MESH_TEXTURES = 7;
    static constexpr std::size_t NUM_SPHERE_VERTEX_BUFFERS = 2;

    explicit LODSphereMesh(celestia::gpu::Device& device) : m_device(device) {}

    LODSphereMesh(const LODSphereMesh&) = delete;
    LODSphereMesh& operator=(const LODSphereMesh&) = delete;
    LODSphereMesh(LODSphereMesh&&) = delete;
    LODSphereMesh& operator=(LODSphereMesh&&) = delete;

    static float innerRadius(float pixWidth);

    void render(unsigned int attributes, const celestia::math::Frustum&, float pixWidth,
                std::span<Texture* const> tex, CelestiaGLProgram *);
    void render(const celestia::math::Frustum&, float pixWidth,
                std::span<Texture* const> tex, CelestiaGLProgram *);

    enum
    {
        Normals    = 0x01,
        Tangents   = 0x02,
    };

 private:
    celestia::gpu::Device& m_device;
    struct RenderInfo
    {
        RenderInfo(int _step,
                   unsigned int _attr,
                   const celestia::math::Frustum& _frustum) :
            step(_step),
            attributes(_attr),
            frustum(_frustum)
        {};

        int step;
        unsigned int attributes;  // vertex attributes
        const celestia::math::Frustum& frustum;   // frustum, for culling
        std::array<Eigen::Vector3f, 8> fp{};    // frustum points, for culling
        std::array<int, MAX_SPHERE_MESH_TEXTURES> texLOD{};
    };

    void renderPatches(int phi0, int theta0,
                       int extent,
                       int level,
                       const RenderInfo&,
                       CelestiaGLProgram *);

    struct CachedIndexBuffer
    {
        celestia::gpu::Buffer::SharedPtr buffer;
        int indexCount{ 0 };
        std::array<celestia::gpu::Buffer::SharedPtr, 4> fullSphereVertices;
        // Four packed layouts, each with or without a normal aliasing position.
        // The last slot in each row uses the cached whole-sphere buffer.
        std::array<std::array<celestia::gpu::VertexObject, NUM_SPHERE_VERTEX_BUFFERS + 1>, 8> inputs;
    };

    CachedIndexBuffer* getOrCreateIndexBuffer(int nSlices);

    void renderSection(int phi0, int theta0, int extent, const RenderInfo&, CelestiaGLProgram *);

    int vertexSize{ 0 };

    std::vector<float> vertices{};

    int nTexturesUsed{ 0 };
    std::array<Texture*, MAX_SPHERE_MESH_TEXTURES> textures{};
    std::array<std::optional<const celestia::gpu::SampledTexture*>, MAX_SPHERE_MESH_TEXTURES> subtextures{};

    std::size_t currentVB{ 0 };
    std::array<celestia::gpu::Buffer::SharedPtr, NUM_SPHERE_VERTEX_BUFFERS> vertexBuffers;

    // Index buffer cache (key = nSlices)
    std::unordered_map<int, CachedIndexBuffer> indexBufferCache{};
};
