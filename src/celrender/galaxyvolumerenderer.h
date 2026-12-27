// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#pragma once

#include <Eigen/Core>
#include <array>
#include <celengine/galaxylight.h>
#include <celengine/framebuffer.h>
#include <celrender/commandencoder.h>
#include <celrender/pipeline.h>
#include <celrender/sampledtexture.h>
#include <celrender/vertexobject.h>
#include <map>
#include <memory>
#include <vector>

class CelestiaGLProgram;
class Galaxy;
enum class GalaxyType;
class Renderer;

namespace celestia::engine { class ResourceSystem; }

namespace celestia::render
{

struct alignas(16) GalaxyVolumeParams
{
    static constexpr unsigned int Slot = 3;
    // std140 mat3 columns occupy four floats each.
    using Matrix = Eigen::Matrix<float, 4, 3, Eigen::DontAlign>;
    // Initialize unused modes and matrix padding as well as active coefficients.
    Eigen::Matrix<float, 4, 4, Eigen::DontAlign> projectionMatrix = Eigen::Matrix4f::Zero();
    Matrix eyeToGalaxy = Matrix::Zero();
    Matrix galaxyToEye = Matrix::Zero();
    Matrix reprojection = Matrix::Zero();
    Eigen::Vector4f screenRect = Eigen::Vector4f::Zero();
    Eigen::Vector4f viewport = Eigen::Vector4f::Zero();
    Eigen::Vector4f spheroidSigma[2]{ Eigen::Vector4f::Zero(), Eigen::Vector4f::Zero() };
    Eigen::Vector4f spheroidCoefficients[2]{ Eigen::Vector4f::Zero(), Eigen::Vector4f::Zero() };
    Eigen::Vector3f diskScaleHeights = Eigen::Vector3f::Zero();
    float patternPhase;
    Eigen::Vector3f volumeBounds = Eigen::Vector3f::Zero();
    float pixelAngle;
    Eigen::Vector3f volumeSize = Eigen::Vector3f::Zero();
    float logicalPixelArea;
    Eigen::Vector3f eyeCenter = Eigen::Vector3f::Zero();
    float radianceScale;
    Eigen::Vector3f catalogCenter = Eigen::Vector3f::Zero();
    float catalogScale;
    Eigen::Vector3f cameraGalaxy = Eigen::Vector3f::Zero();
    float planeDistance;
    Eigen::Vector3f pointFlux = Eigen::Vector3f::Zero();
    float pointSigma;
    Eigen::Vector2f projectionScale = Eigen::Vector2f::Zero();
    Eigen::Vector2f projectionOffset = Eigen::Vector2f::Zero();
    Eigen::Vector2f rayCenter = Eigen::Vector2f::Zero();
    Eigen::Vector2f pointCenter = Eigen::Vector2f::Zero();
    Eigen::Vector2f clusterFractions = Eigen::Vector2f::Zero();
    Eigen::Vector2f halfResUvScale = Eigen::Vector2f::Zero();
    Eigen::Vector2f halfResUvMax = Eigen::Vector2f::Zero();
    Eigen::Vector2f halfResBorder = Eigen::Vector2f::Zero();
    float volumeWeight, clusterWeight, cameraExposure;
    int renderMode, samplingGrid, maxSteps, planeOrigin, separableDisk, analyticElliptical;
    float targetHeight;
    int padding[2];
};

static_assert(sizeof(GalaxyVolumeParams) == 528);

class GalaxyVolumeRenderer
{
    struct Volume;

public:
    explicit GalaxyVolumeRenderer(Renderer &);
    ~GalaxyVolumeRenderer();

    enum class Detail { Point, Prewarm, Resolved };
    Volume* request(const Galaxy&, engine::ResourceSystem&, Detail = Detail::Resolved);
    void begin(gpu::RenderPassEncoder*);
    bool render(const Galaxy& galaxy, const Eigen::Vector3f& offset, const Eigen::Matrix4f& projection, float pixelSize, float legacyBrightness, engine::ResourceSystem& system);
    void purgeStale(const engine::ResourceSystem&);
    void flush();

private:
    struct Textures
    {
        const gpu::SampledTexture* volume{};
        const gpu::SampledTexture* surface{};
        const gpu::RenderTarget* field{};
    };

    bool prepareResources(const engine::GalaxyLightModel* resolved);
    void preparePoints(float sigma);
    void drawPoints(CelestiaGLProgram&);
    gpu::RenderPipeline* getPipeline(CelestiaGLProgram&, gpu::VertexObject&, gpu::RenderTarget::Layout,
                                     gpu::PipelineState);
    bool draw(CelestiaGLProgram&, gpu::VertexObject&, const Textures&, int instances = 1,
              gpu::RenderPassEncoder* fieldPass = nullptr, gpu::RenderPipeline* pipeline = nullptr);

    GalaxyVolumeParams params{};
    static constexpr std::size_t DrawsPerBuffer = 32;
    std::vector<gpu::Buffer::SharedPtr> uniforms;
    gpu::RenderPassEncoder* scenePass{};
    std::size_t uniformStride{}, drawIndex{};
    std::unique_ptr<gpu::CommandEncoder> encoder;
    std::vector<std::unique_ptr<gpu::RenderPipeline>> pipelines;

    struct HalfResView
    {
        const Galaxy* galaxy;
        Eigen::Vector3f offset;
        Eigen::Matrix3f eyeToGalaxy;
        Eigen::Matrix4f projection;
        int width, height, samplingGrid;
        float pixelSize, dpi, detail;
        bool resolvedStars, calibrated;
        bool operator==(const HalfResView&) const = default;
    };

    Renderer                                                      &renderer;
    gpu::VertexObject                                               quad;
    gpu::VertexObject                                               pointQuad;
    gpu::Buffer::SharedPtr                                          quadBuffer;
    gpu::Buffer::SharedPtr                                          pointBuffer;
    std::vector<std::array<float, 9>>                              points;
    using VolumeKey = std::pair<GalaxyType, engine::GalaxyProfile>;
    std::map<VolumeKey, std::unique_ptr<Volume>>                    volumes;
    std::size_t                                                    frame{ 1 };
    std::unique_ptr<gpu::SampledTexture>                            noiseTexture;
    bool                                                           noiseReady{}, noiseFailed{};
    std::unique_ptr<gpu::SampledTexture>                            dummy2DTexture;
    std::unique_ptr<gpu::SamplerState>                              lightSampler;
    std::unique_ptr<gpu::SamplerState>                              noiseSampler;
    std::unique_ptr<gpu::SamplerState>                              fieldSampler;
    struct HalfResTarget
    {
        std::unique_ptr<FramebufferObject> field, preview;
        int border{};
        HalfResView view{};
        HalfResView previousView{};
        int repeatedFrames{}, motionHold{};
        float turnSquared{};
        int divisor{ 2 };
        bool showingPreview{};
        int completedRows{};
        Eigen::Vector2f rayCenter{};
        float planeDistance{}, filterWidth{};
        float fieldScale{}, clusterWeight{}, area{};
        gpu::TargetBinding scene;
        std::size_t lastUsed{};
    };
    std::array<HalfResTarget, 4> targets{};
    bool                                                           halfResUnavailable{ false };
};

} // namespace celestia::render
