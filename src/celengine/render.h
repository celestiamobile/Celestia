// render.h
//
// Copyright (C) 2001-2008, Celestia Development Team
// Contact: Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstddef>
#include <list>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <Eigen/Core>

#include <celengine/body.h>
#include <celengine/depthpartition.h>
#include <celengine/eclipse.h>
#include <celengine/lightenv.h>
#include <celengine/marker.h>
#include <celengine/meshmanager.h>
#include <celengine/multiscattering.h>
#include <celengine/universe.h>
#include <celengine/selection.h>
#include <celengine/shadermanager.h>
#include <celengine/starcolors.h>
#include <celengine/projectionmode.h>
#include <celengine/rendcontext.h>
#include <celengine/renderlistentry.h>
#include <celengine/texmanager.h>
#include <celengine/textlayout.h>
#include <celimage/pixelformat.h>
#include <celrender/device.h>
#include <celrender/pipelinestate.h>
#include <celrender/rendererfwd.h>
#include "framebuffer.h"
#include "rendercolors.h"
#include "renderflags.h"

class RendererWatcher;
class Galaxy;
class FrameTree;
class LODSphereMesh;
enum class SurfaceDraw;
class ReferenceMark;
class CurvePlot;
class CurvePlotVertexBuffer;
class PointStarVertexBuffer;
namespace celestia::render { class PsfStarVertexBuffer; class StarPipelineOwner; }
namespace celestia::engine { class ResourceSystem; }
namespace celestia::engine { class ScatteringCache; }
namespace celestia::engine { class TerrainRenderer; }
namespace celestia::engine { class TerrainMeshShadows; }
namespace celestia::engine { class SurfacePsf; }
namespace celestia::engine { struct MarkerBatch; }
namespace celestia::engine { struct MeshResources; }
namespace celestia::engine { struct AnnotationText; }
namespace celestia::engine { struct OverlayRenderer; }
namespace celestia::engine { struct AnnotationTextParams; }
class Observer;
class RenderGeometry;
struct Surface;
struct RenderInfo;
class Texture;
namespace celestia::font { class Provider; }

namespace celestia
{
class Rect;

namespace gpu
{
class DataTexture;
class VertexObject;
}

namespace math
{
class Frustum;
class InfiniteFrustum;
}

namespace ttf
{
class FontCache;
class TextureFont;
}
}

struct Matrices
{
    const Eigen::Matrix4f *projection;
    const Eigen::Matrix4f *modelview;
};


struct LightSource
{
    Eigen::Vector3d position;
    Color color;
    float luminosity;
    float radius;
};


struct SecondaryIlluminator
{
    const Body*     body;
    Color           color;
    float           lunarLambert;
    float           illuminationScale{ 1.0f };
    Eigen::Vector3d position_v;       // viewer relative position
    float           radius;           // radius in km
    float           reflectedIrradiance;  // albedo times total irradiance from direct sources
};


enum class RenderMode
{
    Fill = 0,
    Line = 1
};

class Renderer
{
 public:
    Renderer();
    ~Renderer();

    using PipelineState = celestia::gpu::PipelineState;
    using Blend = celestia::gpu::Blend;

    struct DetailOptions
    {
        unsigned int orbitPathSamplePoints{ 100 };
        unsigned int atmosphereSegmentCount{ 3 };
        unsigned int cloudSegmentCount{ 2 };
        float atmosphereExtinctionThreshold{ 0.000125f };
        unsigned int shadowTextureSize{ 256 };
        unsigned int eclipseTextureSize{ 128 };
        double orbitWindowEnd{ 0.5 };
        double orbitPeriodsShown{ 1.0 };
        double linearFadeFraction{ 0.0 };

        float renderAsterismsFadeStartDist{ 600.0f };
        float renderAsterismsFadeEndDist{ 6.52e4f };
        float renderBoundariesFadeStartDist{ 6.0f };
        float renderBoundariesFadeEndDist{ 20.0f };
        float labelConstellationsFadeStartDist{ 6.0f };
        float labelConstellationsFadeEndDist{ 20.0f };
        bool useMesaPackInvert{ true };
    };

    bool init(int, int, const DetailOptions&, celestia::engine::TextureResolution,
              std::shared_ptr<celestia::engine::GeometryManager>,
              std::shared_ptr<const celestia::engine::TexturePaths>,
              std::shared_ptr<celestia::engine::ResourceSystem>);
    bool setDevice(std::shared_ptr<celestia::gpu::Device>);
    celestia::gpu::Device& device() const { return *deviceHandle(); }
    std::unique_ptr<celestia::gpu::CommandEncoder> createCommandEncoder()
    {
        return device().createCommandEncoder(m_pipelineState, transparentBackground);
    }
    void shutdown() {};
    void resize(int, int);
    float getAspectRatio() const;

    void setFaintestAM45deg(float);
    float getFaintestAM45deg() const;
    // Requires an alpha-capable output target. May be changed between frames.
    void setTransparentBackground(bool);
    bool getTransparentBackground() const;
    void setRTL(bool);
    bool isRTL() const;

    bool supportsWireframe() const;
    void setRenderMode(RenderMode);
    void autoMag(float& faintestMag, float zoom);
    void renderScene(const Observer&,
                     const Universe&,
                     float faintestVisible,
                     const Selection& sel,
                     celestia::gpu::RenderPassEncoder* pass = nullptr);
    // Draw after scene display mapping, using retained scene depth.
    void renderAnnotations(const FramebufferObject* sceneDepth = nullptr,
                           celestia::gpu::RenderPassEncoder* pass = nullptr, int x = 0, int top = 0);
    void renderSelectionPointer(celestia::gpu::RenderPassEncoder&);
    bool annotationsRequireDepth() const;
    bool annotationsWriteDepth() const;
    bool canSampleAnnotationDepth() const;
    CelestiaGLProgram* annotationTextShader() const { return m_annotationTextShader; }
    void drawAnnotationText(celestia::gpu::VertexObject&, int, Texture&, celestia::engine::AnnotationTextParams&) const;
    void discardAnnotations();
    void beginOverlay(FramebufferObject&);
    celestia::engine::OverlayRenderer* overlayRenderer() const { return m_overlayRenderer.get(); }
    bool endOverlay();

