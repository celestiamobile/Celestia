// lodspheremesh.cpp
//
// Copyright (C) 2000-2009, theCelestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "lodspheremesh.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <limits>
#include <numbers>

#include <celrender/capabilities.h>
#include <celengine/shadermanager.h>
#include <celengine/surfaceparams.h>
#include <celengine/texture.h>
#include <celmath/frustum.h>
#include <celmath/mathlib.h>

namespace gpu = celestia::gpu;
namespace math = celestia::math;

namespace
{

constexpr const int maxDivisions   = 16384;
constexpr const int thetaDivisions = maxDivisions;
constexpr const int phiDivisions   = maxDivisions / 2;
constexpr std::size_t uniformPageSize = 32;
constexpr const int minStep        = 128;

constexpr int maxThetaSteps = thetaDivisions / minStep;
constexpr int maxPhiSteps   = phiDivisions / minStep;
constexpr int nIndices      = maxPhiSteps * 2 * (maxThetaSteps + 2) - 2;
static_assert(nIndices < std::numeric_limits<unsigned short>::max());


using ThetaArray = std::array<float, thetaDivisions + 1>;
using PhiArray   = std::array<float, phiDivisions + 1>;


void
createThetaArrays(ThetaArray& sinTheta, ThetaArray& cosTheta)
{
    static_assert((thetaDivisions % 4) == 0);
    constexpr auto thetaDivisionsDbl = static_cast<double>(thetaDivisions);
    constexpr int thetaDivisions_2 = thetaDivisions / 2;
    constexpr int thetaDivisions_4 = thetaDivisions / 4;
    int i = 0;
    for (;;)
    {
        double stheta;
        double ctheta;
        // Ensure values at multiples of 90 degrees are exact
        if (i == 0)
        {
            stheta = 0;
            ctheta = 1;
        }
        else if (i == thetaDivisions_4)
        {
            stheta = 1;
            ctheta = 0;
        }
        else
        {
            double theta = static_cast<double>(i) / thetaDivisionsDbl * 2.0 * std::numbers::pi;
            math::sincos(theta, stheta, ctheta);
        }

        sinTheta[i] = static_cast<float>(stheta);
        cosTheta[i] = static_cast<float>(ctheta);

        // Populate other quadrants by symmetry
        // Ensure that the 360 degrees value has same sign of signed zero as 0 degrees
        sinTheta[thetaDivisions - i] = i == 0 ? sinTheta[i] : -sinTheta[i];
        cosTheta[thetaDivisions - i] = cosTheta[i];

        if (i == thetaDivisions_4)
            break;

        sinTheta[thetaDivisions_2 - i] =  sinTheta[i];
        cosTheta[thetaDivisions_2 - i] = -cosTheta[i];

        if (i != 0)
        {
            sinTheta[thetaDivisions_2 + i] = -sinTheta[i];
            cosTheta[thetaDivisions_2 + i] = -cosTheta[i];
        }

        ++i;
    }
}


void
createPhiArrays(PhiArray& sinPhi, PhiArray& cosPhi)
{
    static_assert((phiDivisions % 2) == 0);
    constexpr auto phiDivisionsDbl = static_cast<double>(phiDivisions);
    constexpr int phiDivisions_2 = phiDivisions / 2;
    int i = 0;
    for (;;)
    {
        double sphi;
        double cphi;
        // Ensure values at multiples of 90 degrees are exact
        if (i == 0)
        {
            sphi = -1;
            cphi = 0;
        }
        else if (i == phiDivisions_2)
        {
            sphi = 0;
            cphi = 1;
        }
        else
        {
            double phi = (static_cast<double>(i) / phiDivisionsDbl - 0.5) * std::numbers::pi;
            math::sincos(phi, sphi, cphi);
        }

        sinPhi[i] = static_cast<float>(sphi);
        cosPhi[i] = static_cast<float>(cphi);
        if (i == phiDivisions_2)
            break;

        // Populate other quadrant by symmetry
        sinPhi[phiDivisions - i] = -sinPhi[i];
        cosPhi[phiDivisions - i] =  cosPhi[i];

        ++i;
    }
}


struct TrigArrays
{
    TrigArrays();
    TrigArrays(const TrigArrays&) = delete;
    TrigArrays& operator=(const TrigArrays&) = delete;
    TrigArrays(TrigArrays&&) = delete;
    TrigArrays& operator=(TrigArrays&&) = delete;

