// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include "galaxyvolumerenderer.h"

#include <Eigen/Geometry>
#include <algorithm>
#include <array>
#include <celastro/astro.h>
#include <celengine/galaxy.h>
#include <celengine/galaxylight.h>
#include <celengine/glsupport.h>
#include <celengine/projectionmode.h>
#include <celengine/radiometry.h>
#include <celengine/render.h>
#include <celengine/resourcesystem.h>
#include <celengine/shadermanager.h>
#include <celrender/gl/buffer.h>
#include <celutil/logger.h>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <future>
#include <limits>
#include <numbers>
#include <random>
#include <span>

namespace celestia::render
{

namespace
{
struct VolumeData
{
    VolumeData(GalaxyType type, const engine::GalaxyProfile& profile, bool pointOnly) :
        light(type, profile)
    {
        if (pointOnly)
            return;
        if (light.isSeparableDisk())
            buildClusters(static_cast<std::uint32_t>(type));
        else if (type == GalaxyType::Irr)
            buildIrregularClusters(profile.irregularPattern);
    }

    void buildIrregularClusters(unsigned int seed)
    {
        // Stratified sampling of the normalized 3D light distribution.
        constexpr unsigned int count = 8192;
        constexpr float fraction = .18f;
        const int n = light.size().x();
        const float step = 2.f / n;
        std::mt19937 rng(seed);
        auto random = [&rng]() { return static_cast<float>(rng() >> 8) / 16777216.f; };
        clusters.reserve(count);
        double cumulative = 0;
        for (std::size_t i = 0; i < light.data().size(); ++i)
        {
            const auto& voxel = light.data()[i];
            cumulative += voxel.y() * step * step * step * count;
            while (clusters.size() < count && clusters.size() + .5 < cumulative)
            {
                auto position = [&](std::size_t k) { return (static_cast<float>(k % n) + random()) * step - 1.f; };
                Eigen::Vector3f flux = voxel.head<3>() * (fraction / (count * voxel.y()));
                clusters.push_back({ position(i), position(i / n), position(i / n / n), .001f,
                                     flux.x(), flux.y(), flux.z(), 0.f });
            }
        }
        clusterFractions.x() = fraction;
    }

    void buildClusters(std::uint32_t seed)
    {
        const auto &data = light.data();
        int         w    = light.size().x();
        int         h    = light.size().z();
        float  cellX    = 2.0f * light.bounds().x() / static_cast<float>(w);
        float  cellZ    = 2.0f * light.bounds().z() / static_cast<float>(h);
        double cellArea = static_cast<double>(cellX) * static_cast<double>(cellZ);
        double totalYoung = 0.0;
        double totalHii   = 0.0;
        std::vector<double> cdf(data.size());
        double              weightSum = 0.0;
        for (std::size_t i = 0; i < data.size(); ++i)
        {
            double young = std::max(0.0, static_cast<double>(data[i].y()));
            double hii   = std::max(0.0, static_cast<double>(data[i].z()));
            totalYoung += young * cellArea;
            totalHii += hii * cellArea;
            weightSum += young + 4.0 * hii;
            cdf[i] = weightSum;
        }
        if (weightSum <= 1e-12 || (totalYoung + totalHii) <= 1e-8)
            return;

        constexpr std::size_t ClusterCount     = 8192;
        constexpr float       YoungClusterFrac = 0.10f;
        constexpr float       HiiClusterFrac   = 0.35f;
        std::uint32_t         state            = 0x9e3779b9u ^ (seed * 0x85ebca6bu);
        auto                  nextFloat        = [&state]() {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            return static_cast<float>(state & 0x00ffffffu) / 16777216.0f;
        };

        clusters.reserve(ClusterCount);
        double youngWeightSum = 0.0;
        double hiiWeightSum   = 0.0;
        float  scaleY         = light.diskScaleHeights().y();
        float  maxY           = std::min(0.5f * light.bounds().y(), 3.2f * scaleY);
        for (std::size_t i = 0; i < ClusterCount; ++i)
        {
            double target = static_cast<double>(nextFloat()) * weightSum;
            auto   it     = std::lower_bound(cdf.begin(), cdf.end(), target);
            std::size_t idx = it == cdf.end() ? cdf.size() - 1 : static_cast<std::size_t>(it - cdf.begin());
            int   ix = static_cast<int>(idx % static_cast<std::size_t>(w));
            int   iz = static_cast<int>(idx / static_cast<std::size_t>(w));
            float px = -light.bounds().x() + (static_cast<float>(ix) + nextFloat()) * cellX;
            float pz = -light.bounds().z() + (static_cast<float>(iz) + nextFloat()) * cellZ;
            float uy = std::clamp(2.0f * nextFloat() - 1.0f, -0.92f, 0.92f);
            float py = std::clamp(2.0f * scaleY * std::atanh(uy), -maxY, maxY);

            float young = std::max(0.0f, data[idx].y());
            float hii   = std::max(0.0f, data[idx].z());
            bool  isHii = totalHii > 0.0 && (nextFloat() * (young + 4.0f * hii) < 4.0f * hii);

            float uLum   = nextFloat();
            float uRad   = nextFloat();
            float uCol   = nextFloat();
            float relLum = 1.0f / std::sqrt(0.05f + 0.95f * uLum);
            float radius;
            Eigen::Vector3f col;
            if (isHii)
            {
                radius = 0.0014f + 0.0032f * uRad * uRad;
                col    = Eigen::Vector3f(2.05f, 1.0f, 1.24f) * (1.0f - uCol)
                      + Eigen::Vector3f(1.75f, 1.0f, 1.12f) * uCol;
                hiiWeightSum += relLum;
            }
            else
            {
                radius = 0.0008f + 0.0024f * uRad * uRad;
                col    = Eigen::Vector3f(0.70f, 1.0f, 1.42f) * (1.0f - uCol)
                      + Eigen::Vector3f(1.06f, 1.0f, 0.88f) * uCol;
                youngWeightSum += relLum;
            }
            clusters.push_back(
                { px, py, pz, radius, col.x() * relLum, col.y() * relLum, col.z() * relLum, isHii ? 1.0f : 0.0f });
        }

        float youngScale = youngWeightSum > 0.0 ? static_cast<float>(totalYoung * YoungClusterFrac / youngWeightSum) : 0.0f;
        float hiiScale   = hiiWeightSum > 0.0 ? static_cast<float>(totalHii * HiiClusterFrac / hiiWeightSum) : 0.0f;
        for (auto &c : clusters)
        {
            float s = c[7] > 0.5f ? hiiScale : youngScale;
            c[4] *= s;
            c[5] *= s;
            c[6] *= s;
        }
        clusterFractions = Eigen::Vector2f(
            youngWeightSum > 0.0 ? YoungClusterFrac : 0.0f,
            hiiWeightSum > 0.0 ? HiiClusterFrac : 0.0f);
    }

