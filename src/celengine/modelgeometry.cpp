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
#include <vector>
#include <utility>

#include <Eigen/Eigenvalues>

#include <celrender/gl/buffer.h>
#include <celrender/gl/vertexobject.h>
#include <celutil/gettext.h>
#include <celutil/logger.h>
#include "glsupport.h"
#include "gltfanimation.h"
#include "gltfdraworder.h"
#include "rendcontext.h"

using celestia::util::GetLogger;
namespace gl = celestia::gl;
namespace util = celestia::util;

namespace
{

constexpr auto FormatCount = static_cast<std::size_t>(cmod::VertexAttributeFormat::FormatMax);

constexpr std::array<gl::VertexObject::DataType, FormatCount> GLComponentTypes
{
     gl::VertexObject::DataType::Float,         // Float1
     gl::VertexObject::DataType::Float,         // Float2
     gl::VertexObject::DataType::Float,         // Float3
     gl::VertexObject::DataType::Float,         // Float4,
     gl::VertexObject::DataType::UnsignedByte,  // UByte4
};

constexpr std::array<int, FormatCount> GLComponentCounts
{
     1,  // Float1
     2,  // Float2
     3,  // Float3
     4,  // Float4,
     4,  // UByte4
};

constexpr std::array<bool, FormatCount> GLComponentNormalized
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
setVertexArrays(gl::VertexObject &vao, const gl::Buffer::SharedPtr &vbo, const cmod::VertexDescription& desc)
{
    auto attributes = desc.attributes();
    for (const auto &attribute : attributes)
    {
        if (attribute.semantic == cmod::VertexAttributeSemantic::InvalidSemantic)
            continue;

        vao.addVertexBuffer(
            vbo,
            convert(attribute.semantic),
            GLComponentCounts[static_cast<std::size_t>(attribute.format)],
            GLComponentTypes[static_cast<std::size_t>(attribute.format)],
            GLComponentNormalized[static_cast<std::size_t>(attribute.format)],
            desc.strideBytes(),
            attribute.offsetWords * sizeof(cmod::VWord));
    }
}

class ModelRenderGeometry : public RenderGeometry
{
public:
    explicit ModelRenderGeometry(std::shared_ptr<const cmod::Model>);

    void render(RenderContext& rc, double t = 0.0) override;