    ThetaArray sinTheta;
    ThetaArray cosTheta;
    PhiArray   sinPhi;
    PhiArray   cosPhi;
};


TrigArrays::TrigArrays()
{
    createThetaArrays(sinTheta, cosTheta);
    createPhiArrays(sinPhi, cosPhi);
}


const TrigArrays trigArrays;


// TODO: figure out how to use std eigen's methods instead
Eigen::Vector3f
intersect3(const math::Frustum::PlaneType& p0,
           const math::Frustum::PlaneType& p1,
           const math::Frustum::PlaneType& p2)
{
    Eigen::Matrix3f m;
    m.row(0) = p0.normal();
    m.row(1) = p1.normal();
    m.row(2) = p2.normal();
    float d = m.determinant();

    return (p0.offset() * p1.normal().cross(p2.normal()) +
            p1.offset() * p2.normal().cross(p0.normal()) +
            p2.offset() * p0.normal().cross(p1.normal())) * (1.0f / d);
}


int
getSphereLOD(float discSizeInPixels)
{
    if (discSizeInPixels < 10)
        return -3;
    if (discSizeInPixels < 20)
        return -2;
    if (discSizeInPixels < 50)
        return -1;
    if (discSizeInPixels < 200)
        return 0;
    if (discSizeInPixels < 1200)
        return 1;
    if (discSizeInPixels < 7200)
        return 2;
    if (discSizeInPixels < 53200)
        return 3;

    return 4;
}

int
sphereDivisions(float pixWidth)
{
    return std::clamp(1 << (6 + getSphereLOD(pixWidth)), 2, maxDivisions);
}



Eigen::Vector3f
spherePoint(int theta, int phi)
{
    return Eigen::Vector3f(trigArrays.cosPhi[phi] * trigArrays.cosTheta[theta],
                           trigArrays.sinPhi[phi],
                           trigArrays.cosPhi[phi] * trigArrays.sinTheta[theta]);
}


struct TextureCoords
{
    explicit TextureCoords(int _nTexturesUsed) : nTexturesUsed(_nTexturesUsed) {}

    TextureCoords(const TextureCoords&) = delete;
    TextureCoords& operator=(const TextureCoords&) = delete;
    TextureCoords(TextureCoords&&) = delete;
    TextureCoords& operator=(TextureCoords&&) = delete;

    int nTexturesUsed;
    std::array<float, LODSphereMesh::MAX_SPHERE_MESH_TEXTURES> du{};
    std::array<float, LODSphereMesh::MAX_SPHERE_MESH_TEXTURES> dv{};
    std::array<float, LODSphereMesh::MAX_SPHERE_MESH_TEXTURES> u0{};
    std::array<float, LODSphereMesh::MAX_SPHERE_MESH_TEXTURES> v0{};
};


template<bool HasTangents>
void
createVertices(std::vector<float>& vertices,
               int phi0, int phi1,
               int theta0, int theta1,
               int step,
               const TextureCoords& tc)
{
    std::vector<float>::size_type index = 0;
    for (int phi = phi0; phi <= phi1; phi += step)
    {
        float cphi = trigArrays.cosPhi[phi];
        float sphi = trigArrays.sinPhi[phi];

        for (int theta = theta0; theta <= theta1; theta += step)
        {
            float ctheta = trigArrays.cosTheta[theta];
            float stheta = trigArrays.sinTheta[theta];

            vertices[index] = cphi * ctheta;
            vertices[index + 1] = sphi;
            vertices[index + 2] = cphi * stheta;
            index += 3;

            if constexpr (HasTangents)
            {
                // Compute the tangent--required for bump mapping
                vertices[index] = stheta;
                vertices[index + 1] = 0.0f;
                vertices[index + 2] = -ctheta;
                index += 3;
            }

            if (tc.nTexturesUsed > 0)
            {
                vertices[index] = static_cast<float>(theta);
                vertices[index + 1] = static_cast<float>(phi);
                index += 2;
            }
        }
    }
}


} // end unnamed namespace

