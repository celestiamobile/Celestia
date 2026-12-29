// shadermanager.h
//
// Copyright (C) 2001-2004, Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <celutil/color.h>
#include <celutil/flag.h>
#include <celrender/shaderprogram.h>
#include <celengine/shadersource.h>
#include <celengine/eclipsetexture.h>

using FloatShaderParameter = celestia::gpu::ShaderParameter<float>;
using IntegerShaderParameter = celestia::gpu::ShaderParameter<int>;
using Vec2ShaderParameter = celestia::gpu::ShaderParameter<Eigen::Vector2f>;
using Vec3ShaderParameter = celestia::gpu::ShaderParameter<Eigen::Vector3f>;
using Vec4ShaderParameter = celestia::gpu::ShaderParameter<Eigen::Vector4f>;
using Mat3ShaderParameter = celestia::gpu::ShaderParameter<Eigen::Matrix3f>;
using Mat4ShaderParameter = celestia::gpu::ShaderParameter<Eigen::Matrix4f>;

extern std::ostream* g_shaderLogFile;

struct Atmosphere;
class LightingState;
class Renderer;
namespace celestia::engine { struct LocalShadowParams; struct SurfaceParams; }

namespace celestia::gpu
{
class Device;
class PipelineStateCache;
class RenderPassEncoder;
class RenderPipeline;
class RenderTarget;
class VertexObject;
struct PipelineState;
}

enum class StaticShader
{
    Comet = 0,
    Crosshair,
    Depth,
    Galaxy,
    Globular,
    PsfStarGlow,
    PsfStarPoint,
    sRGB,
    SelPointer,
    SkyLine,
    Star,
    Text,
    Tidal,
    WarpMesh,
    ExposureSample,
    ExposureHistogram,
    ExposureReduce,
    ExposureTarget,
    BloomDownsample,
    BloomUpsample,
    GalaxyVolume,
    SurfacePsf,
    Overlay,
    ScriptOverlay,
    TerrainDepth,
    _Count,
};

// Compile-time options that select variants of a static shader.
enum class StaticShaderOptions : std::uint32_t
{
    None            = 0,
    GalaxyPoints    = 0x01,
    Billboard       = 0x02,
    ConvertToSRGB   = 0x04,
    PreserveDepth   = 0x08,
    SurfaceBrightness = 0x10,
    Bloom           = 0x20,
    BloomPrefilter  = 0x40,
    BloomCoarse     = 0x80,
    GalaxyComposite = 0x100,
    GalaxyClusters  = 0x200,
    SingleSampleDisk = 0x400,
    CalibratedLighting = 0x800,
    ToneMap         = 0x1000,
    MultisampleDepth = 0x2000,
    LineAsTriangles = 0x4000,
    Orbit           = 0x8000,
    AlphaMask       = 0x10000,
    BaseMap         = 0x20000,
    SecondaryUV     = 0x40000,
    ClearOpaque     = 0x80000,
    ClearTransparent = 0x100000,
    BorderClamp     = 0x200000,
};

ENUM_CLASS_BITWISE_OPS(StaticShaderOptions);

struct StaticShaderProperties
{
    bool operator==(const StaticShaderProperties&) const noexcept = default;
    bool isExposure() const
    {
        return shader >= StaticShader::ExposureSample && shader <= StaticShader::ExposureTarget;
    }

    StaticShader        shader;
    StaticShaderOptions options;
};

template<>
struct std::hash<StaticShaderProperties>
{
    std::size_t operator()(const StaticShaderProperties&) const;
};