    bool getInfo(std::map<std::string, std::string>& info) const;

    RenderFlags getRenderFlags() const;
    bool isVisibleBody(const Body&) const;
    void resolveSurfaceTextures(RenderInfo&, const Surface&, bool mesh) const;
    void setRenderFlags(RenderFlags);
    AdditionalRenderFlags getAdditionalRenderFlags() const { return additionalRenderFlags; }
    bool showTerrainMesh() const { return celestia::util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrainMesh); }
    void setAdditionalRenderFlags(AdditionalRenderFlags);
    const Surface* displayedBodySurface(const Body&) const;
    RenderLabels getLabelMode() const;
    void setLabelMode(RenderLabels);
    std::shared_ptr<celestia::engine::ProjectionMode> getProjectionMode() const;
    void setProjectionMode(std::shared_ptr<celestia::engine::ProjectionMode>);
    float getAmbientLightLevel() const;
    void setAmbientLightLevel(float);
    float getTintSaturation() const;
    void setTintSaturation(float);
    float getMinimumOrbitSize() const;
    void setMinimumOrbitSize(float);
    float getMinimumFeatureSize() const;
    void setMinimumFeatureSize(float);
    float getDistanceLimit() const;
    void setDistanceLimit(float);
    BodyClassification getOrbitMask() const;
    void setOrbitMask(BodyClassification);
    int getScreenDpi() const;
    void setScreenDpi(int);
    float getTextScaleFactor() const;
    void setTextScaleFactor(float);

    // Register before loading fonts; existing font sessions retain their provider.
    void setFontProvider(std::shared_ptr<celestia::font::Provider> value) { fontProvider = std::move(value); }
    const std::shared_ptr<celestia::font::Provider>& getFontProvider() const { return fontProvider; }

    float getScaleFactor() const;
    float getLogicalPixelAngularWidth() const
    {
        return pixelSize * static_cast<float>(screenDpi) / 96.0f;
    }
    float getPointWidth() const;
    float getPointHeight() const;
    int getViewportHeight() const { return viewportHeight; }

    // GL wrappers
    void getViewport(int* x, int* y, int* w, int* h) const;
    void getViewport(std::span<int, 4> viewport) const;
    void setViewport(int x, int y, int w, int h);
    void setViewport(std::span<const int, 4> viewport);
    void setScissor(int x, int y, int w, int h);
    void removeScissor();

    void enableMSAA() noexcept;
    void disableMSAA() noexcept;
    bool isMSAAEnabled() const noexcept;

    void setPipelineState(const PipelineState &ps) noexcept;
    PipelineState getPipelineState() const noexcept { return m_pipelineState.current(); }
    void bindPipeline(const CelestiaGLProgram&, const celestia::gpu::VertexObject&,
                      const FramebufferObject&, const PipelineState& = {});
    celestia::gpu::PassLoad scenePassLoad(bool meterScene) const;
    void clearSceneIfNeeded();
    // True only while the scene pass owns stencil bit 0 of this draw target.
    void setRingStencilEnabled(bool enabled);
    bool isRingStencilEnabled() const { return ringStencilEnabled; }
    void setMeteringScene(bool enabled) { m_meteringScene = enabled; }
    bool isMeteringScene() const { return m_meteringScene; }

    celestia::engine::PixelFormat getPreferredCaptureFormat() const noexcept;
    void setCaptureTarget(const FramebufferObject* target) { m_captureTarget = target; }

    void drawRectangle(const celestia::Rect& r,
                       const Eigen::Matrix4f& p,
                       const Eigen::Matrix4f& m = Eigen::Matrix4f::Identity()) const;
    void setRenderRegion(int x, int y, int width, int height, bool withScissor = true);

    ColorTableType getStarColorTable() const;
    void setStarColorTable(ColorTableType);
    void setSolarSystemMaxDistance(float);
    void setShadowMapSize(unsigned);
    void setAtmosphereSegmentCount(unsigned int) noexcept;
    unsigned int getAtmosphereSegmentCount() const noexcept;
    void setCloudSegmentCount(unsigned int) noexcept;
    unsigned int getCloudSegmentCount() const noexcept;
    float getAtmosphereExtinctionThreshold() const noexcept;
    float getAtmosphereShellHeight(float scaleHeight) const noexcept;
    float getAtmosphereShellHeight(const Atmosphere&) const noexcept;
    const celestia::gpu::DataTexture* setupScattering(ShaderProperties&, const Atmosphere&, float radius, bool terrainView = false);

    bool captureFrame(int, int, int, int, celestia::engine::PixelFormat format, std::byte*) const;

    void renderMarker(celestia::engine::MarkerSymbol symbol,
                      float size,
                      const Color &color,
                      const Matrices &m);

    using DynamicModelId = std::uint64_t;

    struct DynamicModel
    {
        celestia::engine::GeometryHandle geometry{ celestia::engine::GeometryHandle::Invalid };
        UniversalCoord position;
        Eigen::Quaterniond orientation{ Eigen::Quaterniond::Identity() };
        float radius{ 1.0f };
        bool visible{ true };
        struct Playback
        {
            double epoch;
            double rate;
            bool loop;
            bool paused{ false };
            bool scheduled{ true };
            std::optional<double> offset;
            std::optional<double> duration;

            enum class Control { Seek, Pause, Rate, Loop };
            struct Change { Control control; double seconds; double value; };
            std::vector<Change> pending;

            double time(double seconds) const;
            bool resolve(celestia::engine::GeometryManager&, celestia::engine::GeometryHandle);
            void setDuration(double);
            void change(Control, double seconds, double value);
        };
        std::optional<Playback> playback;
        bool exposureMetering{ true };
    };

    DynamicModelId addDynamicModel(const DynamicModel& model);
    bool removeDynamicModel(DynamicModelId id);
    void clearDynamicModels();
    DynamicModel* getDynamicModel(DynamicModelId id);
    const DynamicModel* getDynamicModel(DynamicModelId id) const;

    std::span<const Star* const> getNearStars() const
    {
        return nearStars;
    }

    const Eigen::Matrix4f& getModelViewMatrix() const
    {
        return m_modelMatrix;
    }

    const Eigen::Matrix4f& getProjectionMatrix() const
    {
        return m_projMatrix;
    }

    const Eigen::Matrix4f& getOrthoProjectionMatrix() const
    {
        return m_orthoProjMatrix;
    }

    const Eigen::Matrix4f& getCurrentProjectionMatrix() const
    {
        return *m_projectionPtr;
    }

    void setCurrentProjectionMatrix(const Eigen::Matrix4f& m)
    {
        m_projectionPtr = &m;
    }

    void setDefaultProjectionMatrix()
    {
        m_projectionPtr = &m_projMatrix;
    }

    void buildProjectionMatrix(Eigen::Matrix4f &mat, float nearZ, float farZ, float zoom) const;

    // Shared interlock so any star-pipeline buffer that wants to bind
    // its program can first flush whichever buffer (of any class) was
    // last to bind.  Returned via const accessor because the owner is
    // transient draw-time state.
    celestia::render::StarPipelineOwner& starPipelineOwner() const
    {
        return *m_starPipelineOwner;
    }

    void setStarStyle(StarStyle);
    StarStyle getStarStyle() const;

    // Point Spread Function star renderer settings (StarStyle::PointSpreadFunction).
    void  setStarPointRadius(float r);
    float getStarPointRadius() const;
    // Positive values are clamped to [0.05, 1.0]; nonpositive values disable glow.
    void  setStarOptimization(float opt);
    float getStarOptimization() const;
    void  setStarMaxIrradiance(float v);
    float getStarMaxIrradiance() const;
    void  setStarDimClipFactor(float v);
    float getStarDimClipFactor() const;
    void  setCameraExposure(float e);
    float getCameraExposure() const;
    void  setExposureMode(ExposureMode mode);
    ExposureMode getExposureMode() const;
    bool  usesCalibratedLighting() const { return exposureMode != ExposureMode::Legacy; }
    void  setAutoCameraExposure(float e);
    void  setAutoExposureCompensation(float ev);
    float getAutoExposureCompensation() const;
    void  setAutoExposureMeteringRate(int hz);
    int   getAutoExposureMeteringRate() const;
    void  setVolumetricGalaxies(bool enabled);
    void  preloadGalaxy(const Galaxy&, celestia::engine::ResourceSystem&);
    bool  getVolumetricGalaxies() const { return celestia::util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowVolumetricGalaxies); }
    bool  usesVolumetricGalaxies() const { return getVolumetricGalaxies(); }
    float getEffectiveCameraExposure() const;
    float getEffectiveStarExposure() const;
    void  setStarExposure(float e);
    float getStarExposure() const;
    void  setToneMappingExposure(float e);
    float getToneMappingExposure() const;
    void  setToneMappingMode(ToneMappingMode mode);
    ToneMappingMode getToneMappingMode() const;
    bool supportsBloom() const;
    void setBloomStrength(float strength);
    float getBloomStrength() const { return bloomStrength; }
    void setResolution(celestia::engine::TextureResolution resolution);
    celestia::engine::TextureResolution getResolution() const;
    void enableSelectionPointer();
    void disableSelectionPointer();

    void loadTextures(Body*);

    // Label related methods
    enum class LabelHorizontalAlignment : std::uint8_t
    {
        Center,
        Start,
        End,
    };

    enum class LabelVerticalAlignment : std::uint8_t
    {
        Center,
        Bottom,
        Top,
    };

    struct Annotation
    {
        std::string labelText;
        std::optional<celestia::engine::MarkerRepresentation> markerRep;
        Color color;
        Eigen::Vector3f position;
        LabelHorizontalAlignment halign : 3;
        LabelVerticalAlignment valign : 3;
        float size;
    };

    void addForegroundAnnotation(const celestia::engine::MarkerRepresentation* markerRep,
                                 std::string_view labelText,
                                 Color color,
                                 const Eigen::Vector3f& position,
                                 LabelHorizontalAlignment halign = LabelHorizontalAlignment::Start,
                                 LabelVerticalAlignment valign = LabelVerticalAlignment::Bottom,
                                 float size = 0.0f);
    void addBackgroundAnnotation(const celestia::engine::MarkerRepresentation* markerRep,
                                 std::string_view labelText,
                                 Color color,
                                 const Eigen::Vector3f& position,
                                 LabelHorizontalAlignment halign = LabelHorizontalAlignment::Start,
                                 LabelVerticalAlignment valign = LabelVerticalAlignment::Bottom,
                                 float size = 0.0f);
    void addSortedAnnotation(const celestia::engine::MarkerRepresentation* markerRep,
                             std::string_view labelText,
                             Color color,
                             const Eigen::Vector3f& position,
                             LabelHorizontalAlignment halign = LabelHorizontalAlignment::Start,
                             LabelVerticalAlignment valign = LabelVerticalAlignment::Bottom,
                             float size = 0.0f);

    ShaderManager& getShaderManager() const { return *shaderManager; }

    // Callbacks for renderables; these belong in a special renderer interface
    // only visible in object's render methods.
    void beginObjectAnnotations();
    void addObjectAnnotation(const celestia::engine::MarkerRepresentation* markerRep,
                             std::string_view labelText,
                             Color,
                             const Eigen::Vector3f&,
                             LabelHorizontalAlignment halign,
                             LabelVerticalAlignment valign);
    void endObjectAnnotations();
    Eigen::Quaternionf getCameraOrientationf() const;
    Eigen::Quaterniond getCameraOrientation() const;
    Eigen::Matrix3d getCameraTransform() const;
    void setCameraTransform(const Eigen::Matrix3d&);

    float getNearPlaneDistance() const;

    void invalidateOrbitCache();

    struct OrbitPathListEntry
    {
        float centerZ;
        float radius;
        Body* body;
        const Star* star;
        Eigen::Vector3d origin;
        float opacity;
    };

    enum class FontStyle : std::uint8_t
    {
        Normal = 0,
        Large  = 1,
        Count  = 2,
    };

    void setFont(FontStyle, const std::shared_ptr<celestia::ttf::TextureFont>&);
    std::shared_ptr<celestia::ttf::TextureFont> getFont(FontStyle) const;
    void updateFonts();

    bool settingsHaveChanged() const;
    void markSettingsChanged();

    void addWatcher(RendererWatcher*);
    void removeWatcher(RendererWatcher*);
    void notifyWatchers() const;

    FramebufferObject* getShadowFBO(int) const;

    celestia::engine::RenderGeometryManager* getGeometryManager() const noexcept { return m_geometryManager.get(); }
    celestia::engine::TextureManager* getTextureManager() const noexcept { return m_textureManager.get(); }

    celestia::ttf::FontCache* getFontCache() const noexcept { return m_fontCache.get(); }

 public:
    struct RenderProperties
    {
        struct TerrainCamera
        {
            TerrainCamera(const Body&, const Eigen::Quaterniond& bodyOrientation, const Eigen::Vector3d& offset);

            Eigen::Vector3f axes;
            Eigen::Vector3d eye;
        };

        const Body* body{ nullptr };
        DynamicModelId dynamicModelId{};
        const Surface* surface{ nullptr };
        const Atmosphere* atmosphere{ nullptr };
        RingSystem* rings{ nullptr };
        LightingState::EclipseShadowVector* eclipseShadows{ nullptr };

        Eigen::Quaternionf orientation{ Eigen::Quaternionf::Identity() };
        std::optional<TerrainCamera> terrainCamera;
        Eigen::Vector3f semiAxes{ Eigen::Vector3f::Ones() };
        float radius{ 1.0f };
        float geometryScale{ 1.0f };
        float emissiveScale{ 1.0f };
        std::optional<double> meshTime;
        celestia::engine::GeometryHandle geometry{ celestia::engine::GeometryHandle::Invalid };
	bool isStar{ false };
    };

    using DepthBufferPartition = celestia::engine::DepthBufferPartition;

 private:
    void setFieldOfView(float);
    void preparePsfStarBuffers();
    void renderPointStars(const StarDatabase& starDB,
                          float faintestVisible,
                          const Observer& observer);
    void renderDeepSkyObjects(const Universe&,
                              const Observer&,
                              float faintestMagNight,
                              celestia::gpu::RenderPassEncoder*);
    void renderSkyGrids(const Observer& observer, celestia::gpu::RenderPassEncoder&);

    void renderAsterisms(const Universe&, float, const Matrices&, celestia::gpu::RenderPassEncoder&);
    void renderBoundaries(const Universe&, float, const Matrices&, celestia::gpu::RenderPassEncoder&);
    void initializeMarkers();
    void queueMarker(celestia::engine::MarkerBatch&, celestia::engine::MarkerSymbol, float, const Color&, const Matrices&);
    void flushMarkers(celestia::engine::MarkerBatch&);
    void drawMarkers(const celestia::engine::MarkerBatch&, celestia::gpu::RenderPassEncoder&);

    void buildNearSystemsLists(const Universe &universe,
                               const Observer &observer,
                               const celestia::math::InfiniteFrustum &xfrustum,
                               double jd);

    const Surface* getLightingSurface(const Body&) const;
    void addSecondaryIlluminator(const Body&, const FrameTree&, const Eigen::Vector3d& position,
                                 const Eigen::Vector3d& fromParent);
    void buildRenderLists(const Eigen::Vector3d& astrocentricObserverPos,
                          const celestia::math::InfiniteFrustum& viewFrustum,
                          const Eigen::Vector3d& viewPlaneNormal,
                          const Eigen::Vector3d& frameCenter,
                          const FrameTree* tree,
                          const Observer& observer,
                          double now);
    void buildOrbitLists(const Eigen::Vector3d& astrocentricObserverPos,
                         const Eigen::Quaterniond& observerOrientation,
                         const celestia::math::InfiniteFrustum& viewFrustum,
                         const FrameTree* tree,
                         double now);
    void buildLabelLists(const celestia::math::InfiniteFrustum& viewFrustum,
                         double now);
    int buildDepthPartitions();


    void addRenderListEntries(RenderListEntry& rle,
                              Body& body,
                              bool isLabeled, double now);

    void addStarOrbitToRenderList(const Star& star,
                                  const Observer& observer,
                                  double now);

    float ellipsoidNearPlane(const RenderListEntry&, const Surface*, const Atmosphere*,
                             double now, float distance, float radius) const;
    void removeInvisibleItems(const celestia::math::InfiniteFrustum &frustum, double now);

    void prepareTerrainShadows(const Observer&, const celestia::math::InfiniteFrustum&);
    FramebufferObject* meshShadowMap(const Body*) const;
    void prepareMeshShadows(const Observer&, const celestia::math::InfiniteFrustum&);
    struct ObjectRenderResult
    {
        SurfaceDraw status;
        float terrainInnerRadius;
    };
    ObjectRenderResult renderObject(const Eigen::Vector3f& pos,
                                    double distance,
                                    const Observer& observer,
                                    float nearPlaneDistance,
                                    float farPlaneDistance,
                                    const RenderProperties& obj,
                                    const LightingState&,
                                    const Matrices&, bool shadowsOnly = false);

    void renderAtmosphere(const Atmosphere* atmosphere,
                          const RenderInfo& ri,
                          const LightingState& ls,
                          const RenderProperties& obj,
                          const Eigen::Vector3f& pos,
                          double distance,
                          float radius,
                          const Eigen::Vector3f& scaleFactors,
                          bool lit,
                          Texture* cloudTex,
                          Texture* cloudNormalMap,
                          float cloudTexOffset,
                          const celestia::math::Frustum& viewFrustum,
                          const Eigen::Matrix4f& planetMV,
                          const Matrices& m);

    celestia::engine::SurfacePsf* getSurfacePsf(const Body&, const Surface&, const Eigen::Vector3f&, float,
                                              std::optional<float>& pointWeight);
    void renderPlanet(Body& body,
                      const Eigen::Vector3f& pos,
                      double distance,
                      float poseRadius,
                      float irradiance,
                      const Observer& observer,
                      float, float,
                      const Matrices&);

    bool usesCalibratedPlanetshine() const;
    enum class PlanetLighting { Surface, Point, ShadowPrepass };
    std::optional<Eigen::Vector3d> catalogReceiver(const Body&, const Surface&, const Observer&,
                                                   PlanetLighting = PlanetLighting::Surface);
    const Body* modelAtmosphere(const Eigen::Vector3d& position, float radius) const;
    bool opaqueForScattering(const RenderGeometry*, const Surface* = nullptr) const;
    bool deferForTerrain(const RenderListEntry&, const Observer&);
    float setupPlanetLighting(Body& body,
                             const Eigen::Vector3f& pos,
                             double now,
                             float nearPlaneDistance,
                             float altitude,
                             RenderProperties& rp,
                             LightingState& lights,
                             Eigen::Quaterniond& q,
                             const std::optional<Eigen::Vector3d>& modelPosition,
                             PlanetLighting mode = PlanetLighting::Surface);

    void renderPlanetAtmosphere(Body& body,
                                const Eigen::Vector3f& pos,
                                double distance,
                                const Observer& observer,
                                float nearPlaneDistance,
                                float farPlaneDistance,
                                const Matrices& m);

    void renderRingSystem(const RenderListEntry& rle,
                          const Observer& observer,
                          float nearPlaneDistance,
                          float farPlaneDistance,
                          const Matrices&,
                          celestia::render::RingRenderHalf);

    void renderStar(const Star& star,
                    const Eigen::Vector3f& pos,
                    float distance,
                    float irradiance,
                    const Observer& observer,
                    float, float,
                    const Matrices&);

    void renderReferenceMark(const ReferenceMark& refMark,
                             const Eigen::Vector3f& pos,
                             float distance,
                             double now,
                             float nearPlaneDistance,
                             const Matrices&) const;

    void renderCometTail(const Body& body,
                         const Eigen::Vector3f& pos,
                         const Observer& observer,
                         float dustTailLength,
                         float discSizeInPixels,
                         const Matrices&);

    void calculatePointSize(float irradiance,
                            float size,
                            float &discSize,
                            float &alpha,
                            float &glareSize,
                            float &glareAlpha) const;

    // Geometric description of a renderable point-like body shared by
    // renderObjectAsPoint / addStarAsPsfPoint, so we can thread the
    // precomputed camera distance without exceeding parameter limits.
    struct PointObjectInfo
    {
        Eigen::Vector3f position;
        float           distance;
        float           radius;
        bool            referenceEmission{ false };
        std::optional<float> surfacePointWeight{};
        Eigen::Vector3f transmission{ Eigen::Vector3f::Ones() };
    };

    void renderObjectAsPoint(const PointObjectInfo& info,
                             float irradiance,
                             float discSizeInPixels,
                             const Color& color,
                             bool useHalos,
                             bool emissive);

    // PSF-mode point-sprite for a close star.  Called from
    // renderObjectAsPoint when the PSF blob still dominates the star's
    // true angular disc.  Adds to psfPointBuffer / psfGlowBuffer (drained
    // per-interval inside renderSolarSystemObjects), or falls back to the
    // m_psfGlowLargeRenderer billboard path for oversize glows.
    void addStarAsPsfPoint(const PointObjectInfo &info,
                           const Color           &color,
                           float                  irradiance,
                           float                  pointScale,
                           float                  discSizeInPixels,
                           bool                   emissive);

    void locationsToAnnotations(const Body& body,
                                const Eigen::Vector3d& bodyPosition,
                                const Eigen::Quaterniond& bodyOrientation);

    // Render an item from the render list
    void renderItem(const RenderListEntry& rle,
                    const Observer& observer,
                    float nearPlaneDistance,
                    float farPlaneDistance,
                    const Matrices&);

    void addDynamicModelsToRenderList(const Universe& universe,
                                      const Observer& observer,
                                      const celestia::math::InfiniteFrustum& frustum,
                                      double now);

    void collectModelCasters(const Observer&);
    enum class ModelLighting { Planet, Mesh, TerrainMesh, BlendedPoint, Point };
    struct ModelRadii
    {
        float body;
        float pose;
        float shadow;
    };
    void applyModelLighting(const Eigen::Vector3d&, ModelRadii, double now, LightingState&,
                            ModelLighting = ModelLighting::Mesh);
    void setupRingShadows(LightingState&, const Eigen::Quaternionf& orientation, float pixelFootprint);
    Eigen::Vector3f catalogPointTint(const Body&, const Eigen::Vector3d&, float poseRadius,
                                    double now, const Surface&, ModelLighting);

    void renderDynamicModel(DynamicModelId id,
                            const Eigen::Vector3f& pos,
                            double distance,
                            const Observer& observer,
                            float nearPlaneDistance,
                            float farPlaneDistance,
                            const Matrices&);

    void setupCatalogEclipses(const Body&, float shadowReceiverRadius, LightingState&, double now, ModelLighting, bool drawMesh);
    void setupModelEclipses(const Eigen::Vector3d&, float, float, LightingState&, double, ModelLighting);

    void testEclipse(const Eigen::Vector3d& posReceiver,
                     float receiverRadius,
                     float receiverShadowRadius,
                     const Body& caster,
                     const Eigen::Vector3d& posCaster,
                     LightingState& lightingState,
                     unsigned int lightIndex,
                     double now,
                     ModelLighting);

    void labelConstellations(const AsterismList& asterisms,
                             const Observer& observer);

    void getLabelAlignmentInfo(const Annotation &annotation,
                               const celestia::ttf::TextureFont *font,
                               celestia::engine::TextLayout::HorizontalAlignment &halign,
                               float &hOffset,
                               float &vOffset) const;

    void addAnnotation(std::vector<Annotation>&,
                       const celestia::engine::MarkerRepresentation*,
                       std::string_view labelText,
                       Color color,
                       const Eigen::Vector3f& position,
                       LabelHorizontalAlignment halign = LabelHorizontalAlignment::Start,
                       LabelVerticalAlignment = LabelVerticalAlignment::Bottom,
                       float size = 0.0f,
                       bool special = false);
    void renderAnnotationMarker(const Annotation &a,
                                celestia::engine::TextLayout &layout,
                                float depth,
                                const Matrices&);
    void renderAnnotationLabel(const Annotation &a,
                               celestia::engine::TextLayout &layout,
                               float hOffset,
                               float vOffset,
                               float depth,
                               const Matrices&);
    void renderAnnotations(std::span<const Annotation>,
                           FontStyle fs);
    void queueBackgroundAnnotations(FontStyle fs);
    std::span<const Annotation> renderAnnotations(std::span<const Annotation>,
                                                  float nearDist,
                                                  float farDist,
                                                  FontStyle fs);

    void markersToAnnotations(const celestia::engine::MarkerList &markers,
                              const Observer &observer,
                              double now);

    bool selectionToAnnotation(const Selection &sel,
                               const Observer &observer,
                               const celestia::math::InfiniteFrustum &xfrustum,
                               double now);

    void adjustMagnitudeInsideAtmosphere(float &faintestMag,
                                         float &saturationMag,
                                         double now);

    void renderOrbit(const OrbitPathListEntry&,
                     double now,
                     const Eigen::Quaterniond& cameraOrientation,
                     const celestia::math::Frustum& frustum,
                     float nearDist,
                     float farDist);

    void renderSolarSystemObjects(const Observer &observer,
                                  int nIntervals,
                                  double now);

    void updateBodyVisibilityMask();

    void createShadowFBO();

 private:
    const std::shared_ptr<celestia::gpu::Device>& deviceHandle() const;
    mutable std::shared_ptr<celestia::gpu::Device> m_device;
    std::unique_ptr<ShaderManager> shaderManager{ std::make_unique<ShaderManager>(*this) };

    bool transparentBackground{ false };
    int viewportWidth{ 0 };
    int viewportHeight{ 0 };
    float fov{ celestia::engine::standardFOV };
    double cosViewConeAngle{ 0.0 };
    int screenDpi{ 96 };
    float textScaleFactor{ 1.0f };
    std::shared_ptr<celestia::font::Provider> fontProvider;
    float corrFac{ 1.12f };
    float pixelSize{ 1.0f };
    float faintestAutoMag45deg{ 8.0f };
    std::array<std::shared_ptr<celestia::ttf::TextureFont>, static_cast<std::size_t>(FontStyle::Count)> fonts;

    std::shared_ptr<celestia::engine::ProjectionMode> projectionMode;
    RenderMode renderMode{ RenderMode::Fill };
    bool ringStencilEnabled{ false };
    bool m_meteringScene{ false };
    RenderLabels labelMode{ RenderLabels::NoLabels };
    bool rtl{ false };
    bool showSelectionPointer{ true };
    RenderFlags renderFlags{ RenderFlags::DefaultRenderFlags };
    AdditionalRenderFlags additionalRenderFlags{ AdditionalRenderFlags::Default };
    BodyClassification bodyVisibilityMask{ ~BodyClassification::EmptyMask };
    BodyClassification orbitMask{ BodyClassification::Planet | BodyClassification::Moon | BodyClassification::Stellar };
    float ambientLightLevel{ 0.0f };
    float tintSaturation{ 1.0f };
    float brightnessBias{ 0.0f };

    float brightnessScale{ 1.0f };
    float faintestMag{ 0.0f };
    float minimumPlanetIrradiance{ 0.0f };
    float starAtmosphereBrightness{ 1.0f };
    float saturationMagNight{ 1.0f };
    float saturationMag{ 1.0f };
    StarStyle starStyle{ StarStyle::FuzzyPointStars };
    float starPointRadius{ 1.5f };
    float starOptimization{ 0.1f };
    float starMaxIrradiance{ 100.0f };
    float starDimClipFactor{ 10.0f };
    float starExposure{ 10.0f };
    float cameraExposure{ 1.0f };
    float autoCameraExposure{ 1.0f };
    float autoExposureCompensation{ 0.0f };
    int autoExposureMeteringRate{ 15 };
    ExposureMode exposureMode{ ExposureMode::Legacy };
    float toneMappingExposure{ 1.0f };
    ToneMappingMode toneMappingMode{ ToneMappingMode::None };
    float bloomStrength{ 0.0f };

    Color ambientColor;
    std::string displayedSurface;

    Eigen::Quaterniond m_cameraOrientation;
    Eigen::Matrix3d m_cameraTransform{ Eigen::Matrix3d::Identity() };
    std::unique_ptr<PointStarVertexBuffer> pointStarVertexBuffer;
    std::unique_ptr<PointStarVertexBuffer> glareVertexBuffer;
    std::unique_ptr<celestia::render::PsfStarVertexBuffer>   psfPointBuffer;
    std::unique_ptr<celestia::render::PsfStarVertexBuffer>   psfGlowBuffer;
    std::unique_ptr<celestia::engine::SurfacePsf> m_surfacePsf;
    std::unique_ptr<celestia::render::StarPipelineOwner>     m_starPipelineOwner;
    std::vector<RenderListEntry> renderList;
    std::vector<SecondaryIlluminator> secondaryIlluminators;
    std::vector<DepthBufferPartition> depthPartitions;
    std::vector<const RenderListEntry*> depthSortedEntries;
    std::vector<std::vector<const RenderListEntry*>> depthPartitionEntries;
    std::vector<Annotation> backgroundAnnotations;
    std::vector<Annotation> foregroundAnnotations;
    CelestiaGLProgram* m_annotationTextShader{ nullptr };
    std::unique_ptr<celestia::engine::AnnotationText> m_annotationText;
    std::unique_ptr<celestia::engine::OverlayRenderer> m_overlayRenderer;
    celestia::gpu::RenderPassEncoder* m_annotationPass{ nullptr };
    celestia::engine::MarkerBatch* m_markerBatch{ nullptr };
    const FramebufferObject* m_annotationDepth{ nullptr };
    Eigen::Vector2f m_annotationOrigin{ Eigen::Vector2f::Zero() };
    PipelineState m_annotationState;
    std::vector<Annotation> depthSortedAnnotations;
    std::vector<Annotation> objectAnnotations;
    struct BackgroundAnnotationBatch
    {
        FontStyle font{ FontStyle::Normal };
        std::size_t start{ 0 };
        std::size_t end{ 0 };
    };

    struct ObjectAnnotationBatch
    {
        std::size_t start{ 0 };
        std::size_t end{ 0 };
    };

    std::vector<BackgroundAnnotationBatch> backgroundAnnotationBatches;
    std::vector<ObjectAnnotationBatch> objectAnnotationBatches;
    std::optional<Eigen::Vector3d> selectionPointerPosition;
    bool annotationsPending{ false };
    std::vector<OrbitPathListEntry> orbitPathList;
    LightingState::EclipseShadowVector eclipseShadows[MaxLights];

    // Per-frame cache of each planet's computed lighting so the atmosphere and
    // ring entries reuse it instead of redoing the eclipse/ring-shadow setup.
    // The entry owns its eclipse-shadow vectors because LightingState::shadows
    // otherwise points into the shared eclipseShadows scratch above.
    struct PlanetLightingCacheEntry
    {
        RenderProperties rp;
        float terrainInnerRadius{ 1.0f };
        bool surfaceRejected{ false };
        LightingState lights;
        Eigen::Quaterniond q;
        std::array<LightingState::EclipseShadowVector, MaxLights> eclipseShadows;
    };
    std::unordered_map<const Body*, PlanetLightingCacheEntry> planetLightingCache;
    struct TerrainEclipses
    {
        LightingState::EclipseShadowVector shadows;
        RingShadow ring;
    };
    std::unordered_map<const Body*, std::vector<TerrainEclipses>> terrainEclipses;
    std::unordered_map<const Body*, LightingState> ringLightingCache;

    std::vector<const Star*> nearStars;

    std::vector<LightSource> lightSourceList;

    struct ModelCaster
    {
        const Body* body;
        Eigen::Vector3d position;
    };
    std::vector<ModelCaster> systemBodies;
    struct CatalogCasters
    {
        static constexpr std::size_t IndexThreshold = 32;
        struct AtmosphericCaster
        {
            std::size_t caster;
            double minimumDistanceSquared;
            celestia::engine::ScatteringMedium medium;
            Eigen::Quaterniond rotation;
            Eigen::Vector3d axes;

            void attenuate(const Body&, const Eigen::Vector3d& relative, float boundingRadius,
                           bool showEclipse, LightingState&) const;
        };
        struct ShadowCaster : ModelCaster
        {
            double stretch;
            bool extended;
        };
        std::vector<ShadowCaster> bodies;
        std::vector<AtmosphericCaster> atmospheres;
        struct Node
        {
            Eigen::Vector3d center{ Eigen::Vector3d::Zero() };
            double radius{ 0.0 };
            double stretch{ 1.0 };
            std::size_t caster;
        };
        std::vector<Node> nodes;
        std::vector<std::size_t> extended;

        void clear();
        void index();
        void candidates(const Eigen::Vector3d&, const DirectionalLight&, float,
                        std::vector<std::size_t>&) const;
    };
    CatalogCasters modelCasters;
    std::unordered_map<const FrameTree*, std::vector<ModelCaster>> catalogEclipseCasters;
    std::unordered_map<const Body*, Eigen::Vector3d> catalogEclipsePositions;
    std::unordered_map<const Body*, Eigen::Quaterniond> eclipseRotations;
    std::unordered_map<DynamicModelId, DynamicModel> dynamicModels;
    struct TerrainParent
    {
        const Body* body;
        const Surface* surface;
        Eigen::Vector3d position;
        Eigen::Quaterniond rotation;
    };
    std::vector<TerrainParent> terrainParents;
    bool collectTerrainParents{};
    struct TerrainModel
    {
        DynamicModelId id;
        const Body* parent;
        Eigen::AlignedBox3f bounds;
        float boundingRadius;
        double meshTime;
        bool casts;
        bool receives;
        bool visible;
    };
    std::vector<TerrainModel> terrainModels;
    const Body* terrainParent(const Eigen::Vector3d& position, float boundingRadius) const;
    DynamicModelId nextDynamicModelId{ 1 };

    Eigen::Matrix4f m_modelMatrix;
    Eigen::Matrix4f m_projMatrix;
    Eigen::Matrix4f m_MVPMatrix;
    Eigen::Matrix4f m_orthoProjMatrix;
    const Eigen::Matrix4f *m_projectionPtr { &m_projMatrix };

    DetailOptions detailOptions;
    bool m_invertedReadback{ false };
    const FramebufferObject* m_captureTarget{ nullptr };
    unsigned int atmosphereSegmentCount{ 3 };
    unsigned int cloudSegmentCount{ 2 };
    float atmosphereExtinctionThreshold{ 0.000125f };
    float atmosphereExtinctionFactor{ 0.0f };

    std::uint32_t frameCount{ 0 };

    int currentIntervalIndex{ 0 };

    celestia::gpu::PipelineStateCache m_pipelineState;
    bool m_sceneClearPending{ false };

    std::array<int, 4> m_viewport { 0, 0, 0, 0 };

    using OrbitCache = std::map<const celestia::ephem::Orbit*, std::unique_ptr<CurvePlot>>;
    std::unique_ptr<CurvePlotVertexBuffer> curvePlotVertexBuffer;
    OrbitCache orbitCache;
    std::uint32_t lastOrbitCacheFlush{ 0 };

    // The minimum apparent size of an objects orbit in pixels before we display
    // a label for it.  This minimizes label clutter.
    float minOrbitSize{ 20.0f };
    float distanceLimit{ 1.0e6f };
    // The minimum apparent size of a surface feature in pixels before we display
    // a label for it.
    float minFeatureSize{ 20.0f };
    std::uint64_t locationFilter{ ~UINT64_C(0) };

    ColorTemperatureTable starColors{ ColorTableType::SunWhite };

    Selection highlightObject;

    bool settingsChanged{ true };

    // True if we're in between a begin/endObjectAnnotations
    bool objectAnnotationSetOpen{ false };

    double realTime{ true };

    // Maximum size of a solar system in light years. Features beyond this distance
    // will not necessarily be rendered correctly. This limit is used for
    // visibility culling of solar systems.
    float SolarSystemMaxDistance{ 1.0f };

    // Size of a texture used in shadow mapping
    unsigned m_shadowMapSize { 0 };
    std::unique_ptr<FramebufferObject> m_shadowFBO;
    struct MeshShadow
    {
        std::unique_ptr<FramebufferObject> target;
        const Body* body{};
        Eigen::Vector3f direction;
        Eigen::Matrix4f matrix;
        float unitsPerPixel{};
        std::uint32_t lastUsed{};
    };
    std::vector<MeshShadow> m_meshShadows;
    std::size_t m_preparedMeshShadows{};

    std::unique_ptr<celestia::gpu::VertexObject> m_markerVO;
    std::unique_ptr<celestia::gpu::RenderPipeline> m_pointerPipeline;
    std::unique_ptr<celestia::gpu::RenderPipeline> m_backgroundCursor;
    std::unique_ptr<celestia::gpu::RenderPipeline> m_sortedCursor;
    std::unique_ptr<celestia::gpu::RenderPipeline> m_foregroundCursor;
    celestia::gpu::Buffer::SharedPtr m_crosshairParams;
    std::size_t m_crosshairOffset{ 0 };
    std::size_t m_crosshairCapacity{ 0 };
    celestia::gpu::Buffer::SharedPtr m_pointerParams;
    bool m_markerDataInitialized{ false };

    std::unique_ptr<celestia::gpu::VertexObject> m_rectVO;
    celestia::gpu::Buffer::SharedPtr m_rectBO;
    mutable bool m_rectInitialized{ false };

    // Logarithmic exposure for the legacy point-style display response.
    float legacyLogExposure{ 0.0f };

    std::unique_ptr<LODSphereMesh> m_lodSphere;
    std::unique_ptr<celestia::engine::TerrainRenderer> m_terrain;
    std::unique_ptr<celestia::engine::TerrainMeshShadows> m_terrainMeshShadows;
    std::unique_ptr<celestia::engine::MeshResources> m_meshResources;
    std::unique_ptr<Texture> m_gaussianDiscTex;
    std::unique_ptr<Texture> m_gaussianGlareTex;
    std::unique_ptr<celestia::gpu::SamplerState> m_anisotropicClampSampler;

    std::unique_ptr<celestia::render::AsterismRenderer> m_asterismRenderer;
    std::unique_ptr<celestia::render::BoundariesRenderer> m_boundariesRenderer;
    std::unique_ptr<celestia::render::AtmosphereRenderer> m_atmosphereRenderer;
    std::unique_ptr<celestia::render::CometRenderer> m_cometRenderer;
    std::unique_ptr<celestia::render::EclipticLineRenderer> m_eclipticLineRenderer;
    std::unique_ptr<celestia::render::GalaxyRenderer> m_galaxyRenderer;
    std::unique_ptr<celestia::render::GlobularRenderer> m_globularRenderer;
    std::unique_ptr<PointStarVertexBuffer> m_legacyLargeStarRenderer;
    std::unique_ptr<PointStarVertexBuffer> m_legacyLargeGlareRenderer;
    std::unique_ptr<celestia::render::PsfStarVertexBuffer> m_psfGlowLargeRenderer;
    std::unique_ptr<celestia::render::SkyLineRenderer> m_hollowMarkerRenderer;
    std::unique_ptr<celestia::render::NebulaRenderer> m_nebulaRenderer;
    std::unique_ptr<celestia::render::OpenClusterRenderer> m_openClusterRenderer;
    std::unique_ptr<celestia::render::ReferenceMarkRenderer> m_referenceMarkRenderer;
    std::unique_ptr<celestia::render::RingRenderer> m_ringRenderer;
    std::array<std::unique_ptr<celestia::render::SkyGridRenderer>, 4> m_skyGridRenderers;

    std::shared_ptr<celestia::engine::ResourceSystem> m_resourceSystem;
    std::unique_ptr<celestia::engine::RenderGeometryManager> m_geometryManager;
    std::unique_ptr<celestia::engine::TextureManager> m_textureManager;
    std::unique_ptr<celestia::engine::ScatteringCache> m_scatteringCache;
    celestia::engine::EclipseProfileCache m_eclipseProfiles;

    std::shared_ptr<celestia::ttf::FontCache> m_fontCache;

    // Location markers
 public:
    celestia::engine::MarkerRepresentation mountainRep;
    celestia::engine::MarkerRepresentation craterRep;
    celestia::engine::MarkerRepresentation observatoryRep;
    celestia::engine::MarkerRepresentation cityRep;
    celestia::engine::MarkerRepresentation genericLocationRep;
    celestia::engine::MarkerRepresentation galaxyRep;
    celestia::engine::MarkerRepresentation nebulaRep;
    celestia::engine::MarkerRepresentation openClusterRep;
    celestia::engine::MarkerRepresentation globularRep;

    std::list<RendererWatcher*> watchers;

    // Colors for all lines and labels
    celestia::engine::RendererColors colors{ celestia::engine::RendererColors::defaults() };

    friend class celestia::render::AtmosphereRenderer;
    friend class celestia::engine::TerrainMeshShadows;
    friend class PointStarRenderer;
    friend struct RendererDepthTest;
};


class RendererWatcher
{
 public:
    RendererWatcher() {};
    virtual ~RendererWatcher() {};

    virtual void notifyRenderSettingsChanged(const Renderer*) = 0;
};