void
LODSphereMesh::beginFrame()
{
    for (auto& pool : uniformPools)
        pool.next = 0;
    for (auto& entry : indexBufferCache)
        entry.second.nextPatch = 0;
}

float
LODSphereMesh::innerRadius(float pixWidth)
{
    // Every vertex is at most two half-steps from the cell center.
    // The same supporting plane therefore bounds both triangles.
    int divisions = sphereDivisions(pixWidth);
    return std::cos(2.0f * std::numbers::pi_v<float> / static_cast<float>(divisions));
}

void
LODSphereMesh::render(const math::Frustum& frustum,
                      float pixWidth,
                      std::span<Texture* const> tex,
                      CelestiaGLProgram *program)
{
    render(Normals, frustum, pixWidth, tex, program);
}

void LODSphereMesh::render(unsigned int attributes,
                           const math::Frustum& frustum,
                           float pixWidth,
                           std::span<Texture* const> tex,
                           CelestiaGLProgram *program, Surface* surface)
{
    assert(program || (tex.empty() && !surface));
    int step = maxDivisions / sphereDivisions(pixWidth);
    int thetaExtent = maxDivisions;
    int phiExtent = thetaExtent / 2;

    int split = 1;
    if (step < minStep)
    {
        split = minStep / step;
        thetaExtent /= split;
        phiExtent /= split;
    }

    auto nTextures = static_cast<int>(tex.size());

    RenderInfo ri(step, attributes, frustum);
    ri.surface = surface;

    // If one of the textures is split into subtextures, we may have to
    // use extra patches, since there can be at most one subtexture per patch.
    int minSplit = 1;
    for (int i = 0; i < nTextures; i++)
    {
        double pixelsPerTexel = pixWidth * 2.0f /
            (static_cast<float>(tex[i]->getWidth()) / 2.0f);
        double l = std::log2(pixelsPerTexel);

        int lod = std::max(std::min(tex[i]->getLODCount() - 1, static_cast<int>(l)), 0);
        // Each patch must span at least one latitude step. Deep virtual
        // textures may need a coarser level even when their root fits.
        for (;; --lod)
        {
            int tiles = std::max(tex[i]->getUTileCount(lod), tex[i]->getVTileCount(lod));
            if (tiles <= phiDivisions)
            {
                ri.texLOD[i] = lod;
                minSplit = std::max(minSplit, tiles);
                break;
            }
            if (lod == 0)
                return;
        }
    }

    if (split < minSplit)
    {
        thetaExtent /= (minSplit / split);
        phiExtent /= (minSplit / split);
        split = minSplit;
        if (phiExtent <= ri.step)
            ri.step /= ri.step / phiExtent;
    }

    if (split > 1 && !vertexBuffers.front() && !m_device.requiresExplicitPasses())
    {
        gpu::clearErrors();
        for (auto& buffer : vertexBuffers)
            buffer = m_device.createBuffer(gpu::Buffer::Type::Vertex);
        if (gpu::hasError())
        {
            vertexBuffers = {};
            return;
        }
    }

    // Set the current textures
    nTexturesUsed = nTextures;
    for (int i = 0; i < nTextures; i++)
    {
        tex[i]->beginUsage();
        textures[i] = tex[i];
        subtextures[i].reset();
    }

    // Compute the size of a vertex
    vertexSize = 3;
    if ((attributes & Tangents) != 0)
        vertexSize += 3;
    if (nTextures > 0)
        vertexSize += 2;

    // An entirely culled ground mesh can still have visible clouds above it.
    if (surface)
        surface->result = SurfaceDraw::Culled;
    else
        ri.immediate.emplace(m_device);
    if (split == 1)
    {
        renderSection(0, 0, thetaExtent, ri, program);
    }
    else
    {
        currentVB = 0;

        // Compute the vertices of the view frustum.  These will be used for
        // culling patches.
        ri.fp[0] = intersect3(frustum.plane(math::FrustumPlane::Near),
                              frustum.plane(math::FrustumPlane::Top),
                              frustum.plane(math::FrustumPlane::Left));
        ri.fp[1] = intersect3(frustum.plane(math::FrustumPlane::Near),
                              frustum.plane(math::FrustumPlane::Top),
                              frustum.plane(math::FrustumPlane::Right));
        ri.fp[2] = intersect3(frustum.plane(math::FrustumPlane::Near),
                              frustum.plane(math::FrustumPlane::Bottom),
                              frustum.plane(math::FrustumPlane::Left));
        ri.fp[3] = intersect3(frustum.plane(math::FrustumPlane::Near),
                              frustum.plane(math::FrustumPlane::Bottom),
                              frustum.plane(math::FrustumPlane::Right));
        ri.fp[4] = intersect3(frustum.plane(math::FrustumPlane::Far),
                              frustum.plane(math::FrustumPlane::Top),
                              frustum.plane(math::FrustumPlane::Left));
        ri.fp[5] = intersect3(frustum.plane(math::FrustumPlane::Far),
                              frustum.plane(math::FrustumPlane::Top),
                              frustum.plane(math::FrustumPlane::Right));
        ri.fp[6] = intersect3(frustum.plane(math::FrustumPlane::Far),
                              frustum.plane(math::FrustumPlane::Bottom),
                              frustum.plane(math::FrustumPlane::Left));
        ri.fp[7] = intersect3(frustum.plane(math::FrustumPlane::Far),
                              frustum.plane(math::FrustumPlane::Bottom),
                              frustum.plane(math::FrustumPlane::Right));

        const int extent = maxDivisions / 2;
        for (int i = 0; i < 2; i++)
        {
            for (int j = 0; j < 2; j++)
            {
                renderPatches(i * extent / 2, j * extent,
                              extent, split / 2, ri, program);
            }
        }
    }

    for (int i = 0; i < nTextures; i++)
    {
        tex[i]->endUsage();
    }

    if (nTextures > 1 && !m_device.requiresExplicitPasses())
        gpu::TextureSlot::restoreDefault();
}


