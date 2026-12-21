// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "terrainmeshshadows.h"

#include "body.h"
#include "frame.h"
#include "framebuffer.h"
#include "frametree.h"
#include "geometry.h"
#include "observer.h"
#include "projectionmode.h"
#include "rendcontext.h"
#include "render.h"
#include "renderglsl.h"
#include "renderinfo.h"
#include "resourcesystem.h"
#include "shadermanager.h"
#include "surface.h"
#include "terrainrenderer.h"
#include "texmanager.h"
#include "timeline.h"
#include "timelinephase.h"

#include <algorithm>
#include <celastro/astro.h>
#include <celastro/date.h>
#include <celephem/orbit.h>
#include <celmath/frustum.h>
#include <celmath/geomutil.h>
#include <celmodel/meshlod.h>
#include <celutil/logger.h>
#include <cmath>
#include <vector>

namespace celestia::engine
{
constexpr double MaxMeshDistance = 64.0;
constexpr float MaxCatalogRadius = 1.0f;
constexpr float TerrainMargin = 1.25f;

Eigen::Vector3d
terrainMeshPosition(const Eigen::Vector3d &direction, const Eigen::Vector3d &axes, double elevation)
{
    const Eigen::Vector3d datum = direction.cwiseProduct(axes);
    return datum * (1.0 + elevation / datum.norm());
}

Eigen::Matrix4f
localShadowTransform(
    const Eigen::Matrix4f &light,
    const Eigen::Vector3d &center,
    const Eigen::Vector3d &origin,
    const Eigen::Matrix3d &basis)
{
    Eigen::Matrix4f transform        = Eigen::Matrix4f::Identity();
    transform.topLeftCorner<3, 3>()  = basis.cast<float>();
    transform.topRightCorner<3, 1>() = (origin - center).cast<float>();
    return light * transform;
}

TerrainMeshShadows::TerrainMeshShadows()  = default;
TerrainMeshShadows::~TerrainMeshShadows() = default;

void
TerrainMeshShadows::prepare(
    Renderer                 &renderer,
    const ResourceSystem     &resources,
    const Body               &receiver,
    const Observer           &view,
    const LightingState      &lights,
    RenderInfo               &info,
    const Eigen::Quaternionf &orientation,
    const Eigen::Vector3f    &scale,
    int                       viewportSpan,
    const math::Frustum      *viewFrustum)
{
    const Body *planet
        = receiver.isTerrainMesh() ? receiver.getSystem()->getPrimaryBody() : &receiver;
    if (!planet || planet->getGeometry() != GeometryHandle::Invalid
        || !util::is_set(renderer.getAdditionalRenderFlags(), AdditionalRenderFlags::ShowTerrain)
        || !util::is_set(
            renderer.getAdditionalRenderFlags(),
            AdditionalRenderFlags::ShowTerrainShadows)
        || lights.nLights == 0 || !lights.lights[0].castsShadows)
        return;
    auto *settings         = renderer.getShadowFBO(0);
    auto *displayedSurface = terrainSurface(*planet, view.getDisplayedSurface());
    if (!settings || !settings->isValid() || !displayedSurface || !planet->getSatellites())
        return;

    const double now            = view.getTime();
    const auto   planetPosition = planet->getPosition(now);
    const auto   viewPosition   = view.getPosition().offsetFromKm(planetPosition);
    const auto   receiverOffset = receiver.getPosition(now).offsetFromKm(planetPosition);
    const double receiverDistance = &receiver == planet ? 0.0 : (receiverOffset - viewPosition).norm();
    if (receiverDistance > MaxMeshDistance)
        return;
    const Eigen::Vector3f direction
        = lights.lights[0].observerRelativePosition.squaredNorm() > 0.0 ?
              (lights.lights[0].observerRelativePosition + viewPosition)
                  .normalized()
                  .cast<float>()
                  .eval() :
              lights.lights[0].direction_eye;
    if (parent != planet || observer != &view || frame != resources.firstViewFrame() || time != now
        || eye != viewPosition || surface != displayedSurface || sunDirection != direction
        || mapSize != settings->width())
    {
        struct GeometryBindings
        {
            GLint program, vao, array, active;
            struct Binding
            {
                GLenum unit;
                GLint  texture{};
            };
            Binding bindings[4]
                = { { GL_TEXTURE0 }, { GL_TEXTURE8 }, { GL_TEXTURE9 }, { GL_TEXTURE11 } };
            GeometryBindings()
            {
                glGetIntegerv(GL_CURRENT_PROGRAM, &program);
                glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
                glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &array);
                glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
                for (auto &binding : bindings)
                {
                    glActiveTexture(binding.unit);
                    glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding.texture);
                }
                glActiveTexture(GL_TEXTURE0);
            }
            ~GeometryBindings()
            {
                glUseProgram(program);
                glBindVertexArray(vao);
                glBindBuffer(GL_ARRAY_BUFFER, array);
                for (const auto &binding : bindings)
                {
                    glActiveTexture(binding.unit);
                    // A survey transition can retire the previously bound atlas.
                    const GLuint texture = binding.texture;
                    glBindTexture(GL_TEXTURE_2D, texture && glIsTexture(texture) ? texture : 0);
                }
                glActiveTexture(active);
            }
        };
        ready        = false;
        localMeshes.clear();
        parent       = planet;
        observer     = &view;
        surface      = displayedSurface;
        sunDirection = direction;
        frame        = resources.firstViewFrame();
        mapSize      = settings->width();
        time         = now;
        eye          = viewPosition;
        rotation = planet->getGeometryOrientationDouble() * planet->getOrientation(now);
        const Eigen::Vector3d localEye = rotation * viewPosition;
        struct Caster
        {
            const Body     *body;
            Eigen::Vector3d origin;
            double          distance;
            int             catalogIndex;
            RenderGeometry *geometry{};
            bool            inSite{};

