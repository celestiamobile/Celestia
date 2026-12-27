// SPDX-License-Identifier: GPL-2.0-or-later

#include "surfacepsf.h"

#include <algorithm>
#include <cmath>
#include <celrender/capabilities.h>
#include "body.h"
#include "eclipse.h"
#include "psfstarvertexbuffer.h"
#include "radiometry.h"
#include "render.h"
#include "surface.h"

celestia::engine::SurfacePsf*
Renderer::getSurfacePsf(const Body& body, const Surface& surface, const Eigen::Vector3f& position,
                        float meshRadius, std::optional<float>& pointWeight)
{
    if (!celestia::util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowBodyPsf) ||
        starStyle != StarStyle::PointSpreadFunction || !usesCalibratedLighting() ||
        m_projMatrix(3, 2) != -1.0f || !body.isEllipsoid() ||
        surface.emissiveTexture != celestia::util::TextureHandle::Invalid ||
        celestia::util::is_set(surface.appearanceFlags, Surface::Flags::Emissive | Surface::Flags::ApplyNightMap))
        return nullptr;

    auto* features = GetBodyFeaturesManager();
    if (features->getAtmosphere(&body) != nullptr || features->getRings(&body) != nullptr)
        return nullptr;

    float z = -m_modelMatrix.row(2).head<3>().dot(position);
    float radius = body.getRadius();
    // A circular disc must not replace a visibly elongated silhouette.
    if (z <= radius || body.getSemiAxes().minCoeff() < 0.95f * radius)
        return nullptr;

    if (!m_surfacePsf)
    {
        auto* shader = shaderManager->getShader(StaticShader::SurfacePsf);
        if (shader == nullptr)
            return nullptr;
        m_surfacePsf = std::make_unique<celestia::engine::SurfacePsf>(device(), *shader);
    }
    // The radial axis is stretched by sec(view angle) near the screen edge.
    float projectedRadius = radius / (pixelSize * (z - radius)) * (position.norm() / z);
    auto weights = celestia::engine::detail::surfacePsfWeights(projectedRadius, meshRadius);
    if (weights.filtered == 0.0f &&
        (weights.point == 0.0f || !celestia::util::is_set(renderFlags, RenderFlags::ShowEclipseShadows)))
    {
        pointWeight = weights.point;
        return nullptr;
    }
    m_surfacePsf->projectedRadius = projectedRadius;
    m_surfacePsf->weights = weights;
    return m_surfacePsf.get();
}