void
LODSphereMesh::renderPatches(int phi0, int theta0,
                             int extent,
                             int level,
                             const RenderInfo& ri,
                             CelestiaGLProgram *program)
{
    if (ri.surface && ri.surface->result == SurfaceDraw::Rejected)
        return;

    int thetaExtent = extent;
    int phiExtent = extent / 2;

    // Compute the plane separating this section of the sphere from
    // the rest of the sphere.  If the view frustum lies entirely
    // on the side of the plane that does not contain the sphere
    // patch, we cull the patch.
    Eigen::Vector3f p0 = spherePoint(theta0, phi0);
    Eigen::Vector3f p1 = spherePoint(theta0 + thetaExtent, phi0);
    Eigen::Vector3f p2 = spherePoint(theta0 + thetaExtent,
                                     phi0 + phiExtent);
    Eigen::Vector3f p3 = spherePoint(theta0, phi0 + phiExtent);
    Eigen::Vector3f v0 = p1 - p0;
    Eigen::Vector3f v2 = p3 - p2;
    Eigen::Vector3f normal = v0.squaredNorm() > v2.squaredNorm()
        ? (p0 - p3).cross(v0)
        : (p2 - p1).cross(v2);

    // If the normal is near zero length, something's going wrong
    assert(normal.norm() != 0.0f);
    normal.normalize();

    // First cull test - if all frustum points are on the wrong side of the
    // separating plane, cull the patch
    if (math::Frustum::PlaneType separatingPlane(normal, p0);
        std::all_of(ri.fp.cbegin(), ri.fp.cend(),
                    [&separatingPlane](const Eigen::Vector3f& fp)
                    {
                        return separatingPlane.signedDistance(fp) <= 0.0f;
                    }))
    {
        return;
    }

    // Second cull test uses the bounding sphere of the patch
#if 0
    // Is this a better choice for the patch center?
    Eigen::Vector3f patchCenter = spherePoint(theta0 + thetaExtent / 2,
                                              phi0 + phiExtent / 2);
#else
    // . . . or is the average of the points better?
    Eigen::Vector3f patchCenter = (p0 + p1 + p2 + p3) * 0.25f;
#endif

    if (float boundingRadius2 = std::max({(patchCenter - p0).squaredNorm(),
                                          (patchCenter - p1).squaredNorm(),
                                          (patchCenter - p2).squaredNorm(),
                                          (patchCenter - p3).squaredNorm()});
        ri.frustum.testSphere(patchCenter, std::sqrt(boundingRadius2)) == math::FrustumAspect::Outside)
    {
        return;
    }

    if (level == 1)
    {
        renderSection(phi0, theta0, thetaExtent, ri, program);
        return;
    }

    for (int i = 0; i < 2; i++)
    {
        for (int j = 0; j < 2; j++)
        {
            renderPatches(phi0 + phiExtent / 2 * i,
                          theta0 + thetaExtent / 2 * j,
                          extent / 2,
                          level / 2,
                          ri,
                          program);
        }
    }
}