enum class TexUsage : std::uint32_t
{
    None                    =       0,
    DiffuseTexture          =    0x01,
    SpecularTexture         =    0x02,
    NormalTexture           =    0x04,
    NightTexture            =    0x08,
    SpecularInDiffuseAlpha  =    0x10,
    RingShadowTexture       =    0x20,
    OverlayTexture          =    0x40,
    CloudShadowTexture      =    0x80,
    CompressedNormalTexture =   0x100,
    EmissiveTexture         =   0x200,
    ShadowMapTexture        =   0x400,
    VertexOpacities         =   0x800,
    VertexColors            =  0x1000,
    Scattering              =  0x2000,
    PointSprite             =  0x4000,
    RegionAlbedo            =  0x8000,
    StaticPointSize         = 0x10000,
    LineAsTriangles         = 0x20000,
    TextureCoordTransform   = 0x40000,
    ClipFarPlane            = 0x80000,
    ScreenRing              = 0x100000,
    Terrain                 = 0x200000,
    ScatteringFallback      = 0x400000,
    MeshScattering          = 0x800000,
    BelowDatum              = 0x1000000,
    GroundAlbedoTexture     = 0x2000000,
    TerrainScattering       = 0x4000000,
    PlanetshineScattering   = 0x8000000,
    Billboard               = 0x10000000,
    StaticSizeAttribute     = 0x20000000,
    RegionSurface           = 0x40000000,
    RegionNormal            = 0x80000000,
};

ENUM_CLASS_BITWISE_OPS(TexUsage);

// Packed in the same order as the ellipsoid's texture transforms.
inline constexpr std::array SurfaceMaps{
    TexUsage::DiffuseTexture, TexUsage::NormalTexture, TexUsage::SpecularTexture,
    TexUsage::NightTexture, TexUsage::EmissiveTexture, TexUsage::OverlayTexture,
};

inline constexpr std::array RegionMaps{TexUsage::RegionSurface, TexUsage::RegionNormal, TexUsage::RegionAlbedo};
// Unit 7 is otherwise used only by a ring shadow after seven surface maps. Leave unit 13 for a shadow map.
inline constexpr std::array RegionMapUnits{12u, 14u, 7u};

enum class LightingModel : std::uint16_t
{
    DiffuseModel          = 0x0001,
    RingIllumModel        = 0x0004,
    PerPixelSpecularModel = 0x0008,
    OrenNayarModel        = 0x0010,
    AtmosphereModel       = 0x0020,
    LunarLambertModel     = 0x0040,
    ParticleDiffuseModel  = 0x0080,
    EmissiveModel         = 0x0100,
    ParticleModel         = 0x0200,
    UnlitModel            = 0x0400,
    StarModel             = 0x0800,
    GltfModel             = 0x1000,
};

ENUM_CLASS_BITWISE_OPS(LightingModel);

enum class LightingEffects : std::uint16_t
{
    None                      = 0,
    VolumetricScattering      = 0x0001,
    VolumetricAbsorption      = 0x0002,
    VolumetricEmission        = 0x0004,
    CloudLighting             = 0x0008,
    AtmosphereTransmission    = 0x0010,
    AtmosphereDualSource      = 0x0020,
    CalibratedEmission        = 0x0040,
    SurfaceEmission           = 0x0080,
    SurfacePsf                = 0x0100,
};

enum class FisheyeOverrideMode : int
{
    None     = 0,
    Enabled  = 1,
    Disabled = 2,
};

enum class ShadowMask : std::uint32_t
{
    None       = 0,
    Eclipse    = 0x3,
    Ring       = 0x4,
    Self       = 0x8,
    Cloud      = 0x10,
    AnyEclipse = 0x03030303,
    AnyRing    = 0x04040404,
    AnySelf    = 0x08080808,
    AnyCloud   = 0x10101010,
};

ENUM_CLASS_BITWISE_OPS(ShadowMask)
ENUM_CLASS_BITSHIFT_OPS(ShadowMask)

struct ShaderProperties
{
    ShaderProperties() = default;
    bool usesTangentSpaceLighting() const;
    bool derivesTerrainNormals() const;
    bool usePointSize() const;

