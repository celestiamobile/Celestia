// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include "galaxyvolumerenderer.h"

#include <Eigen/Geometry>
#include <algorithm>
#include <array>
#include <celastro/astro.h>
#include <celengine/framebuffer.h>
#include <celengine/galaxy.h>
#include <celengine/galaxylight.h>
#include <celengine/projectionmode.h>
#include <celengine/radiometry.h>
#include <celengine/render.h>
#include <celengine/resourcesystem.h>
#include <celengine/shadermanager.h>
#include <celrender/buffer.h>
#include <celrender/capabilities.h>
#include <celrender/rasterstate.h>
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
int
rowsPerFrame(int width)
{
    constexpr int raysPerFrame = 48 * 1024;
    return std::max(1, raysPerFrame / width);
}

bool
fitsField(const Eigen::Matrix3f& transform, int width, int height, int border)
{
    // A homography maps the viewport to a quadrilateral. All four corners
    // must be in front and inside the cached field, including filter taps.
    for (int i = 0; i < 4; ++i)
    {
        Eigen::Vector3f q = transform * Eigen::Vector3f(i & 1 ? 1 : -1, i & 2 ? 1 : -1, 1);
        if (q.z() <= 0 || std::abs(q.x()) * width > (width + 2 * border - 1) * q.z()
                       || std::abs(q.y()) * height > (height + 2 * border - 1) * q.z())
            return false;
    }
    return true;
}

Eigen::Matrix3f
skyProjection(const Eigen::Matrix4f& projection)
{
    Eigen::Matrix3f k;
    k.topRows<2>() = projection.topLeftCorner<2, 3>();
    k.row(2) << 0, 0, -1;
    return k;
}

CelestiaGLProgram* getGalaxyProgram(Renderer& renderer, StaticShaderOptions options = StaticShaderOptions::None)
{
    if (!renderer.usesCalibratedLighting())
    {
        options |= StaticShaderOptions::SurfaceBrightness;
        if (!gpu::sRGBRendering())
            options |= StaticShaderOptions::ConvertToSRGB;
    }
    return renderer.getShaderManager().getShader(StaticShader::GalaxyVolume, options);
}

gpu::Sampler lightSampling(const gpu::Device& device)
{
    gpu::Sampler sampler;
    sampler.wrapS = sampler.wrapT = gpu::Sampler::AddressMode::EdgeClamp;
    if (!device.colorBufferHalfFloat())
        sampler.mipFilter = gpu::Sampler::MipFilter::None;
    return sampler;
}

void finishUpload(const gpu::Device& device, const gpu::SampledTexture& texture)
{
    // GL uploads bind the current unit, which may not be a slot used by the draw.
    if (!device.requiresExplicitPasses())
        gpu::SampledTexture::unbind(texture.type());
}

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
        if (texture)
        {
            texture.reset();
            clusterQuad = {};
            clusterBuffer.reset();
        }
    }

    bool loading() const
    {
        return pending.valid() && pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
    }

    void prepareClusters(gpu::Device& device, const gpu::Buffer::SharedPtr &quadBuf)
    {
        const auto& clusters = data->clusters;
        if (!clusterBuffer)
        {
            clusterBuffer = device.createBuffer(
                gpu::Buffer::Type::Vertex,
                std::as_bytes(std::span{ clusters }));
            clusterQuad = device.createVertexObject(gpu::VertexObject::Primitive::TriangleStrip);
            clusterQuad.addVertexBuffer(
                           quadBuf,
                           CelestiaGLProgram::VertexCoordAttributeIndex,
                           2,
                           gpu::VertexObject::DataType::Float,
                           false)
                .setCount(4);
            constexpr int stride = sizeof(std::array<float, 8>);
            clusterQuad.addInstanceBuffer(
                clusterBuffer,
                4,
                4,
                gpu::VertexObject::DataType::Float,
                false,
                stride,
                0);
            clusterQuad.addInstanceBuffer(
                clusterBuffer,
                5,
                4,
                gpu::VertexObject::DataType::Float,
                false,
                stride,
                4 * sizeof(float));
        }
    }

    void upload(gpu::Device& device)
    {
        if (texture)
            return;
        auto& light = data->light;
        const bool disk = light.isSeparableDisk();
        using Type = gpu::SampledTexture::Type;
        texture = device.createSampledTexture(disk ? Type::Image2D : Type::Volume, lightSampling(device));
        const auto& size = light.size();
        texture->uploadRGBA16F(size.x(), disk ? size.z() : size.y(), disk ? 1 : size.z(),
                               std::as_bytes(std::span(light.data())));
        if (device.colorBufferHalfFloat())
            texture->generateMipmaps();
        finishUpload(device, *texture);
        light.releaseRaster();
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
    std::unique_ptr<gpu::SampledTexture> texture;
    gpu::Buffer::SharedPtr             clusterBuffer;
    gpu::VertexObject                  clusterQuad;
};

namespace
{

void
uploadTileableDustNoise(gpu::SampledTexture& texture)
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

    texture.uploadR8Volume(N, N, N, texels);
}

} // namespace

GalaxyVolumeRenderer::GalaxyVolumeRenderer(Renderer &r) : renderer(r)
{
}

GalaxyVolumeRenderer::~GalaxyVolumeRenderer() = default;

