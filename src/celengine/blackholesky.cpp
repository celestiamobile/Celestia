#include "blackholesky.h"

#include <numbers>

#include <celrender/gl/vertexobject.h>
#include <celutil/logger.h>
#include "galaxy.h"
#include "observer.h"
#include "perspectiveprojectionmode.h"
#include "pointstarrenderer.h"
#include "render.h"
#include "star.h"
#include "stardb.h"

namespace engine = celestia::engine;

namespace
{
constexpr int FaceSize = 512;

Eigen::Quaterniond faceOrientation(int face)
{
    Eigen::Vector3d forward = Eigen::Vector3d::Unit(face / 2) * (face % 2 ? -1.0 : 1.0);
    Eigen::Vector3d up(0, -1, 0);
    if (face / 2 == 1)
        up = Eigen::Vector3d(0, 0, forward.y());
    Eigen::Matrix3d rotation;
    rotation.row(0) = forward.cross(up);
    rotation.row(1) = up;
    rotation.row(2) = -forward;
    return Eigen::Quaterniond(rotation);
}
}

engine::BlackHoleSky::~BlackHoleSky()
{
    if (!framebuffer)
        return;
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &angles);
    glDeleteTextures(1, &cube);
    glDeleteTextures(1, &volumeCube);
}

void engine::BlackHoleSky::renderStars(const StarDatabase& db, PointStarRenderer& renderer,
                                      const Eigen::Vector3f& position, float minimumIrradiance)
{
    // A secondary image may come from anywhere on the sky. The octree
    // query depends only on float catalog position and limiting flux, not
    // orientation, lens distance or time. Replay in the original draw order;
    // the renderer still recomputes precise positions and orbital motion.
    bool changed = catalog != db.getOctree() || position != catalogPosition || minimumIrradiance != cutoff;
    if (changed)
    {
        catalog = db.getOctree();
        catalogPosition = position;
        cutoff = minimumIrradiance;
        candidates.clear();
        cached = true;
    }
    else if (cached)
    {
        if (renderer.lensPointOnlyFlux > 0.0f && renderer.lensMinimumFlux > 0.0f)
        {
            const auto thresholds = lens.offscreenCutoffs(renderer.lensPointOnlyFlux, renderer.lensMinimumFlux);
            // Keep the float-position error well inside the gain bins' 1e-5
            // padding. Close stars and moving binaries need the exact path.
            float minDistance = std::max(renderer.SolarSystemMaxDistance,
                static_cast<float>((renderer.obsPos - position.cast<double>()).norm() * 1.0e6));
            float margin = 1.0e-5f * (2.0f + std::max(renderer.lensScreenX.norm(), renderer.lensScreenY.norm()));
            for (const auto& source : candidates)
            {
                const auto& dir = source.direction;
                if (source.distance > minDistance &&
                    source.irradiance < thresholds[BlackHoleLens::gainBin(dir.dot(lens.direction))] &&
                    std::max(std::abs(dir.dot(renderer.lensScreenX)), std::abs(dir.dot(renderer.lensScreenY)))
                        > dir.dot(renderer.viewNormal) + margin)
                    continue;
                renderer.process(*db.getStar(source.index), source.distance, source.irradiance);
            }
            return;
        }
        for (const auto& source : candidates)
            renderer.process(*db.getStar(source.index), source.distance, source.irradiance);
        return;
    }

    struct Collector final : StarHandler
    {
        Collector(BlackHoleSky& sky, StarHandler& renderer, const StarDatabase& db) :
            sky(sky), renderer(renderer), db(db) {}

        void process(const Star& source, float distance, float irradiance) override
        {
            constexpr std::size_t MaxCandidates = 524288;
            if (sky.candidates.size() < MaxCandidates)
            {
                auto index = static_cast<std::uint32_t>(&source - db.getStar(0));
                // A zero direction always passes the frustum test.
                Eigen::Vector3f direction = Eigen::Vector3f::Zero();
                if (distance > 0.0f && source.getOrbitalRadius() <= 0.0f)
                    direction = (source.getPosition() - sky.catalogPosition) / distance;
                sky.candidates.push_back({index, distance, irradiance, direction});
            }
            else
                sky.cached = false;
            renderer.process(source, distance, irradiance);
        }
        BlackHoleSky& sky;
        StarHandler& renderer;
        const StarDatabase& db;
    };
    Collector collector(*this, renderer, db);
    std::array<StarOctreeVisibleObjectsProcessor::PlaneType, 5> planes;
    for (auto& plane : planes)
        plane.coeffs().setZero();
    StarHandler* handler = &renderer;
    if (cached)
        handler = &collector;
    StarOctreeVisibleObjectsProcessor processor(handler, position, planes, cutoff);
    catalog->processDepthFirst(processor);
}