void
LODSphereMesh::renderSection(int phi0, int theta0, int extent,
                             const RenderInfo& ri, CelestiaGLProgram *program)

{
    // A failed visible patch leaves the surface incomplete even if earlier patches drew.
    if (ri.surface)
    {
        ri.surface->result = SurfaceDraw::Rejected;
        if (ri.surface->params && !ri.surface->bound)
        {
            const auto& pool = uniformPools[program->surfaceLayout() + (ri.surface->localShadow ? 5 : 0)];
            const auto page = pool.next / uniformPageSize;
            if (page < pool.pages.size() && !pool.pages[page])
                return;
        }
    }

    // Calculate the index buffer configuration for this section
    int thetaExtent = extent;
    int phiExtent = extent / 2;
    int nSlices = thetaExtent / ri.step;

    // Get or create the cached index buffer
    CachedIndexBuffer* cachedIB = getOrCreateIndexBuffer(nSlices);
    TextureCoords tc{ nTexturesUsed };

    // Whole spheres share vertex data at a given LOD and layout. Texture
    // transforms are uniforms; split patches also depend on their origin.
    const bool fullSphere = extent == maxDivisions;
    const bool tangents = (ri.attributes & Tangents) != 0;
    auto* params = ri.surface ? ri.surface->params : nullptr;
    // The explicit surface shader uses the position directly as the normal.
    const bool normals = !params && (ri.attributes & Normals) != 0;
    const auto layout = (tangents ? 2 : 0) + (nTexturesUsed > 0 ? 1 : 0);
    const auto slot = fullSphere ? NUM_SPHERE_VERTEX_BUFFERS : currentVB;
    const auto inputLayout = layout + (normals ? 4 : 0);
    auto* inputSlot = &cachedIB->inputs[inputLayout][slot];
    auto* vertexBuffer = fullSphere ? &cachedIB->fullSphereVertices[layout] : &vertexBuffers[currentVB];
    std::size_t vertexOffset = 0;
    bool reusePatch = false;
    // Queue writes precede submission. Pack small patches into disjoint ranges
    // instead of rotating the GL buffers or allocating a buffer per tile.
    if (!fullSphere && params)
    {
        const std::size_t patchSize = (nSlices + 1) * (nSlices / 2 + 1) * 8 * sizeof(float);
        const auto perPage = std::max<std::size_t>(1, 256 * 1024 / patchSize);
        const auto pageIndex = cachedIB->nextPatch / perPage;
        if (pageIndex == cachedIB->pages.size())
        {
            auto& page = cachedIB->pages.emplace_back();
            page.vertices = m_device.createBuffer(gpu::Buffer::Type::Vertex, patchSize * perPage, gpu::Buffer::Usage::Stream);
        }
        auto& page = cachedIB->pages[pageIndex];
        if (!page.vertices)
            return;
        inputSlot = &page.input;
        vertexBuffer = &page.vertices;
        vertexOffset = (cachedIB->nextPatch++ % perPage) * patchSize;
        // A dedicated page keeps its entire grid. The index cache already keys nSlices.
        if (perPage == 1)
        {
            const std::array patch{ phi0, theta0, ri.step, layout };
            reusePatch = page.patch == patch;
            page.patch = patch;
        }
    }
    auto& buffer = *vertexBuffer;
    if (!reusePatch && (!fullSphere || !buffer))
    {
        assert(nSlices <= maxThetaSteps && phiExtent / ri.step <= maxPhiSteps);
        vertices.resize((phiExtent / ri.step + 1) * (nSlices + 1) * vertexSize);
        if (tangents)
            createVertices<true>(vertices, phi0, phi0 + phiExtent, theta0, theta0 + thetaExtent, ri.step, tc);
        else
            createVertices<false>(vertices, phi0, phi0 + phiExtent, theta0, theta0 + thetaExtent, ri.step, tc);

        if (fullSphere)
        {
            buffer = m_device.createBuffer(gpu::Buffer::Type::Vertex, std::as_bytes(std::span{vertices}));
        }
        else if (params)
        {
            buffer->setSubData(vertexOffset, std::as_bytes(std::span{vertices}));
        }
        else
        {
            buffer->setData(std::as_bytes(std::span{vertices}), gpu::Buffer::Usage::Stream);
            currentVB = (currentVB + 1) % NUM_SPHERE_VERTEX_BUFFERS;
        }
    }

    auto& input = *inputSlot;
    if (!input.created() || (!fullSphere && params))
    {
        using VO = gpu::VertexObject;
        if (input.created())
        {
            // Explicit encoders consume the offsets immediately, not at submission.
            input.clearAttributes();
        }
        else
        {
            input = m_device.createVertexObject(VO::Primitive::TriangleStrip);
            input.setIndexBuffer(cachedIB->buffer, 0, VO::IndexType::UnsignedShort);
        }
        auto attribute = [&](int location, int components, int offset)
        {
            input.addVertexBuffer(buffer, location, components, VO::DataType::Float, false,
                                  vertexSize * sizeof(float), vertexOffset + offset * sizeof(float));
        };
        attribute(CelestiaGLProgram::VertexCoordAttributeIndex, 3, 0);
        if (normals)
            attribute(CelestiaGLProgram::NormalAttributeIndex, 3, 0);
        if (nTexturesUsed > 0)
            attribute(CelestiaGLProgram::TextureCoord0AttributeIndex, 2, tangents ? 6 : 3);
        if (tangents)
            attribute(CelestiaGLProgram::TangentAttributeIndex, 3, 3);
    }

    if (ri.surface && !ri.surface->bound && !bindSurface(*ri.surface, *program, input, inputLayout))
        return;
    // Set the current texture.  This is necessary because the texture
    // may be split into subtextures.
    for (int tex = 0; tex < nTexturesUsed; tex++)
    {
        tc.du[tex] = 1.0f / static_cast<float>(thetaDivisions);
        tc.dv[tex] = 1.0f / static_cast<float>(phiDivisions);
        tc.u0[tex] = 1.0f;
        tc.v0[tex] = 1.0f;

        if (textures[tex] != nullptr)
        {
            int uTexSplit = textures[tex]->getUTileCount(ri.texLOD[tex]);
            int vTexSplit = textures[tex]->getVTileCount(ri.texLOD[tex]);
            int patchSplit = maxDivisions / extent;
            assert(patchSplit >= uTexSplit && patchSplit >= vTexSplit);

            int u = theta0 / thetaExtent;
            int v = phi0 / phiExtent;
            int patchesPerUSubtex = patchSplit / uTexSplit;
            int patchesPerVSubtex = patchSplit / vTexSplit;

            tc.du[tex] *= static_cast<float>(uTexSplit);
            tc.dv[tex] *= static_cast<float>(vTexSplit);
            tc.u0[tex] = 1.0f - (static_cast<float>(u % patchesPerUSubtex) /
                                 static_cast<float>(patchesPerUSubtex));
            tc.v0[tex] = 1.0f - (static_cast<float>(v % patchesPerVSubtex) /
                                 static_cast<float>(patchesPerVSubtex));
            tc.u0[tex] += static_cast<float>(theta0) * tc.du[tex];
            tc.v0[tex] += static_cast<float>(phi0) * tc.dv[tex];

            u /= patchesPerUSubtex;
            v /= patchesPerVSubtex;

            TextureTile tile = textures[tex]->getTile(ri.texLOD[tex],
                                                      uTexSplit - u - 1,
                                                      vTexSplit - v - 1);
            tc.du[tex] *= tile.du;
            tc.dv[tex] *= tile.dv;
            tc.u0[tex] = tc.u0[tex] * tile.du + tile.u;
            tc.v0[tex] = tc.v0[tex] * tile.dv + tile.v;

            // pack two 2-element vectors: first two elements are base, last two are delta
            Eigen::Vector4f transform(tc.u0[tex], tc.v0[tex], -tc.du[tex], -tc.dv[tex]);
            if (params)
            {
                // The constant fallback texel is independent of the patch UVs.
                // The seventh map can only be a continuous cloud shadow.
                if (tile.texture && tex < std::ssize(params->uv) && params->uv[tex] != transform)
                {
                    params->uv[tex] = transform;
                    ri.surface->uniformsDirty = true;
                }
            }
            else
            {
                program->texCoordTransforms[tex] = transform;
            }

            // A missing first tile must clear any binding from the previous sphere.
            if (tile.texture != subtextures[tex])
            {
                if (params)
                {
                    if (!bindTile(ri.surface->pass, tex, tile.texture, uTexSplit > 1 || vTexSplit > 1))
                        return;
                }
                else
                {
                    tile.bind(tex);
                }
                subtextures[tex] = tile.texture;
            }
        }
    }

    input.setCount(cachedIB->indexCount);
    if (!ri.surface)
    {
        ri.immediate->draw(input);
        return;
    }

    drawSurface(*ri.surface, *program, input);
}