            bool fixedTo(const Body *planet, double time) const
            {
                const auto &phase = body->getTimeline()->findPhase(time);
                return phase.getFrameTree()->getOwner().body() == planet
                    && dynamic_cast<const BodyFixedFrame *>(phase.orbitFrame().get())
                    && dynamic_cast<const ephem::FixedOrbit *>(phase.orbit().get());
            }

            float meshScale() const
            {
                return geometry->isNormalized() ? body->getRadius() : std::abs(body->getGeometryScale());
            }
        };
        std::vector<Caster> casters;
        const auto         *satellites = planet->getSatellites();
        const double        seconds    = astro::daysToSecs(now - astro::J2000);
        const double        eyeRadius
            = localEye.cwiseQuotient(planet->getSemiAxes().cast<double>()).norm();
        if (eyeRadius == 0.0)
            return;
        center = localEye / eyeRadius;
        gatherDistance = MaxMeshDistance;
        for (int i = 0; i < satellites->getSystemSize(); ++i)
        {
            const auto *mesh = satellites->getBody(i);
            if (!mesh->isTerrainMesh() || mesh->getGeometry() == GeometryHandle::Invalid
                || mesh->getGeometry() == GeometryHandle::Empty || !mesh->extant(now)
                || !renderer.isVisibleBody(*mesh))
                continue;
            Eigen::Vector3d origin = rotation * mesh->getPosition(now).offsetFromKm(planetPosition);
            double          distance = (origin - localEye).norm();
            if (distance > MaxMeshDistance)
                continue;
            casters.push_back({ mesh, origin, distance, i });
        }
        if (casters.empty())
            return;

