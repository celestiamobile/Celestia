// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "referencemarks.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <celengine/observer.h>
#include <celengine/referencemark.h>
#include <celmath/geomutil.h>
#include "context.h"
#include "lines.h"
#include "mesh.h"
#include "rendertarget.h"
#include "texture.h"

namespace celestia::render::webgpu
{

struct ReferenceMarks::Impl
{
    struct Primitive
    {
        engine::ReferencePrimitive geometry;
        std::unique_ptr<Mesh> mesh;
        std::vector<LineSegment> lines;
    };
    explicit Impl(Context& value) :
        context(value), fills{ LitMeshPipeline(value), LitMeshPipeline(value) },
        lines{ LinePipeline(value), LinePipeline(value) } {}
    Context& context;
    std::array<LitMeshPipeline, 2> fills;
    std::array<LinePipeline, 2> lines;
    std::unique_ptr<Texture2D> white;
    std::unordered_map<const ReferenceMark*, std::vector<Primitive>> marks;
    std::vector<engine::BodyLabel> labels;
    std::uint32_t samples{ 0 };
    int screenDpi{ 96 };
    wgpu::TextureFormat format{ wgpu::TextureFormat::Undefined };
};

ReferenceMarks::ReferenceMarks(Context& context) : m_impl(std::make_unique<Impl>(context)) {}
ReferenceMarks::~ReferenceMarks() = default;

bool ReferenceMarks::prepare(const Observer& observer, std::span<const Body* const> bodies,
    const engine::RendererColors& colors, int screenDpi, const RenderTarget& target, std::vector<RenderListEntry>& entries,
    std::string& error)
{
    auto& impl = *m_impl;
    impl.marks.clear();
    impl.labels.clear();
    if (screenDpi <= 0 || target.width() == 0 || target.height() == 0)
    {
        error = "Invalid WebGPU reference-mark viewport or DPI.";
        return false;
    }
    impl.screenDpi = screenDpi;
    float aspect = static_cast<float>(target.width()) / target.height();
    float pixelSize = 2 * std::tan(observer.getFOV() * 0.5f) / target.height();
    math::InfiniteFrustum frustum(observer.getFOV(), aspect, 0.001f);
    bool success = true;
    for (const auto* body : bodies)
    {
        Eigen::Vector3f position = body->getPosition(observer.getTime()).offsetFromKm(observer.getPosition()).cast<float>();
        Eigen::Vector3f camera = observer.getOrientationf() * position;
        GetBodyFeaturesManager()->processReferenceMarks(body, [&](const ReferenceMark* mark)
        {
            if (!success)
                return;
            float radius = mark->boundingSphereRadius();
            if (!std::isfinite(radius) || radius < 0 || !position.allFinite())
            {
                error = "Invalid WebGPU reference-mark radius or position.";
                success = false;
                return;
            }
            if (radius == 0 || frustum.testSphere(camera, radius * 1.01f) == math::FrustumAspect::Outside)
                return;
            engine::ReferenceMarkGeometry geometry;
            float distance = position.norm();
            engine::ReferenceMarkParameters parameters{
                observer, colors, position, body->getRadius() / (std::max(distance, body->getRadius()) * pixelSize),
            };
            if (!mark->buildGeometry(parameters, geometry, error))
            {
                success = false;
                return;
            }
            if (geometry.primitives.empty() && geometry.labels.empty())
                return;
            std::vector<Impl::Primitive> primitives;
            for (auto& primitive : geometry.primitives)
            {
                if (!primitive.worldFromLocal.allFinite() || !std::isfinite(primitive.width) || primitive.width <= 0 ||
                    !std::ranges::all_of(primitive.vertices, [](const auto& vertex) { return vertex.allFinite(); }))
                {
                    error = "Invalid WebGPU reference-mark transform, line width, or geometry.";
                    success = false;
                    return;
                }
                Impl::Primitive prepared{ std::move(primitive), nullptr, {} };
                const auto& source = prepared.geometry;
                if (source.mode == engine::ReferencePrimitive::Mode::Triangles)
                {
                    std::vector<MeshVertex> vertices;
                    vertices.reserve(source.vertices.size());
                    for (const auto& vertex : source.vertices)
                        vertices.push_back({ { vertex.x(), vertex.y(), vertex.z() }, { 0, 0, 1 }, { 0, 0 } });
                    prepared.mesh = Mesh::create(impl.context, vertices, source.indices, error);
                    if (prepared.mesh == nullptr)
                    {
                        success = false;
                        return;
                    }
                }
                else
                {
                    if (source.vertices.size() % 2 != 0)
                    {
                        error = "WebGPU reference-mark lines require vertex pairs.";
                        success = false;
                        return;
                    }
                    auto rgba = source.color.toVector4();
                    std::array<float, 4> color{ rgba.x(), rgba.y(), rgba.z(), rgba.w() };
                    for (std::size_t i = 0; i < source.vertices.size(); i += 2)
                    {
                        const auto& a = source.vertices[i];
                        const auto& b = source.vertices[i + 1];
                        prepared.lines.push_back({ { a.x(), a.y(), a.z() }, { b.x(), b.y(), b.z() }, color });
                    }
                }
                primitives.push_back(std::move(prepared));
            }
            impl.labels.insert(impl.labels.end(), std::make_move_iterator(geometry.labels.begin()),
                               std::make_move_iterator(geometry.labels.end()));
            impl.marks.emplace(mark, std::move(primitives));
            RenderListEntry entry{};
            entry.renderableType = RenderListEntry::RenderableReferenceMark;
            entry.refMark = mark;
            entry.position = position;
            entry.distance = distance;
            entry.radius = radius * 1.01f;
            entry.centerZ = camera.z();
            entry.nearZ = std::min(-0.001f, camera.z() + entry.radius);
            entry.farZ = camera.z() - entry.radius;
            entry.discSizeInPixels = parameters.discSize;
            entry.isOpaque = mark->isOpaque();
            entries.push_back(entry);
        });
        if (!success)
            return false;
    }
    return true;
}

bool ReferenceMarks::draw(const RenderListEntry& entry, const Observer& observer, const RenderTarget& target,
    const EllipsoidRenderer::DepthInterval& interval, const wgpu::RenderPassEncoder& pass, std::string& error)
{
    auto& impl = *m_impl;
    if (impl.samples != target.samples() || impl.format != target.format())
    {
        for (std::size_t i = 0; i < 2; ++i)
        {
            LitMeshPipeline::Options fills;
            fills.samples = target.samples();
            fills.colorFormat = target.format();
            fills.blend = LitMeshPipeline::Options::Blend::Alpha;
            fills.depthWrite = i == 1;
            LinePipeline::Options lines;
            lines.samples = target.samples();
            lines.colorFormat = target.format();
            lines.depthWrite = i == 1;
            if (!impl.fills[i].initialize(fills, error) || !impl.lines[i].initialize(lines, error))
                return false;
        }
        impl.samples = target.samples();
        impl.format = target.format();
    }
    if (impl.white == nullptr)
    {
        constexpr std::array<std::byte, 4> texel{
            std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 },
        };
        Texture2D::Options options;
        options.mipmaps = false;
        impl.white = Texture2D::create(impl.context, 1, 1, texel, options, error);
        if (impl.white == nullptr)
            return false;
    }
    auto found = impl.marks.find(entry.refMark);
    if (found == impl.marks.end())
    {
        error = "WebGPU reference-mark geometry was not prepared.";
        return false;
    }
    Eigen::Matrix4f view = Eigen::Matrix4f::Identity();
    view.topLeftCorner<3, 3>() = observer.getOrientationf().toRotationMatrix();
    Eigen::Matrix4f projection = math::Perspective(math::radToDeg(observer.getFOV()),
        static_cast<float>(target.width()) / target.height(),
        static_cast<float>(interval.nearPlaneKm), static_cast<float>(interval.farPlaneKm));
    for (const auto& primitive : found->second)
    {
        const auto& source = primitive.geometry;
        Eigen::Matrix4f clip = projection * view * source.worldFromLocal;
        if (primitive.mesh != nullptr)
        {
            LitMeshPipeline::Parameters parameters;
            parameters.lighting = LitMeshPipeline::Parameters::Lighting::Unlit;
            auto rgba = source.color.toVector4();
            parameters.diffuseColor = { rgba.x(), rgba.y(), rgba.z(), rgba.w() };
            std::copy_n(clip.data(), 16, parameters.clipFromModel.begin());
            if (!impl.fills[source.depthWrite].draw(pass, *primitive.mesh, *impl.white, parameters, error))
                return false;
        }
        else
        {
            LinePipeline::Parameters parameters;
            parameters.viewport = { static_cast<float>(target.width()), static_cast<float>(target.height()) };
            parameters.width = source.width * impl.screenDpi / 96.0f;
            std::copy_n(clip.data(), 16, parameters.clipFromWorld.begin());
            if (!impl.lines[source.depthWrite].draw(pass, primitive.lines, parameters, error))
                return false;
        }
    }
    return true;
}

std::span<const engine::BodyLabel> ReferenceMarks::labels() const { return m_impl->labels; }
std::size_t ReferenceMarks::count() const { return m_impl->marks.size(); }

} // namespace celestia::render::webgpu