void
LODSphereMesh::drawSurface(Surface& surface, const CelestiaGLProgram& program, gpu::VertexObject& input,
                           int instances, unsigned int firstInstance)
{
    auto& pass = surface.pass;
    auto* params = surface.params;
    if (params && surface.uniformsDirty)
    {
        const auto alignment = m_device.uniformBufferOffsetAlignment();
        const auto layout = program.surfaceLayout();
        const auto size = params->size(layout);
        const auto extra = surface.localShadow ? sizeof(*surface.shadowParams) : 0;
        const auto stride = (size + extra + alignment - 1) / alignment * alignment;
        auto& pool = uniformPools[layout + (surface.localShadow ? 5 : 0)];
        const auto page = pool.next / uniformPageSize;
        if (page == pool.pages.size())
            pool.pages.push_back(m_device.createBuffer(gpu::Buffer::Type::Uniform, stride * uniformPageSize, gpu::Buffer::Usage::Stream));
        const auto& uniforms = pool.pages[page];
        if (!uniforms)
            return;
        const auto offset = (pool.next++ % uniformPageSize) * stride;
        uniforms->setSubData(offset, std::as_bytes(std::span{ params, 1 }).first(size));
        if (surface.localShadow)
            uniforms->setSubData(offset + size, std::as_bytes(std::span{ surface.shadowParams, 1 }));
        if (!pass.setUniformBuffer(params->Slot, *uniforms, offset))
            return;
        surface.uniformsDirty = false;
    }
    if (pass.draw(input, instances, 0, firstInstance))
        surface.result = SurfaceDraw::Drawn;
}

