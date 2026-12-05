// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "scene.h"
#include <celengine/bodyvisibility.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include <celastro/astro.h>
#include <celengine/body.h>
#include <celengine/atmosphere.h>
#include <celengine/depthpartition.h>
#include <celengine/frametree.h>
#include <celengine/lightenv.h>
#include <celengine/observer.h>
#include <celengine/pointstarrenderer.h>
#include <celengine/meshmanager.h>
#include <celengine/nebula.h>
#include <celengine/resourcesystem.h>
#include <celengine/renderlistentry.h>
#include <celengine/render.h>
#include <celengine/solarsys.h>
#include <celengine/timelinephase.h>
#include <celengine/universe.h>
#include <celmath/frustum.h>
#include <celmath/geomutil.h>
#include <celrender/comettail.h>
#include <celrender/legacyatmosphere.h>
#include <celephem/rotation.h>
#include <celmodel/material.h>

#include "context.h"
#include "buffer.h"
#include "bodyparameters.h"
#include "ellipsoid.h"
#include "rendertarget.h"
#include "model.h"
#include "texturecache.h"
#include "rings.h"
#include "atmosphere.h"
#include "comet.h"
#include "bodypoints.h"
#include "referencemarks.h"

namespace celestia::render::webgpu
{

void
Scene::Options::applyRendererSettings(const Renderer& renderer, float faintestMagnitude,
                                      const Selection& selection, double realTime)
{
    const auto flags = renderer.getRenderFlags();
    const auto& detail = renderer.getDetailOptions();
    showStars = util::is_set(flags, RenderFlags::ShowStars);
    showBodies = util::is_set(flags, RenderFlags::ShowSolarSystemObjects | RenderFlags::ShowOrbits);
    bodyMask = engine::bodyVisibilityMask(flags);
    showClouds = util::is_set(flags, RenderFlags::ShowCloudMaps);
    showCloudShadows = util::is_set(flags, RenderFlags::ShowCloudShadows);
    showNightMaps = util::is_set(flags, RenderFlags::ShowNightMaps);
    showRings = util::is_set(flags, RenderFlags::ShowPlanetRings);
    showRingShadows = util::is_set(flags, RenderFlags::ShowRingShadows);
    showEclipseShadows = util::is_set(flags, RenderFlags::ShowEclipseShadows);
    showAtmospheres = util::is_set(flags, RenderFlags::ShowAtmospheres);
    showCometTails = util::is_set(flags, RenderFlags::ShowCometTails);
    solarSystemDistance = renderer.getSolarSystemMaxDistance();
    tintSaturation = renderer.getTintSaturation();
    ambientLight = renderer.getAmbientLightLevel();
    textureResolution = renderer.getResolution();
    starColors = renderer.getStarColorTable();
    stars.pointRadius = renderer.getStarPointRadius();
    stars.pointScale = renderer.getScaleFactor();
    stars.optimization = renderer.getStarOptimization();
    stars.exposure = renderer.getStarExposure();
    stars.maxIrradiance = renderer.getStarMaxIrradiance();
    stars.dimClipFactor = renderer.getStarDimClipFactor();
    stars.faintestMagnitude = faintestMagnitude;
    stars.style = renderer.getStarStyle();
    stars.colors = starColors;
    stars.saturationMagnitude = renderer.getStarSaturationMagnitude();
    stars.distanceLimit = renderer.getDistanceLimit();
    scattering.segments = renderer.getAtmosphereSegmentCount();
    scattering.extinctionThreshold = renderer.getAtmosphereExtinctionThreshold();
    scattering.separateScaleHeights = renderer.getSeparateRayleighMieScaleHeights();
    skyLines.showAsterisms = util::is_set(flags, RenderFlags::ShowDiagrams);
    skyLines.showBoundaries = util::is_set(flags, RenderFlags::ShowBoundaries);
    skyLines.asterismColor = renderer.colors.Constellation;
    skyLines.boundaryColor = renderer.colors.Boundary;
    skyLines.asterismFade = { detail.renderAsterismsFadeStartDist, detail.renderAsterismsFadeEndDist };
    skyLines.boundaryFade = { detail.renderBoundariesFadeStartDist, detail.renderBoundariesFadeEndDist };
    skyLines.gridFlags = flags;
    skyLines.gridColors = renderer.colors;
    skyLines.width = renderer.getScaleFactor();
    skyLines.screenDpi = renderer.getScreenDpi();
    skyLines.textScale = renderer.getTextScaleFactor();
    skyLines.rightToLeft = renderer.isRTL();
    deepSky.showGalaxies = util::is_set(flags, RenderFlags::ShowGalaxies);
    deepSky.showGlobulars = util::is_set(flags, RenderFlags::ShowGlobulars);
    deepSky.showNebulae = util::is_set(flags, RenderFlags::ShowNebulae);
    deepSky.faintestMagnitude = faintestMagnitude;
    deepSky.faintestAt45Degrees = renderer.getFaintestAM45deg();
    deepSky.distanceLimit = renderer.getDistanceLimit();
    deepSky.screenDpi = renderer.getScreenDpi();
    orbits.enabled = util::is_set(flags, RenderFlags::ShowOrbits);
    orbits.mask = renderer.getOrbitMask();
    orbits.minimumSize = renderer.getMinimumOrbitSize();
    orbits.width = renderer.getScaleFactor();
    orbits.selection = selection;
    orbits.colors = renderer.colors;
    orbits.plot = { detail.orbitWindowEnd, detail.orbitPeriodsShown, detail.linearFadeFraction,
                    util::is_set(flags, RenderFlags::ShowFadingOrbits),
                    util::is_set(flags, RenderFlags::ShowPartialTrajectories) };
    annotations.mode = renderer.getLabelMode();
    annotations.screenDpi = renderer.getScreenDpi();
    annotations.textScale = renderer.getTextScaleFactor();
    annotations.rightToLeft = renderer.isRTL();
    annotations.minimumOrbitSize = renderer.getMinimumOrbitSize();
    annotations.minimumFeatureSize = renderer.getMinimumFeatureSize();
    annotations.colors = renderer.colors;
    annotations.showMarkers = util::is_set(flags, RenderFlags::ShowMarkers);
    annotations.realTime = realTime;
    annotations.selection = selection;
    annotations.showSelection = !selection.empty();
    annotations.showSelectionPointer = renderer.isSelectionPointerEnabled();
}

struct Scene::Impl
{
    struct CachedModel
    {
        std::weak_ptr<const cmod::Model> source;
        std::unique_ptr<Model> model;
        std::uint64_t lastUsed;
    };

