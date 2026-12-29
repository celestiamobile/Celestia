// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "terrainmeshshadows.h"

#include "body.h"
#include "frame.h"
#include "frametree.h"
#include "geometry.h"
#include "meshpass.h"
#include "observer.h"
#include "pointstarrenderer.h"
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
#include <array>
#include <boost/container/static_vector.hpp>
#include <celastro/astro.h>
#include <celastro/date.h>
#include <celephem/orbit.h>
#include <celmath/frustum.h>
#include <celmath/geomutil.h>
#include <celmodel/meshlod.h>
#include <celrender/capabilities.h>
#include <celrender/rasterstate.h>
#include <cmath>
#include <optional>
#include <vector>

namespace celestia::engine
{
constexpr float MaxCatalogRadius = 1.0f;
constexpr float TerrainMargin = 1.25f;
constexpr float MaxFocus = 16.0f;
constexpr float FocusStep = 1.189207115f; // 2^(1/4)
constexpr float MaxNearRatio = 8.0f;
constexpr double MinNearDistance = 0.001;
constexpr double NearReach = 1.5;

namespace
{
// Extend bounds by the light-space footprint of a box clipped to the view pyramid
// up to a distance along the view axis. All positions are relative to the eye.
void
extendVisibleBounds(
    Eigen::AlignedBox2f                  &bounds,
    const std::array<Eigen::Vector3d, 8> &corners,
    const std::array<Eigen::Vector3d, 4> &rays,
    const Eigen::Vector3d                &forward,
    double                                distance,
    const Eigen::Matrix4f                &eyeToLight)
{
    auto extend = [&](const Eigen::Vector3d &point)
    {
        const Eigen::Vector4f clip = eyeToLight * point.cast<float>().homogeneous();
        bounds.extend(clip.head<2>());
    };
    constexpr int faces[6][4]
        = { { 0, 2, 6, 4 }, { 1, 5, 7, 3 }, { 0, 4, 5, 1 }, { 2, 3, 7, 6 }, { 0, 1, 3, 2 }, { 4, 6, 7, 5 } };
    std::array<Eigen::Vector4d, 5> planes;
    std::array<Eigen::Vector3d, 5> apexes;
    for (int i = 0; i < 4; ++i)
    {
        planes[i] << rays[(i + 1) % 4].cross(rays[i]), 0.0;
        apexes[i] = rays[i] * distance;
    }
    planes[4] << -forward, distance;
    apexes[4].setZero();
    // Most boxes lie wholly inside the pyramid or beyond one of its planes.
    bool contained = true;
    for (const auto &plane : planes)
    {
        const auto count = std::count_if(corners.begin(), corners.end(), [&](const Eigen::Vector3d &corner)
        {
            return plane.dot(corner.homogeneous()) >= 0.0;
        });
        if (count == 0)
            return;
        contained = contained && count == 8;
    }
    if (contained)
    {
        std::for_each(corners.begin(), corners.end(), extend);
        return;
    }
    std::array<bool, 5> inside;
    inside.fill(true);
    const Eigen::Vector3d        middle = 0.5 * (corners[0] + corners[7]);
    // Clipping a convex quad adds at most one vertex per plane.
    boost::container::static_vector<Eigen::Vector3d, 9> polygon, clipped;
    for (const auto &face : faces)
    {
        polygon.clear();
        for (int corner : face)
            polygon.push_back(corners[corner]);
        const Eigen::Vector3d normal = (polygon[1] - polygon[0]).cross(polygon[3] - polygon[0]);
        for (std::size_t i = 0; i < apexes.size(); ++i)
            inside[i] = inside[i] && normal.dot(polygon[0] - apexes[i]) * normal.dot(polygon[0] - middle) > 0.0;
        for (const auto &plane : planes)
        {
            clipped.clear();
            for (std::size_t i = 0; i < polygon.size(); ++i)
            {
                const auto  &a  = polygon[i];
                const auto  &b  = polygon[(i + 1) % polygon.size()];
                const double da = plane.dot(a.homogeneous());
                const double db = plane.dot(b.homogeneous());
                if (da >= 0.0)
                    clipped.push_back(a);
                if ((da >= 0.0) != (db >= 0.0))
                    clipped.push_back(a + (b - a) * (da / (da - db)));
            }
            polygon.swap(clipped);
        }
        for (const auto &point : polygon)
            extend(point);
    }
    for (std::size_t i = 0; i < apexes.size(); ++i)
    {
        if (inside[i])
            extend(apexes[i]);
    }
}

// Subtract planet-sized translations before narrowing to GPU precision.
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
} // namespace

Eigen::Vector3d
terrainMeshPosition(const Eigen::Vector3d &direction, const Eigen::Vector3d &axes, double elevation)
{
    const Eigen::Vector3d datum = direction.cwiseProduct(axes);
    return datum * (1.0 + elevation / datum.norm());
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
    const math::Frustum      &viewFrustum)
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
    if (parent != planet || observer != &view || frame != resources.currentFrame() || time != now
        || eye != viewPosition || surface != displayedSurface || sunDirection != direction
        || mapSize != settings->width())
    {
        const Eigen::Quaterniond bodyRotation = planet->getGeometryOrientationDouble() * planet->getOrientation(now);
        const Eigen::Vector3d localEye = bodyRotation * viewPosition;
        struct Caster
        {
            const Body     *body;
            Eigen::Vector3d origin;
            double          distance;
            int             catalogIndex;
            RenderGeometry *geometry{};
            bool            inSite{};
            bool            casts{};
            bool            receives{};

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
        double gatherDistance = MaxMeshDistance;
        for (int i = 0; i < satellites->getSystemSize(); ++i)
        {
            const auto *mesh = satellites->getBody(i);
            if (!mesh->isTerrainMesh() || mesh->getGeometry() == GeometryHandle::Invalid
                || mesh->getGeometry() == GeometryHandle::Empty || !mesh->extant(now)
                || !renderer.isVisibleBody(*mesh))
                continue;
            Eigen::Vector3d origin = bodyRotation * mesh->getPosition(now).offsetFromKm(planetPosition);
            double          distance = (origin - localEye).norm();
            if (distance > MaxMeshDistance)
                continue;
            casters.push_back({ mesh, origin, distance, i });
        }
        if (casters.empty())
            return;

        // A distant terrain body drawn first must not evict the local prepass.
        ready        = false;
        localMeshes.clear();
        parent       = planet;
        observer     = &view;
        surface      = displayedSurface;
        sunDirection = direction;
        frame        = resources.currentFrame();
        mapSize      = settings->width();
        time         = now;
        eye          = viewPosition;
        rotation     = bodyRotation;
        center       = localEye / eyeRadius;

        // Reserve coverage for pending models, but not failed decodes.
        std::sort(casters.begin(), casters.end(), [](const Caster &a, const Caster &b)
        {
            return a.distance < b.distance;
        });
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
        // Step the size so that camera motion does not continuously rescale the grid.
        extent = std::pow(FocusStep, std::ceil(std::log(extent * TerrainMargin) / std::log(FocusStep)));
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
                const float snapMargin = 2.0f * previousExtent / settings->width();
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
                return entry.frame != resources.firstViewFrame() && entry.frame != resources.previousViewFrame();
            });
            auto it = std::find_if(movingAxes.begin(), movingAxes.end(), [&](const GridAxis &entry)
            {
                return entry.observer == &view && entry.planet == planet;
            });
            if (it == movingAxes.end())
                it = movingAxes.insert(it, GridAxis{ &view, planet, 0, Eigen::Vector3f::Zero() });
            it->frame = resources.firstViewFrame();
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
        // Put a depth sample through the anchor. Move by pairs of texels
        // so the same neighbors share a comparison depth as the view moves.
        const double texel = 2.0 * extent / size;
        const double phase = size % 2 == 0 ? 0.5 : 0.0;
        Eigen::Vector3d shift(-phase * texel, -phase * texel, 0.0);
        if (fixedExtent == 0.0f)
        {
            const Eigen::Array2d grid = lightCenter.head<2>().array() / texel - phase;
            shift.head<2>() = ((grid * 0.5).round() * 2.0 - grid) * texel;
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
        if (info.terrain)
            info.terrain->requestDetail(viewFrustum);
        Eigen::Matrix4f projection = math::Ortho(-extent, extent, -extent, extent, -sunward, depth);
        light                      = projection;
        light.topLeftCorner<3, 3>() *= lightRotation;

        auto &device = renderer.device();
        const bool explicitPass = device.requiresExplicitPasses();
        // Match Renderer::renderObject: fisheye views keep full detail.
        const Eigen::Matrix4f viewProjection
            = renderer.getProjectionMode()->getProjectionMatrix(1.0f, 2.0f, view.getZoom());
        const bool useLod = viewProjection(3, 3) == 0.0f;
        // The right half of the mesh receiver map holds the near map.
        const bool hasNear = useLod && 2 * size <= device.maxTextureSize();
        const float pixelSize = renderer.getProjectionMode()->getPixelSize(view.getZoom());
        auto meshBasis = [&](const Caster &caster)
        {
            const Eigen::Vector3d meshScale
                = caster.geometry->isNormalized() ?
                      caster.body->getSemiAxes().cast<double>().eval() :
                      Eigen::Vector3d::Constant(caster.body->getGeometryScale()).eval();
            const Eigen::Quaterniond meshRotation
                = caster.body->getGeometryOrientationDouble() * caster.body->getOrientation(now);
            const Eigen::Matrix3d basis
                = (rotation * meshRotation.conjugate()).toRotationMatrix() * meshScale.asDiagonal();
            return basis;
        };
        auto isLocal = [&](const Caster &caster)
        {
            return caster.distance <= gatherDistance || (compactSite && caster.inSite);
        };

        // Magnify the map read by meshes onto their visible part; terrain reads the full map.
        float           focus       = 1.0f;
        Eigen::Vector2f focusCenter = Eigen::Vector2f::Zero();
        float           nearFocus   = 0.0f;
        Eigen::Vector2f nearCenter  = Eigen::Vector2f::Zero();
        bool            meshVisible = false;
        bool hasMeshCasters = false;
        const float minPixels = renderer.getStarStyle() == StarStyle::ScaledDiscStars ? MaxScaledDiscStarSize : 1.0f;
        const Eigen::Matrix3d toBody
            = (rotation * renderer.getCameraOrientation().cast<double>().conjugate()).toRotationMatrix();
        const Eigen::Vector3d forward = -toBody.col(2);
        for (auto &caster : casters)
        {
            if (!caster.geometry)
                continue;
            const auto *material = renderer.displayedBodySurface(*caster.body);
            const bool overrides = material->baseTexture != util::TextureHandle::Invalid;
            caster.casts = overrides || caster.geometry->hasShadowCasters();
            hasMeshCasters |= caster.casts;
            // Conservative camera bound: the near plane can only reduce the disc size.
            const float radius = caster.body->getRadius();
            const float poseRadius = caster.body->getAnimationRadius() > 0.0f
                ? std::max(radius, caster.meshScale() * caster.geometry->poseRadius(seconds)) : radius;
            caster.receives = isLocal(caster) && caster.body->hasVisibleGeometry() &&
                forward.dot(caster.origin - localEye) > -caster.body->getCullingRadius() &&
                poseRadius >= minPixels * pixelSize * static_cast<float>(caster.distance - radius) &&
                !util::is_set(material->appearanceFlags, Surface::Flags::Emissive) &&
                (overrides || caster.geometry->hasShadowReceivers());
            meshVisible |= caster.receives;
        }
        const bool visiblePlanet = renderer.isVisibleBody(*planet) && planet->extant(now);
        if (!visiblePlanet && !hasMeshCasters)
            return;
        // Test the entire light volume, not individual casters: an offscreen
        // building can still shadow visible ground.
        const float groundRadius = planet->getRadius() + std::max(0.0f, displayedSurface->heightMaxElevation);
        auto intersects = [&](const Eigen::Vector3d &normal)
        {
            const Eigen::Vector3d axis = lightRotation.cast<double>() * normal;
            const double reach = extent * (std::abs(axis.x()) + std::abs(axis.y())) +
                                 std::max(sunward * axis.z(), -depth * axis.z());
            return normal.dot(localEye - center) <= reach && normal.dot(localEye) <= groundRadius * normal.norm();
        };
        hasTerrainMap = hasMeshCasters && visiblePlanet && intersects(forward) &&
                        !util::is_set(displayedSurface->appearanceFlags, Surface::Flags::Emissive);

        if (useLod)
        {
            auto ray = [&](double x, double y)
            {
                const Eigen::Vector3d direction((x + viewProjection(0, 2)) / viewProjection(0, 0),
                                                (y + viewProjection(1, 2)) / viewProjection(1, 1),
                                                -1.0);
                return Eigen::Vector3d(toBody * direction);
            };
            const std::array<Eigen::Vector3d, 4> rays{ ray(-1, -1), ray(1, -1), ray(1, 1), ray(-1, 1) };
            for (std::size_t i = 0; hasTerrainMap && i < rays.size(); ++i)
                hasTerrainMap = intersects(rays[(i + 1) % rays.size()].cross(rays[i]));
            const Eigen::Matrix4f eyeToLight
                = localShadowTransform(light, center, localEye, Eigen::Matrix3d::Identity());
            std::vector<std::array<Eigen::Vector3d, 8>> boxes;
            double farthest = 0.0;
            for (const auto &caster : casters)
            {
                if (!caster.receives)
                    continue;
                const auto *bounds = caster.geometry->staticBounds();
                const float radius = caster.geometry->poseRadius(seconds);
                const Eigen::AlignedBox3f box
                    = bounds ? *bounds :
                               Eigen::AlignedBox3f(Eigen::Vector3f::Constant(-radius).eval(),
                                                   Eigen::Vector3f::Constant(radius).eval());
                const Eigen::Matrix3d basis = meshBasis(caster);
                auto &corners = boxes.emplace_back();
                for (int i = 0; i < 8; ++i)
                {
                    const Eigen::Vector3f corner = box.corner(static_cast<Eigen::AlignedBox3f::CornerType>(i));
                    corners[i] = caster.origin - localEye + basis * corner.cast<double>();
                    farthest = std::max(farthest, forward.dot(corners[i]));
                }
            }
            auto visibleBounds = [&](double distance)
            {
                Eigen::AlignedBox2f bounds;
                for (const auto &corners : boxes)
                    extendVisibleBounds(bounds, corners, rays, forward, distance, eyeToLight);
                // Points outside the full map stay lit.
                return Eigen::AlignedBox2f(bounds.intersection(
                    Eigen::AlignedBox2f(-Eigen::Vector2f::Ones().eval(), Eigen::Vector2f::Ones().eval())));
            };
            // Count texels from the anchor; the full map's center can move by fractions of a finer texel.
            const Eigen::Array2f anchorPoint = (light * (origin - center).cast<float>().homogeneous()).head<2>();
            auto snap = [&](const Eigen::Vector2f &point, float magnification)
            {
                const float step = 4.0f / (magnification * size);
                const float offset = static_cast<float>(phase) * 0.5f;
                return Eigen::Vector2f(anchorPoint + (((point.array() - anchorPoint) / step - offset).round() + offset) * step);
            };
            // Leave the same margin, and a texel for snapping, on each side.
            const float padding = 0.5f * size / std::max(size - 24.0f, 1.0f);
            const auto  visible = visibleBounds(farthest);
            meshVisible         = !visible.isEmpty();
            if (meshVisible)
            {
                // Fixed magnifications and two-texel steps keep the comparison groups still.
                // Small ratios between them keep changes in sharpness from showing.
                const float half = padding * visible.sizes().maxCoeff();
                while (focus * FocusStep < MaxFocus * 1.001f && focus * FocusStep * half <= 1.0f)
                    focus *= FocusStep;
                if (focus > 1.0f)
                    focusCenter = snap(visible.center(), focus);
                if (hasNear)
                {
                    // Find the greatest distance up to which a condition holds.
                    auto search = [&](double low, auto &&holds)
                    {
                        double high = farthest;
                        for (int i = 0; i < 16; ++i)
                        {
                            const double middle = std::sqrt(low * high);
                            (holds(visibleBounds(middle)) ? low : high) = middle;
                        }
                        return low;
                    };
                    auto gain = [&](const Eigen::AlignedBox2f &bounds)
                    {
                        return 1.0f / (padding * bounds.sizes().maxCoeff() * focus);
                    };
                    // Start with the nearest meshes, then reach as far as the magnification allows.
                    const double nearest = search(std::min(MinNearDistance, farthest),
                                                  [](const auto &bounds) { return bounds.isEmpty(); });
                    const double reach   = std::min(NearReach * nearest, farthest);
                    const auto   first   = visibleBounds(reach);
                    float        ratio   = 1.0f;
                    while (ratio * FocusStep < MaxNearRatio * 1.001f && !first.isEmpty() && ratio * FocusStep <= gain(first))
                        ratio *= FocusStep;
                    if (ratio > 1.0f)
                    {
                        const double distance
                            = search(reach, [&](const auto &bounds) { return ratio <= gain(bounds); });
                        nearFocus  = focus * ratio;
                        nearCenter = snap(visibleBounds(distance).center(), nearFocus);
                    }
                }
            }
        }
        if (!meshVisible && !hasTerrainMap)
            return;

        auto magnified = [&](float magnification, const Eigen::Vector2f &middle)
        {
            Eigen::Matrix4f magnify = Eigen::Matrix4f::Identity();
            magnify.diagonal().head<2>().setConstant(magnification);
            magnify.topRightCorner<2, 1>() = -magnification * middle;
            return Eigen::Matrix4f(magnify * light);
        };
        meshLight = magnified(focus, focusCenter);
        const Eigen::Matrix4f nearLight = magnified(nearFocus, nearCenter);
        auto overlaps = [&](const Caster &caster, const Eigen::Matrix4f &target, float magnification)
        {
            const Eigen::Vector4f middle = target * (caster.origin - center).cast<float>().homogeneous();
            return middle.head<2>().cwiseAbs().maxCoeff()
                   <= 1.0f + magnification * caster.body->getBoundingRadius() / extent;
        };
        nearShadow.setZero();
        if (nearFocus > 0.0f)
            nearShadow << (0.5f * focus * (nearCenter - focusCenter)).array() + 0.5f, nearFocus / focus;

        // Pending draws keep their maps until the next frame.
        if (nextMap == maps.size())
            maps.emplace_back();
        auto &[buffer, meshBuffer, triedCombined, triedMeshOnly] = maps[nextMap];
        if (meshVisible && !triedCombined)
        {
            triedCombined = true;
            buffer = device.createRenderTarget(size * (hasNear ? 2 : 1), size, gpu::Attachment::Depth);
        }
        if (hasTerrainMap && !triedMeshOnly)
        {
            triedMeshOnly = true;
            meshBuffer = device.createRenderTarget(size, size, gpu::Attachment::Depth);
        }
        if ((meshVisible && (!buffer || !buffer->isValid())) ||
            (hasTerrainMap && (!meshBuffer || !meshBuffer->isValid())))
            return;
        auto *depthProgram = renderer.getShaderManager().getShader(StaticShader::Depth);
        if (!depthProgram)
            return;
        auto encoder = explicitPass ? renderer.createCommandEncoder() : nullptr;
        gpu::RenderPassEncoder *pass = nullptr;
        const gpu::PipelineState state{ .depthTest = true, .depthMask = true };
        auto &targets = device.targets();
        const auto previous = targets.current();
        const auto range = targets.depthRange();
        const auto previousState = renderer.getPipelineState();
        std::array<int, 4> viewport;
        renderer.getViewport(viewport);
        const bool scissor = !explicitPass && gpu::scissorEnabled();
        const auto scissorBox = scissor ? gpu::scissorBox() : std::array<int, 4>{};
        const bool cull = !explicitPass && gpu::cullingEnabled();
        if (explicitPass)
        {
            if (!encoder)
                return;
            if (!meshResources)
                meshResources = std::make_unique<MeshResources>();
            meshResources->casterUniforms.next = 0;
        }
        else
        {
            renderer.setPipelineState(state);
            targets.setDepthRange(0.0f, 1.0f);
        }
        auto begin = [&](gpu::RenderTarget &target)
        {
            if (encoder)
            {
                pass = encoder->beginRenderPass({ .target = target, .load = { .clear = gpu::Attachment::Depth } });
                return pass != nullptr;
            }
            renderer.removeScissor();
            target.binding().bindForDrawing();
            targets.clearAttachments(gpu::Attachment::Depth);
            return true;
        };
        auto region = [&](int left)
        {
            if (pass)
                return pass->setRenderRegion(left, 0, size, size);
            renderer.setRenderRegion(left, 0, size, size);
            return true;
        };
        Eigen::AlignedBox2f receivers;
        auto drawMeshes = [&](const Eigen::Matrix4f &target, float magnification)
        {
            const bool drawCasters = magnification == 0.0f ? hasTerrainMap : hasMeshCasters;
            if (!explicitPass && drawCasters)
            {
                gpu::setCulling(true);
                gpu::setCullFace(gpu::CullFace::Back);
                depthProgram->use();
            }
            for (const auto &caster : casters)
            {
                if (!caster.geometry || (magnification > 0.0f && !caster.casts))
                    continue;
                const auto *mesh = caster.body;
                float meshUnitsPerPixel = -1.0f;
                if (useLod)
                {
                    const float unitScale = caster.meshScale();
                    const float finest
                        = nearFocus > 0.0f && overlaps(caster, nearLight, nearFocus) ? nearFocus :
                          overlaps(caster, meshLight, focus)                         ? focus :
                                                                                       1.0f;
                    meshUnitsPerPixel = static_cast<float>(texel) / (finest * unitScale);
                    // The visible surface of a local mesh uses the same reduction.
                    if (isLocal(caster))
                    {
                        const float cameraDepth = static_cast<float>(forward.dot(caster.origin - localEye)) / unitScale;
                        const float radius = caster.geometry->poseRadius(seconds);
                        if (cameraDepth > -radius)
                            meshUnitsPerPixel = std::min(
                                meshUnitsPerPixel,
                                cmod::meshUnitsPerPixel(static_cast<float>(caster.distance) / unitScale,
                                                        cameraDepth, radius, pixelSize));
                    }
                }
                const Eigen::Matrix4f matrix
                    = localShadowTransform(target, center, caster.origin, meshBasis(caster));
                if (magnification > 0.0f)
                {
                    if (!overlaps(caster, target, magnification))
                        continue;
                }
                else if (isLocal(caster))
                {
                    localMeshes.push_back({ mesh, meshUnitsPerPixel, meshVisible && caster.receives });
                }
                if (magnification == 0.0f && meshVisible && caster.receives)
                {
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
                if (!drawCasters || !caster.casts)
                    continue;
                ShadowParams params;
                std::optional<MeshPass> draw;
                if (pass)
                {
                    draw.emplace(MeshPass{ *pass, *meshResources, state, {} });
                    draw->caster = &params;
                }
                else
                {
                    depthProgram->MVPMatrix = matrix;
                }
                Shadow_RenderContext context(&renderer, *depthProgram, matrix, draw ? &*draw : nullptr, true);
                const auto *material = renderer.displayedBodySurface(*caster.body);
                RenderInfo materialInfo;
                materialInfo.meshUnitsPerPixel = meshUnitsPerPixel;
                materialInfo.color         = material->color.linearize(gpu::sRGBRendering());
                materialInfo.specularColor = material->specularColor.linearize(gpu::sRGBRendering());
                materialInfo.specularPower = material->specularPower;
                renderGeometryWithMaterialOverride(
                    caster.geometry,
                    materialInfo,
                    renderer.getTextureManager()->meshHandle(material->baseTexture),
                    seconds,
                    context);
                if (draw && draw->incomplete)
                    return false;
            }
            if (!explicitPass)
                gpu::setCulling(false);
            return true;
        };
        bool success = (!hasTerrainMap || (begin(*meshBuffer) && region(0))) && drawMeshes(light, 0.0f);
        if (pass)
            success = pass->end() && success;

        // Nothing samples the combined map unless a local mesh is in view.
        if (success && meshVisible)
        {
            // Only local meshes sample the combined map. Pad their clip-space bounds for
            // the filter: samples up to 9 texels away, each with a radius of 2.
            auto receiverPixels = [&](float magnification, const Eigen::Vector2f &middle)
            {
                if (receivers.isEmpty())
                    return std::pair<Eigen::Vector2i, Eigen::Vector2i>(Eigen::Vector2i::Zero(),
                                                                       Eigen::Vector2i::Constant(size));
                const Eigen::Array2f low  = (magnification * (receivers.min() - middle)).array();
                const Eigen::Array2f high = (magnification * (receivers.max() - middle)).array();
                return std::pair<Eigen::Vector2i, Eigen::Vector2i>(
                    (((low + 1.0f) * (0.5f * size)).floor() - 11).max(0).min(size - 1).cast<int>(),
                    (((high + 1.0f) * (0.5f * size)).ceil() + 11).max(1).min(size).cast<int>());
            };

            // Terrain already traces its own height field. Keep its receiver map
            // mesh-only so independently morphed depth triangles cannot cause acne.
            success = begin(*buffer) && region(0) && drawMeshes(meshLight, focus);
            if (success && nearFocus > 0.0f)
                success = region(size) && drawMeshes(nearLight, nearFocus);

            RenderInfo terrainInfo;
            if (&receiver == planet)
            {
                terrainInfo = info;
            }
            else if (visiblePlanet)
            {
                if (displayedSurface->baseTexture != util::TextureHandle::Invalid)
                    terrainInfo.baseTex
                        = renderer.getTextureManager()->find(displayedSurface->baseTexture);
                renderer.resolveSurfaceTextures(terrainInfo, *displayedSurface, false);
            }
            const float radius   = planet->getRadius();
            const auto  axes     = planet->getSemiAxes();
            const Eigen::Vector3f terrainEye
                = localEye.cwiseQuotient(axes.cast<double>()).cast<float>();
            if (success && visiblePlanet)
            {
                Eigen::Matrix4f bodyToLight        = Eigen::Matrix4f::Identity();
                bodyToLight.topLeftCorner<3, 3>()  = lightRotation * axes.asDiagonal();
                bodyToLight.topRightCorner<3, 1>() = -lightRotation * center.cast<float>();
                // Each map resolves different detail, so each keeps its own terrain LOD history.
                auto drawTerrain = [&](std::unique_ptr<TerrainRenderer> &terrain,
                                       const Eigen::Matrix4f            &target,
                                       float                             magnification,
                                       const Eigen::Vector2f            &middle,
                                       int                               left)
                {
                    terrainInfo.pixWidth = radius * magnification * size / (2.0f * extent);
                    auto *terrainDraw    = TerrainRenderer::prepare(
                        terrain,
                        *renderer.getTextureManager(),
                        resources,
                        view,
                        *displayedSurface,
                        terrainInfo,
                        axes,
                        pixelSize,
                        terrainEye,
                        viewportSpan,
                        true);
                    if (!terrainDraw)
                        return true;
                    const Eigen::Matrix4f model = localShadowTransform(
                        target,
                        center,
                        axes.cast<double>().cwiseProduct(terrainEye.cast<double>()),
                        axes.cast<double>().asDiagonal());
                    const auto [first, last] = receiverPixels(magnification, middle);
                    const Eigen::Array2f low
                        = extent * (middle.array() + (first.cast<float>().array() * 2.0f / size - 1.0f) / magnification);
                    const Eigen::Array2f high
                        = extent * (middle.array() + (last.cast<float>().array() * 2.0f / size - 1.0f) / magnification);
                    const auto crop = math::Ortho(low.x(), high.x(), low.y(), high.y(), -sunward, depth);
                    math::Frustum frustum((crop * bodyToLight).eval());
                    if (!region(left))
                        return false;
                    const auto span = last - first;
                    if (pass)
                    {
                        pass->setScissor(left + first.x(), first.y(), span.x(), span.y());
                        return terrainDraw->renderDepth(*pass, renderer, frustum, model);
                    }
                    renderer.setScissor(left + first.x(), first.y(), span.x(), span.y());
                    // Unlike immediate mesh draws, terrain binds a pipeline and
                    // needs the renderer's state cache for the current GL target.
                    auto terrainEncoder = renderer.createCommandEncoder();
                    auto *current = terrainEncoder ? terrainEncoder->beginCurrentRenderPass() : nullptr;
                    if (!current)
                        return false;
                    const bool drawn = terrainDraw->renderDepth(*current, renderer, frustum, model);
                    return current->end() && drawn && device.submit(terrainEncoder->finish());
                };
                success = drawTerrain(wideTerrain, meshLight, focus, focusCenter, 0);
                if (success && nearFocus > 0.0f)
                    success = drawTerrain(nearTerrain, nearLight, nearFocus, nearCenter, size);
            }
            if (pass)
                success = pass->end() && success;
        }
        if (encoder)
        {
            success = success && device.submit(encoder->finish());
        }
        else
        {
            previous.bindForDrawing();
            renderer.setRenderRegion(viewport[0], viewport[1], viewport[2], viewport[3], scissor);
            if (scissor)
                renderer.setScissor(scissorBox[0], scissorBox[1], scissorBox[2], scissorBox[3]);
            renderer.setPipelineState(previousState);
            targets.setDepthRange(range[0], range[1]);
            gpu::setCulling(cull);
        }
        if (!success)
            return;
        ++nextMap;
        ready = true;
    }
    // Uncovered receivers retain conventional mesh self-shadows.
    if (!ready || (&receiver == planet && !hasTerrainMap))
        return;
    const auto drawn = std::find_if(localMeshes.begin(), localMeshes.end(),
                                    [&](const auto &entry) { return entry.body == &receiver; });
    if (drawn != localMeshes.end())
    {
        info.meshUnitsPerPixel = drawn->unitsPerPixel;
        if (!drawn->receives)
            return;
    }
    else if (&receiver != planet)
    {
        return;
    }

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
    const auto &map = maps[nextMap - 1];
    info.localShadowMap = &receiver == planet ? map.meshOnly.get() : map.combined.get();
    info.localShadowNear   = nearShadow;
    info.localShadowDepthPerKm = 0.5f * light.row(2).head<3>().norm();
    info.localShadowMatrix = localShadowTransform(&receiver == planet ? light : meshLight, center, origin, basis);
}
} // namespace celestia::engine
