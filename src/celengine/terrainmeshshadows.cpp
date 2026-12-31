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
#include <celrender/rasterstate.h>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

namespace celestia::engine
{
constexpr float MaxCatalogRadius = 1.0f;
constexpr float TerrainMargin = 1.25f;
constexpr float MinSiteExtent = 0.01f;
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

// A caster outside the camera can still project into the view along the light ray.
static bool
shadowReachesView(const math::InfiniteFrustum &frustum, const Eigen::Vector3d &position,
                  const Eigen::Vector3d &ray, double radius)
{
    double first = 0.0;
    double last = TerrainMeshShadows::MaxMeshDistance;
    for (auto side : { math::FrustumPlane::Near, math::FrustumPlane::Left, math::FrustumPlane::Right,
                       math::FrustumPlane::Top, math::FrustumPlane::Bottom })
    {
        const auto plane = frustum.plane(side).cast<double>();
        const double gap = plane.signedDistance(position) + radius;
        const double rate = plane.normal().dot(ray);
        if (rate > 0.0)
            first = std::max(first, -gap / rate);
        else if (rate < 0.0)
            last = std::min(last, -gap / rate);
        else if (gap < 0.0)
            return false;
        if (first > last)
            return false;
    }
    return true;
}

void
TerrainMeshShadows::prepare(
    Renderer                 &renderer,
    const ResourceSystem     &resources,
    const Body               &body,
    std::uint64_t             modelId,
    const Observer           &view,
    const LightingState      &lights,
    RenderInfo               &info,
    const Eigen::Quaternionf &orientation,
    const Eigen::Vector3f    &scale,
    int                       viewportSpan,
    const math::Frustum      &viewFrustum)
{
    const auto *model = modelId ? renderer.getDynamicModel(modelId) : nullptr;
    const Body *receiver = model ? nullptr : &body;
    const Body *planet = body.isEllipsoid() ? &body : body.getSystem()->getPrimaryBody();
    if (!planet || planet->getGeometry() != GeometryHandle::Invalid
        || !util::is_set(renderer.getAdditionalRenderFlags(), AdditionalRenderFlags::ShowTerrain)
        || !util::is_set(
            renderer.getAdditionalRenderFlags(),
            AdditionalRenderFlags::ShowTerrainShadows)
        || lights.nLights == 0 || !lights.lights[0].castsShadows)
        return;
    auto *settings         = renderer.getShadowFBO(0);
    auto *displayedSurface = terrainSurface(*planet, view.getDisplayedSurface());
    if (!settings || !settings->isValid() || !displayedSurface)
        return;

    const double now            = view.getTime();
    const auto   planetPosition = planet->getPosition(now);
    const auto   viewPosition   = view.getPosition().offsetFromKm(planetPosition);
    const auto   receiverOffset = (model ? model->position : body.getPosition(now)).offsetFromKm(planetPosition);
    // Dynamic receivers have already passed the range check at their pose center.
    if (receiver && receiver != planet && (receiverOffset - viewPosition).norm() > MaxMeshDistance)
        return;
    const Eigen::Vector3f direction
        = lights.lights[0].observerRelativePosition.squaredNorm() > 0.0 ?
              (lights.lights[0].observerRelativePosition + viewPosition)
                  .normalized()
                  .cast<float>()
                  .eval() :
              lights.lights[0].direction_eye;
    // The view is fixed between beginFrame calls, but receivers can alternate between sites.
    auto active = std::span(maps).first(nextMap);
    auto found = std::ranges::find_if(active, [&](const Maps &entry)
    {
        return entry.parent == planet && entry.sunDirection == direction;
    });
    const bool prepareMap = found == active.end();
    const auto index = prepareMap ? nextMap : static_cast<std::size_t>(found - active.begin());
    if (index == maps.size())
        maps.emplace_back();
    auto &map = maps[index];
    auto &localMeshes = map.localMeshes;
    auto &rotation = map.rotation;
    auto &center = map.center;
    auto &light = map.light;
    auto &meshLight = map.meshLight;
    auto &nearShadow = map.nearShadow;
    auto &hasTerrainMap = map.hasTerrainMap;
    if (prepareMap)
    {
        const Eigen::Quaterniond bodyRotation = planet->getGeometryOrientationDouble() * planet->getOrientation(now);
        const Eigen::Vector3d localEye = bodyRotation * viewPosition;
        struct Caster
        {
            const Body     *body;
            Eigen::Vector3d origin;
            double          distance;
            int             catalogIndex;
            GeometryHandle  handle;
            float           boundingRadius;
            double          meshTime;
            const Renderer::DynamicModel *model{};
            std::uint64_t modelId{};
            const Eigen::AlignedBox3f *modelBounds{};
            Eigen::Vector3d pivot{ Eigen::Vector3d::Zero() };
            RenderGeometry *geometry{};
            bool            inSite{};
            bool            casts{};
            bool            receives{};
            bool            visibleCaster{};
            bool            materialOverride{};
            float           finest{ 1.0f };

            const Eigen::AlignedBox3f *bounds() const
            {
                return model ? modelBounds : geometry ? geometry->shadowBounds(meshTime, materialOverride) : nullptr;
            }

            bool fixedTo(const Body *planet, double time) const
            {
                if (model)
                    return false;
                const auto &phase = body->getTimeline()->findPhase(time);
                return phase.getFrameTree()->getOwner().body() == planet
                    && dynamic_cast<const BodyFixedFrame *>(phase.orbitFrame().get())
                    && dynamic_cast<const ephem::FixedOrbit *>(phase.orbit().get());
            }

            float meshScale() const
            {
                if (model)
                    return std::max(model->radius, 1e-6f);
                return geometry->isNormalized() ? body->getRadius() : std::abs(body->getGeometryScale());
            }
        };
        std::vector<Caster> casters;
        auto *models = renderer.getGeometryManager();
        const auto         *satellites = planet->getSatellites();
        const double        seconds    = astro::daysToSecs(now - astro::J2000);
        const double        eyeRadius
            = localEye.cwiseQuotient(planet->getSemiAxes().cast<double>()).norm();
        if (eyeRadius == 0.0)
            return;
        const float pixelSize = renderer.getProjectionMode()->getPixelSize(view.getZoom());
        const float minPixels = renderer.getStarStyle() == StarStyle::ScaledDiscStars ? MaxScaledDiscStarSize : 1.0f;
        auto frustum = renderer.getProjectionMode()->getInfiniteFrustum(0.0001f, view.getZoom());
        const Eigen::Matrix3d toBody
            = (bodyRotation * renderer.getCameraOrientation().cast<double>().conjugate()).toRotationMatrix();
        frustum.transform(toBody.cast<float>().eval());
        const Eigen::Vector3d forward = -toBody.col(2);
        auto catalogRoles = [&](Caster &c)
        {
            const auto *material = renderer.displayedBodySurface(*c.body);
            const auto roles = c.geometry->shadowRoles(c.meshTime);
            const bool overrides = !roles.collapsed && material->baseTexture != util::TextureHandle::Invalid;
            c.materialOverride = overrides;
            c.casts = overrides || roles.casts;
            const float radius = c.body->getRadius();
            float poseRadius = radius;
            if (c.body->getAnimationRadius() > 0.0f)
                poseRadius = std::max(radius, c.meshScale() * c.geometry->poseRadius(c.meshTime));
            // The near plane can only reduce the disc size.
            c.receives = (overrides || roles.receives) && c.body->hasVisibleGeometry() &&
                !util::is_set(material->appearanceFlags, Surface::Flags::Emissive) &&
                poseRadius >= minPixels * pixelSize * static_cast<float>(c.distance - radius) &&
                forward.dot(c.origin - localEye) > -c.body->getCullingRadius();
        };
        double gatherDistance = MaxMeshDistance;
        for (int i = 0; satellites && i < satellites->getSystemSize(); ++i)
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
            casters.push_back({ mesh, origin, distance, i, mesh->getGeometry(), mesh->getBoundingRadius(), seconds });
        }
        const auto catalogSize = casters.size();
        const Eigen::Vector3d toSun = (bodyRotation * direction.cast<double>()).normalized();
        for (const auto &entry : renderer.terrainModels)
        {
            if (entry.parent != planet)
                continue;
            const auto *dynamic = renderer.getDynamicModel(entry.id);
            if (!dynamic)
                continue;
            const Eigen::Vector3d pivot = bodyRotation * dynamic->position.offsetFromKm(planetPosition);
            Eigen::Vector3d origin = pivot;
            const auto *bounds = entry.bounds.isEmpty() ? nullptr : &entry.bounds;
            if (bounds)
                origin += (bodyRotation * dynamic->orientation.conjugate()) *
                          (bounds->center().cast<double>() * std::max(dynamic->radius, 1e-6f));
            if (!entry.visible && !shadowReachesView(frustum, origin - localEye, -toSun, entry.boundingRadius))
                continue;
            casters.push_back({ nullptr, origin, (origin - localEye).norm(), -1, dynamic->geometry,
                                entry.boundingRadius, entry.meshTime, dynamic, entry.id, bounds, pivot });
            casters.back().casts = entry.casts;
            casters.back().receives = entry.receives;
            casters.back().visibleCaster = entry.visible && entry.casts;
        }
        auto loadGeometry = [&](Caster &caster)
        {
            if (caster.geometry)
                return;
            caster.geometry = models->find(caster.handle);
            if (!caster.model && caster.geometry)
                catalogRoles(caster);
        };
        const int size = settings->width();
        const float resolutionBudget = size / (8.0f * TerrainMargin);
        const Eigen::Vector3d bodyAxes = planet->getSemiAxes().cast<double>();
        const Eigen::Vector3d scaledSun = toSun.cwiseQuotient(bodyAxes).normalized();
        auto sunRayDistance = [&](const Caster &c)
        {
            const Eigen::Vector3d pos = c.origin.cwiseQuotient(bodyAxes);
            return (pos - std::min(0.0, pos.dot(scaledSun)) * scaledSun).norm();
        };
        const double outer = 1.0 + std::max(0.0f, displayedSurface->heightMaxElevation) / bodyAxes.minCoeff();
        auto clearsTerrain = [&](const Caster &c)
        {
            return sunRayDistance(c) > outer + c.boundingRadius / bodyAxes.minCoeff();
        };
        auto steppedExtent = [](float radius)
        {
            return std::pow(FocusStep, std::ceil(std::log(radius * TerrainMargin) / std::log(FocusStep)));
        };
        auto meshBasis = [&](const Caster &caster) -> Eigen::Matrix3d
        {
            if (caster.model)
                return (bodyRotation * caster.model->orientation.conjugate()).toRotationMatrix() * caster.meshScale();
            const Eigen::Vector3d meshScale
                = caster.geometry->isNormalized() ?
                      caster.body->getSemiAxes().cast<double>().eval() :
                      Eigen::Vector3d::Constant(caster.body->getGeometryScale()).eval();
            const Eigen::Quaterniond meshRotation
                = caster.body->getGeometryOrientationDouble() * caster.body->getOrientation(now);
            return (bodyRotation * meshRotation.conjugate()).toRotationMatrix() * meshScale.asDiagonal();
        };
        ++nextMap;
        map.ready = false;
        map.hasTerrainMap = false;
        localMeshes.clear();
        map.parent = planet;
        map.sunDirection = direction;
        if (casters.empty())
            return;
        rotation     = bodyRotation;
        center       = localEye / eyeRadius;
        auto &device = renderer.device();
        const bool hasNear = 2 * size <= device.maxTextureSize();

        // Reserve coverage for pending models, but not failed decodes.
        std::sort(casters.begin(), casters.end(), [](const Caster &a, const Caster &b)
        {
            return a.distance < b.distance;
        });
        // Fit one local group around the nearest object in view. Distance
        // along the light ray does not separate a caster from its receiver.
        bool hasModels = casters.size() != catalogSize;
        if (hasModels)
        {
            const auto nearest = std::ranges::find_if(casters, [&](const Caster &c)
            {
                const Eigen::Vector3d position = c.origin - localEye;
                return c.model || (frustum.testSphere(position, static_cast<double>(c.boundingRadius))
                                       != math::FrustumAspect::Outside &&
                                   !models->geometryManager()->touchIfFailed(c.handle));
            });
            const Eigen::Vector3d site = nearest->origin;
            const double reach = std::max(0.5, static_cast<double>(nearest->boundingRadius));
            auto inSite = [&](const Caster &c)
            {
                const Eigen::Vector3d offset = c.origin - site;
                return offset.cross(toSun).norm() <= reach + c.boundingRadius &&
                       std::abs(offset.dot(toSun)) <= MaxMeshDistance;
            };
            hasModels = std::ranges::any_of(casters, [&](const Caster &c) { return c.model && inSite(c); });
            std::erase_if(casters, [&](const Caster &c)
            {
                return hasModels ? !inSite(c) : c.model != nullptr;
            });
            if (hasModels)
                center = site;
        }
        float extent = 0.0f;
        const Eigen::Vector3f sun = toSun.cast<float>();
        const Caster *anchor = nullptr;
        std::size_t catalogCount = 0;
        Eigen::Vector3d origin;
        float resolvedRadius;
        bool compactSite;
        float fixedExtent;
        float depth;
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
        auto movingRotation = [&]()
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
        };
        for (auto &caster : casters)
        {
            if (hasModels || caster.distance > gatherDistance)
                break;
            loadGeometry(caster);
            if (!caster.geometry && !models->geometryManager()->isLoading(caster.handle))
                continue;
            // Preserve the catalog layout independently of material roles.
            ++catalogCount;
            if ((!anchor || caster.catalogIndex < anchor->catalogIndex) && caster.fixedTo(planet, now))
                anchor = &caster;
            gatherDistance = std::min(gatherDistance, std::max(0.5, 2.0 * caster.distance));
            extent = std::max(
                extent,
                static_cast<float>((caster.origin - center).norm()) + caster.body->getBoundingRadius());
        }
        // Step the size so that camera motion does not continuously rescale the grid.
        if (catalogCount != 0)
            extent = std::max(extent, std::clamp(static_cast<float>(gatherDistance) * 0.5f, 0.5f, 2.0f));
        extent = steppedExtent(std::max(extent, MinSiteExtent));
        // Include fixed neighbors outside the gather radius: they cast onto terrain
        // and must not change the grid as the observer moves between buildings.
        origin = anchor ? anchor->origin : center.array().round().matrix().eval();
        float siteRadius = 0.0f;
        resolvedRadius = 0.0f;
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
                if (!caster.geometry && models->geometryManager()->touchIfFailed(caster.handle))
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
                             && !models->geometryManager()->touchIfFailed(caster.handle))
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
        compactSite = false;
        fixedExtent = 0.0f;
        if (catalogCount == 1 && anchor && anchor->geometry)
        {
            const float radius = std::max(anchor->body->getRadius(),
                                          anchor->meshScale() * anchor->geometry->boundingRadius());
            fixedExtent = std::max(MinSiteExtent, std::sqrt(2.0f) * radius);
        }
        depth = std::max(2.5f, extent);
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
                const float snapMargin = 2.0f * previousExtent / size;
                for (const auto &caster : casters)
                {
                    if (caster.inSite || caster.distance <= gatherDistance)
                        continue;
                    const float radius = caster.body->getBoundingRadius();
                    const Eigen::Vector3f old = lightRotation * (caster.origin - previousCenter).cast<float>();
                    if (old.head<2>().cwiseAbs().maxCoeff() > previousExtent + snapMargin + radius
                        || old.z() < -previousDepth - radius
                        || models->geometryManager()->touchIfFailed(caster.handle))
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
                    loadGeometry(caster);
                    if (!caster.geometry)
                        continue;
                    const float distance = static_cast<float>((caster.origin - origin).norm());
                    const float meshRadius = caster.meshScale() * caster.geometry->boundingRadius();
                    resolvedRadius = std::min(resolvedRadius, meshRadius * resolutionBudget);
                    siteRadius = std::max(siteRadius, distance + meshRadius);
                    if (siteRadius > resolvedRadius)
                        break;
                }
                compactSite = std::max(siteRadius, MinSiteExtent / TerrainMargin) <= resolvedRadius;
            }
            if (compactSite)
            {
                siteRadius = std::max(siteRadius, std::min(0.5f, resolvedRadius));
                fixedExtent = std::max(MinSiteExtent, siteRadius * TerrainMargin);
                fixedRotation(origin);
            }
            else
            {
                origin = anchor->origin;
            }
        }
        else
        {
            movingRotation();
        }

        if (hasModels)
        {
            Eigen::AlignedBox2f group;
            for (auto &c : casters)
            {
                loadGeometry(c);
                if (!c.geometry || (!c.casts && !c.receives))
                    continue;
                if (!c.model)
                    c.boundingRadius = std::max(c.boundingRadius, c.meshScale() * c.geometry->boundingRadius());
                if (const auto *bounds = c.bounds())
                {
                    const Eigen::Vector3d &pivot = c.model ? c.pivot : c.origin;
                    const Eigen::Matrix3f basis = lightRotation * meshBasis(c).cast<float>();
                    const Eigen::Vector3f middle = lightRotation * (pivot - center).cast<float>() + basis * bounds->center();
                    const Eigen::Vector3f half = 0.5f * basis.cwiseAbs() * bounds->sizes();
                    group.extend((middle - half).head<2>());
                    group.extend((middle + half).head<2>());
                }
                else
                {
                    const Eigen::Vector3f offset = lightRotation * (c.origin - center).cast<float>();
                    group.extend((offset.head<2>().array() - c.boundingRadius).matrix());
                    group.extend((offset.head<2>().array() + c.boundingRadius).matrix());
                }
            }
            if (group.isEmpty())
                return;
            center += lightRotation.topRows<2>().transpose().cast<double>() * group.center().cast<double>();
            origin = center.array().round().matrix();
            extent = steppedExtent(std::max(MinSiteExtent, 0.5f * group.sizes().maxCoeff()));
            depth = static_cast<float>(MaxMeshDistance);
        }
        const Eigen::Matrix4f viewProjection
            = renderer.getProjectionMode()->getProjectionMatrix(1.0f, 2.0f, view.getZoom());
        auto rayDirection = [&](double x, double y)
        {
            const Eigen::Vector3d direction((x + viewProjection(0, 2)) / viewProjection(0, 0),
                                            (y + viewProjection(1, 2)) / viewProjection(1, 1),
                                            -1.0);
            return Eigen::Vector3d(toBody * direction);
        };
        const std::array<Eigen::Vector3d, 4> rays{ rayDirection(-1, -1), rayDirection(1, -1),
                                                  rayDirection(1, 1), rayDirection(-1, 1) };
        using Corners = std::array<Eigen::Vector3d, 8>;
        auto visibleFootprint = [&](const Caster &caster, const Eigen::Matrix4f &eyeToLight,
                                    Corners &corners, double &reach)
        {
            const auto *bounds = caster.bounds();
            Eigen::AlignedBox3f box;
            if (bounds)
            {
                box = *bounds;
            }
            else
            {
                const float radius = caster.geometry->poseRadius(caster.meshTime);
                box.min().setConstant(-radius);
                box.max().setConstant(radius);
            }
            const Eigen::Matrix3d basis = meshBasis(caster);
            for (int i = 0; i < 8; ++i)
            {
                const Eigen::Vector3f corner = box.corner(static_cast<Eigen::AlignedBox3f::CornerType>(i));
                corners[i] = (caster.model ? caster.pivot : caster.origin) - localEye + basis * corner.cast<double>();
                reach = std::max(reach, forward.dot(corners[i]));
            }
            Eigen::AlignedBox2f visible;
            extendVisibleBounds(visible, corners, rays, forward, reach, eyeToLight);
            return visible;
        };
        float sunward = depth;
        Eigen::Vector3d lightCenter = lightRotation.cast<double>() * (center - origin);
        if (fixedExtent > 0.0f)
        {
            extent = fixedExtent;
            // Keep the long depth offset out of the subtexel XY translation.
            center = origin;
            sunward = std::max(fixedExtent, sunward + static_cast<float>(lightCenter.z()));
            depth = std::max(fixedExtent, depth - static_cast<float>(lightCenter.z()));
        }
        const float groundRadius = planet->getRadius() + std::max(0.0f, displayedSurface->heightMaxElevation);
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
            const Eigen::Vector3f offset = lightRotation * (caster.origin - center).cast<float>();
            const float radius = caster.boundingRadius;
            if (offset.head<2>().cwiseAbs().maxCoeff() > extent + radius || offset.z() < -depth - radius)
            {
                caster.geometry = nullptr;
                continue;
            }
            if (!hasModels && caster.distance > gatherDistance)
                loadGeometry(caster);
            if (caster.geometry)
                sunward = std::max(sunward, offset.z() + radius);
        }
        if (std::none_of(casters.begin(), casters.end(), [](const Caster &c) { return c.geometry && (c.casts || c.receives); }))
            return;
        if (info.terrain)
            info.terrain->requestDetail(viewFrustum);
        Eigen::Matrix4f projection = math::Ortho(-extent, extent, -extent, extent, -sunward, depth);
        light                      = projection;
        light.topLeftCorner<3, 3>() *= lightRotation;

        const bool explicitPass = device.requiresExplicitPasses();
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
        bool            meshInteraction = false;
        std::size_t casterCount = 0;
        float casterRadius = 0.0f;
        static const Surface defaultSurface(Color::White);
        for (auto &caster : casters)
        {
            if (!caster.geometry)
            {
                caster.receives = false;
                continue;
            }
            caster.receives &= isLocal(caster);
            if (caster.casts)
            {
                ++casterCount;
                casterRadius = std::max(casterRadius, caster.boundingRadius);
            }
        }
        const bool hasMeshCasters = casterCount != 0;
        const bool visiblePlanet = renderer.isVisibleBody(*planet) && planet->extant(now);
        if (!visiblePlanet && !hasMeshCasters)
            return;
        // Limit the ground test to the part of the light column inside the planet.
        const double columnRadius = std::sqrt(2.0) * extent;
        const double radial = std::max(0.0, center.cross(toSun).norm() - columnRadius);
        const double halfChord = std::sqrt(std::max(0.0, groundRadius * groundRadius - radial * radial));
        const double groundTop = std::min<double>(sunward, halfChord - center.dot(toSun));
        auto intersects = [&](const Eigen::Vector3d &normal)
        {
            const Eigen::Vector3d axis = lightRotation.cast<double>() * normal;
            const double reach = extent * (std::abs(axis.x()) + std::abs(axis.y())) +
                                 std::max(groundTop * axis.z(), -depth * axis.z());
            return normal.dot(localEye - center) <= reach && normal.dot(localEye) <= groundRadius * normal.norm();
        };
        hasTerrainMap = hasMeshCasters && visiblePlanet && radial <= groundRadius &&
                        groundTop >= -depth && intersects(forward) &&
                        !util::is_set(displayedSurface->appearanceFlags, Surface::Flags::Emissive);

        {
            for (std::size_t i = 0; hasTerrainMap && i < rays.size(); ++i)
                hasTerrainMap = intersects(rays[(i + 1) % rays.size()].cross(rays[i]));
            const Eigen::Matrix4f eyeToLight
                = localShadowTransform(light, center, localEye, Eigen::Matrix3d::Identity());
            std::vector<Corners> boxes;
            double farthest = 0.0;
            Eigen::AlignedBox2f visible;
            const Eigen::AlignedBox2f coverage(-Eigen::Vector2f::Ones().eval(), Eigen::Vector2f::Ones().eval());
            for (auto &caster : casters)
            {
                if (!caster.receives)
                    continue;
                const bool otherCaster = casterCount > (caster.casts ? 1u : 0u);
                if (caster.model && !otherCaster && clearsTerrain(caster))
                {
                    caster.receives = false;
                    continue;
                }
                auto &corners = boxes.emplace_back();
                double reach = 0.0;
                auto footprint = visibleFootprint(caster, eyeToLight, corners, reach);
                // The shared map replaces self-shadowing for the entire draw.
                if (caster.model && caster.casts && !coverage.contains(footprint))
                    footprint.setEmpty();
                footprint = footprint.intersection(coverage);
                if (footprint.isEmpty())
                {
                    caster.receives = false;
                    boxes.pop_back();
                    continue;
                }
                visible.extend(footprint);
                meshInteraction |= otherCaster;
                farthest = std::max(farthest, reach);
            }
            auto visibleBounds = [&](double distance)
            {
                Eigen::AlignedBox2f bounds;
                for (const auto &corners : boxes)
                    extendVisibleBounds(bounds, corners, rays, forward, distance, eyeToLight);
                // Points outside the full map stay lit.
                return bounds.intersection(coverage);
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
                   <= 1.0f + magnification * caster.boundingRadius / extent;
        };
        RenderInfo terrainInfo;
        const auto axes = planet->getSemiAxes();
        const Eigen::Vector3f terrainEye = localEye.cwiseQuotient(axes.cast<double>()).cast<float>();
        auto prepareTerrain = [&](std::unique_ptr<TerrainRenderer> &terrain, float magnification)
        {
            terrainInfo.pixWidth = planet->getRadius() * magnification * size / (2.0f * extent);
            return TerrainRenderer::prepare(terrain, *renderer.getTextureManager(), resources, view,
                                            *displayedSurface, terrainInfo, axes, pixelSize, terrainEye,
                                            viewportSpan, true);
        };
        TerrainRenderer *wideDraw = nullptr;

        const auto needsTerrain = [&](const Caster &c)
        {
            return c.receives && (!c.model || !clearsTerrain(c));
        };
        if (meshVisible && visiblePlanet && std::ranges::any_of(casters, needsTerrain))
        {
            if (receiver == planet)
            {
                terrainInfo = info;
            }
            else
            {
                if (displayedSurface->baseTexture != util::TextureHandle::Invalid)
                    terrainInfo.baseTex = renderer.getTextureManager()->find(displayedSurface->baseTexture);
                renderer.resolveSurfaceTextures(terrainInfo, *displayedSurface, false);
            }
            wideDraw = prepareTerrain(wideTerrain, focus);
        }
        meshVisible &= wideDraw != nullptr || meshInteraction;
        // Skip only very small ground-only shadows (under 1/8 pixel), allowing
        // for stretching toward the limb. The map's padding is not a caster.
        const double groundDistance = std::max(localEye.norm() - groundRadius,
                                               (localEye - center).cross(toSun).norm() - columnRadius);
        if (hasModels && !meshVisible && 16.0 * casterRadius * groundRadius < pixelSize * groundDistance * halfChord)
            return;
        if (!meshVisible && !hasTerrainMap)
            return;
        for (auto &caster : casters)
        {
            if (!caster.geometry)
                continue;
            if (nearFocus > 0.0f && overlaps(caster, nearLight, nearFocus))
                caster.finest = nearFocus;
            else if (overlaps(caster, meshLight, focus))
                caster.finest = focus;
        }
        nearShadow.setZero();
        if (nearFocus > 0.0f)
            nearShadow << (0.5f * focus * (nearCenter - focusCenter)).array() + 0.5f, nearFocus / focus;

        // Empty gathers are cached too, but only pending draws need targets.
        if (nextTarget == targetPool.size())
            targetPool.emplace_back();
        map.targetIndex = nextTarget++;
        auto &pair = targetPool[map.targetIndex];
        auto &buffer = pair.combined;
        auto &meshBuffer = pair.meshOnly;
        if (meshVisible && !pair.triedCombined)
        {
            pair.triedCombined = true;
            buffer = device.createRenderTarget(size * (hasNear ? 2 : 1), size, gpu::Attachment::Depth);
        }
        if (hasTerrainMap && !pair.triedMeshOnly)
        {
            pair.triedMeshOnly = true;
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
            if (device.reversedDepth())
                gpu::setReverseDepth(false);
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
                const float unitScale = caster.meshScale();
                float meshUnitsPerPixel = static_cast<float>(texel) / (caster.finest * unitScale);
                // The visible surface of a local mesh uses the same reduction.
                if (isLocal(caster))
                {
                    const float cameraDepth = static_cast<float>(forward.dot(caster.origin - localEye)) / unitScale;
                    const float radius = caster.geometry->poseRadius(caster.meshTime);
                    // A caster without a shared receiver still draws its own self-shadow.
                    if (!caster.receives && caster.visibleCaster)
                        meshUnitsPerPixel = std::min(meshUnitsPerPixel, 2.0f * radius / size);
                    if (cameraDepth > -radius)
                        meshUnitsPerPixel = std::min(
                            meshUnitsPerPixel,
                            cmod::meshUnitsPerPixel(static_cast<float>(caster.distance) / unitScale,
                                                    cameraDepth, radius, pixelSize));
                }
                const Eigen::Matrix4f matrix
                    = localShadowTransform(target, center, caster.model ? caster.pivot : caster.origin, meshBasis(caster));
                if (magnification > 0.0f)
                {
                    if (!overlaps(caster, target, magnification))
                        continue;
                }
                else if (isLocal(caster))
                {
                    localMeshes.push_back({ mesh, caster.modelId, meshUnitsPerPixel, meshVisible && caster.receives });
                }
                if (magnification == 0.0f && meshVisible && caster.receives)
                {
                    if (const auto *bounds = caster.bounds())
                    {
                        const auto box = bounds->transformed(Eigen::Affine3f(matrix));
                        receivers.extend(box.min().head<2>());
                        receivers.extend(box.max().head<2>());
                    }
                    else
                    {
                        const float radius = caster.meshScale() * caster.geometry->poseRadius(caster.meshTime) / extent;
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
                const auto *material = caster.model ? &defaultSurface : renderer.displayedBodySurface(*caster.body);
                RenderInfo materialInfo;
                materialInfo.meshUnitsPerPixel = meshUnitsPerPixel;
                materialInfo.color         = material->color.linearize();
                materialInfo.specularColor = material->specularColor.linearize();
                materialInfo.specularPower = material->specularPower;
                renderGeometryWithMaterialOverride(
                    caster.geometry,
                    materialInfo,
                    renderer.getTextureManager()->meshHandle(material->baseTexture),
                    caster.meshTime,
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

            if (success && wideDraw)
            {
                Eigen::Matrix4f bodyToLight        = Eigen::Matrix4f::Identity();
                bodyToLight.topLeftCorner<3, 3>()  = lightRotation * axes.asDiagonal();
                bodyToLight.topRightCorner<3, 1>() = -lightRotation * center.cast<float>();
                // Each map resolves different detail, so each keeps its own terrain LOD history.
                auto drawTerrain = [&](TerrainRenderer                  *terrainDraw,
                                       const Eigen::Matrix4f            &target,
                                       float                             magnification,
                                       const Eigen::Vector2f            &middle,
                                       int                               left)
                {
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
                success = drawTerrain(wideDraw, meshLight, focus, focusCenter, 0);
                if (success && nearFocus > 0.0f)
                    success = drawTerrain(prepareTerrain(nearTerrain, nearFocus), nearLight, nearFocus, nearCenter, size);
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
            if (device.reversedDepth())
                gpu::setReverseDepth(true);
            renderer.setRenderRegion(viewport[0], viewport[1], viewport[2], viewport[3], scissor);
            if (scissor)
                renderer.setScissor(scissorBox[0], scissorBox[1], scissorBox[2], scissorBox[3]);
            renderer.setPipelineState(previousState);
            targets.setDepthRange(range[0], range[1]);
            gpu::setCulling(cull);
        }
        if (!success)
            return;
        std::ranges::sort(localMeshes, {}, &LocalMesh::modelId);
        map.ready = true;
    }
    // Uncovered receivers retain conventional mesh self-shadows.
    if (!map.ready || (receiver == planet && !hasTerrainMap))
        return;
    const auto drawn = model ? std::ranges::lower_bound(localMeshes, modelId, {}, &LocalMesh::modelId)
                             : std::ranges::find(localMeshes, receiver, &LocalMesh::body);
    if (drawn != localMeshes.end() && drawn->modelId == modelId)
    {
        info.meshUnitsPerPixel = drawn->unitsPerPixel;
        if (!drawn->receives)
            return;
    }
    else if (receiver != planet)
    {
        return;
    }

    Eigen::Vector3d origin;
    Eigen::Matrix3d basis;
    if (receiver == planet)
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
    const auto &pair = targetPool[map.targetIndex];
    info.localShadowMap = receiver == planet ? pair.meshOnly.get() : pair.combined.get();
    info.localShadowNear   = nearShadow;
    const auto &target = receiver == planet ? light : meshLight;
    info.localShadowDepthPerKm = 0.5f * target.row(2).head<3>().norm();
    info.localShadowMatrix = localShadowTransform(target, center, origin, basis);
}
} // namespace celestia::engine