    Impl(Context& value, std::shared_ptr<engine::GeometryManager> geometry,
         std::shared_ptr<engine::ResourceSystem> resources) :
        context(value), stars(value), skyLines(value), deepSky(value), orbits(value), annotations(value), referenceMarks(value),
        textures(std::make_shared<TextureCache>(value, resources)),
        ellipsoids(value, textures), rings(value, textures), atmospheres(value), comets(value), points(value),
        geometryManager(std::move(geometry)),
        resourceSystem(std::move(resources)) {}

    bool resolvesBodySurface(const RenderListEntry& entry, const EllipsoidRenderer::DepthInterval& interval,
                             double pixelSize) const
    {
        if (options.stars.style != StarStyle::ScaledDiscStars)
            return entry.discSizeInPixels > 1;
        double radius = entry.body->getRadius();
        double discSize = radius / (std::max(interval.nearPlaneKm, entry.distance - radius) * pixelSize);
        return discSize >= MaxScaledDiscStarSize;
    }

    bool findModel(engine::GeometryHandle handle, Model*& result, bool& normalized, std::string& error)
    {
        result = nullptr;
        if (geometryManager == nullptr)
        {
            error = "No geometry manager is available for the WebGPU scene.";
            return false;
        }
        const auto* geometry = geometryManager->find(handle);
        if (geometry == nullptr)
            return true; // The CPU resource cache may still be decoding this model.
        normalized = geometry->isNormalized();
        auto source = geometry->model();
        if (source == nullptr)
        {
            error = "The loaded geometry does not expose a WebGPU-compatible CPU model.";
            return false;
        }
        auto found = models.find(handle);
        if (found == models.end() || found->second.source.lock() != source)
        {
            auto uploaded = Model::create(context, *source, error);
            if (uploaded == nullptr)
                return false;
            found = models.insert_or_assign(handle, CachedModel{ source, std::move(uploaded), frame }).first;
        }
        found->second.lastUsed = frame;
        result = found->second.model.get();
        return true;
    }

    bool drawModel(const Observer& observer, const Body& body, const engine::TexturePaths& paths,
                    const RenderTarget& target, const EllipsoidRenderer::DepthInterval& interval,
                    const wgpu::RenderPassEncoder& pass, bool translucent, std::string& error)
    {
        if (body.getGeometry() == engine::GeometryHandle::Empty)
            return true;
        bool normalized;
        Model* model;
        if (!findModel(body.getGeometry(), model, normalized, error))
            return false;
        if (model == nullptr)
            return true;
        LitMeshPipeline::Parameters parameters;
        const auto* lighting = &bodyLights.at(&body);
        float aspect = static_cast<float>(target.width()) / static_cast<float>(target.height());
        if (!bodyParameters(observer, body, normalized, interval, aspect, parameters, error, lighting))
            return false;
        float pixelSize = 2 * std::tan(observer.getFOV() * 0.5f) / target.height();
        parameters.raster[2] = options.stars.pointScale;
        parameters.raster[3] = 2 * (normalized ? 1.0f : body.getGeometryScale() / body.getRadius()) / pixelSize;
        LitMeshPipeline::Maps lightingMaps;
        if (options.showRingShadows &&
            !ringShadowParameters(observer, body, paths, *textures, target, interval, parameters, lightingMaps, error))
            return false;
        if (translucent && options.showAtmospheres)
        {
            LitMeshPipeline::Parameters atmosphereBase;
            if (!bodyParameters(observer, body, true, interval, aspect, atmosphereBase, error, lighting))
                return false;
            atmosphereBase.eclipses = parameters.eclipses;
            atmosphereBase.ringShadow = parameters.ringShadow;
            atmosphereBase.additionalLights = parameters.additionalLights;
            if (!atmosphereParameters(body, atmosphereBase, options.scattering, parameters.atmosphere, error))
                return false;
        }
        const auto& surface = bodySurface(observer, body);
        parameters.lunarLambert = surface.lunarLambert;
        if (util::is_set(surface.appearanceFlags, ::Surface::Flags::Emissive))
        {
            parameters.ambientLight = 1;
            parameters.lightColor = { 0, 0, 0 };
            parameters.additionalLightCount = 0;
        }
        cmod::Material material;
        const cmod::Material* overrideMaterial = nullptr;
        if (surface.baseTexture != util::TextureHandle::Invalid)
        {
            auto color = util::is_set(surface.appearanceFlags, ::Surface::Flags::BlendTexture)
                ? surface.color.linearize(context.linearRendering()) : Color(1.0f, 1.0f, 1.0f);
            material.diffuse = cmod::Color(color);
            material.specular = cmod::Color(surface.specularColor.linearize(context.linearRendering()));
            material.specularPower = surface.specularPower;
            material.setMap(cmod::TextureSemantic::DiffuseMap, surface.baseTexture);
            overrideMaterial = &material;
        }
        return model->draw(pass, target, *textures, paths, parameters, translucent, error,
                            lightingMaps.ringShadow, overrideMaterial);
    }