        // Reserve coverage for pending models, but not failed decodes.
        std::sort(casters.begin(), casters.end(), [](const Caster &a, const Caster &b)
        {
            return a.distance < b.distance;
        });
        GeometryBindings restoreBindings;
        auto *models = renderer.getGeometryManager();
        float extent = 0.0f;
        const Caster *anchor = nullptr;
        std::size_t eligible = 0;
        for (auto &caster : casters)
        {
            if (caster.distance > gatherDistance)
                break;
            const auto handle = caster.body->getGeometry();
            caster.geometry = models->find(handle);
            if (!caster.geometry && !models->geometryManager()->isLoading(handle))
                continue;
            ++eligible;
            if ((!anchor || caster.catalogIndex < anchor->catalogIndex) && caster.fixedTo(planet, now))
                anchor = &caster;
            gatherDistance = std::min(gatherDistance, std::max(0.5, 2.0 * caster.distance));
            extent = std::max(
                extent,
                static_cast<float>((caster.origin - center).norm()) + caster.body->getBoundingRadius());
        }
        if (extent == 0.0f)
            return;
        extent = std::max(extent, std::clamp(static_cast<float>(gatherDistance) * 0.5f, 0.5f, 2.0f));
        extent *= TerrainMargin;
        // Include fixed neighbors outside the gather radius: they cast onto terrain
        // and must not change the grid as the observer moves between buildings.
        Eigen::Vector3d origin = anchor ? anchor->origin : center.array().round().matrix().eval();
        float siteRadius = 0.0f;
        float resolvedRadius = 0.0f;
        // Keep at least two four-texel filters across the smallest installation.
        const float resolutionBudget = settings->width() / (8.0f * TerrainMargin);
        if (anchor && casters.size() > 1)
        {
            Eigen::AlignedBox3d sites;
            float smallestRadius = MaxCatalogRadius;
            unsigned int count = 0;
            for (auto &caster : casters)
            {
                if (caster.distance > std::max(gatherDistance, anchor->distance + 2.0 * MaxCatalogRadius))
                    break;
                if (caster.distance > gatherDistance
                    && (caster.origin - anchor->origin).squaredNorm() > 4.0 * MaxCatalogRadius * MaxCatalogRadius)
                    continue;
                if (!caster.geometry && models->geometryManager()->touchIfFailed(caster.body->getGeometry()))
                    continue;
                if (!caster.fixedTo(planet, now))
                {
                    if (caster.distance > gatherDistance)
                        continue;
                    count = 0;
                    break;
                }
                caster.inSite = true;
                ++count;
                sites.extend(caster.origin);
                smallestRadius = std::min(smallestRadius, caster.body->getRadius());
                if (sites.diagonal().maxCoeff() > 2.0 * MaxCatalogRadius)
                {
                    count = 0;
                    break;
                }
            }
            if (count > 1)
            {
                const Eigen::Vector3d site = sites.center();
                float radius = 0.0f;
                for (const auto &caster : casters)
                {
                    if (caster.inSite)
                    {
                        const float distance = static_cast<float>((caster.origin - site).norm());
                        radius = std::max(radius, distance + caster.body->getBoundingRadius());
                    }
                    else if (sites.exteriorDistance(caster.origin) <= 2.0 * MaxCatalogRadius
                             && caster.fixedTo(planet, now)
                             && !models->geometryManager()->touchIfFailed(caster.body->getGeometry()))
                    {
                        // Another anchor in this group could gather a different set.
                        radius = 2.0f * MaxCatalogRadius;
                        break;
                    }
                }
                resolvedRadius = smallestRadius * resolutionBudget;
                // A site spanning the parent center has no common surface tangent.
                if (radius <= std::min(MaxCatalogRadius, resolvedRadius) && site.norm() > radius)
                {
                    origin = site;
                    siteRadius = radius;
                }
            }
        }
        bool compactSite = false;
        float fixedExtent = 0.0f;
        if (eligible == 1 && anchor && anchor->geometry)
        {
            const float radius = std::max(anchor->body->getRadius(),
                                          anchor->meshScale() * anchor->geometry->boundingRadius());
            fixedExtent = std::max(0.01f, std::sqrt(2.0f) * radius);
        }
        Eigen::Vector3f sun = (rotation * direction.cast<double>()).cast<float>().normalized();
        float depth = std::max(2.5f, extent);
        Eigen::Matrix3f lightRotation;
        lightRotation.row(2) = sun.transpose();
        auto fixedRotation = [&](const Eigen::Vector3d &point)
        {
            // Transport a fixed site tangent so crossing a Sun axis cannot roll the grid.
            const Eigen::Vector3d up = point.normalized();
            const Eigen::Vector3d tangent = std::abs(up.y()) < 0.99
                                               ? up.cross(Eigen::Vector3d::UnitY()).normalized()
                                               : up.cross(Eigen::Vector3d::UnitZ()).normalized();
            const auto toLight = Eigen::Quaterniond::FromTwoVectors(up, sun.cast<double>());
            lightRotation.row(0) = (toLight * tangent).cast<float>().transpose();
            lightRotation.row(1) = sun.cross(lightRotation.row(0).transpose()).transpose();
        };
        if (anchor && !anchor->origin.isZero())
        {
            fixedRotation(anchor->origin);
            if (siteRadius > 0.0f)
            {
                // Preserve the original map for mixed sites. Catalog bounds
                // suffice for admission, not for clipping a scaled remote mesh.
                const auto &previousCenter = fixedExtent > 0.0f ? anchor->origin : center;
                const float previousExtent = fixedExtent > 0.0f ? fixedExtent : extent;
                const float previousDepth = depth - sun.dot((center - previousCenter).cast<float>());
                const float snapMargin = previousExtent / settings->width();
                for (const auto &caster : casters)
                {
                    if (caster.inSite || caster.distance <= gatherDistance)
                        continue;
                    const float radius = caster.body->getBoundingRadius();
                    const Eigen::Vector3f old = lightRotation * (caster.origin - previousCenter).cast<float>();
                    if (old.head<2>().cwiseAbs().maxCoeff() > previousExtent + snapMargin + radius
                        || old.z() < -previousDepth - radius
                        || models->geometryManager()->touchIfFailed(caster.body->getGeometry()))
                        continue;
                    siteRadius = 0.0f;
                    break;
                }
            }
            if (siteRadius > 0.0f)
            {
                // Only request neighbors after the catalog and mixed-site checks.
                for (auto &caster : casters)
                {
                    if (!caster.inSite)
                        continue;
                    if (caster.distance > gatherDistance)
                        caster.geometry = models->find(caster.body->getGeometry());
                    if (!caster.geometry)
                        continue;
                    const float distance = static_cast<float>((caster.origin - origin).norm());
                    const float meshRadius = caster.meshScale() * caster.geometry->boundingRadius();
                    resolvedRadius = std::min(resolvedRadius, meshRadius * resolutionBudget);
                    siteRadius = std::max(siteRadius, distance + meshRadius);
                    if (siteRadius > resolvedRadius)
                        break;
                }
                compactSite = std::max(siteRadius, 0.01f / TerrainMargin) <= resolvedRadius;
            }
            if (compactSite)
            {
                siteRadius = std::max(siteRadius, std::min(0.5f, resolvedRadius));
                fixedExtent = std::max(0.01f, siteRadius * TerrainMargin);
                fixedRotation(origin);
            }
            else
            {
                origin = anchor->origin;
            }
        }
        else
        {
            // Transport only this view's moving grid; split views share the depth buffers.
            std::erase_if(movingAxes, [&](const GridAxis &entry)
            {
                return entry.frame != frame && entry.frame != resources.previousViewFrame();
            });
            auto it = std::find_if(movingAxes.begin(), movingAxes.end(), [&](const GridAxis &entry)
            {
                return entry.observer == &view && entry.planet == planet;
            });
            if (it == movingAxes.end())
                it = movingAxes.insert(it, GridAxis{ &view, planet, frame, Eigen::Vector3f::Zero() });
            it->frame = frame;
            it->axis -= sun * sun.dot(it->axis);
            if (it->axis.squaredNorm() < 1e-6f)
                it->axis = sun.unitOrthogonal();
            it->axis.normalize();
            lightRotation.row(0) = it->axis.transpose();
            lightRotation.row(1) = sun.cross(lightRotation.row(0).transpose()).transpose();
        }
        float sunward = depth;
        const Eigen::Vector3d lightCenter = lightRotation.cast<double>() * (center - origin);
        const int size = settings->width();
        if (fixedExtent > 0.0f)
        {
            extent = fixedExtent;
            // Keep the long depth offset out of the subtexel XY translation.
            center = origin;
            sunward = std::max(fixedExtent, sunward + static_cast<float>(lightCenter.z()));
            depth = std::max(fixedExtent, depth - static_cast<float>(lightCenter.z()));
        }
        // Put a depth sample through the anchor, not between sample columns.
        const double texel = 2.0 * extent / size;
        const double phase = size % 2 == 0 ? 0.5 : 0.0;
        Eigen::Vector3d shift(-phase * texel, -phase * texel, 0.0);
        if (fixedExtent == 0.0f)
        {
            const Eigen::Array2d grid = lightCenter.head<2>().array() / texel - phase;
            shift.head<2>() = (grid.round() - grid) * texel;
        }
        center += lightRotation.cast<double>().transpose() * shift;
        for (auto &caster : casters)
        {
            if (!compactSite && caster.distance > gatherDistance)
                caster.geometry = nullptr;
            const Eigen::Vector3f offset = lightRotation * (caster.origin - center).cast<float>();
            const float radius = caster.body->getBoundingRadius();
            if (offset.head<2>().cwiseAbs().maxCoeff() > extent + radius || offset.z() < -depth - radius)
                continue;
            if (caster.distance > gatherDistance && !(compactSite && caster.inSite))
                caster.geometry = models->find(caster.body->getGeometry());
            if (caster.geometry)
                sunward = std::max(sunward, offset.z() + radius);
        }
        if (std::none_of(casters.begin(), casters.end(), [](const Caster &c) { return c.geometry; }))
            return;
        if (info.terrain && viewFrustum)
            info.terrain->requestDetail(*viewFrustum);
        Eigen::Matrix4f projection = math::Ortho(-extent, extent, -extent, extent, -sunward, depth);
        light                      = projection;
        light.topLeftCorner<3, 3>() *= lightRotation;