void Renderer::updateBlackHole(const Observer& observer)
{
    // The cubemap ray reconstruction requires a perspective projection.
    if (!celestia::util::is_set(renderFlags, RenderFlags::ShowStars) || m_projMatrix(3, 3) != 0.0f)
    {
        m_blackHoleSky.reset();
        return;
    }

    const Star* selected = nullptr;
    Eigen::Vector3d offset;
    // The Einstein angle for a distant source is approximately sqrt(2 Rs/D).
    double ratio = 0.5 * pixelSize * pixelSize;
    for (const Star* star : nearStars)
    {
        if (star->getSpectralType().getSpectralClass() != engine::SpectralClass::BlackHole || !star->getVisibility())
            continue;
        Eigen::Vector3d position = star->getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
        double distance = position.norm();
        if (distance <= 1.5 * star->getRadius() || star->getRadius() <= ratio * distance)
            continue;
        selected = star;
        offset = position;
        ratio = star->getRadius() / distance;
    }
    if (!selected)
    {
        m_blackHoleSky.reset();
        return;
    }
    if (!m_blackHoleSky)
        m_blackHoleSky = std::make_unique<engine::BlackHoleSky>();
    m_blackHoleSky->star = selected;
    m_blackHoleSky->lens.direction = offset.normalized().cast<float>();
    m_blackHoleSky->lens.update(ratio);
}

void Renderer::renderLensedSky(const Universe& universe, const Observer& observer)
{
    auto& sky = *m_blackHoleSky;
    auto* program = getShaderManager().getShader(StaticShader::BlackHole);
    if (!program)
    {
        renderDeepSkyObjects(universe, observer, faintestMag);
        return;
    }

    glActiveTexture(GL_TEXTURE0);
    auto createCube = [](GLuint& texture)
    {
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_CUBE_MAP, texture);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        for (int face = 0; face < 6; ++face)
            glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA16F, FaceSize, FaceSize,
                         0, GL_RGBA, GL_HALF_FLOAT, nullptr);
        glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    };
    if (!sky.cube)
    {
        createCube(sky.cube);
        glGenTextures(1, &sky.angles);
        glGenFramebuffers(1, &sky.framebuffer);
    }
    bool volumetric = usesVolumetricGalaxies() && celestia::util::is_set(renderFlags, RenderFlags::ShowGalaxies);
    if (volumetric && !sky.volumeCube)
        createCube(sky.volumeCube);

    GLint target;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &target);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, sky.framebuffer);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_CUBE_MAP_POSITIVE_X, sky.cube, 0);
    if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
        celestia::util::GetLogger()->warn("Cannot render black hole sky cubemap\n");
        renderDeepSkyObjects(universe, observer, faintestMag);
        return;
    }

    // The sky is world-aligned. Nearby camera motion during a flyby is
    // negligible at galactic distances; don't cache asynchronously loaded DSOs.
    auto center = observer.getPosition().toLy();
    if (!sky.complete || sky.volumetric != volumetric || sky.flags != renderFlags ||
        sky.dpi != screenDpi || sky.gain != Galaxy::getLightGain() || sky.magnitude != faintestMag ||
        sky.exposure != getEffectiveCameraExposure() || (sky.center - center).norm() > 1.0e-6 ||
        sky.calibrated != usesCalibratedLighting() || sky.dsoCatalog != universe.getDSOCatalog())
    {
        sky.dsoCatalog = universe.getDSOCatalog();
        sky.calibrated = usesCalibratedLighting();
        sky.volumetric = volumetric;
        sky.complete = true;
        sky.dpi = screenDpi;
        sky.gain = Galaxy::getLightGain();
        captureLensBackground(universe, observer);
        sky.center = center;
        sky.flags = renderFlags;
        sky.magnitude = faintestMag;
        sky.exposure = getEffectiveCameraExposure();
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_CUBE_MAP, sky.cube);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, sky.angles);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    const auto& angles = sky.lens.angles();
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, static_cast<GLsizei>(angles.size()), 1,
                 0, GL_RED, GL_FLOAT, angles.data());
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_CUBE_MAP, volumetric ? sky.volumeCube : sky.cube);
    program->use();
    program->samplerParam("sky") = 0;
    program->samplerParam("angles") = 1;
    program->samplerParam("volumeSky") = 2;
    float ratio = pixelSize * (FaceSize / 2.0f);
    program->floatParam("pixelAreaRatio") = volumetric ? ratio * ratio : 0.0f;
    program->floatParam("visualGain") = 1.0f + 4.0f * sky.gain;
    program->floatParam("shadow") = sky.lens.shadow();
    program->floatParam("backgroundAlpha") = transparentBackground ? 0.0f : 1.0f;
    program->vec3Param("axis") = sky.lens.direction;
    Eigen::Matrix3f rays = getCameraOrientationf().conjugate().toRotationMatrix();
    rays.col(0) /= m_projMatrix(0, 0);
    rays.col(1) /= m_projMatrix(1, 1);
    program->mat3Param("rays") = rays;
    setPipelineState(PipelineState{});
    celestia::gl::VertexObject triangle(celestia::gl::VertexObject::Primitive::Triangles);
    triangle.draw(3);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_CUBE_MAP, 0);
}