bool
LODSphereMesh::bindTile(gpu::RenderPassEncoder& pass, unsigned int slot, const gpu::SampledTexture* texture, bool clamp)
{
    auto& sampler = samplers[clamp];
    if (!sampler)
    {
        const auto wrap = clamp ? Texture::EdgeClamp : Texture::Wrap;
        sampler = m_device.createSampler({ .wrapS = wrap, .wrapT = wrap,
                                           .anisotropy = celestia::engine::GetTextureAnisotropy() });
    }
    if (!texture)
    {
        // Match an unbound GL texture while a virtual tile has no resident ancestor.
        if (!missingTile)
        {
            missingTile = m_device.createSampledTexture(gpu::SampledTexture::Type::Image2D, {});
            if (missingTile)
                missingTile->uploadRGBA8(1, 1, std::array<std::uint8_t, 4>{ 0, 0, 0, 255 });
        }
        texture = missingTile.get();
    }
    return texture && sampler && pass.setTexture(slot, *texture, *sampler);
}

bool
LODSphereMesh::bindSurface(Surface& surface, const CelestiaGLProgram& program, const gpu::VertexObject& input, int layout)
{
    const auto& shader = program.shaderProgram();
    const auto target = surface.pass.targetLayout();
    auto it = std::find_if(surfacePipelines.begin(), surfacePipelines.end(), [&](const auto& pipeline)
    {
        return pipeline.shader == &shader && pipeline.target == target &&
               pipeline.transparent == surface.transparent && pipeline.layout == layout &&
               pipeline.layer == surface.layer && pipeline.bias == surface.bias;
    });
    if (it == surfacePipelines.end())
    {
        const bool shell = surface.layer == Layer::Transmission || surface.layer == Layer::Scattering;
        auto blend = gpu::Blend::Disabled;
        if (surface.layer == Layer::Clouds || surface.layer == Layer::CloudsInside)
            blend = gpu::Blend::Alpha;
        else if (shell)
            blend = surface.layer == Layer::Transmission ? gpu::Blend::Multiply : gpu::Blend::Additive;
        auto pipeline = m_device.createRenderPipeline({
            shader, input.layout(), target,
            { .blend = blend, .depthTest = true, .depthMask = blend == gpu::Blend::Disabled },
            surface.transparent, surface.layer != Layer::Interior, shell || surface.layer == Layer::CloudsInside,
            surface.bias ? -1 : 0 });
        it = surfacePipelines.insert(it, { &shader, target, surface.transparent, layout, surface.layer,
                                          surface.bias, std::move(pipeline) });
    }
    // All visible patches of one sphere have the same layout and material.
    surface.bound = it->pipeline && program.bindPipeline(surface.pass, *it->pipeline);
    using Params = celestia::engine::SurfaceParams;
    if (surface.bound && m_device.requiresExplicitPasses() && surface.scattering)
        surface.bound = surface.pass.setDataTexture(Params::ScatteringSlot, *surface.scattering);
    if (surface.bound && m_device.requiresExplicitPasses() && surface.ringShadow)
        surface.bound = bindTile(surface.pass, Params::RingSlot, surface.ringShadow->getTile(0, 0, 0).texture, true);
    if (surface.bound && surface.localShadow)
        surface.bound = surface.pass.setDepthTexture(*surface.localShadow);
    return surface.bound;
}