        GLint oldFbo, oldReadFbo;
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &oldReadFbo);
        if (!buffer || buffer->width() != settings->width())
        {
            buffer = std::make_unique<FramebufferObject>(
                settings->width(),
                settings->width(),
                FramebufferObject::Attachment::Depth);
            meshBuffer = std::make_unique<FramebufferObject>(
                settings->width(),
                settings->width(),
                FramebufferObject::Attachment::Depth);
            if (buffer->isValid())
            {
                // Mesh receivers read raw blocker depths, which require nearest filtering on GLES.
                glBindTexture(GL_TEXTURE_2D, buffer->depthTexture());
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                glBindTexture(GL_TEXTURE_2D, 0);
            }
            glBindFramebuffer(GL_READ_FRAMEBUFFER, oldReadFbo);
        }
        if (!buffer->isValid() || !meshBuffer->isValid())
        {
            util::GetLogger()->error("Unable to allocate terrain mesh shadow map.\n");
            return;
        }
        auto            *depthProgram = renderer.getShaderManager().getShader(StaticShader::Depth);
        ShaderProperties properties;
        properties.texUsage        = TexUsage::Terrain;
        properties.fishEyeOverride = FisheyeOverrideMode::Disabled;
        auto *terrainProgram       = renderer.getShaderManager().getShader(properties);
        if (!depthProgram || !terrainProgram)
            return;

        GLint     viewport[4], cullFace, depthFunc, frontFace;
        GLboolean colorMask[4], depthMask;
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetIntegerv(GL_CULL_FACE_MODE, &cullFace);
        glGetIntegerv(GL_DEPTH_FUNC, &depthFunc);
        glGetIntegerv(GL_FRONT_FACE, &frontFace);
        glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
        glGetBooleanv(GL_DEPTH_WRITEMASK, &depthMask);
        const bool scissor   = glIsEnabled(GL_SCISSOR_TEST);
        const bool cull      = glIsEnabled(GL_CULL_FACE);
        const bool depthTest = glIsEnabled(GL_DEPTH_TEST);
        GLfloat    range[2];
        glGetFloatv(GL_DEPTH_RANGE, range);
        meshBuffer->bind();
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_CULL_FACE);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glDepthMask(GL_TRUE);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        glDepthRange(0.0, 1.0);
        glViewport(0, 0, buffer->width(), buffer->height());
        const GLfloat clearDepth = 1.0f;
        glClearBufferfv(GL_DEPTH, 0, &clearDepth);

        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);
        depthProgram->use();
        const float pixelSize = renderer.getProjectionMode()->getPixelSize(view.getZoom());
        // Match Renderer::renderObject: fisheye views keep full detail.
        const bool useLod = renderer.getProjectionMode()->getProjectionMatrix(1.0f, 2.0f, view.getZoom())(3, 3) == 0.0f;
        Eigen::AlignedBox2f receivers;
        for (const auto &caster : casters)
        {
            if (!caster.geometry)
                continue;
            const auto *mesh = caster.body;
            float meshUnitsPerPixel = -1.0f;
            if (useLod)
            {
                const float unitScale = caster.meshScale();
                const Eigen::Vector3d eyeOffset = renderer.getCameraOrientation()
                    * (rotation.conjugate() * (caster.origin - localEye));
                meshUnitsPerPixel = std::min(
                    cmod::meshUnitsPerPixel(static_cast<float>(caster.distance) / unitScale,
                                            static_cast<float>(-eyeOffset.z()) / unitScale,
                                            caster.geometry->poseRadius(seconds), pixelSize),
                    static_cast<float>(texel) / unitScale);
            }
            Eigen::Vector3d meshScale
                = caster.geometry->isNormalized() ?
                      mesh->getSemiAxes().cast<double>().eval() :
                      Eigen::Vector3d::Constant(mesh->getGeometryScale()).eval();
            Eigen::Quaterniond meshRotation
                = mesh->getGeometryOrientationDouble() * mesh->getOrientation(now);
            Eigen::Matrix3d basis
                = (rotation * meshRotation.conjugate()).toRotationMatrix() * meshScale.asDiagonal();
            Eigen::Matrix4f matrix
                = localShadowTransform(light, center, caster.origin, basis);
            if (caster.distance <= gatherDistance || (compactSite && caster.inSite))
            {
                localMeshes.emplace_back(mesh, meshUnitsPerPixel);
                if (const auto *bounds = caster.geometry->staticBounds())
                {
                    const auto box = bounds->transformed(Eigen::Affine3f(matrix));
                    receivers.extend(box.min().head<2>());
                    receivers.extend(box.max().head<2>());
                }
                else
                {
                    const float radius = caster.meshScale() * caster.geometry->poseRadius(seconds) / extent;
                    receivers.extend((matrix.topRightCorner<2, 1>().array() - radius).matrix());
                    receivers.extend((matrix.topRightCorner<2, 1>().array() + radius).matrix());
                }
            }
            Shadow_RenderContext context(&renderer, *depthProgram, matrix, GL_BACK);
            depthProgram->MVPMatrix = matrix;
            const auto *material    = view.getDisplayedSurface().empty() ?
                                          nullptr :
                                          GetBodyFeaturesManager()->getAlternateSurface(
                                              caster.body,
                                              view.getDisplayedSurface());
            if (!material)
                material = &caster.body->getSurface();
            RenderInfo materialInfo;
            materialInfo.meshUnitsPerPixel = meshUnitsPerPixel;
            materialInfo.color         = material->color.linearize(gl::sRGBRendering);
            materialInfo.specularColor = material->specularColor.linearize(gl::sRGBRendering);
            materialInfo.specularPower = material->specularPower;
            renderGeometryWithMaterialOverride(
                caster.geometry,
                materialInfo,
                renderer.getTextureManager()->meshHandle(material->baseTexture),
                seconds,
                context);
        }
        glDisable(GL_CULL_FACE);

        // Only local meshes sample the combined map. Pad their clip-space bounds for PCF.
        Eigen::Vector2i first = Eigen::Vector2i::Zero();
        Eigen::Vector2i last = Eigen::Vector2i::Constant(size);
        if (!receivers.isEmpty())
        {
            first = (((receivers.min().array() + 1.0f) * (0.5f * size)).floor() - 2).max(0).min(size - 1).cast<int>();
            last = (((receivers.max().array() + 1.0f) * (0.5f * size)).ceil() + 2).max(1).min(size).cast<int>();
        }

        // Terrain already traces its own height field. Keep its receiver map
        // mesh-only so independently morphed depth triangles cannot cause acne.
        buffer->bind();
        glClearBufferfv(GL_DEPTH, 0, &clearDepth);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, meshBuffer->id());
        glBlitFramebuffer(
            first.x(), first.y(), last.x(), last.y(),
            first.x(), first.y(), last.x(), last.y(),
            GL_DEPTH_BUFFER_BIT,
            GL_NEAREST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, buffer->id());

        const bool visiblePlanet = renderer.isVisibleBody(*planet);
        RenderInfo terrainInfo;
        if (&receiver == planet)
            terrainInfo = info;
        else if (visiblePlanet)
        {
            if (displayedSurface->baseTexture != util::TextureHandle::Invalid)
                terrainInfo.baseTex
                    = renderer.getTextureManager()->find(displayedSurface->baseTexture);
            renderer.resolveSurfaceTextures(terrainInfo, *displayedSurface, false);
        }
        const float radius   = planet->getRadius();
        const auto  axes     = planet->getSemiAxes();
        terrainInfo.pixWidth = radius * buffer->width() / (2.0f * extent);
        const Eigen::Vector3f terrainEye
            = localEye.cwiseQuotient(axes.cast<double>()).cast<float>();
        auto *terrainDraw = visiblePlanet ?
                                TerrainRenderer::prepare(
                                    terrain,
                                    *renderer.getTextureManager(),
                                    resources,
                                    view,
                                    *displayedSurface,
                                    terrainInfo,
                                    axes,
                                    renderer.getProjectionMode()->getPixelSize(view.getZoom()),
                                    terrainEye,
                                    viewportSpan,
                                    true) :
                                nullptr;
        if (terrainDraw)
        {
            terrainProgram->use();
            Eigen::Matrix4f model = localShadowTransform(
                light,
                center,
                axes.cast<double>().cwiseProduct(terrainEye.cast<double>()),
                axes.cast<double>().asDiagonal());
            terrainProgram->setMVPMatrices(Eigen::Matrix4f::Identity(), model);
            Eigen::Matrix4f bodyToLight        = Eigen::Matrix4f::Identity();
            bodyToLight.topLeftCorner<3, 3>()  = lightRotation * axes.asDiagonal();
            bodyToLight.topRightCorner<3, 1>() = -lightRotation * center.cast<float>();
            const auto crop = math::Ortho(
                static_cast<float>(first.x() * texel - extent),
                static_cast<float>(last.x() * texel - extent),
                static_cast<float>(first.y() * texel - extent),
                static_cast<float>(last.y() * texel - extent),
                -sunward,
                depth);
            math::Frustum frustum((crop * bodyToLight).eval());
            GLint box[4];
            glGetIntegerv(GL_SCISSOR_BOX, box);
            glScissor(first.x(), first.y(), last.x() - first.x(), last.y() - first.y());
            glEnable(GL_SCISSOR_TEST);
            terrainDraw->render(frustum, {}, *terrainProgram);
            glDisable(GL_SCISSOR_TEST);
            glScissor(box[0], box[1], box[2], box[3]);
        }
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, oldFbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, oldReadFbo);
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
        glDepthMask(depthMask);
        glDepthFunc(depthFunc);
        glDepthRange(range[0], range[1]);
        glCullFace(cullFace);
        glFrontFace(frontFace);
        if (scissor)
            glEnable(GL_SCISSOR_TEST);
        if (cull)
            glEnable(GL_CULL_FACE);
        if (!depthTest)
            glDisable(GL_DEPTH_TEST);
        ready = true;
    }
    // Uncovered receivers retain conventional mesh self-shadows.
    if (!ready)
        return;
    const auto drawn = std::find_if(localMeshes.begin(), localMeshes.end(),
                                    [&](const auto &entry) { return entry.first == &receiver; });
    if (drawn != localMeshes.end())
        info.meshUnitsPerPixel = drawn->second;
    else if (receiverDistance > gatherDistance)
        return;

    Eigen::Vector3d origin;
    Eigen::Matrix3d basis;
    if (&receiver == planet)
    {
        // Terrain shaders expose camera-relative positions to avoid global float UV precision.
        origin = Eigen::Vector3d::Zero();
        if (info.terrain)
            origin = scale.cast<double>().cwiseProduct(info.terrain->normalizedEye().cast<double>());
        basis = scale.cast<double>().asDiagonal();
    }
    else
    {
        origin = rotation * receiverOffset;
        basis  = (rotation * orientation.cast<double>().normalized().conjugate()).toRotationMatrix()
                 * scale.cast<double>().asDiagonal();
    }
    info.localShadowMap = &receiver == planet ? meshBuffer->depthTexture() : buffer->depthTexture();
    info.localShadowSize   = buffer->width();
    info.localShadowDepthPerKm = 0.5f * light.row(2).head<3>().norm();
    info.localShadowMatrix = localShadowTransform(light, center, origin, basis);
}
} // namespace celestia::engine