void Renderer::captureLensBackground(const Universe& universe, const Observer& observer)
{
    auto& sky = *m_blackHoleSky;
    // Only distant extended sources belong in the cubemap. Point stars are
    // projected separately so that sub-texel stars survive magnification.
    auto oldProjection = projectionMode;
    auto oldCamera = m_cameraOrientation;
    auto oldModel = m_modelMatrix;
    auto oldMatrix = m_projMatrix;
    auto oldViewport = m_viewport;
    auto oldWidth = viewportWidth;
    auto oldHeight = viewportHeight;
    auto oldFov = fov;
    auto oldPixelSize = pixelSize;
    auto oldLabels = labelMode;
    labelMode = RenderLabels::NoLabels;
    viewportWidth = viewportHeight = FaceSize;
    setViewport(0, 0, FaceSize, FaceSize);
    projectionMode = std::make_shared<engine::PerspectiveProjectionMode>(FaceSize, FaceSize, 400, screenDpi);
    Observer camera(observer);
    camera.setZoom(projectionMode->getZoom(std::numbers::pi_v<float> / 2.0f));
    fov = 90.0f;
    pixelSize = 2.0f / FaceSize;
    auto [nearZ, farZ] = projectionMode->getDefaultDepthRange();
    buildProjectionMatrix(m_projMatrix, nearZ, farZ, camera.getZoom());
    setPipelineState(PipelineState{});
    glClearColor(0, 0, 0, 0);
    for (int face = 0; face < 6; ++face)
    {
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, sky.cube, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        m_cameraOrientation = faceOrientation(face);
        m_modelMatrix = Eigen::Affine3f(getCameraOrientationf()).matrix();
        renderDeepSkyObjects(universe, camera, faintestMag, face);
    }
    glClearColor(0, 0, 0, transparentBackground ? 0.0f : 1.0f);
    projectionMode = oldProjection;
    m_cameraOrientation = oldCamera;
    m_modelMatrix = oldModel;
    m_projMatrix = oldMatrix;
    viewportWidth = oldWidth;
    viewportHeight = oldHeight;
    setViewport(oldViewport);
    fov = oldFov;
    pixelSize = oldPixelSize;
    labelMode = oldLabels;
}