    bool drawStarModel(const Observer& observer, const Star& star, const engine::TexturePaths& paths,
                        const RenderTarget& target, const EllipsoidRenderer::DepthInterval& interval,
                        const wgpu::RenderPassEncoder& pass, bool translucent, std::string& error)
    {
        if (star.getGeometry() == engine::GeometryHandle::Empty)
            return true;
        bool normalized;
        Model* model;
        if (!findModel(star.getGeometry(), model, normalized, error))
            return false;
        if (model == nullptr)
            return true;
        LitMeshPipeline::Parameters parameters;
        Eigen::Vector3d relative = star.getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
        Eigen::Matrix3f rotation = star.getRotationModel()->orientationAtTime(observer.getTime())
            .conjugate().cast<float>().toRotationMatrix();
        Eigen::Vector3f scale = normalized ? star.getEllipsoidSemiAxes()
            : Eigen::Vector3f::Constant(1.0f / star.getRadius());
        if (!objectParameters(observer, relative, star.getRadius(), rotation, scale, interval,
                               static_cast<float>(target.width()) / target.height(), parameters, error))
            return false;
        parameters.ambientLight = 1;
        parameters.lightColor = { 0, 0, 0 };
        float pixelSize = 2 * std::tan(observer.getFOV() * 0.5f) / target.height();
        parameters.raster[2] = options.stars.pointScale;
        parameters.raster[3] = 2 * (normalized ? 1.0f : 1.0f / star.getRadius()) / pixelSize;
        cmod::Material material;
        const cmod::Material* overrideMaterial = nullptr;
        if (star.getTexture() != util::TextureHandle::Invalid)
        {
            material.diffuse = cmod::Color(1, 1, 1);
            material.setMap(cmod::TextureSemantic::DiffuseMap, star.getTexture());
            overrideMaterial = &material;
        }
        return model->draw(pass, target, *textures, paths, parameters, translucent, error, nullptr, overrideMaterial);
    }

    bool drawNebula(const Observer& observer, const Nebula& nebula, const Eigen::Vector3f& relative,
                    double surfaceDistance, const engine::TexturePaths& paths, const RenderTarget& target,
                    const wgpu::RenderPassEncoder& pass, std::string& error)
    {
        auto handle = nebula.getGeometry();
        if (handle == engine::GeometryHandle::Invalid || handle == engine::GeometryHandle::Empty)
            return true;
        bool normalized;
        Model* model;
        if (!findModel(handle, model, normalized, error))
            return false;
        if (model == nullptr)
            return true;
        double radius = nebula.getRadius();
        double near = std::max(surfaceDistance * 0.5, radius * 0.001);
        double far = surfaceDistance * 0.5 < radius * 0.001 ? near * 10000 :
            std::max(near * 2, surfaceDistance + radius * 3.4641016151377544);
        LitMeshPipeline::Parameters parameters;
        constexpr double kilometersPerLightYear = astro::KM_PER_LY<double>;
        if (!objectParameters(observer, relative.cast<double>() * kilometersPerLightYear, radius * kilometersPerLightYear,
                               nebula.getOrientation().toRotationMatrix(), Eigen::Vector3f::Ones(),
                               { near * kilometersPerLightYear, far * kilometersPerLightYear },
                               static_cast<float>(target.width()) / target.height(), parameters, error))
            return false;
        parameters.ambientLight = 1;
        parameters.lightColor = { 0, 0, 0 };
        parameters.lighting = LitMeshPipeline::Parameters::Lighting::Unlit;
        parameters.raster[2] = options.stars.pointScale;
        parameters.raster[3] = 2 / (2 * std::tan(observer.getFOV() * 0.5f) / target.height());
        return model->draw(pass, target, *textures, paths, parameters, false, error) &&
               model->draw(pass, target, *textures, paths, parameters, true, error);
    }

    bool requiresAtmosphereDepth(const Body& body) const
    {
        if (body.getGeometry() != engine::GeometryHandle::Invalid ||
            options.stars.style == StarStyle::ScaledDiscStars)
            return true;
        auto receiver = std::ranges::find_if(entries, [&](const auto& entry)
        {
            return entry.renderableType == RenderListEntry::RenderableBody && entry.body == &body;
        });
        if (receiver == entries.end())
            return true;
        return std::ranges::any_of(entries, [&](const auto& entry)
        {
            // Geometry wholly behind the atmosphere cannot truncate its optical path.
            return entry.isOpaque && entry.nearZ > receiver->farZ &&
                (entry.renderableType != RenderListEntry::RenderableBody || entry.body != &body);
        });
    }

    bool compositeAtmosphere(const Observer& observer, const Body& body, const engine::TexturePaths& paths,
                              const RenderTarget& target, std::span<const engine::DepthBufferPartition> partitions,
                              const wgpu::CommandEncoder& encoder, const wgpu::RenderPassEncoder& pass,
                              std::string& error)
    {
        LitMeshPipeline::Parameters parameters;
        EllipsoidRenderer::DepthInterval interval{ 1, 2 };
        ScatteringParameters scattering;
        if (!bodyParameters(observer, body, true, interval,
                             static_cast<float>(target.width()) / target.height(), parameters, error,
                             &bodyLights.at(&body)))
            return false;
        LitMeshPipeline::Maps maps;
        if (options.showRingShadows &&
            !ringShadowParameters(observer, body, paths, *textures, target, interval, parameters, maps, error))
            return false;
        if (!atmosphereParameters(body, parameters, options.scattering, scattering, error))
            return false;
        atmosphereDepths.clear();
        for (std::size_t i = 0; i < partitions.size(); ++i)
        {
            float count = static_cast<float>(partitions.size());
            atmosphereDepths.push_back({
                -partitions[i].nearZ / body.getRadius(), -partitions[i].farZ / body.getRadius(),
                1.0f - static_cast<float>(i + 1) / count, 1.0f - static_cast<float>(i) / count });
        }
        return atmospheres.encode(encoder, target, scattering, observer.getFOV(), atmosphereDepths, error,
                                   maps.ringShadow, pass, requiresAtmosphereDepth(body));
    }