    unsigned int getEclipseShadowCountForLight(unsigned int lightIndex) const;
    void setEclipseShadowCountForLight(unsigned int lightIndex, unsigned int shadowCount);
    bool hasEclipseShadows() const;
    bool hasRingShadowForLight(unsigned int lightIndex) const;
    void setRingShadowForLight(unsigned int lightIndex, bool enabled);
    bool hasRingShadows() const;
    void setSelfShadowForLight(unsigned int lightIndex, bool enabled);
    bool hasSelfShadowForLight(unsigned int lightIndex) const;
    bool hasSelfShadows() const;
    void setCloudShadowForLight(unsigned int lightIndex, bool enabled);
    bool hasCloudShadowForLight(unsigned int lightIndex) const;
    bool hasCloudShadows() const;
    bool hasShadowMap() const;
    bool hasLocalShadowMap() const;

    bool hasShadowsForLight(unsigned int) const;
    bool hasTextureCoordTransform() const;
    bool isLitMesh() const
    {
        return !hasTextureCoordTransform() && (lightModel == LightingModel::DiffuseModel ||
            lightModel == LightingModel::LunarLambertModel || lightModel == LightingModel::PerPixelSpecularModel ||
            lightModel == LightingModel::ParticleDiffuseModel || lightModel == LightingModel::ParticleModel ||
            lightModel == LightingModel::GltfModel);
    }
    bool hasSpecular() const;
    bool hasScattering() const;
    unsigned int surfaceLayout() const
    {
        if (celestia::util::is_set(texUsage, TexUsage::Terrain))
            return celestia::util::is_set(texUsage, TexUsage::RegionSurface | TexUsage::RegionNormal | TexUsage::RegionAlbedo) ? 4 : 3;
        if (hasEclipseShadows())
            return 2;
        return celestia::util::is_set(texUsage, TexUsage::Scattering | TexUsage::RingShadowTexture) ? 1 : 0;
    }
    bool usesAtmosphericLighting() const;
    bool usesDisplacedAtmosphere() const;
    bool usesSolarLutOnly() const;
    bool extendsBelowDatum() const;
    bool usesPlanetshine() const;
    bool needsTransmission() const;
    bool isViewDependent() const;

    bool operator==(const ShaderProperties&) const noexcept = default;

    std::uint16_t nLights{ 0 };
    LightingModel lightModel{ LightingModel::DiffuseModel };
    TexUsage texUsage{ TexUsage::None };

    // Effects that may be applied with any light model
    LightingEffects effects{ LightingEffects::None };

    // Eight bits per light, up to four lights
    // For each light:
    //   Bits 0-1, eclipse shadow count, from 0-3
    //   Bit  2,   on if there are ring shadows
    //   Bit  3,   on for self shadowing
    //   Bit  4,   on for cloud shadows
    ShadowMask shadowCounts{ ShadowMask::None };

    FisheyeOverrideMode fishEyeOverride { FisheyeOverrideMode::None };
    bool separateRayleighMieScaleHeights{ false };
    bool multipleScattering{ false };
    bool applyCameraExposure{ true };
    bool animatedMesh{ false };
    bool localShadow{ false };
    std::uint8_t gltfMaps{};
    bool gltfSecondaryUV{};
    bool defaultMeshUV{ false };
    bool streamedTerrain{ false };
    bool storedHorizons{ false };
    // The body and every region supply normal maps, so slopes would be hidden.
    bool regionalSlopes{ false };
};

template<>
struct std::hash<ShaderProperties>
{
    std::size_t operator()(const ShaderProperties&) const;
};

constexpr inline unsigned int MaxShaderLights = 4;
constexpr inline unsigned int MaxShaderEclipseShadows = 3;

struct CelestiaGLProgramLight
{
    std::array<Vec3ShaderParameter, MaxShaderLights> direction;
    std::array<Vec3ShaderParameter, MaxShaderLights> color;
    std::array<Vec3ShaderParameter, MaxShaderLights> diffuse;
    std::array<Vec3ShaderParameter, MaxShaderLights> specular;
    std::array<Vec3ShaderParameter, MaxShaderLights> halfVector;
    std::array<FloatShaderParameter, MaxShaderLights> brightness; // max of diffuse r, g, b
};

