// modelgeometry.cpp
//
// Copyright (C) 2004-2010, Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "modelgeometry.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <span>
#include <unordered_map>
#include <vector>
#include <utility>

#include <Eigen/Eigenvalues>

#include <celrender/device.h>
#include <celrender/vertexobject.h>
#include <celutil/gettext.h>
#include <celutil/logger.h>
#include "gltfanimation.h"
#include "gltfdraworder.h"
#include "rendcontext.h"
#include "texmanager.h"

using celestia::util::GetLogger;
namespace gpu = celestia::gpu;
namespace util = celestia::util;

namespace
{

bool outsideView(const Eigen::AlignedBox3f& box, const Eigen::Matrix4f& clip)
{
    // Only test the side planes: depth conventions vary between passes and backends.
    const Eigen::Vector3f center = box.center();
    const Eigen::Vector3f extent = box.sizes() * 0.5f;
    for (int axis = 0; axis < 2; ++axis)
    {
        for (float sign : { -1.0f, 1.0f })
        {
            Eigen::Vector4f plane = clip.row(3) + sign * clip.row(axis);
            const auto normal = plane.head<3>();
            float radius = normal.cwiseAbs().dot(extent);
            float margin = 1.0e-5f * (normal.cwiseAbs().dot(center.cwiseAbs()) + std::abs(plane.w()) + radius);
            if (normal.dot(center) + plane.w() + radius < -margin)
                return true;
        }
    }
    return false;
}

constexpr auto FormatCount = static_cast<std::size_t>(cmod::VertexAttributeFormat::FormatMax);

constexpr std::array<gpu::VertexObject::DataType, FormatCount> ComponentTypes
{
     gpu::VertexObject::DataType::Float,         // Float1
     gpu::VertexObject::DataType::Float,         // Float2
     gpu::VertexObject::DataType::Float,         // Float3
     gpu::VertexObject::DataType::Float,         // Float4,
     gpu::VertexObject::DataType::UnsignedByte,  // UByte4
};

constexpr std::array<int, FormatCount> ComponentCounts
{
     1,  // Float1
     2,  // Float2
     3,  // Float3
     4,  // Float4,
     4,  // UByte4
};

constexpr std::array<bool, FormatCount> ComponentNormalized
{
     false,  // Float1
     false,  // Float2
     false,  // Float3
     false,  // Float4,
     true,  // UByte4
};

constexpr int
convert(cmod::VertexAttributeSemantic semantic)
{
    switch (semantic)
    {
    case cmod::VertexAttributeSemantic::Position:
        return CelestiaGLProgram::VertexCoordAttributeIndex;
    case cmod::VertexAttributeSemantic::Normal:
        return CelestiaGLProgram::NormalAttributeIndex;
    case cmod::VertexAttributeSemantic::Color0:
        return CelestiaGLProgram::ColorAttributeIndex;
    case cmod::VertexAttributeSemantic::Texture0:
        return CelestiaGLProgram::TextureCoord0AttributeIndex;
    case cmod::VertexAttributeSemantic::Texture1:
        return CelestiaGLProgram::TextureCoord1AttributeIndex;
    case cmod::VertexAttributeSemantic::Texture2:
        return CelestiaGLProgram::TextureCoord2AttributeIndex;
    case cmod::VertexAttributeSemantic::Texture3:
        return CelestiaGLProgram::TextureCoord3AttributeIndex;
    case cmod::VertexAttributeSemantic::Tangent:
        return CelestiaGLProgram::TangentAttributeIndex;
    case cmod::VertexAttributeSemantic::PointSize:
        return CelestiaGLProgram::PointSizeAttributeIndex;
    default:
        return -1; // other attributes are not supported
        break;
    }
}

void
setVertexArrays(gpu::VertexObject &vao, const gpu::Buffer::SharedPtr &vbo, const cmod::VertexDescription& desc,
                bool explicitPass, bool instances = false, std::size_t base = 0, bool gltf = false)
{
    auto add = instances ? &gpu::VertexObject::addInstanceBuffer : &gpu::VertexObject::addVertexBuffer;
    auto attributes = desc.attributes();
    for (const auto &attribute : attributes)
    {
        using Semantic = cmod::VertexAttributeSemantic;
        // Explicit pipelines use a buffer slot per attribute.
        if (explicitPass)
        {
            if (!gltf && attribute.semantic != Semantic::Position && attribute.semantic != Semantic::Color0 &&
                attribute.semantic != Semantic::Normal && attribute.semantic != Semantic::Tangent &&
                attribute.semantic != Semantic::PointSize && attribute.semantic != Semantic::Texture0)
                continue;
            if (&desc.getAttribute(attribute.semantic) != &attribute)
                continue;
        }
        const int location = convert(attribute.semantic);
        if (location < 0)
            continue;

        (vao.*add)(
            vbo,
            location,
            ComponentCounts[static_cast<std::size_t>(attribute.format)],
            ComponentTypes[static_cast<std::size_t>(attribute.format)],
            ComponentNormalized[static_cast<std::size_t>(attribute.format)],
            desc.strideBytes(),
            base + attribute.offsetWords * sizeof(cmod::VWord));
    }
}

class ModelRenderGeometry : public RenderGeometry
{
public:
    ModelRenderGeometry(gpu::Device&, std::shared_ptr<const cmod::Model>);