    void collectStar(const Star& star, const Observer& observer,
                     const math::InfiniteFrustum& frustum, double pixelSize)
    {
        if (!star.getVisibility())
            return;
        Eigen::Vector3d relative = star.getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
        Eigen::Vector3d camera = observer.getOrientation() * relative;
        double radius = star.getRadius() * star.getEllipsoidSemiAxes().maxCoeff();
        double distance = relative.norm();
        if (distance > astro::lightYearsToKilometers(static_cast<double>(options.stars.distanceLimit)))
            return;
        if (!camera.allFinite() || !std::isfinite(radius) || radius <= 0 ||
            frustum.testSphere(camera, radius) == math::FrustumAspect::Outside)
            return;
        double pixels = radius / (std::max(distance, radius) * pixelSize);
        float irradiance = star.getApparentIrradiance(astro::kilometersToLightYears(static_cast<float>(distance)));
        float minimum = options.stars.minimumIrradiance(context.linearRendering());
        if (pixels <= 1 && irradiance <= minimum)
            return;
        RenderListEntry entry{};
        entry.star = &star;
        entry.position = relative.cast<float>();
        entry.distance = distance;
        entry.radius = static_cast<float>(radius);
        entry.centerZ = static_cast<float>(camera.z());
        entry.nearZ = static_cast<float>(std::min(-0.001, camera.z() + radius * 1.01));
        entry.farZ = static_cast<float>(camera.z() - radius * 1.01);
        entry.discSizeInPixels = static_cast<float>(pixels);
        entry.irradiance = irradiance;
        entry.renderableType = RenderListEntry::RenderableStar;
        entry.isOpaque = pixels > 1;
        if (pixels <= 1)
            entry.nearZ = entry.farZ = static_cast<float>(camera.z() + radius);
        entries.push_back(entry);
        ++starCount;
    }

    void collect(const FrameTree& tree, const Observer& observer,
                 const math::InfiniteFrustum& frustum, double pixelSize, const Options& options)
    {
        for (unsigned int i = 0; i < tree.childCount(); ++i)
        {
            const auto* phase = tree.getChild(i);
            if (!phase->includes(observer.getTime()))
                continue;
            auto* body = phase->body();
            if (const auto* children = body->getFrameTree(); children != nullptr)
                collect(*children, observer, frustum, pixelSize, options);
            if (options.showReferenceMarks)
                GetBodyFeaturesManager()->processReferenceMarks(body, [&](const ReferenceMark*)
                {
                    if (referenceBodies.empty() || referenceBodies.back() != body)
                        referenceBodies.push_back(body);
                });
            if (!body->hasVisibleGeometry() || !engine::isBodyVisible(body, options.bodyMask))
                continue;
            casters.push_back({ body, body->getPosition(observer.getTime()) });
            const auto& position = casters.back().position;
            Eigen::Vector3d relative = position.offsetFromKm(observer.getPosition());
            Eigen::Vector3d camera = observer.getOrientation() * relative;
            float influenceRadius = body->getBoundingRadius() +
                body->getRadius() * engine::PlanetshineDistanceLimitFactor;
            casters.back().illuminatesView = body->isSecondaryIlluminator() &&
                engine::lightInfluenceIntersectsView(-camera.z(), camera.head<2>().squaredNorm(),
                    influenceRadius, sinViewAngle, invCosViewAngle) &&
                (body->getRadius() / static_cast<float>(relative.norm())) / pixelSize >
                    engine::PlanetshinePixelSizeLimit;
            if (options.showCometTails && body->getClassification() == BodyClassification::Comet)
            {
                const auto* system = body->getSystem();
                const auto* star = system == nullptr ? nullptr : system->getStar();
                if (star != nullptr)
                {
                    Eigen::Vector3f sun = star->getPosition(observer.getTime())
                        .offsetFromKm(position).cast<float>();
                    float length = cometDustTailLength(sun.norm(), body->getRadius());
                    double bound = length * 1.1 + body->getRadius() * 100.0;
                    double distance = relative.norm();
                    double pixels = length / (std::max(distance, bound) * pixelSize);
                    if (camera.allFinite() && std::isfinite(bound) && bound > 0 && pixels > 1 &&
                        frustum.testSphere(camera, bound) != math::FrustumAspect::Outside)
                    {
                        RenderListEntry tail{};
                        tail.body = body;
                        tail.position = relative.cast<float>();
                        tail.distance = distance;
                        tail.radius = static_cast<float>(bound);
                        tail.centerZ = static_cast<float>(camera.z());
                        tail.nearZ = static_cast<float>(std::min(-0.001, camera.z() + bound * 1.01));
                        tail.farZ = static_cast<float>(camera.z() - bound * 1.01);
                        tail.discSizeInPixels = static_cast<float>(pixels);
                        tail.sun = sun;
                        tail.renderableType = RenderListEntry::RenderableCometTail;
                        tail.isOpaque = false;
                        entries.push_back(tail);
                    }
                }
            }
            double radius = body->getClassification() == BodyClassification::Comet
                ? body->getBoundingRadius() : body->getCullingRadius();
            const auto* features = GetBodyFeaturesManager();
            if (options.showClouds)
            {
                if (const auto* atmosphere = features->getAtmosphere(body); atmosphere != nullptr)
                    radius = std::max(radius, static_cast<double>(body->getBoundingRadius() + atmosphere->cloudHeight));
            }
            if (options.showRings)
            {
                if (const auto* rings = features->getRings(body); rings != nullptr)
                    radius = std::max(radius, static_cast<double>(rings->outerRadius));
            }
            if (options.showAtmospheres)
            {
                radius = std::max(radius, static_cast<double>(body->getBoundingRadius() +
                    atmosphereShellHeight(*body, options.scattering)));
                const auto* atmosphere = GetBodyFeaturesManager()->getAtmosphere(body);
                if (atmosphere != nullptr && atmosphere->mieScaleHeight <= 0)
                {
                    // Legacy sky construction expands the zenith, then scales every ring again.
                    double height = atmosphere->height / body->getRadius();
                    radius = std::max(radius, body->getBoundingRadius() * (1.0 + 2.0 * height) * (1.0 + height));
                }
            }
            if (!camera.allFinite() || !std::isfinite(radius) || radius <= 0.0 ||
                frustum.testSphere(camera, radius) == math::FrustumAspect::Outside)
                continue;
            double distance = relative.norm();
            double pixels = radius / (std::max(distance, radius) * pixelSize);
            float irradiance = 0;
            if (options.showPlanetPoints && body->isVisibleAsPoint())
            {
                for (const auto* star : nearStars)
                {
                    if (!star->getVisibility())
                        continue;
                    Eigen::Vector3d sun = position.offsetFromKm(star->getPosition(observer.getTime()));
                    irradiance = std::max(irradiance, body->getApparentIrradiance(
                        star->getLuminosity(), sun, relative));
                }
            }
            float minimum = options.stars.minimumIrradiance(context.linearRendering());
            if (pixels <= 1 && irradiance <= minimum)
                continue;
            RenderListEntry entry{};
            entry.body = body;
            entry.position = relative.cast<float>();
            entry.distance = distance;
            entry.radius = static_cast<float>(radius);
            entry.centerZ = static_cast<float>(camera.z());
            entry.nearZ = static_cast<float>(std::min(-0.001, camera.z() + radius * 1.01));
            entry.farZ = static_cast<float>(camera.z() - radius * 1.01);
            entry.discSizeInPixels = static_cast<float>(pixels);
            entry.irradiance = irradiance;
            entry.renderableType = RenderListEntry::RenderableBody;
            entry.isOpaque = pixels > 1;
            if (pixels <= 1)
                entry.nearZ = entry.farZ = static_cast<float>(camera.z() + body->getRadius());
            entries.push_back(entry);
        }
    }