struct CelestiaGLProgramShadow
{
    Vec4ShaderParameter texGenS;
    Vec4ShaderParameter texGenT;
    FloatShaderParameter falloff;
    FloatShaderParameter maxDepth;
    Vec4ShaderParameter geometry;
    Vec4ShaderParameter sourceRadius;
};

class CelestiaGLProgram
{
public:
    CelestiaGLProgram(celestia::gpu::Device&, std::unique_ptr<celestia::gpu::ShaderProgram>, StaticShader = StaticShader::_Count);
    CelestiaGLProgram(celestia::gpu::Device&, std::unique_ptr<celestia::gpu::ShaderProgram>, const ShaderProperties&);

    void use() const;
    const celestia::gpu::ShaderProgram& shaderProgram() const { return *program; }
    const ShaderProperties& properties() const { return props; }
    [[nodiscard]] bool bindPipeline(celestia::gpu::RenderPassEncoder&, const celestia::gpu::RenderPipeline&,
                                    const celestia::engine::EclipseTexture* profiles = nullptr) const;
    void bindPipeline(celestia::gpu::PipelineStateCache&, const celestia::gpu::VertexObject&,
                      const celestia::gpu::RenderTarget&, const celestia::gpu::PipelineState&,
                      bool transparentBackground) const;
    bool hasSelfShadows() const { return props.hasSelfShadows(); }
    bool storedHorizons() const { return props.storedHorizons; }
    bool hasEclipseShadows() const { return props.hasEclipseShadows(); }
    bool hasCloudMap() const { return celestia::util::is_set(props.texUsage, TexUsage::CloudShadowTexture); }
    unsigned int surfaceLayout() const { return props.surfaceLayout(); }
    void bindLocalShadow(const celestia::gpu::RenderTarget&, const celestia::engine::LocalShadowParams&);
    bool derivesTerrainNormals() const { return props.derivesTerrainNormals(); }
    bool hasRegionMap(std::size_t i) const { return celestia::util::is_set(props.texUsage, RegionMaps[i]); }
    bool regionalSlopes() const { return props.regionalSlopes; }
    void setCameraExposure(float exposure);
    void setPhysicalLightScale(float scale);

    void setLightParameters(const LightingState& ls,
                            Color materialDiffuse,
                            Color materialSpecular,
                            Color materialEmissive,
                            bool applySurfaceReflectance,
                            float textureCalibrationScale);
    void setLightParameters(const LightingState& ls,
                            const Eigen::Vector3f& materialDiffuse,
                            const Eigen::Vector3f& materialSpecular,
                            const Eigen::Vector3f& materialEmissive,
                            float materialOpacity,
                            bool applySurfaceReflectance,
                            float textureCalibrationScale,
                            celestia::engine::SurfaceParams* surface = nullptr);
    void setEclipseShadowParameters(const LightingState& ls,
                                    const Eigen::Vector3f& scale,
                                    const Eigen::Quaternionf& orientation,
                                    celestia::engine::SurfaceParams* surface = nullptr,
                                    celestia::engine::EclipseTexture* profiles = nullptr);
    void setRingShadowParameters(const LightingState& ls,
                                 const Eigen::Vector3f& scale,
                                 celestia::engine::SurfaceParams* surface = nullptr);
    void setAtmosphereParameters(const Atmosphere& atmosphere,
                                 float atmPlanetRadius,
                                 float objRadius,
                                 float skySphereRadius,
                                 unsigned int segmentCount,
                                 float extinctionThreshold,
                                 const celestia::gpu::DataTexture* scatteringTexture,
                                 float terrainInnerRadius = 1.0f,
                                 celestia::engine::SurfaceParams* surface = nullptr);
    void setMVPMatrices(const Eigen::Matrix4f& p, const Eigen::Matrix4f& m = Eigen::Matrix4f::Identity());