    engine::GalaxyLightModel          light;
    std::unique_ptr<engine::GalaxyPhotometry> customPhotometry;
    std::vector<std::array<float, 8>> clusters;
    Eigen::Vector2f                   clusterFractions{ 0.0f, 0.0f };
};
} // namespace

struct GalaxyVolumeRenderer::Volume
{
    void load(engine::ResourceSystem& system, GalaxyType type, const engine::GalaxyProfile& profile)
    {
        auto result = std::make_shared<std::promise<std::unique_ptr<VolumeData>>>();
        pending = result->get_future();
        system.submit([result, type, profile, needTable = !photometry, discard = discardRaster]
        {
            auto model = std::make_unique<VolumeData>(type, profile, discard);
            if (needTable && model->light.isSeparableDisk())
                model->customPhotometry = std::make_unique<engine::GalaxyPhotometry>(model->light.buildPhotometry());
            if (discard)
                model->light.releaseRaster();
            result->set_value(std::move(model));
        });
    }

    ~Volume() { dropRaster(); }

    void dropRaster()
    {
        data.reset();
        pending = {};
        if (texture != 0)
        {
            glDeleteTextures(1, &texture);
            texture = 0;
            clusterQuad = {};
            clusterBuffer.reset();
        }
    }

    bool loading() const
    {
        return pending.valid() && pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
    }

    void drawClusters(const gl::Buffer::SharedPtr &quadBuf)
    {
        const auto& clusters = data->clusters;
        if (!clusterBuffer)
        {
            clusterBuffer = gl::Buffer::create(
                gl::Buffer::TargetHint::Array,
                std::as_bytes(std::span{ clusters }));
            clusterQuad = gl::VertexObject(gl::VertexObject::Primitive::TriangleStrip);
            clusterQuad.addVertexBuffer(
                           quadBuf,
                           CelestiaGLProgram::VertexCoordAttributeIndex,
                           2,
                           gl::VertexObject::DataType::Float,
                           false)
                .setCount(4);
            constexpr int stride = sizeof(std::array<float, 8>);
            clusterQuad.addInstanceBuffer(
                clusterBuffer,
                4,
                4,
                gl::VertexObject::DataType::Float,
                false,
                stride,
                0);
            clusterQuad.addInstanceBuffer(
                clusterBuffer,
                5,
                4,
                gl::VertexObject::DataType::Float,
                false,
                stride,
                4 * sizeof(float));
        }
        clusterQuad.drawInstances(static_cast<GLsizei>(clusters.size()));
    }