    Context& context;
    CatalogStars stars;
    SkyLines skyLines;
    DeepSky deepSky;
    OrbitRenderer orbits;
    Annotations annotations;
    ReferenceMarks referenceMarks;
    std::shared_ptr<TextureCache> textures;
    EllipsoidRenderer ellipsoids;
    RingRenderer rings;
    AtmospherePipeline atmospheres;
    CometRenderer comets;
    BodyPoints points;
    std::shared_ptr<engine::GeometryManager> geometryManager;
    std::shared_ptr<engine::ResourceSystem> resourceSystem;
    std::unordered_map<engine::GeometryHandle, CachedModel> models;
    std::unordered_map<const Body*, BodyLighting> bodyLights;
    ColorTemperatureTable lightColors{ ColorTableType::SunWhite };
    std::vector<const Star*> nearStars;
    std::vector<BodyPosition> casters;
    std::vector<const Body*> referenceBodies;
    std::vector<RenderListEntry> entries;
    std::vector<const RenderListEntry*> depthEntries;
    std::vector<engine::DepthBufferPartition> partitions;
    std::vector<std::vector<const RenderListEntry*>> groups;
    std::vector<AtmospherePipeline::DepthInterval> atmosphereDepths;
    std::size_t starCount{ 0 };
    std::size_t galaxyCount{ 0 };
    std::size_t globularCount{ 0 };
    std::size_t nebulaCount{ 0 };
    std::uint64_t frame{ 0 };
    double sinViewAngle{ 0 };
    double invCosViewAngle{ 1 };
    Options options;
};

Scene::Scene(Context& context) : Scene(context, {}, {}) {}
Scene::Scene(Context& context, std::shared_ptr<engine::GeometryManager> geometry,
             std::shared_ptr<engine::ResourceSystem> resources) :
    m_impl(std::make_unique<Impl>(context, std::move(geometry), std::move(resources))) {}
Scene::~Scene() = default;

bool Scene::preloadTexture(const engine::TexturePaths& paths, util::TextureHandle handle,
                           engine::TextureResolution resolution, bool clampU, std::string& error)
{
    m_impl->textures->setResolution(resolution);
    m_impl->textures->setAsynchronous(false);
    return m_impl->textures->find(paths, handle, true, error, clampU) != nullptr;
}

bool
Scene::render(const Observer& observer, const Universe& universe, const engine::TexturePaths& paths,
                const Options& options, RenderTarget& target, std::string& error)
{
    error.clear();
    auto& impl = *m_impl;
    auto previousFrame = impl.frame;
    impl.textures->setAsynchronous(options.asynchronousTextures);
    impl.textures->setAnisotropy(options.textureAnisotropy);
    impl.textures->setResolution(options.textureResolution);
    impl.textures->setVirtualTextureBudgetBytes(options.virtualTextureBudgetBytes);
    impl.textures->beginFrame();
    if (impl.resourceSystem != nullptr && !options.externalResourceFrame)
    {
        impl.resourceSystem->beginFrame();
        impl.resourceSystem->drainCaches();
        impl.resourceSystem->purgeIfDue();
    }
    impl.frame = impl.resourceSystem == nullptr ? impl.frame + 1 : impl.resourceSystem->currentFrame();
    if (impl.frame != previousFrame && impl.frame % 600 == 0)
    {
        auto graceFrames = impl.resourceSystem == nullptr ? 1800 : impl.resourceSystem->graceFrames();
        std::erase_if(impl.models, [&](const auto& entry)
        {
            return impl.frame - entry.second.lastUsed > graceFrames;
        });
        impl.textures->purgeStale(graceFrames);
    }
    impl.entries.clear();
    impl.casters.clear();
    impl.referenceBodies.clear();
    impl.bodyLights.clear();
    impl.options = options;
    auto starOptions = options.stars;
    starOptions.colors = options.starColors;
    impl.options.stars = starOptions;
    impl.starCount = 0;
    impl.galaxyCount = 0;
    impl.globularCount = 0;
    impl.nebulaCount = 0;
    float fov = observer.getFOV();
    if (target.width() == 0 || target.height() == 0 ||
        !std::isfinite(fov) || fov <= 0.0f || fov >= std::numbers::pi_v<float> ||
        !options.stars.valid() || !std::isfinite(options.distanceToScreen) || options.distanceToScreen <= 0 ||
        !std::isfinite(options.solarSystemDistance) || options.solarSystemDistance <= 0.0f ||
        !std::isfinite(options.tintSaturation) || options.tintSaturation < 0 || options.tintSaturation > 1 ||
        !std::isfinite(options.ambientLight) || options.ambientLight < 0 || options.ambientLight > 1 ||
        options.textureResolution < engine::TextureResolution::lores ||
        options.textureResolution > engine::TextureResolution::hires ||
        options.starColors < ColorTableType::Enhanced || options.starColors > ColorTableType::VegaWhite)
    {
        error = "Invalid WebGPU scene dimensions, field of view, or system distance.";
        return false;
    }
    float aspect = static_cast<float>(target.width()) / static_cast<float>(target.height());
    math::InfiniteFrustum frustum(fov, aspect, 0.001f);
    double pixelSize = 2.0 * std::tan(fov * 0.5) / target.height();
    double halfHeight = std::tan(fov * 0.5);
    double halfWidth = halfHeight * aspect;
    impl.invCosViewAngle = std::sqrt(1.0 + halfHeight * halfHeight + halfWidth * halfWidth);
    impl.sinViewAngle = std::sqrt(1.0 - 1.0 / (impl.invCosViewAngle * impl.invCosViewAngle));
    const auto* catalog = universe.getStarCatalog();
    if (options.showStars && catalog == nullptr)
    {
        error = "No star catalog is available for the WebGPU scene.";
        return false;
    }
    impl.nearStars.clear();
    if (catalog != nullptr)
        universe.getNearStars(observer.getPosition(), options.solarSystemDistance, impl.nearStars);
    for (const auto* star : impl.nearStars)
    {
        if (options.showStars)
            impl.collectStar(*star, observer, frustum, pixelSize);
        const auto* system = options.showBodies && universe.getSolarSystemCatalog() != nullptr
            ? universe.getSolarSystem(star) : nullptr;
        if (system != nullptr && system->getFrameTree() != nullptr)
            impl.collect(*system->getFrameTree(), observer, frustum, pixelSize, options);
    }
    auto deepSkyOptions = options.deepSky;
    if (options.showAtmospheres)
    {
        float unadjusted = starOptions.faintestMagnitude;
        for (const auto& entry : impl.entries)
        {
            if (entry.renderableType != RenderListEntry::RenderableBody)
                continue;
            const auto* star = entry.body->getSystem()->getStar();
            Eigen::Vector3f sun = star->getPosition(observer.getTime())
                .offsetFromKm(entry.body->getPosition(observer.getTime())).cast<float>();
            float reduction = render::atmosphereMagnitudeReduction(
                *entry.body, entry.position, sun, observer.getTime());
            starOptions.faintestMagnitude -= reduction;
            starOptions.saturationMagnitude -= reduction;
            deepSkyOptions.faintestMagnitude -= reduction;
        }
        starOptions.atmosphereBrightness *= engine::detail::psfAtmosphereBrightness(
            starOptions.faintestMagnitude, unadjusted);
    }
    impl.options.stars = starOptions;
    const auto* dsoCatalog = universe.getDSOCatalog();
    bool starLabels = !options.annotations.fonts.empty() &&
        util::is_set(options.annotations.mode, RenderLabels::StarLabels);
    bool dsoLabels = !options.annotations.fonts.empty() &&
        util::is_set(options.annotations.mode, RenderLabels::GalaxyLabels | RenderLabels::GlobularLabels |
                                              RenderLabels::NebulaLabels | RenderLabels::OpenClusterLabels);
    bool deepSky = dsoCatalog != nullptr &&
        (options.deepSky.showGalaxies || options.deepSky.showGlobulars || options.deepSky.showNebulae || dsoLabels);
    auto skyEncoder = impl.context.device().CreateCommandEncoder();
    UniformArena skyUniforms(impl.context);
    auto skyPass = target.beginPass(skyEncoder, { 0, 0, 0, 1 });
    if (deepSky)
    {
        auto drawNebula = [&](const Nebula& nebula, const Eigen::Vector3f& relative, double distance,
                              const wgpu::RenderPassEncoder& pass, std::string& drawError)
        {
            return impl.drawNebula(observer, nebula, relative, distance, paths, target, pass, drawError);
        };
        if (!impl.deepSky.render(observer, *dsoCatalog, deepSkyOptions, target, error,
                                 true, drawNebula, dsoLabels, skyPass))
        {
            skyPass.End();
            return false;
        }
        impl.galaxyCount = impl.deepSky.visibleGalaxyCount();
        impl.globularCount = impl.deepSky.visibleGlobularCount();
        impl.nebulaCount = impl.deepSky.visibleNebulaCount();
    }
    if (options.showStars)
    {
        if (!impl.stars.render(observer, *catalog, starOptions, target, error,
                               impl.nearStars, !deepSky, starLabels, skyPass))
        {
            skyPass.End();
            return false;
        }
        impl.starCount += impl.stars.visibleStarCount();
    }
    skyPass.End();
    skyUniforms.finish();
    auto skyCommands = skyEncoder.Finish();
    if (!skyUniforms.submit(skyCommands, error))
        return false;
    if (!impl.skyLines.render(observer, universe, options.skyLines, target, error))
        return false;
    if (!impl.orbits.prepare(observer, universe, impl.nearStars, options.orbits, target, error))
        return false;
    auto annotationOptions = options.annotations;
    if (!impl.referenceMarks.prepare(observer, impl.referenceBodies, annotationOptions.colors,
                                     annotationOptions.screenDpi, target, impl.entries, error))
        return false;
    annotationOptions.starFaintestMagnitude = starOptions.faintestMagnitude;
    annotationOptions.deepSkyFaintestMagnitude = deepSkyOptions.faintestMagnitude;
    if (impl.geometryManager != nullptr && util::is_set(annotationOptions.mode, RenderLabels::LocationLabels))
        for (const auto& entry : impl.entries)
            if (entry.renderableType == RenderListEntry::RenderableBody && entry.discSizeInPixels > 1)
                GetBodyFeaturesManager()->computeLocations(entry.body, *impl.geometryManager);
    if (!impl.annotations.prepare(observer, universe, impl.entries, annotationOptions, target, error,
            options.showStars ? impl.stars.labelCandidates() : std::span<const engine::StarLabelCandidate>{},
            deepSky ? impl.deepSky.labelCandidates() : std::span<const engine::DeepSkyLabelCandidate>{},
            impl.referenceMarks.labels()))
        return false;
    if (impl.entries.empty() && impl.orbits.count() == 0 && !impl.annotations.nearestZ().has_value())
    {
        impl.partitions.clear();
        return true;
    }
    if (impl.lightColors.type() != options.starColors)
        impl.lightColors.setType(options.starColors);
    for (const auto& entry : impl.entries)
    {
        if (entry.renderableType == RenderListEntry::RenderableBody && entry.discSizeInPixels > 1 &&
            !impl.bodyLights.contains(entry.body))
        {
            impl.bodyLights.emplace(entry.body,
                bodyLighting(observer, *entry.body, impl.nearStars, impl.casters, impl.lightColors,
                              options.tintSaturation, options.showPlanetshine, options.showEclipseShadows,
                              impl.context.linearRendering()));
            impl.bodyLights.at(entry.body).ambientLight = options.ambientLight;
        }
    }
    std::ranges::sort(impl.entries, {}, &RenderListEntry::distance);
    auto nearestAnnotation = impl.orbits.nearestZ();
    if (auto label = impl.annotations.nearestZ(); label.has_value())
        nearestAnnotation = std::max(nearestAnnotation.value_or(*label), *label);
    auto partitions = engine::detail::buildDepthPartitions(
        impl.entries, nearestAnnotation, impl.orbits.farthestZ(), impl.depthEntries, impl.partitions);
    auto groups = engine::detail::partitionRenderList(impl.entries, partitions, impl.groups);
    bool sceneDepthRequired = options.showAtmospheres &&
        std::ranges::any_of(impl.entries, [&](const auto& entry)
        {
            if (entry.renderableType != RenderListEntry::RenderableBody || entry.discSizeInPixels <= 1)
                return false;
            const auto* atmosphere = GetBodyFeaturesManager()->getAtmosphere(entry.body);
            return atmosphere != nullptr && atmosphere->mieScaleHeight > 0 &&
                impl.requiresAtmosphereDepth(*entry.body);
        });
    auto encoder = impl.context.device().CreateCommandEncoder();
    UniformArena uniforms(impl.context);
    auto pass = target.beginPass(encoder, {}, false, true);
    for (std::size_t i = 0; i < partitions.size(); ++i)
    {
        if (groups[i].empty())
            continue;
        float count = static_cast<float>(partitions.size());
        pass.SetViewport(0, 0, static_cast<float>(target.width()), static_cast<float>(target.height()),
                         1.0f - static_cast<float>(i + 1) / count,
                         1.0f - static_cast<float>(i) / count);
        EllipsoidRenderer::DepthInterval interval{ -partitions[i].nearZ, -partitions[i].farZ };
        for (const auto* entry : groups[i])
        {
            if (entry->renderableType == RenderListEntry::RenderableReferenceMark)
            {
                if (entry->isOpaque && !impl.referenceMarks.draw(*entry, observer, target, interval, pass, error))
                {
                    pass.End();
                    return false;
                }
                continue;
            }
            if (entry->renderableType == RenderListEntry::RenderableCometTail)
                continue;
            if (entry->renderableType == RenderListEntry::RenderableStar)
            {
                if (entry->discSizeInPixels <= 1)
                    continue;
                bool success = entry->star->getGeometry() == engine::GeometryHandle::Invalid
                    ? impl.ellipsoids.drawStar(observer, *entry->star, paths, target, interval, pass, error)
                    : impl.drawStarModel(observer, *entry->star, paths, target, interval, pass, false, error);
                if (!success)
                {
                    pass.End();
                    return false;
                }
                continue;
            }
            if (!impl.resolvesBodySurface(*entry, interval, pixelSize))
                continue;
            bool success = entry->body->getGeometry() == engine::GeometryHandle::Invalid
                ? impl.ellipsoids.draw(observer, *entry->body, paths, target, interval, pass, error,
                                        options.showCloudShadows, nullptr, options.showRingShadows,
                                        &impl.bodyLights.at(entry->body), options.showNightMaps)
                : impl.drawModel(observer, *entry->body, paths, target, interval, pass, false, error);
            if (!success)
            {
                pass.End();
                return false;
            }
        }
    }
    if (sceneDepthRequired)
    {
        pass.End();
        pass = target.beginPass(encoder, {}, false, false, true, nullptr, true);
    }
    for (std::size_t i = 0; i < partitions.size(); ++i)
    {
        float count = static_cast<float>(partitions.size());
        pass.SetViewport(0, 0, static_cast<float>(target.width()), static_cast<float>(target.height()),
                         1.0f - static_cast<float>(i + 1) / count, 1.0f - static_cast<float>(i) / count);
        EllipsoidRenderer::DepthInterval interval{ -partitions[i].nearZ, -partitions[i].farZ };
        if (!impl.orbits.draw(observer, options.orbits, target, interval, pass, error))
        {
            pass.End();
            return false;
        }
    }
    for (std::size_t i = 0; i < partitions.size(); ++i)
    {
        float count = static_cast<float>(partitions.size());
        pass.SetViewport(0, 0, static_cast<float>(target.width()), static_cast<float>(target.height()),
                         1.0f - static_cast<float>(i + 1) / count,
                         1.0f - static_cast<float>(i) / count);
        EllipsoidRenderer::DepthInterval interval{ -partitions[i].nearZ, -partitions[i].farZ };
        for (const auto* entry : groups[i])
        {
            if (entry->renderableType == RenderListEntry::RenderableReferenceMark)
            {
                if (!entry->isOpaque && !impl.referenceMarks.draw(*entry, observer, target, interval, pass, error))
                {
                    pass.End();
                    return false;
                }
                continue;
            }
            bool success = true;
            if (entry->renderableType == RenderListEntry::RenderableStar)
                success = impl.points.drawStar(observer, *entry->star, starOptions,
                    options.distanceToScreen, target, interval, pass, error);
            else if (options.showPlanetPoints && entry->renderableType == RenderListEntry::RenderableBody)
                success = impl.points.draw(observer, *entry->body, entry->irradiance, starOptions,
                    options.distanceToScreen, target, interval, pass, error);
            if (!success)
            {
                pass.End();
                return false;
            }
            bool resolvedBody = entry->renderableType == RenderListEntry::RenderableBody &&
                                entry->discSizeInPixels > 1;
            if (options.showAtmospheres && resolvedBody)
            {
                const auto* atmosphere = GetBodyFeaturesManager()->getAtmosphere(entry->body);
                if (atmosphere != nullptr && atmosphere->mieScaleHeight > 0)
                {
                    if (!impl.compositeAtmosphere(observer, *entry->body, paths, target, partitions, encoder, pass, error))
                    {
                        pass.End();
                        return false;
                    }
                }
            }
            if (entry->renderableType == RenderListEntry::RenderableStar)
            {
                if (entry->discSizeInPixels > 1 && entry->star->getGeometry() != engine::GeometryHandle::Invalid &&
                    !impl.drawStarModel(observer, *entry->star, paths, target, interval, pass, true, error))
                {
                    pass.End();
                    return false;
                }
                continue;
            }
            if (entry->renderableType == RenderListEntry::RenderableCometTail)
            {
                float length = cometDustTailLength(entry->sun.norm(), entry->body->getRadius());
                if (!impl.comets.draw(observer, *entry->body, impl.nearStars, length,
                                      entry->discSizeInPixels, target, interval, pass, error))
                {
                    pass.End();
                    return false;
                }
                continue;
            }
            if (!resolvedBody)
                continue;
            if (impl.resolvesBodySurface(*entry, interval, pixelSize) &&
                entry->body->getGeometry() != engine::GeometryHandle::Invalid &&
                !impl.drawModel(observer, *entry->body, paths, target, interval, pass, true, error))
            {
                pass.End();
                return false;
            }
            const auto& body = *entry->body;
            const auto* lighting = &impl.bodyLights.at(&body);
            const auto* atmosphere = GetBodyFeaturesManager()->getAtmosphere(&body);
            bool clouds = options.showClouds && atmosphere != nullptr &&
                          atmosphere->cloudTexture != util::TextureHandle::Invalid;
            ScatteringParameters scattering;
            if (options.showAtmospheres)
            {
                LitMeshPipeline::Parameters parameters;
                LitMeshPipeline::Maps maps;
                if (!bodyParameters(observer, body, true, interval, aspect, parameters, error, lighting) ||
                    (options.showRingShadows && !ringShadowParameters(observer, body, paths, *impl.textures,
                                                                     target, interval, parameters, maps, error)) ||
                    !atmosphereParameters(body, parameters, options.scattering, scattering, error))
                {
                    pass.End();
                    return false;
                }
            }
            bool legacySky = options.showAtmospheres && atmosphere != nullptr &&
                             atmosphere->mieScaleHeight <= 0 && atmosphere->height > 0;
            bool splitRings = clouds || legacySky;
            float splitRadius = body.getRadius() + std::max(clouds ? atmosphere->cloudHeight : 0.0f,
                                                            legacySky ? atmosphere->height : 0.0f);
            if ((options.showRings && !impl.rings.draw(observer, body, paths, target, interval, pass,
                    splitRings ? RingRenderer::Half::Far : RingRenderer::Half::All,
                    splitRadius, error, &scattering, nullptr, options.showRingShadows, lighting)) ||
                (legacySky && !impl.ellipsoids.drawLegacyAtmosphere(observer, body, paths, target,
                                                                   interval, pass, error, lighting)) ||
                (clouds && !impl.ellipsoids.drawClouds(observer, body, paths, target, interval, pass, error,
                                                      &scattering, nullptr, options.showRingShadows, lighting)) ||
                (options.showRings && splitRings && !impl.rings.draw(observer, body, paths, target, interval,
                    pass, RingRenderer::Half::Near, splitRadius, error, &scattering, nullptr,
                    options.showRingShadows, lighting)))
            {
                pass.End();
                return false;
            }
        }
    }
    pass.End();
    uniforms.finish();
    auto commands = encoder.Finish();
    if (!uniforms.submit(commands, error))
        return false;
    if (!impl.context.healthy())
    {
        error = "WebGPU reported an error while encoding the scene.";
        return false;
    }
    return true;
}

std::size_t Scene::visibleGalaxyCount() const
{
    return m_impl->galaxyCount;
}

std::size_t Scene::visibleGlobularCount() const
{
    return m_impl->globularCount;
}

std::size_t Scene::visibleNebulaCount() const
{
    return m_impl->nebulaCount;
}

std::size_t Scene::visibleStarCount() const { return m_impl->starCount; }
bool Scene::hasAnnotations() const { return !m_impl->annotations.empty(); }
bool
Scene::renderAnnotations(const Observer& observer, const RenderTarget& sceneDepth,
                          const RenderTarget& display, std::string& error)
{
    return m_impl->annotations.render(observer, m_impl->partitions, sceneDepth, display, error);
}

std::size_t Scene::visibleBodyLabelCount() const { return m_impl->annotations.count(); }
std::size_t Scene::visibleMarkerCount() const { return m_impl->annotations.markerCount(); }
std::size_t Scene::visibleSkyLabelCount() const { return m_impl->annotations.skyLabelCount(); }
std::size_t Scene::visibleSelectionCount() const { return m_impl->annotations.selectionCount(); }
std::size_t Scene::visibleLocationLabelCount() const { return m_impl->annotations.locationCount(); }
std::size_t Scene::visibleReferenceMarkCount() const { return m_impl->referenceMarks.count(); }
std::size_t Scene::visibleOrbitCount() const { return m_impl->orbits.count(); }
std::size_t Scene::visibleBodyCount() const
{
    return std::ranges::count(m_impl->entries, RenderListEntry::RenderableBody, &RenderListEntry::renderableType);
}

} // namespace celestia::render::webgpu