    enum
    {
        VertexCoordAttributeIndex   = 0,
        NormalAttributeIndex        = 1,
        TextureCoord0AttributeIndex = 2,
        TextureCoord1AttributeIndex = 3,
        TextureCoord2AttributeIndex = 4,
        TextureCoord3AttributeIndex = 5,
        TangentAttributeIndex       = 6,
        PointSizeAttributeIndex     = 7,
        ColorAttributeIndex         = 8,
        IntensityAttributeIndex     = 9,
        NextVCoordAttributeIndex    = 10,
        ScaleFactorAttributeIndex   = 11,
        LineSideAttributeIndex      = 12,
        AlphaAttributeIndex         = 13,
        LimbRadiusAttributeIndex    = 14,
        CenterAttributeIndex        = 15,
    };

    CelestiaGLProgramLight lights;
    std::array<FloatShaderParameter, MaxShaderLights> ringShadowLOD;
    Vec3ShaderParameter eyePosition;
    FloatShaderParameter shininess;
    Vec3ShaderParameter ambientColor;
    FloatShaderParameter opacity;
    FloatShaderParameter emissiveScale;
    FloatShaderParameter nightEmissiveScale;
    FloatShaderParameter materialEmissiveScale;
    Vec3ShaderParameter materialEmission;

    FloatShaderParameter ringWidth;
    FloatShaderParameter ringRadius;
    FloatShaderParameter ringHalf;
    FloatShaderParameter ringAtmosphereRadius;
    Vec4ShaderParameter ringFarClipPlane;
    FloatShaderParameter ringPass;
    Mat3ShaderParameter ringFromPixel;
    Vec4ShaderParameter ringPlane;
    Vec3ShaderParameter ringCenter;
    Vec3ShaderParameter ringScale;

    // Mix of Lambertian and "lunar" (Lommel-Seeliger) photometric models.
    // 0 = pure Lambertian, 1 = L-S
    FloatShaderParameter lunarLambert;

    // Diffuse texture coordinate offset
    FloatShaderParameter textureOffset;

    // Cloud shadow parameters
    // Height of cloud layer above planet, in units of object radius
    FloatShaderParameter cloudHeight;
    FloatShaderParameter shadowTextureOffset;
    FloatShaderParameter cloudHorizon;

    std::array<Vec4ShaderParameter, 7> texCoordTransforms;
    std::array<Vec4ShaderParameter, 3> regionTransforms;
    Vec3ShaderParameter regionLoaded;
    celestia::gpu::ShaderParameter<std::span<const int>> regionalBase;
    Vec3ShaderParameter uncoveredColor;
    IntegerShaderParameter wideHeights;
    FloatShaderParameter heightLevels;
    Vec2ShaderParameter heightRange;
    Vec3ShaderParameter terrainAxes;
    Vec3ShaderParameter terrainEye;
    Vec4ShaderParameter heightTile;
    FloatShaderParameter heightWindowFade;
    IntegerShaderParameter heightPages;
    IntegerShaderParameter horizonStart;

    // Parameters for atmospheric scattering; all distances are normalized for
    // a unit sphere.
    Vec3ShaderParameter mieCoeff;
    Vec3ShaderParameter mieExtinction;
    FloatShaderParameter mieScaleHeight;
    // Value of k for Schlick approximation to Henyey-Greenstein phase function
    // A value of 0 is isotropic, negative values a primarily backscattering,
    // positive values are forward scattering.
    FloatShaderParameter miePhaseAsymmetry;

    // Rayleigh scattering terms. There are three scattering coefficients: red,
    // green, and blue light. To simulate Rayleigh scattering, the coefficients
    // should be in ratios that fit 1/wavelength^4, but other values may be used
    // to simulate different types of wavelength dependent scattering.
    Vec3ShaderParameter rayleighCoeff;
    FloatShaderParameter rayleighScaleHeight;

    // Precomputed sum of absorption and scattering coefficients--identical to
    // the scattering coefficient sum when there is no absorption.
    Vec3ShaderParameter extinctionCoeff;