    void bind()
    {
        auto& light = data->light;
        GLenum target = light.isSeparableDisk() ? GL_TEXTURE_2D : GL_TEXTURE_3D;
        glActiveTexture(light.isSeparableDisk() ? GL_TEXTURE1 : GL_TEXTURE0);
        if (texture == 0)
        {
            glGenTextures(1, &texture);
            glBindTexture(target, texture);
            bool useMipmaps = gl::colorBufferHalfFloat;
            glTexParameteri(target, GL_TEXTURE_MIN_FILTER, useMipmaps ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
            glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            if (light.isSeparableDisk())
                glTexImage2D(
                    target,
                    0,
                    GL_RGBA16F,
                    light.size().x(),
                    light.size().z(),
                    0,
                    GL_RGBA,
                    GL_FLOAT,
                    light.data().data());
            else
            {
                glTexParameteri(target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
                glTexImage3D(
                    target,
                    0,
                    GL_RGBA16F,
                    light.size().x(),
                    light.size().y(),
                    light.size().z(),
                    0,
                    GL_RGBA,
                    GL_FLOAT,
                    light.data().data());
            }
            if (useMipmaps)
                glGenerateMipmap(target);
            light.releaseRaster();
        }
        else
            glBindTexture(target, texture);
        glActiveTexture(GL_TEXTURE0);
    }

    std::future<std::unique_ptr<VolumeData>> pending;
    std::unique_ptr<VolumeData>       data;
    const engine::GalaxyPhotometry*  photometry{ nullptr };
    std::unique_ptr<engine::GalaxyPhotometry> customPhotometry;
    std::uint64_t                     lastUsed{ 0 };
    std::uint64_t                     lastRasterUse{ 0 };
    std::uint64_t                     lastResolvedUse{ 0 };
    bool                              pointReady{ false };
    bool                              discardRaster{ false };
    GLuint                            texture{ 0 };
    gl::Buffer::SharedPtr             clusterBuffer;
    gl::VertexObject                  clusterQuad;
};

namespace
{

GLuint
createTileableDustNoiseTexture()
{
    constexpr int N = 32;
    auto hash3 = [](int x, int y, int z, int period) {
        int wx = ((x % period) + period) % period;
        int wy = ((y % period) + period) % period;
        int wz = ((z % period) + period) % period;
        std::uint32_t h = static_cast<std::uint32_t>(wx) * 0x8da6b343u
                          ^ static_cast<std::uint32_t>(wy) * 0xd8163841u
                          ^ static_cast<std::uint32_t>(wz) * 0xcb1ab31fu;
        h ^= h >> 13;
        h *= 0x85ebca6bu;
        h ^= h >> 16;
        return static_cast<float>(h & 0x00ffffffu) / 16777215.0f;
    };
    auto valueNoise = [&](float px, float py, float pz, int period) {
        int ix = static_cast<int>(std::floor(px));
        int iy = static_cast<int>(std::floor(py));
        int iz = static_cast<int>(std::floor(pz));
        float fx = px - ix;
        float fy = py - iy;
        float fz = pz - iz;
        fx = fx * fx * (3.0f - 2.0f * fx);
        fy = fy * fy * (3.0f - 2.0f * fy);
        fz = fz * fz * (3.0f - 2.0f * fz);
        float sum = 0.0f;
        for (int dz = 0; dz < 2; ++dz)
        {
            for (int dy = 0; dy < 2; ++dy)
            {
                for (int dx = 0; dx < 2; ++dx)
                {
                    sum += hash3(ix + dx, iy + dy, iz + dz, period)
                           * (dx ? fx : 1.0f - fx)
                           * (dy ? fy : 1.0f - fy)
                           * (dz ? fz : 1.0f - fz);
                }
            }
        }
        return sum;
    };

    std::vector<std::uint8_t> texels(N * N * N);
    for (int z = 0; z < N; ++z)
    {
        for (int y = 0; y < N; ++y)
        {
            for (int x = 0; x < N; ++x)
            {
                float u = static_cast<float>(x) / N;
                float v = static_cast<float>(y) / N;
                float w = static_cast<float>(z) / N;
                float fbm = 0.55f * valueNoise(u * 4.0f, v * 4.0f, w * 4.0f, 4)
                            + 0.30f * valueNoise(u * 8.0f, v * 8.0f, w * 8.0f, 8)
                            + 0.15f * valueNoise(u * 16.0f, v * 16.0f, w * 16.0f, 16);
                texels[(z * N + y) * N + x] = static_cast<std::uint8_t>(std::clamp(fbm, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }
    }

    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_3D, tex);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_REPEAT);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, N, N, N, 0, GL_RED, GL_UNSIGNED_BYTE, texels.data());
    return tex;
}

} // namespace

GalaxyVolumeRenderer::GalaxyVolumeRenderer(Renderer &r) : renderer(r)
{
}

GalaxyVolumeRenderer::~GalaxyVolumeRenderer()
{
    if (noiseTexture != 0)
        glDeleteTextures(1, &noiseTexture);
    if (dummy2DTexture != 0)
        glDeleteTextures(1, &dummy2DTexture);
    for (auto& target : targets)
    {
        if (target.fbo == 0)
            continue;
        glDeleteTextures(1, &target.texture);
        glDeleteFramebuffers(1, &target.fbo);
    }
}

GalaxyVolumeRenderer::Volume*
GalaxyVolumeRenderer::request(const Galaxy& galaxy, engine::ResourceSystem& system, Detail detail)
{
    if (!galaxy.hasVolume())
        return nullptr;
    auto type = std::min(galaxy.getGalaxyType(), GalaxyType::E0);
    const auto& profile = galaxy.getGalaxyModel()->profile;
    VolumeKey key{type, profile};
    auto it = volumes.find(key);
    if (it != volumes.end() && detail == Detail::Point && it->second->pointReady)
    {
        it->second->lastUsed = system.currentFrame();
        return it->second.get();
    }
    if (it == volumes.end() || (!it->second->data && !it->second->pending.valid()))
    {
        // Reserve a worker for other resources when possible.
        const unsigned limit = system.workerCount() > 2 ? 2 : 1;
        unsigned loading = 0;
        unsigned resident = 0;
        Volume* oldest = nullptr;
        for (const auto& [_, entry] : volumes)
        {
            if (!entry->data && !entry->pending.valid())
                continue;
            if (entry->loading())
            {
                if (++loading == limit)
                    return nullptr;
            }
            else if (!entry->discardRaster && entry->lastResolvedUse < system.previousViewFrame() &&
                     (entry->pointReady || entry->lastRasterUse < system.previousViewFrame()) &&
                     (!oldest || entry->lastResolvedUse < oldest->lastResolvedUse))
                oldest = entry.get();
            if (!entry->discardRaster)
                ++resident;
        }
        // Bound raster residency, not the number of visible point sources.
        bool discardRaster = resident >= 24 && detail == Detail::Point;
        if (resident >= 24 && !discardRaster)
        {
            if (detail == Detail::Prewarm || !oldest)
                return nullptr;
            oldest->dropRaster();
        }
        if (it == volumes.end())
        {
            it = volumes.emplace(key, std::make_unique<Volume>()).first;
            it->second->photometry = engine::GalaxyPhotometry::find(type, profile);
        }
        auto& model = *it->second;
        model.discardRaster = discardRaster;
        model.load(system, type, profile);
        model.lastUsed = model.lastRasterUse = system.currentFrame();
        if (detail == Detail::Resolved)
            model.lastResolvedUse = system.currentFrame();
        return nullptr;
    }
    auto& volume = *it->second;
    // Once a view has skipped this model, keep it hidden in its sibling views.
    bool deferred = !volume.data && volume.lastRasterUse >= system.firstViewFrame();
    volume.lastUsed = system.currentFrame();
    volume.lastRasterUse = system.currentFrame();
    if (detail == Detail::Resolved)
        volume.lastResolvedUse = system.currentFrame();
    if (deferred || volume.loading())
        return nullptr;
    if (!volume.data)
    {
        volume.data = volume.pending.get();
        if (volume.data->customPhotometry)
        {
            volume.customPhotometry = std::move(volume.data->customPhotometry);
            volume.photometry = volume.customPhotometry.get();
        }
    }
    volume.pointReady = true;
    if (volume.discardRaster)
    {
        volume.data.reset();
        if (detail == Detail::Resolved)
            return nullptr;
    }
    return &volume;
}

bool
GalaxyVolumeRenderer::render(
    const Galaxy          &galaxy,
    const Eigen::Vector3f &offset,
    const Eigen::Matrix4f &projection,
    float                  pixelSize,
    engine::ResourceSystem& system)
{
    float radius     = galaxy.getRadius();
    auto  luminosity = engine::detail::globularLuminosity(galaxy.getLogReferenceIrradiance());
    if (!luminosity.has_value() || !std::isfinite(radius) || radius <= 0 || !offset.allFinite()
        || !std::isfinite(pixelSize) || pixelSize <= 0)
    {
        util::GetLogger()->error(
            "Invalid galaxy luminosity, radius, or observer for calibrated rendering\n");
        return false;
    }
    auto *program = renderer.getShaderManager().getShader(StaticShader::GalaxyVolume);
    if (program == nullptr)
        return false;
    if (quad.count() == 0)
    {
        constexpr std::array vertices{ -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
        quadBuffer = gl::Buffer::create(
            gl::Buffer::TargetHint::Array,
            std::as_bytes(std::span{ vertices }));
        quad = gl::VertexObject(gl::VertexObject::Primitive::TriangleStrip);
        quad.addVertexBuffer(
                quadBuffer,
                CelestiaGLProgram::VertexCoordAttributeIndex,
                2,
                gl::VertexObject::DataType::Float,
                false)
            .setCount(4);
    }

    // CustomTemplate describes the sprite renderer, not the volumetric light model.
    auto   type       = galaxy.getGalaxyType();
    bool   irregular  = type == GalaxyType::Irr;
    double distance   = offset.cast<double>().norm();
    float  dpi        = renderer.getScaleFactor();
    bool fisheye = std::abs(projection(3, 3)) > .5f;
    Eigen::Matrix3f eyeToWorld = renderer.getModelViewMatrix().topLeftCorner<3, 3>().transpose();
    Eigen::Vector3d eyeCenter = eyeToWorld.transpose().cast<double>() * offset.cast<double>() / radius;
    if (fisheye && eyeCenter.z() * radius >= galaxy.getCullingRadius())
        return true;
    // Largest local projection derivative: sec^2(theta) for a perspective
    // camera, theta/sin(theta) in the tangential direction for a fisheye.
    if (fisheye)
        pixelSize *= std::numbers::pi_v<float> / 2.f;
    float filterScale = 1.f;
    if (distance > radius)
    {
        double cosine = std::clamp(-eyeCenter.z() * radius / distance, 0., 1.);
        double stretch = fisheye
            ? (cosine < 1 ? std::acos(cosine) / std::sqrt(1 - cosine * cosine) : 1.)
            : 1 / std::max(1.e-6, cosine * cosine);
        if (!fisheye)
            stretch = std::min(stretch, 1. + 1. / (projection(0, 0) * projection(0, 0))
                                            + 1. / (projection(1, 1) * projection(1, 1)));
        stretch = 1 + (stretch - 1) * std::min(1., distance / radius - 1);
        pixelSize /= static_cast<float>(stretch);
        // LOD uses the longer projected axis. Filter cores and thin disks
        // for the shorter one: sec(theta) in perspective, 1 in fisheye.
        filterScale = static_cast<float>(fisheye ? stretch : std::sqrt(stretch));
    }
    float angularPixels = static_cast<float>(radius / (pixelSize * std::max(distance, 1.e-6 * radius)));
    float logicalRadius = angularPixels / std::max(1.0f, dpi);
    float t            = std::clamp((logicalRadius - 4) / 4, 0.0f, 1.0f);
    float volumeWeight = distance <= radius ? 1.f : t * t * (3 - 2 * t);

    const auto& definition = *galaxy.getGalaxyModel();
    double calibratedLuminosity = *luminosity * definition.luminosityScale;
    Eigen::Matrix3f worldToGalaxy = galaxy.getOrientation().toRotationMatrix();
    if (definition.patternPhase != 0)
        worldToGalaxy = Eigen::AngleAxisf(definition.patternPhase, Eigen::Vector3f::UnitY()) * worldToGalaxy;
    Eigen::Vector3d referencePosition = -worldToGalaxy.cast<double>() * galaxy.getPosition();
    Eigen::Vector3f referenceDirection = engine::galaxyReferenceDirection(referencePosition, radius);
    Eigen::Vector3f viewDirection = referenceDirection;
    if (distance > 0)
        viewDirection = (-worldToGalaxy.cast<double>() * offset.cast<double>() / distance).cast<float>();

    if (volumeWeight == 0 && fisheye && eyeCenter.z() >= 0)
        return true;
    std::array<int, 4> viewport;
    renderer.getViewport(viewport);
    Eigen::Vector3f center;
    bool projected = (volumeWeight < 1 || fisheye) && renderer.getProjectionMode()->project(
        offset,
        renderer.getModelViewMatrix(),
        projection,
        projection * renderer.getModelViewMatrix(),
        viewport,
        center);
    Eigen::Vector2f pointCenter = projected ? center.head<2>().eval() : Eigen::Vector2f::Zero();
    float pointSigma = 1.2f * std::max(1.0f, dpi);
    Eigen::Vector4f rect(-1, -1, 1, 1);
    if (volumeWeight < 1 && projected)
    {
        Eigen::Vector2f local = pointCenter - Eigen::Vector2f(viewport[0], viewport[1]);
        Eigen::Vector2f extent = Eigen::Vector2f::Constant(4 * pointSigma);
        Eigen::Vector2f size(viewport[2], viewport[3]);
        rect.head<2>() = (local - extent).cwiseQuotient(size) * 2 - Eigen::Vector2f::Ones();
        rect.tail<2>() = (local + extent).cwiseQuotient(size) * 2 - Eigen::Vector2f::Ones();
    }
    if (volumeWeight == 0 && !projected)
        return true;
    Eigen::Vector3f axes = engine::galaxyLightAxes(type, galaxy.getAbsoluteMagnitude());
    if (volumeWeight > 0)
    {
        Eigen::Vector3f bounds = engine::galaxyLightBounds(type).cwiseProduct(axes);
        Eigen::Vector2f lower   = Eigen::Vector2f::Constant(std::numeric_limits<float>::max());
        Eigen::Vector2f upper   = -lower;
        bool            clipped = fisheye;
        for (int corner = 0; corner < 8 && !clipped; ++corner)
        {
            Eigen::Vector3f local(
                (corner & 1) ? 1 : -1,
                (corner & 2) ? 1 : -1,
                (corner & 4) ? 1 : -1);
            Eigen::Vector3d eye
                = eyeCenter
                  + (eyeToWorld.transpose() * worldToGalaxy.transpose()).cast<double>()
                        * local.cwiseProduct(bounds).cast<double>();
            Eigen::Vector4d clip = projection.cast<double>() * eye.homogeneous();
            if (clip.w() <= 0)
                clipped = true;
            else
            {
                Eigen::Vector2f ndc = (clip.head<2>() / clip.w()).cast<float>();
                lower               = lower.cwiseMin(ndc);
                upper               = upper.cwiseMax(ndc);
            }
        }
        // On the forward hemisphere the equidistant fisheye stretches
        // angles by at most one unit of image radius per radian.
        if (fisheye && projected && distance > galaxy.getCullingRadius())
        {
            Eigen::Vector2f ndc = (pointCenter - Eigen::Vector2f(viewport[0], viewport[1]))
                                      .cwiseQuotient(Eigen::Vector2f(viewport[2], viewport[3])) * 2
                                  - Eigen::Vector2f::Ones();
            // For a cap straddling the horizon, moving its center to the
            // rim only reduces angular distances to its visible points.
            if (eyeCenter.z() > 0)
                ndc = eyeCenter.head<2>().normalized().cast<float>().cwiseProduct(projection.diagonal().head<2>());
            Eigen::Vector2f span = projection.diagonal().head<2>().cwiseAbs()
                                   * static_cast<float>(std::asin(galaxy.getCullingRadius() / distance));
            lower = ndc - span;
            upper = ndc + span;
            clipped = false;
        }
        if (clipped)
            rect = Eigen::Vector4f(-1, -1, 1, 1);
        else if (volumeWeight == 1)
            rect << lower, upper;
        else
        {
            rect.head<2>() = rect.head<2>().cwiseMin(lower);
            rect.tail<2>() = rect.tail<2>().cwiseMax(upper);
        }
    }
    rect = rect.cwiseMax(-1).cwiseMin(1);
    if (rect.x() >= rect.z() || rect.y() >= rect.w())
        return true;

    // Warm the raster one zoom octave before the point-to-volume crossfade.
    auto detail = volumeWeight > 0 ? Detail::Resolved : logicalRadius >= 2 ? Detail::Prewarm : Detail::Point;
    auto* volume = request(galaxy, system, detail);
    if (!volume && detail == Detail::Prewarm)
        volume = request(galaxy, system, Detail::Point);
    if (!volume)
    {
        deferredVolume = true;
        return true; // Don't substitute a sprite while loading.
    }
    const auto* photometry = volume->photometry;
    float referenceLight = photometry ? photometry->light(referenceDirection).y() : 1.f;
    if (!(referenceLight > 0) || !std::isfinite(referenceLight))
    {
        util::GetLogger()->error("Invalid galaxy reference-view transmission\n");
        return false;
    }
    Eigen::Vector3f pointFlux = Eigen::Vector3f::Zero();
    if (volumeWeight < 1 && projected && (!fisheye || eyeCenter.z() < 0))
    {
        if (photometry)
            pointFlux = photometry->light(viewDirection) / referenceLight;
        else
            pointFlux = irregular ? engine::GalaxyLightModel::irregularColor() : Eigen::Vector3f(1.22f, 1.f, .76f);
        pointFlux *= static_cast<float>(calibratedLuminosity / (distance * distance) * dpi * dpi);
        if (!pointFlux.allFinite())
            return false;
    }
    if (volumeWeight == 0)
    {
        points.push_back({ rect.x(), rect.y(), rect.z(), rect.w(), pointCenter.x(), pointCenter.y(),
                           pointFlux.x(), pointFlux.y(), pointFlux.z() });
        return true;
    }

    auto& model = volume->data->light;
    Eigen::Matrix3f eyeToGalaxy = axes.cwiseInverse().asDiagonal() * worldToGalaxy * eyeToWorld;
    bool planeOrigin = !fisheye && eyeCenter.z() < -4;
    Eigen::Vector3f camera = Eigen::Vector3f::Zero();
    Eigen::Vector2f rayCenter = Eigen::Vector2f::Zero();
    if (planeOrigin)
        rayCenter = (eyeCenter.head<2>().array() / -eyeCenter.z()
                         * Eigen::Array2d(projection(0, 0), projection(1, 1))
                     - Eigen::Array2d(projection(0, 2), projection(1, 2)))
                        .matrix()
                        .cast<float>();
    else
        camera = (-worldToGalaxy * offset / radius).cwiseQuotient(axes);
    double radiance
        = calibratedLuminosity / (static_cast<double>(radius) * radius * axes.prod() * referenceLight);
    if (!std::isfinite(radiance) || radiance > std::numeric_limits<float>::max())
    {
        util::GetLogger()->error("Unrepresentable galaxy radiance\n");
        return false;
    }

    Renderer::PipelineState state;
    state.blending  = true;
    state.blendFunc = { GL_ONE, GL_ONE };
    renderer.setPipelineState(state);
    glActiveTexture(GL_TEXTURE2);
    if (noiseTexture == 0)
        noiseTexture = createTileableDustNoiseTexture();
    else
        glBindTexture(GL_TEXTURE_3D, noiseTexture);
    glActiveTexture(GL_TEXTURE0);
    if (dummy2DTexture == 0)
    {
        glActiveTexture(GL_TEXTURE1);
        glGenTextures(1, &dummy2DTexture);
        glBindTexture(GL_TEXTURE_2D, dummy2DTexture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        constexpr std::array<std::uint8_t, 4> zero{ 0, 0, 0, 0 };
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero.data());
        glActiveTexture(GL_TEXTURE0);
    }
    if (!model.isAnalytic())
        volume->bind();
    if (model.isSeparableDisk() || model.isAnalytic())
        glBindTexture(GL_TEXTURE_3D, noiseTexture);
    if (!model.isSeparableDisk())
    {
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, dummy2DTexture);
    }
    glActiveTexture(GL_TEXTURE0);
    // Transfer the same fraction in both passes. A typical disk association
    // has sigma ~0.002 radii. Leave unresolved knots in the disk mipmaps.
    float clusterWeight
        = volume->data->clusters.empty() ?
              0.0f :
              std::clamp(static_cast<float>(distance / radius) - 1.0f, 0.0f, 1.0f);
    if (irregular && clusterWeight > 0)
    {
        clusterWeight *= std::clamp((logicalRadius - 32.0f) / 48.0f, 0.f, 1.f);
        double nearest = distance - radius;
        double sigma = .001 * radius / (nearest * pixelSize * std::max(1.f, dpi));
        clusterWeight *= static_cast<float>(std::clamp(2.5 - sigma, 0., 1.));
    }
    else if (model.isSeparableDisk())
    {
        float sigma = .002f * logicalRadius;
        clusterWeight *= std::clamp(2 * sigma - 1, 0.f, 1.f) * std::clamp((6 - sigma) / 3.5f, 0.f, 1.f);
    }
    program->use();
    program->intParam("renderMode")        = 0;
    program->vec4Param("screenRect")       = rect;
    program->samplerParam("galaxyVolume")  = 0;
    program->samplerParam("galaxySurface") = 1;
    program->samplerParam("dustNoise")     = 2;
    program->floatParam("patternPhase")    = definition.patternPhase;
    program->intParam("separableDisk")      = model.isSeparableDisk() ? 1 : 0;
    program->vec2Param("clusterFractions")  = volume->data->clusterFractions;
    program->floatParam("clusterWeight")    = clusterWeight;
    // The resolved stellar catalog is centered on the Sun, not the camera.
    bool resolvedStars = model.isSeparableDisk() && galaxy.getPosition().norm() < radius
                         && util::is_set(renderer.getRenderFlags(), RenderFlags::ShowStars);
    program->floatParam("catalogScale") = resolvedStars ? astro::lightYearsToParsecs(radius) / 1584.8932f : 0.f;
    if (resolvedStars)
        program->vec3Param("catalogCenter") = (referencePosition / radius).cast<float>();
    program->intParam("analyticElliptical") = model.isAnalytic() ? 1 : 0;
    program->vec3Param("cameraGalaxy")    = camera;
    program->mat3Param("eyeToGalaxy")     = eyeToGalaxy;
    program->vec3Param("volumeBounds")    = model.bounds();
    Eigen::Vector3f samplingSize          = model.size().cast<float>();
    if (model.isSeparableDisk())
        samplingSize.y() = 44;
    program->vec3Param("volumeSize") = samplingSize;
    program->vec4Param("viewport")
        = Eigen::Vector4f(viewport[0], viewport[1], viewport[2], viewport[3]);
    program->vec2Param("projectionScale")   = Eigen::Vector2f(projection(0, 0), projection(1, 1));
    program->vec2Param("projectionOffset")  = Eigen::Vector2f(projection(0, 2), projection(1, 2));
    program->intParam("fisheye")            = fisheye ? 1 : 0;
    program->intParam("planeOrigin")        = planeOrigin ? 1 : 0;
    program->vec2Param("rayCenter")         = rayCenter;
    program->floatParam("planeDistance")    = static_cast<float>(-eyeCenter.z());
    float diffuseFraction = irregular ? 1 - clusterWeight * volume->data->clusterFractions.x() : 1.f;
    program->floatParam("radianceScale")    = static_cast<float>(radiance) * diffuseFraction;
    program->floatParam("logicalPixelArea") = dpi * dpi;
    program->floatParam("volumeWeight")     = volumeWeight;
    program->floatParam("visualGain")       = 1 + 4 * Galaxy::getLightGain();
    program->floatParam("pointSigma")       = pointSigma;
    program->vec2Param("pointCenter")       = pointCenter;
    program->vec3Param("pointFlux")         = pointFlux;
    program->floatParam("pixelAngle")       = pixelSize;
    float featureScale                      = model.isAnalytic() ? .045f : .015f;
    if (model.isSeparableDisk())
        featureScale = std::min(
            featureScale,
            std::max(std::min(model.diskScaleHeights().y(), model.diskScaleHeights().z()),
                     featureScale * std::abs(viewDirection.y())));
    float feature = featureScale * axes.minCoeff() * angularPixels;
    int samplingGrid
        = (gl::colorBufferHalfFloat || model.isAnalytic())
              ? (feature < 0.15f ? 2 : 1)
              : static_cast<int>(std::clamp(std::ceil(.65f / feature), 1.0f, 4.0f));
    program->intParam("samplingGrid") = samplingGrid;
    program->intParam("maxSteps")
        = static_cast<int>(40 + 40 * std::clamp(galaxy.getDetail(), 0.0f, 1.0f));

    float rectPxW = (rect.z() - rect.x()) * 0.5f * static_cast<float>(viewport[2]);
    float rectPxH = (rect.w() - rect.y()) * 0.5f * static_cast<float>(viewport[3]);
    bool  useHalfRes
        = !halfResUnavailable && gl::colorBufferHalfFloat && !model.isAnalytic()
          && volumeWeight >= 1.0f && viewport[2] >= 64 && viewport[3] >= 64
          && (rectPxW * rectPxH) >= 128.0f * 128.0f;
    // Split views have independent scene framebuffers. Keep a bounded
    // working set, reusing the same target as the observer moves.
    GLint scene = 0;
    auto* target = &targets.front();
    if (useHalfRes)
    {
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &scene);
        // Give split views two passes to revisit a slot. On overflow, reuse
        // the smallest recent field rather than cycling through every view.
        auto retention = [this, scene](const HalfResTarget& slot)
        {
            auto age = frame - slot.lastUsed;
            bool stale = age > (slot.scene == scene ? 1 : 2 * targets.size());
            return std::pair{ stale ? 0.f : slot.area, stale ? slot.lastUsed : 0u };
        };
        for (auto& candidate : targets)
        {
            if (candidate.scene == scene && candidate.view.galaxy == &galaxy)
            {
                target = &candidate;
                break;
            }
            if (retention(candidate) < retention(*target))
                target = &candidate;
        }
        target->scene = scene;
        target->lastUsed = frame;
        target->area = rectPxW * rectPxH;
    }
    auto& halfResFbo = target->fbo;
    auto& halfResTexture = target->texture;
    auto& halfResWidth = target->width;
    auto& halfResHeight = target->height;
    auto& lastView = target->view;
    int halfW = viewport[2] / 2;
    int halfH = viewport[3] / 2;
    // A small border lets a rotating observer reuse the sky without
    // resampling or accumulating errors in the stored image.
    // At extreme zoom float rotation roundoff can reach a visible fraction of a pixel.
    constexpr float minRotationPixel = 32 * std::numeric_limits<float>::epsilon();
    bool canRotate = !fisheye && model.isSeparableDisk() && pixelSize > minRotationPixel;
    // Keep the interior sky padded. Outside, wait for a rotation so travel
    // and zoom don't pay for extra rays that cannot be reused.
    int border = 0;
    if (useHalfRes && canRotate)
    {
        if (distance <= radius)
            border = halfH / 12;
        else if (lastView.galaxy == &galaxy && offset == lastView.offset && projection == lastView.projection)
            border = eyeToGalaxy == lastView.eyeToGalaxy ? target->border : halfH / 12;
    }
    int fieldW = halfW + 2 * border;
    int fieldH = halfH + 2 * border;
    if (useHalfRes)
    {
        if (halfResFbo == 0 || halfResWidth < fieldW || halfResHeight < fieldH)
        {
            lastView.galaxy = nullptr;
            int allocW = std::max(halfResWidth, fieldW);
            int allocH = std::max(halfResHeight, fieldH);
            if (halfResTexture == 0)
                glGenTextures(1, &halfResTexture);
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, halfResTexture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, allocW, allocH, 0, GL_RGBA, GL_FLOAT, nullptr);
            if (halfResFbo == 0)
                glGenFramebuffers(1, &halfResFbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, halfResFbo);
            glFramebufferTexture2D(
                GL_DRAW_FRAMEBUFFER,
                GL_COLOR_ATTACHMENT0,
                GL_TEXTURE_2D,
                halfResTexture,
                0);
            bool complete = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(scene));
            if (complete)
            {
                halfResWidth  = allocW;
                halfResHeight = allocH;
            }
            else
            {
                glDeleteFramebuffers(1, &halfResFbo);
                glDeleteTextures(1, &halfResTexture);
                halfResFbo          = 0;
                halfResTexture      = 0;
                halfResWidth        = 0;
                halfResHeight       = 0;
                halfResUnavailable  = true;
                useHalfRes          = false;
            }
            // Restore the galaxy surface before ray marching.
            if (model.isSeparableDisk())
                volume->bind();
            else
            {
                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, dummy2DTexture);
            }
            glActiveTexture(GL_TEXTURE0);
        }
    }
    float fieldScale = 1.f;
    if (model.isAnalytic() || model.isSeparableDisk())
    {
        engine::GalaxyLightModel::Components sigma, coeff;
        float pixelWidth = filterScale * (useHalfRes ? 2.0f : 1.0f) / (angularPixels * axes.minCoeff() * samplingGrid);
        // A sech^2(z/2h) layer has sigma = pi*h/sqrt(3). Keep at least
        // half a sample of vertical dispersion; the shader renormalizes it.
        float minHeight = .276f * pixelWidth * std::sqrt(std::max(0.f, 1.f - viewDirection.y() * viewDirection.y()));
        program->vec3Param("diskScaleHeights") = model.diskScaleHeights().cwiseMax(minHeight);
        model.filteredSpheroid(pixelWidth, sigma, coeff);
        // Keep the normalized central column of compact bulges in FP16 range.
        float peak = 0;
        for (std::size_t i = 0; i < sigma.size(); ++i)
            peak += 2.506628f * coeff[i] * sigma[i];
        fieldScale = 1.f / std::max(1.f, peak / 16384.f);
        program->vec4Param("spheroidSigma[0]") = Eigen::Map<const Eigen::Vector4f>(sigma.data());
        program->vec4Param("spheroidSigma[1]") = Eigen::Map<const Eigen::Vector4f>(sigma.data() + 4);
        program->vec4Param("spheroidCoefficients[0]") = Eigen::Map<const Eigen::Vector4f>(coeff.data());
        program->vec4Param("spheroidCoefficients[1]") = Eigen::Map<const Eigen::Vector4f>(coeff.data() + 4);
    }
    if (useHalfRes)
    {
        // Cache linear light in units of the central pixel's solid angle.
        // Exposure, display gain and metering all apply at composition.
        HalfResView view{ &galaxy, offset, eyeToGalaxy, projection, viewport[2], viewport[3], samplingGrid,
                          pixelSize, dpi, galaxy.getDetail(), resolvedStars };
        float solidAngle = 4.f / (viewport[2] * static_cast<float>(viewport[3]) * std::abs(projection(0, 0) * projection(1, 1)));
        Eigen::Matrix3f reprojection = Eigen::Matrix3f::Identity();
        bool reuse = view == lastView;
        // Perspective stretch changes the filter footprint even for pure rotation.
        // Bound the change relative to the original integration, not the last pan.
        if (!reuse && border > 0 && target->border == border
            && lastView.galaxy == &galaxy
            && std::abs(pixelSize - lastView.pixelSize) <= .01f * lastView.pixelSize)
        {
            auto rotated = view;
            rotated.eyeToGalaxy = lastView.eyeToGalaxy;
            rotated.pixelSize = lastView.pixelSize;
            if (rotated == lastView)
            {
                Eigen::Matrix3f k;
                k << projection(0, 0), 0, projection(0, 2),
                     0, projection(1, 1), projection(1, 2),
                     0, 0, -1;
                Eigen::Matrix3f transform = k * lastView.eyeToGalaxy.transpose() * eyeToGalaxy * k.inverse();
                // A homography maps the viewport to a quadrilateral. All
                // four corners must be in front and inside the cached sky.
                reuse = true;
                for (int i = 0; i < 4; ++i)
                {
                    Eigen::Vector3f q = transform * Eigen::Vector3f(i & 1 ? 1 : -1, i & 2 ? 1 : -1, 1);
                    if (q.z() <= 0 || std::abs(q.x()) * halfW > (fieldW - 1) * q.z()
                                   || std::abs(q.y()) * halfH > (fieldH - 1) * q.z())
                        reuse = false;
                }
                if (reuse)
                    reprojection = transform;
            }
        }
        if (reuse)
        {
            // Composite with the normalization and resolved light split used at integration.
            fieldScale = target->fieldScale;
            if (clusterWeight != target->clusterWeight)
            {
                clusterWeight = target->clusterWeight;
                program->floatParam("clusterWeight") = clusterWeight;
            }
        }
        else
        {
            GLboolean scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
            if (scissorEnabled)
                glDisable(GL_SCISSOR_TEST);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, halfResFbo);
            glViewport(0, 0, fieldW, fieldH);
            Renderer::PipelineState halfState;
            halfState.blending = false;
            renderer.setPipelineState(halfState);
            constexpr std::array<float, 4> clearZero{};
            glClearBufferfv(GL_COLOR, 0, clearZero.data());

            float areaRatio = static_cast<float>(halfW * halfH)
                              / static_cast<float>(viewport[2] * viewport[3]);
            program->vec4Param("viewport")
                = Eigen::Vector4f(border, border, halfW, halfH);
            program->intParam("renderMode") = 4;
            program->floatParam("radianceScale") = fieldScale / solidAngle;
            program->floatParam("logicalPixelArea") = areaRatio;
            program->floatParam("pixelAngle")
                = pixelSize * (static_cast<float>(viewport[2]) / static_cast<float>(halfW));
            // Cover the border even when the galaxy is clipped by the current viewport.
            if (border > 0)
            {
                Eigen::Vector4f fieldRect = rect;
                for (int i = 0; i < 4; ++i)
                    if (std::abs(rect[i]) < 1)
                        fieldRect[i] *= i % 2 ? static_cast<float>(halfH) / fieldH
                                              : static_cast<float>(halfW) / fieldW;
                program->vec4Param("screenRect") = fieldRect;
            }
            quad.draw();
            if (border > 0)
                program->vec4Param("screenRect") = rect;
            lastView = view;
            target->border = border;
            target->fieldScale = fieldScale;
            target->clusterWeight = clusterWeight;

            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(scene));
            if (scissorEnabled)
                glEnable(GL_SCISSOR_TEST);
            glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
            renderer.setPipelineState(state);
        }
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, halfResTexture);
        glActiveTexture(GL_TEXTURE0);
        program->intParam("renderMode")         = 3;
        program->mat3Param("reprojection") = reprojection;
        program->vec2Param("halfResBorder") = Eigen::Vector2f(static_cast<float>(border) / halfResWidth,
                                                             static_cast<float>(border) / halfResHeight);
        program->floatParam("radianceScale") = static_cast<float>(radiance) * diffuseFraction * solidAngle / fieldScale;
        program->vec4Param("viewport")          = Eigen::Vector4f(viewport[0], viewport[1], viewport[2], viewport[3]);
        program->vec2Param("halfResUvScale") = Eigen::Vector2f(
            static_cast<float>(halfW) / static_cast<float>(halfResWidth),
            static_cast<float>(halfH) / static_cast<float>(halfResHeight));
        program->vec2Param("halfResUvMax") = Eigen::Vector2f(
            (static_cast<float>(fieldW) - 0.5f) / static_cast<float>(halfResWidth),
            (static_cast<float>(fieldH) - 0.5f) / static_cast<float>(halfResHeight));
        program->floatParam("logicalPixelArea") = dpi * dpi;
        program->floatParam("pixelAngle")       = pixelSize;
    }
    quad.draw();

    if (clusterWeight > 0.0f)
    {
        if (useHalfRes)
            volume->bind();
        Eigen::Matrix3f galaxyToEye = eyeToWorld.transpose() * worldToGalaxy.transpose() * axes.asDiagonal();
        if (irregular)
            program->floatParam("radianceScale") = static_cast<float>(radiance * axes.prod());
        else if (useHalfRes)
            program->floatParam("radianceScale") = static_cast<float>(radiance);
        program->intParam("renderMode")        = 2;
        program->mat3Param("galaxyToEye")      = galaxyToEye;
        program->vec3Param("eyeCenter")        = eyeCenter.cast<float>();
        program->mat4Param("projectionMatrix") = projection;
        volume->drawClusters(quadBuffer);
    }
    return true;
}