    bool isOpaque() const override { return m_model->isOpaque(); }
    bool isNormalized() const override { return m_model->isNormalized(); }
    float boundingRadius() const override { return m_boundingRadius; }
    float poseRadius(double) override;
    const Eigen::AlignedBox3f* staticBounds() const override
    {
        return m_model->animation || m_bounds.isEmpty() ? nullptr : &m_bounds;
    }
    double animationDuration() const override { return m_model->animation ? m_model->animation->duration : 0.0; }
    std::size_t gpuBytes() const override { return m_gpuBytes; }

private:
    std::shared_ptr<const cmod::Model> m_model;
    std::vector<gl::VertexObject> m_vaos;
    celestia::engine::GltfDrawOrder m_blends;
    std::vector<Eigen::Affine3d> m_pose;
    std::vector<Eigen::AlignedBox3d> m_meshBounds;
    float m_poseRadius{};
    std::vector<int> m_winding;
    double m_poseTime{ std::numeric_limits<double>::quiet_NaN() };
    std::size_t m_gpuBytes{ 0 };
    unsigned int m_vboCount{ 0 };
    float m_boundingRadius{ 1.0f };
    Eigen::AlignedBox3f m_bounds;
};

ModelRenderGeometry::ModelRenderGeometry(std::shared_ptr<const cmod::Model> model) :
    m_model(model)
{
    // The first time the mesh is rendered, we will try and place the
    // vertex data in a vertex buffer object and potentially get a huge
    // rendering performance boost.  This can consume a great deal of
    // memory, since we're duplicating the vertex data.  TODO: investigate
    // the possibility of deleting the original data.  We can always map
    // read-only later on for things like picking, but this could be a low
    // performance path.
    std::vector<cmod::Index32> indices;
    for (unsigned int i = 0; i < model->getMeshCount(); ++i)
    {
        const cmod::Mesh* mesh = model->getMesh(i);
        auto bounds = mesh->getBoundingBox();
        if (model->animation)
            m_meshBounds.push_back(bounds.cast<double>());
        m_bounds.extend(bounds);
        const cmod::VertexDescription& vertexDesc = mesh->getVertexDescription();

        const std::size_t vertexBytes = mesh->getVertexCount() * vertexDesc.strideBytes();
        auto vbo = gl::Buffer::create(gl::Buffer::TargetHint::Array,
                                      std::span(reinterpret_cast<const std::byte*>(mesh->getVertexData()), vertexBytes));
        m_gpuBytes += vertexBytes;

        indices.reserve(std::max(indices.capacity(), static_cast<std::size_t>(mesh->getIndexCount())));
        for (unsigned int groupIndex = 0; groupIndex < mesh->getGroupCount(); ++groupIndex)
        {
            const auto* group = mesh->getGroup(groupIndex);
            std::copy(group->indices.begin(), group->indices.end(), std::back_inserter(indices));
        }

        if (!model->lods.empty())
            indices.insert(indices.end(), model->lods[i].indices.begin(), model->lods[i].indices.end());

        m_gpuBytes += indices.size() * sizeof(cmod::Index32);
        auto indexBuffer = gl::Buffer::create(gl::Buffer::TargetHint::ElementArray, std::as_bytes(std::span{indices}));
        if (mesh->getGroupCount() == 1)
        {
            auto* material = model->getMaterial(mesh->getGroup(0)->materialIndex);
            if (material && material->pbr && material->pbr->blend)
                m_blends.add(i, bounds.center());
        }
        indices.clear();

        gl::VertexObject& vao = m_vaos.emplace_back(gl::VertexObject::Primitive::Triangles);
        setVertexArrays(vao, vbo, mesh->getVertexDescription());
        vao.setIndexBuffer(indexBuffer, 0, gl::VertexObject::IndexType::UnsignedInt);
        ++m_vboCount;
    }

    if (model->animation)
        m_boundingRadius = model->animation->cullingRadius;
    else if (!m_bounds.isEmpty())
    {
        Eigen::Vector3f maxAbs = m_bounds.min().cwiseAbs().cwiseMax(m_bounds.max().cwiseAbs());
        float norm = maxAbs.norm();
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
        double radius = 0.0;
        for (std::size_t i = 0; i < m_meshBounds.size(); ++i)
        {
            auto transform = animation->meshPose(i, m_pose);
            // A hidden part's pivot must not expand the shadow projection.
            Eigen::Matrix3d edges = transform.linear() * m_meshBounds[i].sizes().asDiagonal();
            if (edges.col(0).cross(edges.col(1)).isZero(0.0) &&
                edges.col(1).cross(edges.col(2)).isZero(0.0) &&
                edges.col(2).cross(edges.col(0)).isZero(0.0))
                continue;
            auto box = m_meshBounds[i].transformed(transform);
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
    poseRadius(t);
    rc.setAnimatedMesh(animation != nullptr);
    // Iterate over all meshes in the model
    m_blends.sort(rc.getModelView(), animation, m_pose);
    for (unsigned int i = 0; i < m_model->getMeshCount(); ++i)
    {
        unsigned int meshIndex = m_blends.index(i);
        const cmod::Mesh* mesh = m_model->getMesh(meshIndex);

        if (meshIndex >= m_vboCount)
        {
            GetLogger()->error(_("Mesh index {} is higher than VBO count {}!"), meshIndex, m_vboCount);
            return;
        }

        const auto* lods = m_model->lods.empty() ? nullptr : &m_model->lods[meshIndex];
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
                glFrontFace(GL_CW);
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
            rc.drawGroup(m_vaos[meshIndex], *group);
        }
        if (mirrored)
            glFrontFace(GL_CCW);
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
ModelGeometry::createRenderGeometry() const
{
    return std::make_unique<ModelRenderGeometry>(m_model);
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