namespace celestia::engine
{

void SurfacePsf::prepareLighting(const LightingState& lights, float radius, float meshRadius,
                                 const Eigen::Vector3f& position, float lunarLambert)
{
    // A faint companion may be the only star illuminating the visible hemisphere.
    const Eigen::Vector3f view = -position.normalized();
    const auto count = std::min(lights.nLights, MaxShaderLights);
    float total = 0.0f;
    for (unsigned int i = 0; i < count; ++i)
    {
        const auto& light = lights.lights[i];
        m_flux[i] = light.irradiance * detail::reflectedPhase(view.dot(light.direction_eye), lunarLambert);
        if (!light.castsShadows)
            m_flux[i] *= weights.secondary;
        total += m_flux[i];
    }
    if (total <= 0.0f)
        return;

    // Match testEclipse's outer contact for both atmospheric and geometric shadows.
    float overlap = 0.0f;
    float visibleFlux = 0.0f;
    for (unsigned int i = 0; i < count; ++i)
    {
        float relativeLight = m_flux[i] / total;
        if (lights.shadows[i] != nullptr)
        {
            for (const auto& shadow : *lights.shadows[i])
            {
                // The filtered disc can be visible before a mesh can take over.
                m_flux[i] *= static_cast<float>(DiscVisibility(std::hypot(radius, shadow.sourceRadius),
                                                               shadow.casterRadius, shadow.origin.norm()));
                float limit = shadow.profile ? shadow.profile->radius + radius
                    : shadow.casterRadius + shadow.sourceRadius + radius * std::hypot(1.0f, shadow.sunAngularRadius);
                // Limit the handoff for small transits, broad penumbrae and faint companions.
                float ratio = shadow.casterRadius / std::max(shadow.casterRadius, shadow.sourceRadius);
                float cap = std::min(shadow.casterRadius, radius * relativeLight * ratio * ratio);
                overlap = std::max(overlap, std::min(limit - shadow.origin.norm(), cap));
            }
        }
        visibleFlux += m_flux[i];
        const auto& ring = lights.ringShadows[i];
        if (ring.ringSystem != nullptr)
        {
            float depth = ring.ringSystem->outerRadius + radius - ring.origin.cross(ring.direction).norm();
            overlap = std::max(overlap, std::min(depth, radius * relativeLight));
        }
    }
    if (overlap > 0.0f)
        weights = detail::surfacePsfWeights(projectedRadius, meshRadius, overlap / radius);
    weights.point *= visibleFlux / total;
}

bool SurfacePsf::prepare(Renderer& renderer, gpu::RenderPassEncoder& pass)
{
    const auto target = pass.targetLayout();
    const bool transparent = renderer.getTransparentBackground();
    if (!m_pipeline || m_pipeline->target != target || m_pipeline->transparentBackground != transparent)
        m_pipeline = renderer.device().createRenderPipeline({
            m_shader.shaderProgram(), m_quad.layout(), target,
            { .blend = gpu::Blend::Additive, .depthTest = true }, transparent });
    return m_pipeline != nullptr;
}

void SurfacePsf::composite(Renderer& renderer, gpu::RenderPassEncoder& pass, const LightingState& lights,
                           const Surface& surface, const Body& body, const Eigen::Vector3f& position, const Matrices& m)
{
    if (!prepare(renderer, pass) || !pass.setPipeline(*m_pipeline))
        return;

    const auto& projection = *m.projection;
    Eigen::Vector4f eye = *m.modelview * position.homogeneous();
    Eigen::Vector4f clip = projection * eye;
    Eigen::Vector2f center = clip.head<2>() / clip.w();
    int width, height;
    renderer.getViewport(nullptr, nullptr, &width, &height);
    Eigen::Vector2f scale(2.0f / width, 2.0f / height);
    float radius = body.getRadius();
    float frontZ = eye.z() + radius;
    float depth = (projection(2, 2) * frontZ + projection(2, 3)) / -frontZ;
    float disc = radius * projection(1, 1) / (-eye.z() * scale.y());
    float cosView = -eye.z() / position.norm();
    float extent = (disc + 15.0f) / cosView;
    SurfacePsfParams params;
    params.rect << center - extent * scale, 2.0f * extent * scale;
    params.depth = std::clamp(depth, -1.0f, 1.0f);
    params.radius = disc;
    params.extent = extent;

    const Eigen::Vector3f view = -position.normalized();
    auto tint = surface.color.linearize(gpu::sRGBRendering());
    Eigen::Vector3f color = tint.toVector3();
    if (surface.baseTexture != util::TextureHandle::Invalid &&
        !util::is_set(surface.appearanceFlags, Surface::Flags::BlendTexture))
        color /= color.maxCoeff();
    float greenScale;
    auto pointColor = render::psfGreenNormalization(tint, 0.1f, greenScale, false);
    // Perspective magnifies projected area by sec^3, unlike the point cone.
    Eigen::Vector3f delta = cosView * cosView * cosView * greenScale * pointColor.toVector3() - color;
    color = (weights.filtered * color + weights.pointFlux * delta).cwiseMax(0.0f);
    float scaleFactor = lights.radianceScale * body.getGeomAlbedo()
                        * renderer.getEffectiveCameraExposure();
    for (unsigned int i = 0; i < std::min(lights.nLights, MaxShaderLights); ++i)
    {
        const auto& light = lights.lights[i];
        float cosine = std::clamp(view.dot(light.direction_eye), -1.0f, 1.0f);
        if (m_flux[i] <= 0.0f)
            continue;
        Eigen::Vector3f tangent = light.direction_eye - cosine * view;
        if (tangent.squaredNorm() < 1.0e-12f)
            tangent = view.unitOrthogonal();
        else
            tangent.normalize();
        // Project pixel offsets onto the body's tangent plane, not the
        // screen plane, so the terminator follows the perspective mesh.
        auto rotation = m.modelview->topLeftCorner<2, 3>();
        params.axis = rotation * tangent;
        params.across = rotation * view.cross(tangent);
        params.cosPhase = cosine;
        params.radiance = color.cwiseProduct(light.color.toVector3()) * (scaleFactor * m_flux[i]);

        auto& device = renderer.device();
        const auto index = device.requiresExplicitPasses() ? m_next++ : 0;
        if (index == m_uniforms.size())
            m_uniforms.push_back(device.createBuffer(gpu::Buffer::Type::Uniform, sizeof(params), gpu::Buffer::Usage::Stream));
        if (auto& buffer = m_uniforms[index])
        {
            const auto bytes = std::as_bytes(std::span{ &params, 1 });
            if (device.requiresExplicitPasses())
                buffer->setSubData(0, bytes);
            else
                buffer->setData(bytes, gpu::Buffer::Usage::Stream);
            if (pass.setUniformBuffer(SurfacePsfParams::Slot, *buffer))
                static_cast<void>(pass.draw(m_quad.setCount(4)));
        }
    }
}

} // namespace celestia::engine