void
GalaxyVolumeRenderer::purgeStale(const engine::ResourceSystem& system)
{
    // Drop unused CPU rasters that never reached the GPU.
    std::erase_if(volumes, [oldest = system.previousViewFrame()](const auto& item)
    {
        auto& volume = *item.second;
        if (volume.texture)
            return false;
        if (volume.lastRasterUse < oldest && !volume.loading())
        {
            volume.dropRaster();
            return volume.lastUsed < oldest;
        }
        return false;
    });
}

bool
GalaxyVolumeRenderer::flush()
{
    bool complete = !deferredVolume;
    deferredVolume = false;
    ++frame;
    if (points.empty())
        return complete;
    auto *program = renderer.getShaderManager().getShader(StaticShader::GalaxyVolume);
    if (program == nullptr)
    {
        points.clear();
        return false;
    }
    if (!pointBuffer)
    {
        pointBuffer = gl::Buffer::create(gl::Buffer::TargetHint::Array);
        pointQuad = gl::VertexObject(gl::VertexObject::Primitive::TriangleStrip);
        pointQuad.addVertexBuffer(
                     quadBuffer,
                     CelestiaGLProgram::VertexCoordAttributeIndex,
                     2,
                     gl::VertexObject::DataType::Float,
                     false)
            .setCount(4);
        constexpr int stride = sizeof(std::array<float, 9>);
        pointQuad.addInstanceBuffer(
            pointBuffer,
            1,
            4,
            gl::VertexObject::DataType::Float,
            false,
            stride,
            0);
        pointQuad.addInstanceBuffer(
            pointBuffer,
            2,
            2,
            gl::VertexObject::DataType::Float,
            false,
            stride,
            4 * sizeof(float));
        pointQuad.addInstanceBuffer(
            pointBuffer,
            3,
            3,
            gl::VertexObject::DataType::Float,
            false,
            stride,
            6 * sizeof(float));
    }
    pointBuffer->setData(std::as_bytes(std::span{ points }), gl::Buffer::BufferUsage::StreamDraw);
    Renderer::PipelineState state;
    state.blending  = true;
    state.blendFunc = { GL_ONE, GL_ONE };
    renderer.setPipelineState(state);
    program->use();
    if (noiseTexture != 0)
    {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_3D, noiseTexture);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_3D, noiseTexture);
    }
    if (dummy2DTexture != 0)
    {
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, dummy2DTexture);
    }
    glActiveTexture(GL_TEXTURE0);
    program->intParam("renderMode")        = 1;
    std::array<int, 4> viewport;
    renderer.getViewport(viewport);
    program->vec4Param("viewport") = Eigen::Vector4f(viewport[0], viewport[1], viewport[2], viewport[3]);
    program->intParam("fisheye") = std::abs(renderer.getProjectionMatrix()(3, 3)) > .5f ? 1 : 0;
    program->samplerParam("galaxyVolume")  = 0;
    program->samplerParam("galaxySurface") = 1;
    program->samplerParam("dustNoise")     = 2;
    program->floatParam("volumeWeight")    = 0;
    program->floatParam("visualGain")      = 1 + 4 * Galaxy::getLightGain();
    program->floatParam("pointSigma")      = 1.2f * std::max(1.0f, renderer.getScaleFactor());
    pointQuad.drawInstances(static_cast<GLsizei>(points.size()));
    points.clear();
    return complete;
}

} // namespace celestia::render