    void render(RenderContext& rc, double t = 0.0) override;

    bool isOpaque() const override { return m_model->isOpaque(); }
    bool blendsDiffuse(celestia::engine::TextureManager& textures) const override
    {
        if (m_blendsDiffuse)
            return true;
        for (auto handle : m_diffuseMaps)
            if (textures.mayHaveAlpha(handle))
                return true;
        return false;
    }
    ShadowRoles shadowRoles(double t) override
    {
        poseRadius(t);
        return m_shadowRoles;
    }
    bool canPrepassShadow() const override
    {
        // An early depth draw must not reorder asynchronous coverage texture requests.
        return !m_model->animation && !m_model->usesTextureType(cmod::TextureSemantic::DiffuseMap) &&
               m_shadowRoles.casts && m_shadowRoles.receives;
    }
    bool isNormalized() const override { return m_model->isNormalized(); }
    float boundingRadius() const override { return m_boundingRadius; }
    bool hasStaticBoundingRadius() const override { return m_hasStaticBoundingRadius; }
    float poseRadius(double) override;
    const Eigen::AlignedBox3f* staticBounds() const override
    {
        return m_model->animation || m_bounds.isEmpty() ? nullptr : &m_bounds;
    }
    const Eigen::AlignedBox3f* shadowBounds(double t, bool materialOverride) override
    {
        poseRadius(t);
        const auto& bounds = materialOverride ? m_bounds : m_shadowBounds;
        return bounds.isEmpty() ? nullptr : &bounds;
    }
    double animationDuration() const override { return m_model->animation ? m_model->animation->duration : 0.0; }
    std::size_t gpuBytes() const override { return m_gpuBytes; }

private:
    std::shared_ptr<const cmod::Model> m_model;
    std::vector<gpu::VertexObject> m_vaos;
    struct ExpandedGroup
    {
        gpu::VertexObject quad;
        cmod::PrimitiveGroup draw;
    };
    std::unordered_map<const cmod::PrimitiveGroup*, ExpandedGroup> m_expanded;
    celestia::engine::GltfDrawOrder m_blends;
    std::vector<Eigen::Affine3d> m_pose;
    struct AnimatedMesh
    {
        Eigen::AlignedBox3d bounds;
        ShadowRoles roles;
    };
    std::vector<AnimatedMesh> m_animatedMeshes;
    ShadowRoles m_shadowRoles;
    std::vector<Eigen::AlignedBox3f> m_staticMeshBounds;
    float m_poseRadius{};
    std::vector<int> m_winding;
    double m_poseTime{ std::numeric_limits<double>::quiet_NaN() };
    std::size_t m_gpuBytes{ 0 };
    unsigned int m_vboCount{ 0 };
    bool m_hasLods;
    bool m_hasStaticBoundingRadius{ false };
    bool m_blendsDiffuse{ false };
    std::vector<util::TextureHandle> m_diffuseMaps;
    float m_boundingRadius{ 1.0f };
    Eigen::AlignedBox3f m_bounds;
    Eigen::AlignedBox3f m_shadowBounds;
};

ModelRenderGeometry::ModelRenderGeometry(gpu::Device& device, std::shared_ptr<const cmod::Model> model) :
    m_model(model),
    m_hasLods(!model->lods.empty())
{
    // The first time the mesh is rendered, we will try and place the
    // vertex data in a vertex buffer object and potentially get a huge
    // rendering performance boost.  This can consume a great deal of
    // memory, since we're duplicating the vertex data.  TODO: investigate
    // the possibility of deleting the original data.  We can always map
    // read-only later on for things like picking, but this could be a low
    // performance path.
    bool completeBounds = true;
    if (!model->animation && model->getMeshCount() > 1)
        m_staticMeshBounds.resize(model->getMeshCount());
    std::vector<cmod::Index32> indices;
    for (unsigned int i = 0; i < model->getMeshCount(); ++i)
    {
        const cmod::Mesh* mesh = model->getMesh(i);
        auto bounds = mesh->getBoundingBox();
        m_bounds.extend(bounds);
        const cmod::VertexDescription& vertexDesc = mesh->getVertexDescription();
        // Signed point sizes can make the box exclude a vertex even when it is nonempty.
        if (bounds.isEmpty() ||
            vertexDesc.getAttribute(cmod::VertexAttributeSemantic::PointSize).format == cmod::VertexAttributeFormat::Float1)
            completeBounds = false;
        else if (!m_staticMeshBounds.empty())
            m_staticMeshBounds[i] = bounds;

        const bool expand = device.requiresExplicitPasses();
        std::vector<cmod::VWord> records;
        gpu::Buffer::SharedPtr instances;
        if (!expand)
            indices.reserve(mesh->getIndexCount());
        auto remap = [&](const cmod::PrimitiveGroup& group, int offset)
        {
            auto& draw = m_expanded[&group].draw;
            draw.prim = group.prim;
            draw.indicesOffset = offset;
            draw.indicesCount = group.indicesCount;
            return &draw;
        };
        if (model->animation)
            m_animatedMeshes.push_back({ bounds.cast<double>(), {} });
        ShadowRoles staticRoles;
        auto& roles = model->animation ? m_animatedMeshes.back().roles : staticRoles;
        for (unsigned int groupIndex = 0; groupIndex < mesh->getGroupCount(); ++groupIndex)
        {
            const auto* group = mesh->getGroup(groupIndex);
            if (!m_staticMeshBounds.empty() && group->prim != cmod::PrimitiveGroupType::TriList &&
                group->prim != cmod::PrimitiveGroupType::TriStrip && group->prim != cmod::PrimitiveGroupType::TriFan)
                m_staticMeshBounds[i].setEmpty();
            if (group->indices.empty())
                continue;
            const auto* material = model->getMaterial(group->materialIndex);
            if (material && !material->pbr)
            {
                m_blendsDiffuse |= material->opacity != 1.0f;
                const auto map = material->getMap(cmod::TextureSemantic::DiffuseMap);
                if (map != util::TextureHandle::Invalid &&
                    (vertexDesc.getAttribute(cmod::VertexAttributeSemantic::Texture0).format != cmod::VertexAttributeFormat::InvalidFormat ||
                     vertexDesc.getAttribute(cmod::VertexAttributeSemantic::PointSize).format == cmod::VertexAttributeFormat::Float1))
                    m_diffuseMaps.push_back(map);
            }
            if (!roles.casts || !roles.receives)
            {
                const auto* pbr = material && material->pbr ? &*material->pbr : nullptr;
                roles.casts |= !pbr || !pbr->blend;
                roles.receives |= pbr ? !pbr->unlit :
                    vertexDesc.getAttribute(cmod::VertexAttributeSemantic::Normal).format == cmod::VertexAttributeFormat::Float3 ||
                    vertexDesc.getAttribute(cmod::VertexAttributeSemantic::Color0).format == cmod::VertexAttributeFormat::InvalidFormat;
            }
            if (expand && (group->prim == cmod::PrimitiveGroupType::PointList ||
                           group->prim == cmod::PrimitiveGroupType::SpriteList))
            {
                // Instancing cannot index the instance stream. Gather it once in draw order.
                auto& quad = m_expanded[group].quad;
                const auto stride = mesh->getVertexStrideWords();
                const auto base = records.size();
                for (auto index : group->indices)
                {
                    if (index >= mesh->getVertexCount())
                        break;
                    const auto* vertex = mesh->getVertexData() + std::size_t(index) * stride;
                    records.insert(records.end(), vertex, vertex + stride);
                }
                if (records.size() - base == group->indices.size() * stride)
                {
                    if (!instances)
                        instances = device.createBuffer(gpu::Buffer::Type::Vertex);
                    if (!instances)
                        continue;
                    quad = device.createVertexObject(gpu::VertexObject::Primitive::TriangleStrip);
                    setVertexArrays(quad, instances, vertexDesc, true, true, base * sizeof(cmod::VWord));
                }
            }
            else if (expand && group->prim == cmod::PrimitiveGroupType::TriFan)
            {
                auto* draw = remap(*group, static_cast<int>(indices.size()));
                draw->prim = cmod::PrimitiveGroupType::TriList;
                for (std::size_t k = 2; k < group->indices.size(); ++k)
                    indices.insert(indices.end(), { group->indices[0], group->indices[k - 1], group->indices[k] });
                draw->indicesCount = static_cast<int>(indices.size()) - draw->indicesOffset;
            }
            else
            {
                if (expand && group->indicesOffset != static_cast<int>(indices.size()))
                    remap(*group, static_cast<int>(indices.size()));
                std::copy(group->indices.begin(), group->indices.end(), std::back_inserter(indices));
            }
        }

        if (!model->animation && (roles.casts || roles.receives))
        {
            m_shadowRoles.casts |= roles.casts;
            m_shadowRoles.receives |= roles.receives;
            m_shadowBounds.extend(bounds);
        }

        if (instances)
        {
            auto bytes = std::as_bytes(std::span{records});
            instances->setData(bytes, gpu::Buffer::Usage::Static);
            m_gpuBytes += bytes.size();
        }
        auto& vao = m_vaos.emplace_back();
        ++m_vboCount;
        if (indices.empty())
            continue;
        const std::size_t vertexBytes = std::size_t(mesh->getVertexCount()) * vertexDesc.strideBytes();
        auto vbo = device.createBuffer(gpu::Buffer::Type::Vertex,
                                       std::span(reinterpret_cast<const std::byte*>(mesh->getVertexData()), vertexBytes));
        m_gpuBytes += vertexBytes;

        if (m_hasLods)
        {
            const auto& lods = model->lods[i];
            const int shift = static_cast<int>(indices.size()) - static_cast<int>(mesh->getIndexCount());
            if (expand && shift != 0)
            {
                for (const auto& levels : lods.groups)
                    for (const auto& level : levels)
                        remap(level.draw, level.draw.indicesOffset + shift);
            }
            indices.insert(indices.end(), lods.indices.begin(), lods.indices.end());
        }

        m_gpuBytes += indices.size() * sizeof(cmod::Index32);
        auto indexBuffer = device.createBuffer(gpu::Buffer::Type::Index, std::as_bytes(std::span{indices}));
        bool gltf = false;
        if (mesh->getGroupCount() == 1)
        {
            auto* material = model->getMaterial(mesh->getGroup(0)->materialIndex);
            gltf = material && material->pbr;
            if (gltf && material->pbr->blend)
                m_blends.add(i, bounds.center());
        }
        indices.clear();

        if (!vbo || !indexBuffer)
            continue;
        vao = device.createVertexObject(gpu::VertexObject::Primitive::Triangles);
        setVertexArrays(vao, vbo, vertexDesc, expand, false, 0, gltf);
        vao.setIndexBuffer(indexBuffer, 0, gpu::VertexObject::IndexType::UnsignedInt);
    }

    if (model->animation)
    {
        m_boundingRadius = model->animation->cullingRadius;
    }
    else if (!m_bounds.isEmpty())
    {
        Eigen::Vector3f maxAbs = m_bounds.min().cwiseAbs().cwiseMax(m_bounds.max().cwiseAbs());
        float norm = maxAbs.norm();
        m_hasStaticBoundingRadius = completeBounds && std::isfinite(norm);
        m_boundingRadius = std::isfinite(norm) ? std::max(norm, 1e-6f) : 1.0f;
    }
}

float
ModelRenderGeometry::poseRadius(double t)
{
    const auto* animation = m_model->animation.get();
    if (!animation)
        return m_boundingRadius;
    const double time = animation->clipTime(t);
    if (m_poseTime != time)
    {
        animation->evaluate(t, m_pose, &m_winding);
        m_shadowRoles = { false, false, true };
        m_bounds.setEmpty();
        m_shadowBounds.setEmpty();
        double radius = 0.0;
        for (std::size_t i = 0; i < m_animatedMeshes.size(); ++i)
        {
            const auto& mesh = m_animatedMeshes[i];
            auto transform = animation->meshPose(i, m_pose);
            // A collapsed part neither contributes to the projection nor casts or receives shadows.
            Eigen::Matrix3d edges = transform.linear() * mesh.bounds.sizes().asDiagonal();
            if (edges.col(0).cross(edges.col(1)).isZero(0.0) &&
                edges.col(1).cross(edges.col(2)).isZero(0.0) &&
                edges.col(2).cross(edges.col(0)).isZero(0.0))
                continue;
            m_shadowRoles.collapsed = false;
            m_shadowRoles.casts |= mesh.roles.casts;
            m_shadowRoles.receives |= mesh.roles.receives;
            auto box = mesh.bounds.transformed(transform);
            m_bounds.extend(box.cast<float>());
            if (mesh.roles.casts || mesh.roles.receives)
                m_shadowBounds.extend(box.cast<float>());
            radius = std::max(radius, box.min().cwiseAbs().cwiseMax(box.max().cwiseAbs()).norm());
        }
        m_poseRadius = std::max(1e-6f, static_cast<float>(radius));
        m_poseTime = time;
    }
    return m_poseRadius;
}

void
ModelRenderGeometry::render(RenderContext& rc, double t)
{
    const auto* animation = m_model->animation.get();
    rc.setAnimatedMesh(animation != nullptr);
    poseRadius(t);
    // Iterate over all meshes in the model
    // A nested shadow pass skips blended groups and must not reset the camera's draw order.
    const auto* modelView = rc.getModelView();
    if (modelView)
        m_blends.sort(modelView, animation, m_pose);
    const auto* projection = rc.getProjection();
    const bool cull = !m_staticMeshBounds.empty() && modelView && projection && rc.canCullMesh();
    Eigen::Matrix4f clip;
    if (cull)
        clip = *projection * *modelView;
    for (unsigned int i = 0; i < m_model->getMeshCount(); ++i)
    {
        unsigned int meshIndex = modelView ? m_blends.index(i) : i;
        const cmod::Mesh* mesh = m_model->getMesh(meshIndex);

        if (meshIndex >= m_vboCount)
        {
            GetLogger()->error(_("Mesh index {} is higher than VBO count {}!"), meshIndex, m_vboCount);
            return;
        }

        const bool culled = cull && !m_staticMeshBounds[meshIndex].isEmpty() &&
                            outsideView(m_staticMeshBounds[meshIndex], clip);
        const auto* lods = m_hasLods ? &m_model->lods[meshIndex] : nullptr;
        float unitsPerPixel = rc.meshUnitsPerPixel;
        Eigen::Affine3f transform;
        bool mirrored = false;
        if (animation)
        {
            transform = animation->meshPose(meshIndex, m_pose).cast<float>();
            if (!transform.matrix().allFinite())
                continue;
            mirrored = m_winding[animation->meshNodes[meshIndex]] < 0;
            if (mirrored)
                rc.setMirrored(true);
            if (lods)
                unitsPerPixel /= transform.linear().operatorNorm();
        }
        // Iterate over all primitive groups in the mesh
        for (unsigned int groupIndex = 0; groupIndex < mesh->getGroupCount(); ++groupIndex)
        {
            const cmod::PrimitiveGroup* group = mesh->getGroup(groupIndex);

            const auto* material = m_model->getMaterial(group->materialIndex);
            rc.updateShader(mesh->getVertexDescription(), group->prim, material && material->pbr);
            rc.setMaterial(material, RenderContext::MaterialColorSpace::sRGB);
            if (animation)
                rc.setNodeTransform(transform, mirrored);
            if (const auto* lod = lods ? lods->select(groupIndex, unitsPerPixel) : nullptr; lod && !rc.hasAlphaTexture())
                group = lod;
            // Material and LOD selection request textures and affect subsequent depth state.
            if (culled)
                continue;
            auto* vertices = &m_vaos[meshIndex];
            if (auto it = m_expanded.find(group); it != m_expanded.end())
            {
                if (group->prim == cmod::PrimitiveGroupType::PointList || group->prim == cmod::PrimitiveGroupType::SpriteList)
                    vertices = &it->second.quad;
                else
                    group = &it->second.draw;
            }
            // Even empty groups can change the depth state of the next material.
            if (group->indicesCount != 0)
                rc.drawGroup(*vertices, *group);
        }
        if (mirrored)
            rc.setMirrored(false);
    }
}

} // anonymous namespace