// getOrCreateIndexBuffer - Cache index buffers for common configurations
LODSphereMesh::CachedIndexBuffer*
LODSphereMesh::getOrCreateIndexBuffer(int nSlices)
{
    // Check if we already have this configuration cached
    auto [it, inserted] = indexBufferCache.try_emplace(nSlices);
    if (!inserted)
        return &it->second;

    // Create new index buffer
    // nRings is always nSlices / 2
    int nRings = nSlices / 2;
    std::vector<std::uint16_t> indices;
    int expectedIndices = 2 * (nRings * (nSlices + 1) + std::max(nRings - 1, 0));
    indices.resize(expectedIndices);

    std::size_t index = 0;
    for (int i = 0; i < nRings; i++)
    {
        if (i > 0)
        {
            indices[index] = static_cast<unsigned short>(i * (nSlices + 1) + 0);
            index += 1;
        }
        for (int j = 0; j <= nSlices; j++)
        {
            indices[index] = static_cast<unsigned short>(i * (nSlices + 1) + j);
            indices[index + 1] = static_cast<unsigned short>((i + 1) * (nSlices + 1) + j);
            index += 2;
        }
        if (i < nRings - 1)
        {
            indices[index] = static_cast<unsigned short>((i + 1) * (nSlices + 1) + nSlices);
            index += 1;
        }
    }

    it->second.buffer = m_device.createBuffer(gpu::Buffer::Type::Index, std::as_bytes(std::span{indices}));
    it->second.indexCount = static_cast<int>(indices.size());
    return &it->second;
}