void
GalaxyVolumeRenderer::begin(gpu::RenderPassEncoder* pass)
{
    scenePass = pass;
    drawIndex = 0;
    if (pass)
    {
        const auto alignment = renderer.device().uniformBufferOffsetAlignment();
        uniformStride = (sizeof(params) + alignment - 1) / alignment * alignment;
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
    const auto* photometry = it == volumes.end() ? engine::GalaxyPhotometry::find(type, profile)
                                                 : it->second->photometry;
    auto getVolume = [&]() -> Volume&
    {
        if (it == volumes.end())
        {
            it = volumes.emplace(key, std::make_unique<Volume>()).first;
            it->second->photometry = photometry;
        }
        return *it->second;
    };
    // Only custom disks need a worker to integrate their point light.
    if (detail == Detail::Point && (photometry || type == GalaxyType::Irr || type == GalaxyType::E0))
    {
        auto& volume = getVolume();
        volume.pointReady = true;
        volume.lastUsed = system.currentFrame();
        return &volume;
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
        auto& model = getVolume();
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
GalaxyVolumeRenderer::render(const Galaxy& galaxy, const Eigen::Vector3f& offset, const Eigen::Matrix4f& projection, float pixelSize, float legacyBrightness, engine::ResourceSystem& system)
{
    float radius     = galaxy.getRadius();
    auto  luminosity = engine::detail::globularLuminosity(galaxy.getLogReferenceIrradiance());
    if (!luminosity.has_value() || !std::isfinite(radius) || radius <= 0 || !offset.allFinite()
        || !std::isfinite(pixelSize) || pixelSize <= 0)
    {
        util::GetLogger()->error(
            "Invalid galaxy luminosity, radius, or observer for volumetric rendering\n");
        return false;
    }
    auto *program = getGalaxyProgram(renderer);
    if (program == nullptr)
        return false;
    if (quad.count() == 0)
    {
        constexpr std::array vertices{ -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f };
        quadBuffer = renderer.device().createBuffer(
            gpu::Buffer::Type::Vertex,
            std::as_bytes(std::span{ vertices }));
        quad = renderer.device().createVertexObject(gpu::VertexObject::Primitive::TriangleStrip);
        quad.addVertexBuffer(
                quadBuffer,
                CelestiaGLProgram::VertexCoordAttributeIndex,
                2,
                gpu::VertexObject::DataType::Float,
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
    if (fisheye)
        pixelSize *= std::numbers::pi_v<float> / 2.f;
    const auto& definition = *galaxy.getGalaxyModel();
    double displayLuminosity = *luminosity * definition.luminosityScale;
    if (!renderer.usesCalibratedLighting())
    {
        // Legacy's magnitude curve sets surface brightness. Cancel pixel area
        // and ease down the foreground as the observer enters the galaxy.
        double pixelRadius = radius / (pixelSize * dpi);
        double foreground = std::clamp(distance / radius - 1., 0., 1.);
        displayLuminosity = legacyBrightness * std::lerp(.004, .025, foreground) * pixelRadius * pixelRadius;
    }
    // Largest local projection derivative: sec^2(theta) for a perspective
    // camera, theta/sin(theta) in the tangential direction for a fisheye.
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
    constexpr float crossfadeStart = 4.f;
    float t            = std::clamp((logicalRadius - crossfadeStart) / crossfadeStart, 0.0f, 1.0f);
    float volumeWeight = distance <= radius ? 1.f : t * t * (3 - 2 * t);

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
    bool canUsePoint = eyeCenter.z() < 0 && distance > galaxy.getCullingRadius();
    bool projected = (volumeWeight < 1 || fisheye || canUsePoint) && renderer.getProjectionMode()->project(
        offset,
        renderer.getModelViewMatrix(),
        projection,
        projection * renderer.getModelViewMatrix(),
        viewport,
        center);
    Eigen::Vector2f pointCenter = projected ? center.head<2>().eval() : Eigen::Vector2f::Zero();
    float pointSigma = 1.2f * std::max(1.0f, dpi);
    auto pointRect = [&](float sigma)
    {
        Eigen::Vector2f local = pointCenter - Eigen::Vector2f(viewport[0], viewport[1]);
        Eigen::Vector2f extent = Eigen::Vector2f::Constant(4 * sigma);
        Eigen::Vector2f size(viewport[2], viewport[3]);
        Eigen::Vector4f bounds;
        bounds.head<2>() = (local - extent).cwiseQuotient(size) * 2 - Eigen::Vector2f::Ones();
        bounds.tail<2>() = (local + extent).cwiseQuotient(size) * 2 - Eigen::Vector2f::Ones();
        return bounds;
    };
    if (volumeWeight == 0 && !projected)
        return true;
    Eigen::Vector4f rect = volumeWeight < 1 && projected ? pointRect(pointSigma) : Eigen::Vector4f(-1, -1, 1, 1);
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
    auto detail = volumeWeight > 0 ? Detail::Resolved : logicalRadius >= crossfadeStart / 2 ? Detail::Prewarm : Detail::Point;
    auto* volume = request(galaxy, system, detail);
    if (!volume && detail != Detail::Point && canUsePoint && projected)
    {
        // A fast zoom can skip prewarming and the entire crossfade.
        if (detail == Detail::Resolved)
        {
            // Spread calibrated flux over the projected area instead of flashing a bright point.
            if (renderer.usesCalibratedLighting())
                pointSigma *= logicalRadius / crossfadeStart;
            else
            {
                double scale = crossfadeStart / logicalRadius;
                displayLuminosity *= scale * scale;
            }
            rect = pointRect(pointSigma).cwiseMax(-1).cwiseMin(1);
            if (rect.x() >= rect.z() || rect.y() >= rect.w())
                return true;
            volumeWeight = 0;
        }
        volume = request(galaxy, system, Detail::Point);
    }
    if (!volume)
        return true; // Don't substitute a sprite while loading.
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
        pointFlux *= static_cast<float>(displayLuminosity / (distance * distance) * dpi * dpi);
        if (!pointFlux.allFinite())
            return false;
    }
    if (!prepareResources(volumeWeight > 0 ? &volume->data->light : nullptr))
        return false;
    if (volumeWeight == 0)
    {
        if (detail == Detail::Resolved && renderer.usesCalibratedLighting())
        {
            // The normal point batch shares a single fixed width.
            preparePoints(pointSigma);
            params.renderMode = 0;
            params.screenRect = rect;
            params.pointCenter = pointCenter;
            params.pointFlux = pointFlux;
            renderer.clearSceneIfNeeded();
            return draw(*program, quad, { noiseTexture.get(), dummy2DTexture.get() });
        }
        if (scenePass && points.empty() && !getGalaxyProgram(renderer, StaticShaderOptions::GalaxyPoints))
            return false;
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
        = displayLuminosity / (static_cast<double>(radius) * radius * axes.prod() * referenceLight);
    if (!std::isfinite(radiance) || radiance > std::numeric_limits<float>::max())
    {
        util::GetLogger()->error("Unrepresentable galaxy radiance\n");
        return false;
    }

    Renderer::PipelineState state;
    state.blend = Renderer::Blend::Additive;
    if (!scenePass)
        renderer.setPipelineState(state);
    Textures textures{ noiseTexture.get(), dummy2DTexture.get() };
    if (!model.isAnalytic())
    {
        volume->upload(renderer.device());
        if (!volume->texture->isSampleable())
            return false;
        if (model.isSeparableDisk())
            textures.surface = volume->texture.get();
        else
            textures.volume = volume->texture.get();
    }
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
    float featureScale = model.isAnalytic() ? .045f : .015f;
    if (model.isSeparableDisk())
        featureScale = std::min(
            featureScale,
            std::max(std::min(model.diskScaleHeights().y(), model.diskScaleHeights().z()),
                     featureScale * std::abs(viewDirection.y())));
    float feature = featureScale * axes.minCoeff() * angularPixels;
    int samplingGrid
        = (renderer.device().colorBufferHalfFloat() || model.isAnalytic())
              ? (feature < 0.15f ? 2 : 1)
              : static_cast<int>(std::clamp(std::ceil(.65f / feature), 1.0f, 4.0f));
    if (model.isSeparableDisk() && !fisheye && samplingGrid == 1 && volumeWeight == 1.f)
    {
        if (auto* disk = getGalaxyProgram(renderer, StaticShaderOptions::SingleSampleDisk))
        {
            program = disk;
            textures.volume = nullptr;
        }
    }
    auto* clusterProgram = scenePass ? nullptr : program;
    auto clustersReady = [&]()
    {
        if (clusterWeight == 0.f || clusterProgram)
            return true;
        auto options = StaticShaderOptions::GalaxyClusters;
        if (!textures.volume)
            options |= StaticShaderOptions::SingleSampleDisk;
        clusterProgram = getGalaxyProgram(renderer, options);
        return clusterProgram != nullptr;
    };
    if (!clustersReady())
        return false;
    params.renderMode = 0;
    params.screenRect = rect;
    params.patternPhase = definition.patternPhase;
    params.separableDisk = model.isSeparableDisk() ? 1 : 0;
    params.clusterFractions = volume->data->clusterFractions;
    params.clusterWeight = clusterWeight;
    // The resolved stellar catalog is centered on the Sun, not the camera.
    bool resolvedStars = model.isSeparableDisk() && galaxy.getPosition().norm() < radius
                         && util::is_set(renderer.getRenderFlags(), RenderFlags::ShowStars);
    params.catalogScale = resolvedStars ? astro::lightYearsToParsecs(radius) / 1584.8932f : 0.f;
    if (resolvedStars)
        params.catalogCenter = (referencePosition / radius).cast<float>();
    params.analyticElliptical = model.isAnalytic() ? 1 : 0;
    params.cameraGalaxy = camera;
    params.eyeToGalaxy.topRows<3>() = eyeToGalaxy;
    params.volumeBounds = model.bounds();
    Eigen::Vector3f samplingSize = model.size().cast<float>();
    if (model.isSeparableDisk())
        samplingSize.y() = 44;
    params.volumeSize = samplingSize;
    params.viewport = Eigen::Vector4f(viewport[0], viewport[1], viewport[2], viewport[3]);
    params.projectionScale = Eigen::Vector2f(projection(0, 0), projection(1, 1));
    params.projectionOffset = Eigen::Vector2f(projection(0, 2), projection(1, 2));
    params.planeOrigin = planeOrigin ? 1 : 0;
    params.rayCenter = rayCenter;
    params.planeDistance = static_cast<float>(-eyeCenter.z());
    float diffuseFraction = irregular ? 1 - clusterWeight * volume->data->clusterFractions.x() : 1.f;
    params.radianceScale = static_cast<float>(radiance) * diffuseFraction;
    params.logicalPixelArea = dpi * dpi;
    params.volumeWeight = volumeWeight;
    params.pointSigma = pointSigma;
    params.pointCenter = pointCenter;
    params.pointFlux = pointFlux;
    params.pixelAngle = pixelSize;
    params.samplingGrid = samplingGrid;
    params.maxSteps = static_cast<int>(40 + 40 * std::clamp(galaxy.getDetail(), 0.0f, 1.0f));

    float rectPxW = (rect.z() - rect.x()) * 0.5f * static_cast<float>(viewport[2]);
    float rectPxH = (rect.w() - rect.y()) * 0.5f * static_cast<float>(viewport[3]);
    bool  useHalfRes
        = !halfResUnavailable && renderer.device().colorBufferHalfFloat() && !model.isAnalytic()
          && volumeWeight >= 1.0f && viewport[2] >= 64 && viewport[3] >= 64
          && (rectPxW * rectPxH) >= 128.0f * 128.0f;
    // Split views have independent scene framebuffers. Keep a bounded
    // working set, reusing the same target as the observer moves.
    gpu::TargetBinding scene;
    auto* target = &targets.front();
    if (useHalfRes)
    {
        scene = scenePass ? scenePass->target()->binding() : renderer.device().targets().current();
        // Give split views two passes to revisit a slot. On overflow, reuse
        // the smallest recent field rather than cycling through every view.
        auto retention = [this, scene](const HalfResTarget& slot)
        {
            auto age = frame - slot.lastUsed;
            bool stale = age > (slot.scene == scene ? 1 : 2 * targets.size());
            return std::pair{ stale ? 0.f : slot.area, stale ? slot.lastUsed : 0u };
        };
        // Field updates are submitted before the scene. Once referenced by
        // a composite, a field cannot be overwritten until the next frame.
        target = nullptr;
        for (auto& candidate : targets)
        {
            if (scenePass && candidate.lastUsed == frame)
                continue;
            if (candidate.scene == scene && candidate.view.galaxy == &galaxy)
            {
                target = &candidate;
                break;
            }
            if (!target || retention(candidate) < retention(*target))
                target = &candidate;
        }
        useHalfRes = target != nullptr;
        if (useHalfRes && (!fieldSampler || !fieldSampler->isValid()))
            return false;
        if (!target)
            target = &targets.front();
    }
    if (useHalfRes)
    {
        if (target->scene != scene)
        {
            // Reuse the buffers, not another view's image or motion history.
            target->view.galaxy = nullptr;
            target->previousView.galaxy = nullptr;
            target->scene = scene;
        }
        target->lastUsed = frame;
        target->area = rectPxW * rectPxH;
    }
    auto& lastView = target->view;
    HalfResView view{ &galaxy, offset, eyeToGalaxy, projection, viewport[2], viewport[3], samplingGrid,
                      pixelSize, dpi, galaxy.getDetail(), resolvedStars, renderer.usesCalibratedLighting() };
    // Ignore sub-texel drift (e.g. planetary motion) relative to the
    // integrated camera, not the last frame. Never accumulate this error.
    bool interior = model.isSeparableDisk() && distance <= radius;
    // A pixel at the nucleus spans much less than a pixel at one galaxy
    // radius when flying near the center. Rotation cannot correct parallax.
    float centerPixel = static_cast<float>(distance * pixelSize);
    if (useHalfRes && interior && lastView.galaxy == &galaxy
        && (offset - lastView.offset).norm() <= std::min(radius * 1.e-6f, .01f * centerPixel))
        view.offset = lastView.offset;
    // During motion reduce only the diffuse pass. Keep at least 180 rows
    // and avoid undersampling small projected disks and their nuclei.
    const auto& previous = target->previousView;
    bool sameGalaxy = useHalfRes && model.isSeparableDisk() && previous.galaxy == &galaxy;
    const float translationLimit = std::min(radius * .0001f, .1f * centerPixel);
    // Keep the pan border on the first move: a camera cut may be followed by a turn.
    const bool translating = interior && sameGalaxy && target->motionHold > 0
                             && (view.offset - previous.offset).norm() > translationLimit;
    // Hold motion across short gaps between camera updates. Keep the
    // angular rate independent of translation and zoom for reprojection.
    const int maxPoseInterval = interior ? 4 : 6;
    if (useHalfRes)
    {
        if (!sameGalaxy)
            target->motionHold = 0;
        else if (view.offset != previous.offset || projection.topRows<2>() != previous.projection.topRows<2>())
            target->motionHold = maxPoseInterval;
        else if (target->motionHold > 0)
            --target->motionHold;

        if (sameGalaxy && eyeToGalaxy != previous.eyeToGalaxy)
        {
            int interval = target->repeatedFrames + 1;
            target->turnSquared = (eyeToGalaxy - previous.eyeToGalaxy).squaredNorm() / (interval * interval);
            target->repeatedFrames = 0;
        }
        else if (sameGalaxy && target->turnSquared > 0.f && target->repeatedFrames + 1 < maxPoseInterval)
        {
            ++target->repeatedFrames;
        }
        else
        {
            target->repeatedFrames = 0;
            target->turnSquared = 0.f;
        }
    }
    float turnSquared = target->turnSquared;
    bool moving = sameGalaxy && (target->motionHold > 0 || turnSquared > .01f * pixelSize * pixelSize);
    int motionDivisor = 2;
    if (useHalfRes && model.isSeparableDisk() && (interior || logicalRadius >= 64.f))
    {
        int limit = std::clamp(std::min(viewport[2], viewport[3]) / 180, 2, interior ? 6 : 3);
        motionDivisor = std::clamp(static_cast<int>(std::ceil(2 * dpi)), 2, limit);
    }
    bool turning = turnSquared > 0.f;
    constexpr float zoomTolerance = .01f;
    bool stationary = sameGalaxy && view == previous;
    bool zoomingOut = sameGalaxy && pixelSize > previous.pixelSize
                      && pixelSize - previous.pixelSize <= zoomTolerance * previous.pixelSize;
    if (useHalfRes)
        target->previousView = view;
    // A small border lets a rotating observer reuse the sky without
    // resampling or accumulating errors in the stored image.
    // At extreme zoom float rotation roundoff can reach a visible fraction of a pixel.
    constexpr float minRotationPixel = 32 * std::numeric_limits<float>::epsilon();
    bool canRotate = !fisheye && model.isSeparableDisk() && pixelSize > minRotationPixel;
    // Keep a complete preview while rebuilding the full field in
    // strips. A full-screen quad overwrites every pixel without a clear.
    bool staged = motionDivisor > 2 && rect == Eigen::Vector4f(-1, -1, 1, 1);
    Eigen::Matrix3f reprojection = Eigen::Matrix3f::Identity();
    auto tryReproject = [&](bool requireFullCoverage)
    {
        Eigen::Matrix3f transform = skyProjection(lastView.projection) * lastView.eyeToGalaxy.transpose()
                                    * eyeToGalaxy * skyProjection(projection).inverse();
        if (!fitsField(transform, viewport[2] / target->divisor, viewport[3] / target->divisor, target->border))
            return false;
        // A preview used during refinement must also fit the completed field.
        if (requireFullCoverage && !fitsField(transform, viewport[2] / 2, viewport[3] / 2, viewport[3] / 24))
            return false;
        reprojection = transform;
        return true;
    };
    // Try the complete padded field before downgrading a pan to a preview.
    bool fullField = canRotate && target->divisor == 2 && target->border > 0;
    if ((moving ? fullField : staged) && lastView.galaxy == &galaxy
        && (moving || eyeToGalaxy != lastView.eyeToGalaxy))
    {
        // A tracking camera can turn by a fraction of a pixel every frame.
        // Integrate all strips at one orientation and rotate only the composite.
        auto anchor = view;
        anchor.eyeToGalaxy = lastView.eyeToGalaxy;
        // Off-axis projection stretch changes the exterior filter footprint.
        if (!interior && std::abs(pixelSize - lastView.pixelSize) <= .01f * lastView.pixelSize)
            anchor.pixelSize = lastView.pixelSize;
        bool sameCamera = anchor == lastView && planeOrigin == (target->planeDistance != 0);
        if (sameCamera && canRotate)
        {
            if (tryReproject(!fullField))
            {
                view = anchor;
                moving = false;
            }
            else if (fullField)
            {
                // Crossing the padded field must not trigger a full march.
                moving = true;
            }
        }
        else if (!canRotate)
        {
            // A small rotation's matrix distance is sqrt(2) times its angle.
            float drift = (eyeToGalaxy - lastView.eyeToGalaxy).norm();
            float limit = pixelSize * std::numbers::sqrt2_v<float> * .5f;
            if (turning && sameCamera && drift <= limit)
            {
                view = anchor;
                if (target->showingPreview)
                {
                    // Keep the preview if the remaining strips would outlive
                    // its half-pixel drift budget at the current turn rate.
                    int rows = viewport[3] / 2 - target->completedRows;
                    int futureFrames = (rows - 1) / rowsPerFrame(viewport[2] / 2);
                    moving = drift + futureFrames * std::sqrt(turnSquared) > limit;
                }
            }
            else
                moving = true;
        }
    }
    bool settling = staged && !moving && lastView.galaxy == &galaxy && target->showingPreview;
    // After a zoom, keep displaying the reprojected preview while building
    // strips at the final projection, not the preview's projection.
    bool zoomPreview = staged && !interior && canRotate && sameGalaxy && lastView.galaxy == &galaxy
                       && eyeToGalaxy == lastView.eyeToGalaxy && offset == lastView.offset
                       && projection.topRows<2>() != lastView.projection.topRows<2>();
    bool reuseZoom = false;
    if (zoomPreview && target->showingPreview && target->divisor == motionDivisor
        && (moving || stationary)
        && std::abs(pixelSize - lastView.pixelSize) <= zoomTolerance * lastView.pixelSize)
    {
        auto anchor = view;
        anchor.projection = lastView.projection;
        anchor.pixelSize = lastView.pixelSize;
        reuseZoom = anchor == lastView && tryReproject(false);
    }
    bool refine = settling && (view == lastView || reuseZoom);
    // Re-anchor only if the cached camera cannot cover both fields.
    int divisor = moving || (settling && !refine) ? motionDivisor : 2;
    int halfW = viewport[2] / divisor;
    int halfH = viewport[3] / divisor;
    bool drawPreview = staged && divisor > 2;
    // Pad zoom previews for a small increase in field of view. The pan
    // border is already reserved, but marching all of it costs extra rays.
    int border = 0;
    if (useHalfRes && canRotate)
    {
        // Beyond the parallax limit the next translation needs fresh rays.
        // Keep just the bilinear filter taps around the moving preview.
        if (drawPreview && translating)
            border = 1;
        else if (interior || (staged && !drawPreview))
            border = halfH / 12;
        else if (zoomPreview && zoomingOut)
            border = std::min(halfH / 12, static_cast<int>(.5f * zoomTolerance * std::max(halfW, halfH)) + 1);
        else if (lastView.galaxy == &galaxy && offset == lastView.offset && projection == lastView.projection
                 && (target->border > 0 || eyeToGalaxy != lastView.eyeToGalaxy))
            border = halfH / 12;
    }
    int fieldW = halfW + 2 * border;
    int fieldH = halfH + 2 * border;
    if (useHalfRes)
    {
        if (!refine)
            target->completedRows = 0;
        // Size both surfaces up front so the first pan doesn't resize the field.
        auto reserve = [&](std::unique_ptr<FramebufferObject>& buffer, int scale)
        {
            int padding = staged && canRotate ? 2 * (viewport[3] / scale / 12) : 2 * border;
            auto width = static_cast<unsigned int>(viewport[2] / scale + padding);
            auto height = static_cast<unsigned int>(viewport[3] / scale + padding);
            if (buffer && buffer->width() >= width && buffer->height() >= height)
                return true;
            if (buffer)
            {
                width = std::max(width, buffer->width());
                height = std::max(height, buffer->height());
            }
            lastView.galaxy = nullptr;
            refine = false;
            reuseZoom = false;
            buffer = renderer.device().createRenderTarget(width, height, FramebufferObject::Attachment::Color, 1, true);
            return buffer && buffer->isValid();
        };
        if (!reserve(target->field, staged ? 2 : divisor)
            || (staged && !reserve(target->preview, motionDivisor)))
        {
            halfResUnavailable = true;
            useHalfRes = false;
        }
    }
    bool sameScale = useHalfRes && target->divisor == divisor && target->showingPreview == drawPreview;
    bool reuse = sameScale && (view == lastView || reuseZoom);
    // Perspective stretch changes the filter footprint even for pure rotation.
    // Bound the change relative to the original integration, not the last pan.
    if (!reuse && !settling && sameScale && border > 0 && (interior ? target->border > 0 : target->border == border)
        && lastView.galaxy == &galaxy
        && std::abs(pixelSize - lastView.pixelSize) <= (moving && interior ? .03f : .01f) * lastView.pixelSize)
    {
        auto reprojected = view;
        reprojected.eyeToGalaxy = lastView.eyeToGalaxy;
        reprojected.pixelSize = lastView.pixelSize;
        if (interior && (moving || projection.topRows<2>() == lastView.projection.topRows<2>()))
        {
            reprojected.projection = lastView.projection;
            if (moving && (offset - lastView.offset).norm() <= translationLimit)
                reprojected.offset = lastView.offset;
        }
        reuse = reprojected == lastView && tryReproject(false);
    }

    float fieldScale = 1.f;
    float filterWidth = filterScale / (angularPixels * axes.minCoeff() * samplingGrid);
    bool refineAtAnchor = refine && !reuseZoom;
    float pixelWidth = (refineAtAnchor ? target->filterWidth : filterWidth) * (useHalfRes ? divisor : 1);
    if (model.isSeparableDisk())
    {
        // A sech^2(z/2h) layer has sigma = pi*h/sqrt(3). Keep at least
        // half a sample of vertical dispersion; the shader renormalizes it.
        float minHeight = .276f * pixelWidth * std::sqrt(std::max(0.f, 1.f - viewDirection.y() * viewDirection.y()));
        params.diskScaleHeights = model.diskScaleHeights().cwiseMax(minHeight);
    }
    if (!reuse && (model.isAnalytic() || model.isSeparableDisk()))
    {
        engine::GalaxyLightModel::Components sigma, coeff;
        model.filteredSpheroid(pixelWidth, sigma, coeff);
        // Keep the normalized central column of compact bulges in FP16 range.
        float peak = 0;
        for (std::size_t i = 0; i < sigma.size(); ++i)
            peak += 2.506628f * coeff[i] * sigma[i];
        fieldScale = 1.f / std::max(1.f, peak / 16384.f);
        params.spheroidSigma[0] = Eigen::Map<const Eigen::Vector4f>(sigma.data());
        params.spheroidSigma[1] = Eigen::Map<const Eigen::Vector4f>(sigma.data() + 4);
        params.spheroidCoefficients[0] = Eigen::Map<const Eigen::Vector4f>(coeff.data());
        params.spheroidCoefficients[1] = Eigen::Map<const Eigen::Vector4f>(coeff.data() + 4);
    }
    const gpu::RenderTarget* cachedField = nullptr;
    auto* composite = useHalfRes ? getGalaxyProgram(renderer, StaticShaderOptions::GalaxyComposite) : nullptr;
    gpu::RenderPipeline* compositePipeline = nullptr;
    if (useHalfRes)
    {
        if (scenePass)
        {
            compositePipeline = getPipeline(composite ? *composite : *program, quad, scenePass->targetLayout(),
                                            { Renderer::Blend::Additive });
            if (!compositePipeline)
                return false;
        }
        // Cache linear light in units of the central pixel's solid angle.
        // Exposure, display gain and metering all apply at composition.
        float solidAngle = 4.f / (viewport[2] * static_cast<float>(viewport[3]) * std::abs(projection(0, 0) * projection(1, 1)));
        if ((reuse || refineAtAnchor) && clusterWeight != target->clusterWeight)
        {
            clusterWeight = target->clusterWeight;
            params.clusterWeight = clusterWeight;
        }
        if (!reuse)
        {
            auto& field = *(drawPreview ? target->preview : target->field);
            const bool scissorEnabled = !scenePass && gpu::scissorEnabled();
            if (scissorEnabled)
                gpu::setScissorEnabled(false);
            int row = refine ? target->completedRows : 0;
            if (refineAtAnchor)
            {
                // Distant disks start their rays on a camera-dependent plane.
                // Keep the plane and filter fixed across all strips too.
                params.eyeToGalaxy.topRows<3>() = view.eyeToGalaxy;
                params.rayCenter = target->rayCenter;
                params.planeDistance = target->planeDistance;
            }
            else if (!refine)
            {
                // A fresh draw uses the live camera even if we found a usable
                // anchor before changing resolution or allocating a surface.
                view = target->previousView;
                reprojection.setIdentity();
            }
            int rows = refine ? std::min(fieldH - row, rowsPerFrame(fieldW)) : fieldH;
            gpu::RenderPassEncoder* fieldPass = nullptr;
            gpu::RenderPipeline* fieldPipeline = nullptr;
            if (scenePass)
            {
                fieldPipeline = getPipeline(*program, quad, field.layout(), {});
                if (!fieldPipeline)
                    return false;
                if (!encoder)
                    encoder = renderer.createCommandEncoder();
                gpu::PassLoad load;
                if (!staged)
                    load.clear = gpu::Attachment::Color;
                fieldPass = encoder ? encoder->beginRenderPass({ field, load }) : nullptr;
                if (!fieldPass || !fieldPass->setRenderRegion(0, row, fieldW, rows))
                {
                    if (fieldPass)
                        static_cast<void>(fieldPass->end());
                    return false;
                }
            }
            else
            {
                field.binding().bindForDrawing();
                renderer.device().targets().setViewport(0, row, fieldW, rows);
                renderer.setPipelineState({});
                if (!staged)
                    renderer.device().targets().clearAttachments(gpu::Attachment::Color);
            }

            float areaRatio = static_cast<float>(halfW * halfH)
                              / static_cast<float>(viewport[2] * viewport[3]);
            params.viewport = Eigen::Vector4f(border, border, halfW, halfH);
            params.renderMode = 4;
            params.radianceScale = fieldScale / solidAngle;
            params.logicalPixelArea = areaRatio;
            params.pixelAngle = view.pixelSize * (static_cast<float>(viewport[2]) / static_cast<float>(halfW));
            // Cover the border even when the galaxy is clipped by the current viewport.
            if (border > 0)
            {
                Eigen::Vector4f fieldRect = rect;
                for (int i = 0; i < 4; ++i)
                    if (std::abs(rect[i]) < 1)
                        fieldRect[i] *= i % 2 ? static_cast<float>(halfH) / fieldH
                                              : static_cast<float>(halfW) / fieldW;
                params.screenRect = fieldRect;
            }
            bool drawn = draw(*program, quad, textures, 1, fieldPass, fieldPipeline);
            if (fieldPass)
                drawn = fieldPass->end() && drawn;
            if (border > 0)
                params.screenRect = rect;
            if (!scenePass)
            {
                scene.bindForDrawing();
                if (scissorEnabled)
                    gpu::setScissorEnabled(true);
                renderer.device().targets().setViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
                renderer.setPipelineState(state);
            }
            if (!drawn)
            {
                lastView.galaxy = nullptr;
                target->completedRows = 0;
                return false;
            }
            if (row + rows < fieldH)
            {
                target->completedRows = row + rows;
                if (reuseZoom && clusterWeight != target->clusterWeight)
                {
                    clusterWeight = target->clusterWeight;
                    params.clusterWeight = clusterWeight;
                }
            }
            else
            {
                if (!refineAtAnchor)
                {
                    reprojection.setIdentity();
                    target->rayCenter = rayCenter;
                    target->planeDistance = planeOrigin ? static_cast<float>(-eyeCenter.z()) : 0.f;
                    target->filterWidth = filterWidth;
                }
                lastView = view;
                target->divisor = divisor;
                target->showingPreview = drawPreview;
                target->border = border;
                target->fieldScale = fieldScale;
                target->clusterWeight = clusterWeight;
            }
        }
        // Composite only the last complete field, even while drawing new strips.
        int cachedW = viewport[2] / target->divisor;
        int cachedH = viewport[3] / target->divisor;
        int padding = 2 * target->border;
        const auto& cached = target->showingPreview ? target->preview : target->field;
        float halfResWidth = static_cast<float>(cached->width());
        float halfResHeight = static_cast<float>(cached->height());
        cachedField = cached.get();
        params.renderMode = 3;
        params.reprojection.topRows<3>() = reprojection;
        params.halfResBorder = Eigen::Vector2f(static_cast<float>(target->border) / halfResWidth,
                                              static_cast<float>(target->border) / halfResHeight);
        params.radianceScale = static_cast<float>(radiance) * diffuseFraction * solidAngle / target->fieldScale;
        params.viewport = Eigen::Vector4f(viewport[0], viewport[1], viewport[2], viewport[3]);
        params.halfResUvScale = Eigen::Vector2f(
            static_cast<float>(cachedW) / halfResWidth,
            static_cast<float>(cachedH) / halfResHeight);
        params.halfResUvMax = Eigen::Vector2f(
            (cachedW + padding - 0.5f) / halfResWidth,
            (cachedH + padding - 0.5f) / halfResHeight);
        params.logicalPixelArea = dpi * dpi;
        params.pixelAngle = pixelSize;
    }
    // A reprojected field can retain the anchor's nonzero cluster weight.
    if (!clustersReady())
        return false;
    renderer.clearSceneIfNeeded();
    auto sceneTextures = composite ? Textures{} : textures;
    sceneTextures.field = cachedField;
    if (!draw(composite ? *composite : *program, quad, sceneTextures, 1, nullptr, compositePipeline))
        return false;

    if (clusterWeight > 0.0f)
    {
        if (refine)
            params.eyeToGalaxy.topRows<3>() = eyeToGalaxy;
        Eigen::Matrix3f galaxyToEye = eyeToWorld.transpose() * worldToGalaxy.transpose() * axes.asDiagonal();
        if (irregular)
            params.radianceScale = static_cast<float>(radiance * axes.prod());
        else if (useHalfRes)
            params.radianceScale = static_cast<float>(radiance);
        params.renderMode = 2;
        params.galaxyToEye.topRows<3>() = galaxyToEye;
        params.eyeCenter = eyeCenter.cast<float>();
        params.projectionMatrix = projection;
        volume->prepareClusters(renderer.device(), quadBuffer);
        draw(*clusterProgram, volume->clusterQuad, textures, static_cast<int>(volume->data->clusters.size()));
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

void
GalaxyVolumeRenderer::flush()
{
    ++frame;
    if (!points.empty())
    {
        if (auto* program = getGalaxyProgram(renderer, scenePass ? StaticShaderOptions::GalaxyPoints : StaticShaderOptions::None))
            drawPoints(*program);
        points.clear();
    }
    scenePass = nullptr;
    if (encoder)
    {
        static_cast<void>(renderer.device().submit(encoder->finish()));
        encoder.reset();
    }
}

void
GalaxyVolumeRenderer::drawPoints(CelestiaGLProgram& program)
{
    if (!pointBuffer)
    {
        pointBuffer = renderer.device().createBuffer(gpu::Buffer::Type::Vertex);
        pointQuad = renderer.device().createVertexObject(gpu::VertexObject::Primitive::TriangleStrip);
        pointQuad.addVertexBuffer(
                     quadBuffer,
                     CelestiaGLProgram::VertexCoordAttributeIndex,
                     2,
                     gpu::VertexObject::DataType::Float,
                     false)
            .setCount(4);
        constexpr int stride = sizeof(std::array<float, 9>);
        pointQuad.addInstanceBuffer(
            pointBuffer,
            1,
            4,
            gpu::VertexObject::DataType::Float,
            false,
            stride,
            0);
        pointQuad.addInstanceBuffer(
            pointBuffer,
            2,
            2,
            gpu::VertexObject::DataType::Float,
            false,
            stride,
            4 * sizeof(float));
        pointQuad.addInstanceBuffer(
            pointBuffer,
            3,
            3,
            gpu::VertexObject::DataType::Float,
            false,
            stride,
            6 * sizeof(float));
    }
    pointBuffer->setData(std::as_bytes(std::span{ points }), gpu::Buffer::Usage::Stream);
    preparePoints(1.2f * std::max(1.0f, renderer.getScaleFactor()));
    params.renderMode = 1;
    draw(program, pointQuad, { noiseTexture.get(), dummy2DTexture.get() }, static_cast<int>(points.size()));
}

bool
GalaxyVolumeRenderer::prepareResources(const engine::GalaxyLightModel* resolved)
{
    auto& device = renderer.device();
    // Reserve the field, scene and cluster draws plus the pending point batch
    // before removing a galaxy from the sprite list.
    const auto lastDraw = drawIndex + (resolved ? 2 : 0) + !points.empty();
    const auto page = lastDraw / DrawsPerBuffer;
    if (scenePass && page == uniforms.size())
        uniforms.push_back(device.createBuffer(gpu::Buffer::Type::Uniform, DrawsPerBuffer * uniformStride,
                                               gpu::Buffer::Usage::Stream));
    else if (uniforms.empty())
        uniforms.push_back(device.createBuffer(gpu::Buffer::Type::Uniform));
    if (!uniforms[page])
        return false;

    gpu::Sampler noise;
    noise.mipFilter = gpu::Sampler::MipFilter::None;
    if (!dummy2DTexture)
    {
        noiseSampler = device.createSampler(noise);
        constexpr std::array<std::uint8_t, 4> zero{};
        auto sampler = noise;
        sampler.wrapS = sampler.wrapT = gpu::Sampler::AddressMode::EdgeClamp;
        fieldSampler = device.createSampler(sampler);
        dummy2DTexture = device.createSampledTexture(gpu::SampledTexture::Type::Image2D, sampler);
        dummy2DTexture->uploadRGBA8(1, 1, zero);
        finishUpload(device, *dummy2DTexture);
        lightSampler = device.createSampler(lightSampling(device));
    }
    if (!lightSampler || !lightSampler->isValid() || !noiseSampler || !noiseSampler->isValid())
        return false;
    if (resolved && resolved->isSeparableDisk() && !noiseReady)
    {
        if (noiseFailed)
            return false;
        auto dustTexture = device.createSampledTexture(gpu::SampledTexture::Type::Volume, noise);
        uploadTileableDustNoise(*dustTexture);
        finishUpload(device, *dustTexture);
        // Keep the placeholder for non-disk draws if the full upload failed.
        if (!dustTexture->isSampleable())
        {
            noiseFailed = true;
            return false;
        }
        noiseTexture = std::move(dustTexture);
        noiseReady = true;
    }
    else if (!noiseTexture)
    {
        // The general shader needs a valid binding even when it never samples dust.
        constexpr std::uint8_t zero{};
        noiseTexture = device.createSampledTexture(gpu::SampledTexture::Type::Volume, noise);
        noiseTexture->uploadR8Volume(1, 1, 1, std::span{ &zero, 1 });
        finishUpload(device, *noiseTexture);
    }
    return noiseTexture && noiseTexture->isSampleable() && dummy2DTexture->isSampleable();
}

void
GalaxyVolumeRenderer::preparePoints(float sigma)
{
    Renderer::PipelineState state;
    state.blend = Renderer::Blend::Additive;
    if (!scenePass)
        renderer.setPipelineState(state);
    std::array<int, 4> viewport;
    renderer.getViewport(viewport);
    params.viewport = Eigen::Vector4f(viewport[0], viewport[1], viewport[2], viewport[3]);
    const auto& projection = renderer.getProjectionMatrix();
    params.projectionScale = Eigen::Vector2f(projection(0, 0), projection(1, 1));
    params.projectionOffset = Eigen::Vector2f(projection(0, 2), projection(1, 2));
    params.volumeWeight = 0;
    params.pointSigma = sigma;
}

gpu::RenderPipeline*
GalaxyVolumeRenderer::getPipeline(CelestiaGLProgram& program, gpu::VertexObject& vertices,
                                  gpu::RenderTarget::Layout target, gpu::PipelineState state)
{
    const auto layout = vertices.layout();
    const bool transparent = renderer.getTransparentBackground();
    const auto& shader = program.shaderProgram();
    for (const auto& pipeline : pipelines)
        if (&pipeline->program == &shader && pipeline->state == state && pipeline->target == target
            && pipeline->transparentBackground == transparent && pipeline->accepts(layout))
            return pipeline.get();
    auto pipeline = renderer.device().createRenderPipeline({ shader, layout, target, state, transparent });
    if (!pipeline)
        return nullptr;
    return pipelines.emplace_back(std::move(pipeline)).get();
}

bool
GalaxyVolumeRenderer::draw(CelestiaGLProgram& program, gpu::VertexObject& vertices, const Textures& textures,
                           int instances, gpu::RenderPassEncoder* fieldPass, gpu::RenderPipeline* pipeline)
{
    const auto uniformOffset = (drawIndex % DrawsPerBuffer) * uniformStride;
    auto& uniform = *uniforms[drawIndex / DrawsPerBuffer];
    // Release each borrowed pass before the next framebuffer or viewport change.
    auto* pass = fieldPass ? fieldPass : scenePass;
    if (!pass)
    {
        if (!encoder)
            encoder = renderer.createCommandEncoder();
        pass = encoder ? encoder->beginCurrentRenderPass() : nullptr;
    }
    if (!pass)
        return false;

    if (!pipeline)
    {
        const auto state = scenePass ? Renderer::PipelineState{ Renderer::Blend::Additive } : renderer.getPipelineState();
        pipeline = getPipeline(program, vertices, pass->targetLayout(), state);
    }
    bool drawn = false;
    if (pipeline && program.bindPipeline(*pass, *pipeline))
    {
        params.cameraExposure = renderer.getEffectiveCameraExposure();
        const auto bytes = std::as_bytes(std::span{ &params, 1 });
        if (scenePass)
        {
            params.targetHeight = static_cast<float>(pass->target()->height());
            uniform.setSubData(uniformOffset, bytes);
            ++drawIndex;
        }
        else
        {
            uniform.setData(bytes, gpu::Buffer::Usage::Stream);
        }
        if (pass->setUniformBuffer(GalaxyVolumeParams::Slot, uniform, uniformOffset)
            && (!textures.volume || pass->setTexture(0, *textures.volume, *lightSampler))
            && (textures.field ? pass->setColorTexture(1, *textures.field, *fieldSampler)
                               : pass->setTexture(1, *textures.surface, *lightSampler))
            && (!textures.surface || pass->setTexture(2, *noiseTexture, *noiseSampler)))
            drawn = pass->draw(vertices, instances);
    }
    if (!scenePass)
        drawn = pass->end() && drawn;
    return drawn;
}

} // namespace celestia::render