/** Create a new ModelGeometry wrapping the specified model.
  * The ModelGeoemtry takes ownership of the model.
  */
ModelGeometry::ModelGeometry(std::unique_ptr<const cmod::Model>&& model) :
    m_model(std::move(model))
{
}

// Needs to be defined at a point where cmod::Model is complete
ModelGeometry::~ModelGeometry() = default;

std::unique_ptr<RenderGeometry>
ModelGeometry::createRenderGeometry(gpu::Device& device) const
{
    return std::make_unique<ModelRenderGeometry>(device, m_model);
}

bool
ModelGeometry::pick(const Eigen::ParametrizedLine<double, 3>& r, double& distance, double t) const
{
    const auto* animation = m_model->animation.get();
    if (!animation)
        return m_model->pick(r.origin(), r.direction(), distance);

    std::vector<Eigen::Affine3d> pose;
    std::vector<int> winding;
    animation->evaluate(t, pose, &winding);
    bool hit = false;
    for (unsigned int i = 0; i < m_model->getMeshCount(); ++i)
    {
        const auto transform = animation->meshPose(i, pose);
        const auto* mesh = m_model->getMesh(i);
        double d;
        if (winding[animation->meshNodes[i]] == 0 || transform.linear().determinant() == 0.0)
        {
            cmod::Mesh::PickResult result;
            if (!mesh->pick(r.origin(), r.direction(), &result, &transform))
                continue;
            d = result.distance;
        }
        else
        {
            auto inverse = transform.inverse();
            if (!mesh->pick(inverse * r.origin(), inverse.linear() * r.direction(), d))
                continue;
        }
        if (!hit || d < distance)
        {
            distance = d;
            hit = true;
        }
    }
    return hit;
}

double
ModelGeometry::animationDuration() const
{
    return m_model->animation ? m_model->animation->duration : 0.0;
}

float
ModelGeometry::animationRadius() const
{
    return m_model->animation ? m_model->animation->cullingRadius : 0.0f;
}

bool
ModelGeometry::isNormalized() const
{
    return m_model->isNormalized();
}