    // Radius of sphere for atmosphere--should be significantly larger than
    // scale height. Three components:
    //    x = radius
    //    y = radius^2
    //    z = 1/radius
    Vec3ShaderParameter atmosphereRadius;
    FloatShaderParameter solidRadius;
    FloatShaderParameter modelUnitsPerRadius;
    IntegerShaderParameter hasAtmosphereShell;
    IntegerShaderParameter atmosphereSegmentCount;
    FloatShaderParameter atmosphereExtinctionThreshold;

    // Scale factor for point sprites
    FloatShaderParameter pointScale;

    // Used to draw line as triangles
    FloatShaderParameter lineWidthX;
    FloatShaderParameter lineWidthY;
    // Position of the visible edge in lineU varying space (visibleHalf / inflatedHalf).
    // Used by the analytical AA in the fragment shader.
    FloatShaderParameter lineEdge;

    // Color sent as a uniform
    Vec4ShaderParameter color;

    // Matrix used to project to light space
    Mat4ShaderParameter ShadowMatrix0;

    CelestiaGLProgramShadow shadows[MaxShaderLights][MaxShaderEclipseShadows];

    FloatShaderParameter floatParam(const char*);
    IntegerShaderParameter intParam(const char*);
    Vec2ShaderParameter vec2Param(const char*);
    Vec3ShaderParameter vec3Param(const char*);
    Vec4ShaderParameter vec4Param(const char*);
    Mat3ShaderParameter mat3Param(const char*);
    Mat4ShaderParameter mat4Param(const char*);

    Mat4ShaderParameter ModelViewMatrix;
    Mat4ShaderParameter ProjectionMatrix;
    Mat4ShaderParameter MVPMatrix;
    Mat4ShaderParameter nodeTransform;
    Mat3ShaderParameter nodeNormalMatrix;

    int attribIndex(const char*) const;

private:
    void updateParameters() const;
    void initCommonParameters();
    void initAtmosphereParameters();
    void initRingParameters();
    void initParameters();
    void initSamplers();

    std::unique_ptr<celestia::gpu::ShaderProgram> program;
    const ShaderProperties props;
    mutable StaticShader pendingSamplers{ StaticShader::_Count };
    unsigned int scatterUnit{ 0 };
    FloatShaderParameter cameraExposureParam;
    float cameraExposure{ 1.0f };
    mutable bool cameraExposureDirty{ true };
    FloatShaderParameter physicalLightScaleParam;
    float physicalLightScale{ 1.0f };
    mutable bool physicalLightScaleDirty{ true };
    celestia::engine::EclipseTexture eclipseTexture;
};

class ShaderManager
{
public:
    explicit ShaderManager(const Renderer&);
    ~ShaderManager() = default;

    CelestiaGLProgram* getShader(const ShaderProperties&);
    std::string terrainCompute(bool streamed) { return sourceProvider().terrainCompute(streamed); }
    CelestiaGLProgram* getShader(StaticShader, StaticShaderOptions = StaticShaderOptions::None);

    void setFisheyeEnabled(bool enabled);
    bool fisheyeEnabled() const { return m_fisheyeEnabled; }
    float physicalLightScale() const { return m_physicalLightScale; }
    void setCameraExposure(float exposure);
    void setPhysicalLightScale(float scale);

private:
    ShaderSourceProvider& sourceProvider();
    std::shared_ptr<CelestiaGLProgram> loadShader(const ShaderProperties&);
    std::shared_ptr<CelestiaGLProgram> loadShader(StaticShaderProperties);
    std::shared_ptr<CelestiaGLProgram> getErrorProgram();

    const Renderer& m_renderer;
    std::unique_ptr<ShaderSourceProvider> m_sourceProvider;
    std::unordered_map<ShaderProperties, std::shared_ptr<CelestiaGLProgram>> m_dynamicShaders;
    std::unordered_map<StaticShaderProperties, std::shared_ptr<CelestiaGLProgram>> m_staticShaders;

    std::shared_ptr<CelestiaGLProgram> m_errorProgram;
    bool m_fisheyeEnabled { false };
    float m_cameraExposure{ 1.0f };
    float m_physicalLightScale{ 1.0f };
};
