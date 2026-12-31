// render.cpp
//
// Copyright (C) 2001-2009, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#define DEBUG_SECONDARY_ILLUMINATION 0
#define DEBUG_ORBIT_CACHE            0

#include <bit>
#include <Eigen/Geometry>

#include <boost/container/static_vector.hpp>

#include "atmosphere.h"
#include "location.h"
#include "render.h"
#include "boundaries.h"
#include "dsorenderer.h"
#include "asterism.h"
#include "spheremesh.h"
#include "lodspheremesh.h"
#include "terrainrenderer.h"
#include "terrainmeshshadows.h"
#include "meshpass.h"
#include "geometry.h"
#include "resourcesystem.h"
#include "scatteringcache.h"
#include "texmanager.h"
#include "renderinfo.h"
#include "renderglsl.h"
#include "axisarrow.h"
#include "frametree.h"
#include "timeline.h"
#include "timelinephase.h"
#include "skygrid.h"
#include "modelgeometry.h"
#include "multiscattering.h"
#include "curveplot.h"
#include "shadermanager.h"
#include "rectangle.h"
#include "framebuffer.h"
#include "planetgrid.h"
#include "pointstarvertexbuffer.h"
#include "pointstarrenderer.h"
#include "radiometry.h"
#include "psfstarvertexbuffer.h"
#include "starpipelineowner.h"
#include "surfaceparams.h"
#include "surfacepsf.h"
#include "orbitsampler.h"
#include "rendcontext.h"
#include "annotationtext.h"
#include "overlayrenderer.h"
#include "selectionpointer.h"
#include "textlayout.h"
#include <celastro/astro.h>
#include <celastro/date.h>
#include <celengine/observer.h>
#include <celephem/rotation.h>
#include <celmath/frustum.h>
#include <celmath/distance.h>
#include <celmath/intersect.h>
#include <celmath/geomutil.h>
#include <celmath/vecgl.h>
#include <celrender/sampledtexture.h>
#include <celrender/capabilities.h>
#include <celrender/gl/profile.h>
#include <celrender/gl/device.h>
#include <celrender/asterismrenderer.h>
#include <celrender/atmosphererenderer.h>
#include <celrender/boundariesrenderer.h>
#include <celrender/cometrenderer.h>
#include <celrender/eclipticlinerenderer.h>
#include <celrender/linerenderer.h>
#include <celrender/skylinerenderer.h>
#include <celrender/galaxyrenderer.h>
#include <celrender/globularrenderer.h>
#include <celrender/nebularenderer.h>
#include <celrender/openclusterrenderer.h>
#include <celrender/rasterstate.h>
#include <celrender/readback.h>
#include <celrender/referencemarkrenderer.h>
#include <celrender/ringrenderer.h>
#include <celrender/skygridrenderer.h>
#include <celrender/vertexobject.h>
#include <celutil/logger.h>
#include <celutil/utf8.h>
#include <celutil/timer.h>
#include <celttf/fontcache.h>
#include <celttf/texturefont.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <sstream>
#include <iomanip>
#include <numbers>
#include <numeric>

using namespace Eigen;
using namespace std;
using namespace celestia;
using namespace celestia::engine;
using namespace celestia::render;
using celestia::util::GetLogger;

namespace ttf = celestia::ttf;
namespace util = celestia::util;

static constexpr int REF_DISTANCE_TO_SCREEN  = 400; //[mm]

// Contribution from planetshine beyond this distance (in units of object radius)
// is considered insignificant.
static constexpr float PLANETSHINE_DISTANCE_LIMIT_FACTOR = 100.0f;

// Planetshine from objects less than this pixel size is treated as insignificant
// and will be ignored.
static constexpr float PLANETSHINE_PIXEL_SIZE_LIMIT      =   0.1f;

// Fractional pixel offset used when rendering text as texture mapped
// quads to ensure consistent mapping of texels to pixels.
static constexpr float PixelOffset = 0.125f;

// These two values constrain the near and far planes of the view frustum
// when rendering planet and object meshes.  The near plane will never be
// closer than MinNearPlaneDistance, and the far plane is set so that far/near
// will not exceed MaxFarNearRatio.
static constexpr float MinNearPlaneDistance = 0.0001f; // km
static constexpr float MaxFarNearRatio      = 2000000.0f;

static constexpr float MinRelativeOccluderRadius = 0.005f;

// Apparent thickness in pixels below which a planet's atmosphere is treated as
// invisible. The atmosphere fades in over the following pixel, and the ring
// system is only split around the atmosphere once it reaches this thickness.
static constexpr float MinAtmosphereThicknessInPixels = 2.0f;

// Size at which the orbit cache will be flushed of old orbit paths
static constexpr unsigned int OrbitCacheCullThreshold = 200;
// Age in frames at which unused orbit paths may be eliminated from the cache
static constexpr std::uint32_t OrbitCacheRetireAge = 16;

static constexpr unsigned int StarBufferCapacity = 2048;
static constexpr unsigned int LegacyLargeStarCapacity = 512;


// Some useful unit conversions
inline float mmToInches(float mm)
{
    return mm * (1.0f / 25.4f);
}

inline float inchesToMm(float in)
{
    return in * 25.4f;
}


// Fade function for objects that shouldn't be shown when they're too small
// on screen such as orbit paths and some object labels. The will fade linearly
// from invisible at minSize pixels to full visibility at opaqueScale*minSize.
inline float sizeFade(float screenSize, float minScreenSize, float opaqueScale)
{
    return min(1.0f, (screenSize - minScreenSize) / (minScreenSize * (opaqueScale - 1)));
}

static bool
usesMultipleScattering(const Atmosphere* atmosphere, RenderFlags flags)
{
    return atmosphere != nullptr && atmosphere->multipleScattering &&
           util::is_set(flags, RenderFlags::ShowAtmospheres);
}

static bool
hasVisibleAtmosphereShell(const Atmosphere& atmosphere, double altitude, float pixelSize)
{
    return atmosphere.height > 0.0f &&
           (altitude <= 0.0 || static_cast<float>(atmosphere.height / (altitude * pixelSize)) > MinAtmosphereThicknessInPixels);
}

// A planet's atmosphere obscures its ring system when the atmosphere is
// visible and large enough on screen relative to the observer's altitude.
// In that case the rings must be split around the atmosphere render pass so
// the near half is drawn behind it.
inline bool
atmosphereObscuresRings(const Atmosphere* atmosphere, float altitude, float pixelSize)
{
    return atmosphere != nullptr &&
           atmosphere->height > 0.0f &&
           altitude > 0.0f &&
           atmosphere->height / (altitude * pixelSize) > MinAtmosphereThicknessInPixels;
}

float
getRingObscuringShellRadius(const Atmosphere* atmosphere,
                            RenderFlags renderFlags,
                            float bodyRadius)
{
    if (atmosphere == nullptr)
        return 0.0f;

    bool hasObscuringShell = false;
    float obscuringHeight = 0.0f;
    if (util::is_set(renderFlags, RenderFlags::ShowAtmospheres) &&
        atmosphere->height > 0.0f)
    {
        obscuringHeight = atmosphere->height;
        hasObscuringShell = true;
    }
    if (util::is_set(renderFlags, RenderFlags::ShowCloudMaps) &&
        atmosphere->cloudTexture != util::TextureHandle::Invalid)
    {
        obscuringHeight = std::max(obscuringHeight, atmosphere->cloudHeight);
        hasObscuringShell = true;
    }

    return hasObscuringShell
        ? (bodyRadius + obscuringHeight) / bodyRadius
        : 0.0f;
}

Renderer::Renderer() :
    pointStarVertexBuffer(std::make_unique<PointStarVertexBuffer>(*this, StarBufferCapacity)),
    glareVertexBuffer(std::make_unique<PointStarVertexBuffer>(*this, StarBufferCapacity)),
    psfPointBuffer(std::make_unique<PsfStarVertexBuffer>(*this, StarBufferCapacity)),
    psfGlowBuffer(std::make_unique<PsfStarVertexBuffer>(*this, StarBufferCapacity)),
    m_starPipelineOwner(std::make_unique<celestia::render::StarPipelineOwner>()),
    curvePlotVertexBuffer(std::make_unique<CurvePlotVertexBuffer>(*this)),
    m_atmosphereRenderer(std::make_unique<AtmosphereRenderer>(*this)),
    m_eclipticLineRenderer(std::make_unique<EclipticLineRenderer>(*this)),
    m_galaxyRenderer(std::make_unique<GalaxyRenderer>(*this)),
    m_globularRenderer(std::make_unique<GlobularRenderer>(*this)),
    m_legacyLargeStarRenderer(std::make_unique<PointStarVertexBuffer>(*this, LegacyLargeStarCapacity)),
    m_legacyLargeGlareRenderer(std::make_unique<PointStarVertexBuffer>(*this, LegacyLargeStarCapacity)),
    m_psfGlowLargeRenderer(std::make_unique<PsfStarVertexBuffer>(*this, StarBufferCapacity)),
    m_hollowMarkerRenderer(std::make_unique<SkyLineRenderer>(*this)),
    m_nebulaRenderer(std::make_unique<NebulaRenderer>(*this)),
    m_openClusterRenderer(std::make_unique<OpenClusterRenderer>(*this)),
    m_referenceMarkRenderer(std::make_unique<ReferenceMarkRenderer>(*this)),
    m_ringRenderer(std::make_unique<RingRenderer>(*this)),
    m_fontCache(ttf::FontCache::create(this))
{
}

Renderer::~Renderer() = default;

bool Renderer::setDevice(std::shared_ptr<gpu::Device> renderDevice)
{
    if (!renderDevice || (m_device && m_device != renderDevice))
        return false;

    m_device = std::move(renderDevice);
    return true;
}

const std::shared_ptr<gpu::Device>& Renderer::deviceHandle() const
{
    if (!m_device)
        m_device = std::make_shared<gl::Device>();
    return m_device;
}

#if 0
// Not used yet.

// The RectToSpherical map converts XYZ coordinates to UV coordinates
// via a cube map lookup. However, a lot of GPUs don't support linear
// interpolation of textures with > 8 bits per component, which is
// inadequate precision for storing texture coordinates. To work around
// this, we'll store the u and v texture coordinates with two 8 bit
// coordinates each: rg for u, ba for v. The coordinates are unpacked
// as: u = r * 255/256 + g * 1/255
//     v = b * 255/256 + a * 1/255
// This gives an effective precision of 16 bits for each texture coordinate.
static void RectToSphericalMapEval(float x, float y, float z,
                                   unsigned char* pixel)
{
    // Compute spherical coodinates (r is always 1)
    double phi = asin(y);
    double theta = atan2(z, -x);

    // Convert to texture coordinates
    double u = (theta / PI + 1.0) * 0.5;
    double v = (-phi / PI + 0.5);

    // Pack texture coordinates in red/green and blue/alpha
    // u = red + green/256
    // v = blue* + alpha/256
    uint16_t rg = (uint16_t) (u * 65535.99);
    uint16_t ba = (uint16_t) (v * 65535.99);
    pixel[0] = rg >> 8;
    pixel[1] = rg & 0xff;
    pixel[2] = ba >> 8;
    pixel[3] = ba & 0xff;
}
#endif


static void BuildGaussianDiscMipLevel(std::byte* mipPixels,
                                      unsigned int log2size,
                                      float fwhm,
                                      float power)
{
    const unsigned int size = 1U << log2size;
    const float sigma = fwhm / 2.3548f;
    const float isig2 = 1.0f / (2.0f * sigma * sigma);
    // Store 1/sqrt(2*pi) in constexpr sfactor
    constexpr auto sfactor = static_cast<float>(0.5 * std::numbers::sqrt2 * std::numbers::inv_sqrtpi);
    const float s = sfactor / sigma;

    const float center = static_cast<float>(size - 1U) * 0.5f;
    for (unsigned int i = 0U; i < size; ++i)
    {
        float y = static_cast<float>(i) - center;
        for (unsigned int j = 0U; j < size; ++j)
        {
            float x = static_cast<float>(j) - center;
            float r2 = x * x + y * y;
            float f = s * std::exp(-r2 * isig2) * power;

            constexpr float colorScale = 0x1.fffffep+7f; // next float below 256
            *mipPixels = static_cast<std::byte>(colorScale * std::min(f, 1.0f));
            ++mipPixels;
        }
    }
}


static void BuildGlareMipLevel(std::byte* mipPixels,
                               unsigned int log2size,
                               float scale,
                               float base)
{
    const unsigned int size = 1U << log2size;
    const float center = static_cast<float>(size - 1U) * 0.5f;
    for (unsigned int i = 0U; i < size; ++i)
    {
        float y = static_cast<float>(i) - center;
        for (unsigned int j = 0U; j < size; ++j)
        {
            float x = static_cast<float>(j) - center;
            float r = std::hypot(x, y);
            float f = std::pow(base, r * scale);
            constexpr float colorScale = 0x1.fffffep+7f; // next float below 256
            *mipPixels = static_cast<std::byte>(colorScale * std::min(f, 1.0f));
            ++mipPixels;
        }
    }
}


#if 0
// An alternate glare function, based roughly on results in Spencer, G. et al,
// 1995, "Physically-Based Glare Effects for Digital Images"
static void BuildGlareMipLevel2(unsigned char* mipPixels,
                                unsigned int log2size,
                                float scale)
{
    unsigned int size = 1 << log2size;

    for (unsigned int i = 0; i < size; i++)
    {
        float y = (float) i - size / 2;
        for (unsigned int j = 0; j < size; j++)
        {
            float x = (float) j - size / 2;
            float r = (float) sqrt(x * x + y * y);
            float f = 0.3f / (0.3f + r * r * scale * scale * 100);
            /*
            if (i == 0 || j == 0 || i == size - 1 || j == size - 1)
                f = 1.0f;
            */
            mipPixels[i * size + j] = (unsigned char) (255.99f * min(f, 1.0f));
        }
    }
}
#endif


static std::unique_ptr<Texture>
BuildGaussianDiscTexture(gpu::Device& device, unsigned int log2size)
{
    unsigned int size = 1U << log2size;
    Image img(PixelFormat::sLuminance, size, size, log2size + 1);

    for (unsigned int mipLevel = 0; mipLevel <= log2size; ++mipLevel)
    {
        float fwhm = std::exp2(static_cast<float>(log2size - mipLevel)) * 0.3f;
        BuildGaussianDiscMipLevel(img.getMipLevel(mipLevel),
                                  log2size - mipLevel,
                                  fwhm,
                                  std::exp2(static_cast<float>(log2size - mipLevel)));
    }

    return std::make_unique<ImageTexture>(device, img,
                                          Texture::EdgeClamp,
                                          Texture::DefaultMipMaps);
}

static std::unique_ptr<Texture>
BuildGaussianGlareTexture(gpu::Device& device, unsigned int log2size)
{
    unsigned int size = 1U << log2size;
    Image img(PixelFormat::sLuminance, size, size, log2size + 1);

    for (unsigned int mipLevel = 0; mipLevel <= log2size; mipLevel++)
    {
#if 0
        // Optional gaussian glare
        float fwhm = std::exp2(static_cast<float>(log2size - mipLevel)) * 0.15f;
        float power = std::exp2(static_cast<float>(log2size - mipLevel)) * 0.15f;
        BuildGaussianDiscMipLevel(img->getMipLevel(mipLevel),
                                  log2size - mipLevel,
                                  fwhm,
                                  power);
#endif
        BuildGlareMipLevel(img.getMipLevel(mipLevel),
                           log2size - mipLevel,
                           25.0f / std::exp2(static_cast<float>(log2size - mipLevel)),
                           0.66f);
#if 0
        BuildGlareMipLevel2(img->getMipLevel(mipLevel),
                            log2size - mipLevel,
                            1.0f / std::exp2(static_cast<float>(log2size - mipLevel)));
#endif
    }

    return std::make_unique<ImageTexture>(device, img,
                                          Texture::EdgeClamp,
                                          Texture::DefaultMipMaps);
}


static BodyClassification
translateLabelModeToClassMask(RenderLabels labelMode)
{
    BodyClassification classMask = BodyClassification::EmptyMask;

    if (util::is_set(labelMode, RenderLabels::PlanetLabels))
        classMask |= BodyClassification::Planet;
    if (util::is_set(labelMode, RenderLabels::DwarfPlanetLabels))
        classMask |= BodyClassification::DwarfPlanet;
    if (util::is_set(labelMode, RenderLabels::MoonLabels))
        classMask |= BodyClassification::Moon;
    if (util::is_set(labelMode, RenderLabels::MinorMoonLabels))
        classMask |= BodyClassification::MinorMoon;
    if (util::is_set(labelMode, RenderLabels::AsteroidLabels))
        classMask |= BodyClassification::Asteroid;
    if (util::is_set(labelMode, RenderLabels::CometLabels))
        classMask |= BodyClassification::Comet;
    if (util::is_set(labelMode, RenderLabels::SpacecraftLabels))
        classMask |= BodyClassification::Spacecraft;

    return classMask;
}

bool Renderer::init(int winWidth, int winHeight,
                    const DetailOptions& _detailOptions,
                    engine::TextureResolution resolution,
                    std::shared_ptr<engine::GeometryManager> geometryManager,
                    std::shared_ptr<const engine::TexturePaths> texturePaths,
                    std::shared_ptr<engine::ResourceSystem> resourceSystem)
{
    if (!resourceSystem->bindDevice(deviceHandle()))
        return false;

    m_scatteringCache.reset();
    m_resourceSystem = std::move(resourceSystem);
    m_geometryManager = std::make_unique<RenderGeometryManager>(geometryManager, *m_resourceSystem);
    m_textureManager = std::make_unique<TextureManager>(texturePaths, resolution, *m_resourceSystem);
    detailOptions = _detailOptions;
    atmosphereSegmentCount = detailOptions.atmosphereSegmentCount;
    cloudSegmentCount = detailOptions.cloudSegmentCount;
    atmosphereExtinctionThreshold = detailOptions.atmosphereExtinctionThreshold;
    atmosphereExtinctionFactor = -std::log(atmosphereExtinctionThreshold);

    m_atmosphereRenderer->initGL();

    m_markerVO = std::make_unique<gpu::VertexObject>(device().createVertexObject(gpu::VertexObject::Primitive::Triangles));

    if (!device().requiresExplicitPasses())
    {
        m_rectVO = std::make_unique<gpu::VertexObject>(device().createVertexObject(gpu::VertexObject::Primitive::TriangleFan));
        m_rectBO = device().createBuffer(gpu::Buffer::Type::Vertex);
    }

    m_lodSphere = std::make_unique<LODSphereMesh>(device());

    m_gaussianDiscTex = BuildGaussianDiscTexture(device(), 8);
    m_gaussianGlareTex = BuildGaussianGlareTexture(device(), 9);

    gpu::Sampler sampler{ Texture::EdgeClamp, Texture::EdgeClamp };
    sampler.anisotropy = GetTextureAnisotropy();
    m_anisotropicClampSampler = device().createSampler(sampler);
    if (device().requiresExplicitPasses())
    {
        m_annotationText = std::make_unique<AnnotationText>();
        m_overlayRenderer = std::make_unique<OverlayRenderer>(*this);
        m_annotationText->sampler = device().createSampler({ .wrapS = Texture::EdgeClamp, .wrapT = Texture::EdgeClamp,
                                                              .mipFilter = gpu::Sampler::MipFilter::None });
    }
    pointStarVertexBuffer->setTexture(*m_gaussianDiscTex, m_anisotropicClampSampler.get());
    glareVertexBuffer->setTexture(*m_gaussianGlareTex, m_anisotropicClampSampler.get());
    m_legacyLargeStarRenderer->setTexture(*m_gaussianDiscTex, m_anisotropicClampSampler.get());
    m_legacyLargeGlareRenderer->setTexture(*m_gaussianGlareTex, m_anisotropicClampSampler.get());

    device().initializeRasterState();

    m_invertedReadback = detailOptions.useMesaPackInvert && device().enableInvertedReadback();

    resize(winWidth, winHeight);

    if (exposureMode == ExposureMode::Auto && !device().colorBufferHalfFloat())
    {
        GetLogger()->warn("Auto exposure mode requires half-float color buffers; using Legacy exposure.\n");
        exposureMode = ExposureMode::Legacy;
        markSettingsChanged();
    }

    return true;
}


void Renderer::resize(int width, int height)
{
    viewportWidth = width;
    viewportHeight = height;
    projectionMode->setSize(static_cast<float>(viewportWidth), static_cast<float>(viewportHeight));
    m_orthoProjMatrix = math::Ortho2D(0.0f, static_cast<float>(viewportWidth), 0.0f, static_cast<float>(viewportHeight));
}

void Renderer::setFieldOfView(float _fov)
{
    fov = _fov;
    corrFac = (0.12f * fov / standardFOV * fov / standardFOV + 1.0f);
}

int Renderer::getScreenDpi() const
{
    return screenDpi;
}

void Renderer::setScreenDpi(int _dpi)
{
    screenDpi = _dpi;
    projectionMode->setScreenDpi(_dpi);
}

float Renderer::getTextScaleFactor() const
{
    return textScaleFactor;
}

void Renderer::setTextScaleFactor(float scale)
{
    textScaleFactor = scale;
}

float Renderer::getScaleFactor() const
{
    return screenDpi / 96.0f;
}

float Renderer::getPointWidth() const
{
    return 2.0f / static_cast<float>(viewportWidth) * getScaleFactor();
}

float Renderer::getPointHeight() const
{
    return 2.0f / static_cast<float>(viewportHeight) * getScaleFactor();
}

void Renderer::setFaintestAM45deg(float _faintestAutoMag45deg)
{
    faintestAutoMag45deg = _faintestAutoMag45deg;
    markSettingsChanged();
}

float Renderer::getFaintestAM45deg() const
{
    return faintestAutoMag45deg;
}

void Renderer::setTransparentBackground(bool enabled)
{
    transparentBackground = enabled;
    markSettingsChanged();
}

bool Renderer::getTransparentBackground() const
{
    return transparentBackground;
}

TextureResolution Renderer::getResolution() const
{
    if (!m_textureManager)
        return TextureResolution::medres;
    return m_textureManager->resolution();
}

void Renderer::enableSelectionPointer()
{
    showSelectionPointer = true;
}

void Renderer::disableSelectionPointer()
{
    showSelectionPointer = false;
}

void Renderer::setRTL(bool value)
{
    rtl = value;
}

bool Renderer::isRTL() const
{
    return rtl;
}

void Renderer::setResolution(TextureResolution resolution)
{
    m_textureManager->resolution(resolution);
    markSettingsChanged();
}


std::shared_ptr<ttf::TextureFont> Renderer::getFont(FontStyle fs) const
{
    return fonts[static_cast<std::size_t>(fs)];
}

void Renderer::setFont(FontStyle fs, const std::shared_ptr<ttf::TextureFont>& font)
{
    fonts[static_cast<std::size_t>(fs)] = font;
    markSettingsChanged();
}

void Renderer::updateFonts()
{
    for (const auto& font : fonts)
    {
        if (font != nullptr)
        {
            font->update();
        }
    }
}

bool Renderer::supportsWireframe() const
{
    return m_device && m_device->supportsWireframe();
}

void Renderer::setRenderMode(RenderMode _renderMode)
{
    if (!supportsWireframe() || (_renderMode != RenderMode::Fill && _renderMode != RenderMode::Line))
        return;
    renderMode = _renderMode;
    markSettingsChanged();
}

RenderFlags Renderer::getRenderFlags() const
{
    return renderFlags;
}

void Renderer::setRenderFlags(RenderFlags _renderFlags)
{
    renderFlags = _renderFlags;
    updateBodyVisibilityMask();
    markSettingsChanged();
}

void Renderer::setAdditionalRenderFlags(AdditionalRenderFlags flags)
{
    if (additionalRenderFlags == flags)
        return;
    additionalRenderFlags = flags;
    markSettingsChanged();
}

RenderLabels Renderer::getLabelMode() const
{
    return labelMode;
}

void Renderer::setLabelMode(RenderLabels _labelMode)
{
    labelMode = _labelMode;
    markSettingsChanged();
}

shared_ptr<celestia::engine::ProjectionMode> Renderer::getProjectionMode() const
{
    return projectionMode;
}

void Renderer::setProjectionMode(shared_ptr<celestia::engine::ProjectionMode> _projectionMode)
{
    projectionMode = _projectionMode;
    markSettingsChanged();
}

BodyClassification
Renderer::getOrbitMask() const
{
    return orbitMask;
}

void
Renderer::setOrbitMask(BodyClassification mask)
{
    orbitMask = mask;
    markSettingsChanged();
}

ColorTableType
Renderer::getStarColorTable() const
{
    return starColors.type();
}


void
Renderer::setStarColorTable(ColorTableType ct)
{
    starColors.setType(ct);
    markSettingsChanged();
}


float Renderer::getAmbientLightLevel() const
{
    return ambientLightLevel;
}


void Renderer::setAmbientLightLevel(float level)
{
    ambientLightLevel = level;
    markSettingsChanged();
}


float Renderer::getTintSaturation() const
{
    return tintSaturation;
}


void Renderer::setTintSaturation(float level)
{
    tintSaturation = level;
    markSettingsChanged();
}


float Renderer::getMinimumFeatureSize() const
{
    return minFeatureSize;
}


void Renderer::setMinimumFeatureSize(float pixels)
{
    minFeatureSize = pixels;
    markSettingsChanged();
}


float Renderer::getMinimumOrbitSize() const
{
    return minOrbitSize;
}

// Orbits and labels are only rendered when the orbit of the object
// occupies some minimum number of pixels on screen.
void Renderer::setMinimumOrbitSize(float pixels)
{
    minOrbitSize = pixels;
    markSettingsChanged();
}


float Renderer::getDistanceLimit() const
{
    return distanceLimit;
}


void Renderer::setDistanceLimit(float distanceLimit_)
{
    distanceLimit = distanceLimit_;
    markSettingsChanged();
}

void Renderer::getLabelAlignmentInfo(const Annotation &annotation,
                                     const ttf::TextureFont *font,
                                     TextLayout::HorizontalAlignment &halign,
                                     float &hOffset,
                                     float &vOffset) const
{
    switch (annotation.halign)
    {
    case LabelHorizontalAlignment::Center:
        halign = TextLayout::HorizontalAlignment::Center;
        hOffset = 0.0f;
        break;
    case LabelHorizontalAlignment::End:
        halign = rtl ? TextLayout::HorizontalAlignment::Left : TextLayout::HorizontalAlignment::Right;
        hOffset = -2.0f;
        break;
    case LabelHorizontalAlignment::Start:
        halign = rtl ? TextLayout::HorizontalAlignment::Right : TextLayout::HorizontalAlignment::Left;
        if (annotation.markerRep)
            hOffset = 2.0f + std::trunc(annotation.markerRep->size() / 2.0f);
        else
            hOffset = 2.0f;
        break;
    }
    if (rtl)
        hOffset = -hOffset;

    switch (annotation.valign)
    {
    case LabelVerticalAlignment::Center:
        vOffset = -static_cast<float>(font->getHeight()) / 2.0f;
        break;
    case LabelVerticalAlignment::Top:
        vOffset = -static_cast<float>(font->getHeight());
        break;
    case LabelVerticalAlignment::Bottom:
        vOffset = 0.0f;
        break;
    }
}

void Renderer::addAnnotation(vector<Annotation>& annotations,
                             const celestia::engine::MarkerRepresentation* markerRep,
                             std::string_view labelText,
                             Color color,
                             const Vector3f& pos,
                             LabelHorizontalAlignment halign,
                             LabelVerticalAlignment valign,
                             float size,
                             bool special)
{
    std::array<int, 4> view{ 0, 0, viewportWidth, viewportHeight };
    Vector3f win;
    bool success = math::ProjectPerspective(pos, m_MVPMatrix, view, win);
    if (success)
    {
        float depth = pos.x() * m_modelMatrix(2, 0) +
                      pos.y() * m_modelMatrix(2, 1) +
                      pos.z() * m_modelMatrix(2, 2);
        win.z() = -depth;

        // Discard annotations behind the camera (negative win.z);
        // they are never rendered and would corrupt the near plane
        // in buildDepthPartitions.
        if (win.z() <= 0.0f)
            return;

        // use round to remove precision error (+/- 0.0000x)
        // which causes label jittering
        float x = round(win.x());
        float y = round(win.y());
        if (abs(x - win.x()) < 0.001) win.x() = x;
        if (abs(y - win.y()) < 0.001) win.y() = y;

        Annotation a;
        if (!special || markerRep == nullptr)
             a.labelText = labelText;
        if (markerRep != nullptr)
            a.markerRep = *markerRep;
        a.color = color;
        a.position = win;
        a.halign = halign;
        a.valign = valign;
        a.size = size;
        annotations.push_back(a);
    }
}


void Renderer::addForegroundAnnotation(const celestia::engine::MarkerRepresentation* markerRep,
                                       std::string_view labelText,
                                       Color color,
                                       const Vector3f& pos,
                                       LabelHorizontalAlignment halign,
                                       LabelVerticalAlignment valign,
                                       float size)
{
    addAnnotation(foregroundAnnotations, markerRep, labelText, color, pos, halign, valign, size);
}


void Renderer::addBackgroundAnnotation(const celestia::engine::MarkerRepresentation* markerRep,
                                       std::string_view labelText,
                                       Color color,
                                       const Vector3f& pos,
                                       LabelHorizontalAlignment halign,
                                       LabelVerticalAlignment valign,
                                       float size)
{
    addAnnotation(backgroundAnnotations, markerRep, labelText, color, pos, halign, valign, size);
}


void Renderer::addSortedAnnotation(const celestia::engine::MarkerRepresentation* markerRep,
                                   std::string_view labelText,
                                   Color color,
                                   const Vector3f& pos,
                                   LabelHorizontalAlignment halign,
                                   LabelVerticalAlignment valign,
                                   float size)
{
    addAnnotation(depthSortedAnnotations, markerRep, labelText, color, pos, halign, valign, size, true);
}


// Return the orientation of the transformed camera orientation used to render the current
// frame. Available only while rendering a frame.
Quaterniond Renderer::getCameraOrientation() const
{
    return m_cameraOrientation;
}

Quaternionf Renderer::getCameraOrientationf() const
{
    return getCameraOrientation().cast<float>();
}

Matrix3d Renderer::getCameraTransform() const
{
    return m_cameraTransform;
}

void Renderer::setCameraTransform(const Matrix3d& transform)
{
    m_cameraTransform = transform;
}

float Renderer::getNearPlaneDistance() const
{
    return depthPartitions[currentIntervalIndex].nearZ;
}


void Renderer::beginObjectAnnotations()
{
    // It's an error to call beginObjectAnnotations a second time
    // without first calling end.
    assert(!objectAnnotationSetOpen);
    objectAnnotationBatches[currentIntervalIndex].start = objectAnnotations.size();
    objectAnnotationSetOpen = true;
}


void Renderer::endObjectAnnotations()
{
    objectAnnotationSetOpen = false;
    objectAnnotationBatches[currentIntervalIndex].end = objectAnnotations.size();
}


void Renderer::addObjectAnnotation(const celestia::engine::MarkerRepresentation* markerRep,
                                   std::string_view labelText,
                                   Color color,
                                   const Vector3f& pos,
                                   LabelHorizontalAlignment halign,
                                   LabelVerticalAlignment valign)
{
    assert(objectAnnotationSetOpen);
    if (objectAnnotationSetOpen)
    {
        addAnnotation(objectAnnotations, markerRep, labelText, color, pos, halign, valign);
    }
}

Vector4f renderOrbitColor(const Body *body, bool selected, float opacity,
                          const celestia::engine::RendererColors& colors)
{
    Color orbitColor;

    if (selected)
    {
        // Highlight the orbit of the selected object in red
        orbitColor = colors.SelectionOrbit;
    }
    else if (body == nullptr || !GetBodyFeaturesManager()->getOrbitColor(body, orbitColor))
    {
        BodyClassification classification = body != nullptr
            ? body->getOrbitClassification()
            : BodyClassification::Stellar;

        switch (classification)
        {
        case BodyClassification::Moon:
            orbitColor = colors.MoonOrbit;
            break;
        case BodyClassification::MinorMoon:
            orbitColor = colors.MinorMoonOrbit;
            break;
        case BodyClassification::Asteroid:
            orbitColor = colors.AsteroidOrbit;
            break;
        case BodyClassification::Comet:
            orbitColor = colors.CometOrbit;
            break;
        case BodyClassification::Spacecraft:
            orbitColor = colors.SpacecraftOrbit;
            break;
        case BodyClassification::Stellar:
            orbitColor = colors.StarOrbit;
            break;
        case BodyClassification::DwarfPlanet:
            orbitColor = colors.DwarfPlanetOrbit;
            break;
        case BodyClassification::Planet:
            [[fallthrough]];
        default:
            orbitColor = colors.PlanetOrbit;
            break;
        }
    }

    return Vector4f(orbitColor.red(), orbitColor.green(), orbitColor.blue(), opacity * orbitColor.alpha());
}

void Renderer::renderOrbit(const OrbitPathListEntry& orbitPath,
                           double t,
                           const Quaterniond& cameraOrientation,
                           const math::Frustum& frustum,
                           float nearDist,
                           float farDist)
{
    const Body* body = orbitPath.body;
    double nearZ = -nearDist;  // negate, becase z is into the screen in camera space
    double farZ = -farDist;

    const auto* orbit = body != nullptr ? body->getOrbit(t) : orbitPath.star->getOrbit();

    CurvePlot* cachedOrbit = nullptr;
    if (auto cached = orbitCache.lower_bound(orbit);
        cached != orbitCache.end() && cached->first == orbit)
    {
        cachedOrbit = cached->second.get();
        cachedOrbit->setLastUsed(frameCount);
    }
    else
    {
        // If it's not in the cache already
        double startTime = t;

        // Adjust the number of samples used for aperiodic orbits--these aren't
        // true orbits, but are sampled trajectories, generally of spacecraft.
        // Better control is really needed--some sort of adaptive sampling would
        // be ideal.
        if (orbit->isPeriodic())
        {
            startTime = t - orbit->getPeriod();
        }
        else
        {
            double begin = 0.0, end = 0.0;
            orbit->getValidRange(begin, end);

            if (begin != end)
                startTime = begin;
        }

        cachedOrbit = orbitCache.emplace_hint(cached, orbit, std::make_unique<CurvePlot>(*curvePlotVertexBuffer))->second.get();
        cachedOrbit->setLastUsed(frameCount);

        OrbitSampler sampler;
        orbit->sample(startTime,
                      startTime + orbit->getPeriod(),
                      sampler);
        sampler.insertForward(cachedOrbit);

        // If the orbit cache is full, first try and eliminate some old orbits
        // Check for old orbits at most once per frame
        if (orbitCache.size() > OrbitCacheCullThreshold && lastOrbitCacheFlush != frameCount)
        {
            // In C++20 replace the below loop with std::erase_if
            for (auto iter = orbitCache.begin(); iter != orbitCache.end();)
            {
                if (frameCount - iter->second->lastUsed() > OrbitCacheRetireAge)
                    iter = orbitCache.erase(iter);
                else
                    ++iter;
            }
            lastOrbitCacheFlush = frameCount;
        }
    }

    if (cachedOrbit->empty())
        return;

    //*** Orbit rendering parameters

    // The 'window' is the interval of time for which the orbit will be drawn.

    // End of the orbit window relative to the current simulation time. Units
    // are orbital periods. The default value is 0.5.
    const double OrbitWindowEnd     = detailOptions.orbitWindowEnd;

    // Number of orbit periods shown. The orbit window is:
    //    [ t + (OrbitWindowEnd - OrbitPeriodsShown) * T, t + OrbitWindowEnd * T ]
    // where t is the current simulation time and T is the orbital period.
    // The default value is 1.0.
    const double OrbitPeriodsShown  = detailOptions.orbitPeriodsShown;

    // Fraction of the window over which the orbit fades from opaque to transparent.
    // Fading is disabled when this value is zero.
    // The default value is 0.0.
    const double LinearFadeFraction = detailOptions.linearFadeFraction;

    // Extra size of the internal sample cache.
    const double WindowSlack        = 0.2;

    //***

    // 'Periodic' orbits are generally not strictly periodic because of perturbations
    // from other bodies. Here we update the trajectory samples to make sure that the
    // orbit covers a time range centered at the current time and covering a full revolution.
    if (orbit->isPeriodic())
    {
        double period = orbit->getPeriod();
        double endTime = t + period * OrbitWindowEnd;
        double startTime = endTime - period * OrbitPeriodsShown;

        double currentWindowStart = cachedOrbit->startTime();
        double currentWindowEnd = cachedOrbit->endTime();
        double newWindowStart = startTime - period * WindowSlack;
        double newWindowEnd = endTime + period * WindowSlack;

        if (startTime < currentWindowStart)
        {
            // Remove samples at the end of the time window
            cachedOrbit->removeSamplesAfter(newWindowEnd);

            // Trim the first sample (because it will be duplicated when we sample the orbit.)
            cachedOrbit->removeSamplesBefore(cachedOrbit->startTime() * (1.0 + 1.0e-15));

            // Add the new samples
            OrbitSampler sampler;
            orbit->sample(newWindowStart, min(currentWindowStart, newWindowEnd), sampler);
            sampler.insertBackward(cachedOrbit);
#if DEBUG_ORBIT_CACHE
            clog << "new sample count: " << cachedOrbit->sampleCount() << endl;
#endif
        }
        else if (endTime > currentWindowEnd)
        {
            // Remove samples at the beginning of the time window
            cachedOrbit->removeSamplesBefore(newWindowStart);

            // Trim the last sample (because it will be duplicated when we sample the orbit.)
            cachedOrbit->removeSamplesAfter(cachedOrbit->endTime() * (1.0 - 1.0e-15));

            // Add the new samples
            OrbitSampler sampler;
            orbit->sample(max(currentWindowEnd, newWindowStart), newWindowEnd, sampler);
            sampler.insertForward(cachedOrbit);
#if DEBUG_ORBIT_CACHE
            clog << "new sample count: " << cachedOrbit->sampleCount() << endl;
#endif
        }
    }

    // We perform vertex tranformations on the CPU because double precision is necessary to
    // render orbits properly. Start by computing the modelview matrix, to transform orbit
    // vertices into camera space.
    Affine3d modelview;
    {
        auto orientation = body == nullptr ? Quaterniond::Identity() : body->getOrbitFrame(t)->getOrientation(t);
        modelview = cameraOrientation * Translation3d(orbitPath.origin) * orientation.conjugate();
    }

    bool highlight = body != nullptr ? highlightObject.body() == body : highlightObject.star() == orbitPath.star;
    Vector4f orbitColor = renderOrbitColor(body, highlight, orbitPath.opacity, colors);

    double subdivisionThreshold = pixelSize * 40.0;

    Eigen::Vector3d viewFrustumPlaneNormals[4];
    for (unsigned int i = 0; i < 4; i++)
    {
        viewFrustumPlaneNormals[i] = frustum.plane(static_cast<math::FrustumPlane>(i)).normal().cast<double>();
    }

    if (orbit->isPeriodic())
    {
        double period = orbit->getPeriod();
        double windowEnd = t + period * OrbitWindowEnd;
        double windowStart = windowEnd - period * OrbitPeriodsShown;
        double windowDuration = windowEnd - windowStart;

        if (LinearFadeFraction == 0.0f || !util::is_set(renderFlags, RenderFlags::ShowFadingOrbits))
        {
            cachedOrbit->render(modelview,
                                nearZ, farZ, viewFrustumPlaneNormals,
                                subdivisionThreshold,
                                windowStart, windowEnd,
                                orbitColor);
        }
        else
        {
            cachedOrbit->renderFaded(modelview,
                                     nearZ, farZ, viewFrustumPlaneNormals,
                                     subdivisionThreshold,
                                     windowStart, windowEnd,
                                     orbitColor,
                                     windowStart,
                                     windowEnd - windowDuration * (1.0 - LinearFadeFraction));
        }
    }
    else
    {
        if (util::is_set(renderFlags, RenderFlags::ShowPartialTrajectories))
        {
            // Show the trajectory from the start time until the current simulation time
            cachedOrbit->render(modelview,
                                nearZ, farZ, viewFrustumPlaneNormals,
                                subdivisionThreshold,
                                cachedOrbit->startTime(), t,
                                orbitColor);
        }
        else
        {
            // Show the entire trajectory
            cachedOrbit->render(modelview,
                                nearZ, farZ, viewFrustumPlaneNormals,
                                subdivisionThreshold,
                                orbitColor);
        }
    }
}


// Convert a position in the universal coordinate system to astrocentric
// coordinates, taking into account possible orbital motion of the star.
static Vector3d astrocentricPosition(const UniversalCoord& pos,
                                     const Star& star,
                                     double t)
{
    return pos.offsetFromKm(star.getPosition(t));
}


void Renderer::autoMag(float& faintestMag, float zoom)
{
    float fieldCorr = getProjectionMode()->getFieldCorrection(zoom);
    faintestMag = faintestAutoMag45deg * std::sqrt(fieldCorr);
    saturationMag = saturationMagNight * (1.0f + fieldCorr * fieldCorr);
}


static Color legacyTintColor(float temp)
{
    // If the star is sufficiently cool, change the light color
    // from white.  Though our sun appears yellow, we still make
    // it and all hotter stars emit white light, as this is the
    // 'natural' light to which our eyes are accustomed.  We also
    // assign a slight bluish tint to light from O and B type stars,
    // though these will almost never have planets for their light
    // to shine upon.
    if (temp > 30000.0f)
        return Color(0.8f, 0.8f, 1.0f);
    else if (temp > 10000.0f)
        return Color(0.9f, 0.9f, 1.0f);
    else if (temp > 5400.0f)
        return Color(1.0f, 1.0f, 1.0f);
    else if (temp > 3900.0f)
        return Color(1.0f, 0.9f, 0.8f);
    else if (temp > 2000.0f)
        return Color(1.0f, 0.7f, 0.7f);
    return Color(1.0f, 0.4f, 0.4f);
}


// Set up the light sources for rendering a solar system.  The positions of
// all nearby stars are converted from universal to viewer-centered
// coordinates.
static void
setupLightSources(const vector<const Star*>& nearStars,
                  const UniversalCoord& observerPos,
                  double t,
                  vector<LightSource>& lightSources,
                  float tintSaturation,
                  const ColorTemperatureTable* starColors)
{
    // Fade out the illumination from cool objects. Objects at the Draper
    // point (798 K) should be visibly glowing, so set the minimum temperature
    // for illumination to be slightly below this.
    constexpr float DARK_POINT = 780.0f;
    constexpr float FADE_POINT = 1000.0f;

    lightSources.clear();

    for (const auto star : nearStars)
    {
        if (star->getVisibility())
        {
            Vector3d v = star->getPosition(t).offsetFromKm(observerPos);
            LightSource ls;
            ls.position = v;
            ls.luminosity = star->getLuminosity();
            ls.radius = star->getRadius();

            float temp = star->getTemperature();
            if (temp <= DARK_POINT)
                continue;

            // If star color mode is Enhanced, uses legacy tint colors
            if (starColors->type() == ColorTableType::Enhanced)
                ls.color = legacyTintColor(temp).linearize();
            else
            {
                float fadeFactor = temp < FADE_POINT
                    ? (temp - DARK_POINT) / (FADE_POINT - DARK_POINT)
                    : 1.0f;

                // Artificially decrease the luminosity below the fade point
                // so that other light sources in the system may provide more
                // illumination.
                ls.luminosity *= fadeFactor;

                ls.color = starColors->lookupTintColor(temp, tintSaturation, fadeFactor);
            }

            lightSources.push_back(ls);
        }
    }
}


// Set up the potential secondary light sources for rendering solar system
// bodies.
static void
setupSecondaryLightSources(vector<SecondaryIlluminator>& secondaryIlluminators,
                           const vector<LightSource>& primaryIlluminators)
{
    constexpr float au2 = math::square(astro::kilometersToAU(1.0f));

    for (auto& i : secondaryIlluminators)
    {
        i.reflectedIrradiance = 0.0f;

        for (const auto& j : primaryIlluminators)
        {
            i.reflectedIrradiance += j.luminosity / ((float) (i.position_v - j.position).squaredNorm() * au2);
        }

        i.reflectedIrradiance *= i.body->getGeomAlbedo() * i.illuminationScale;
    }
}


// Render an item from the render list
void Renderer::renderItem(const RenderListEntry& rle,
                          const Observer& observer,
                          float nearPlaneDistance,
                          float farPlaneDistance,
                          const Matrices& m)
{
    switch (rle.renderableType)
    {
    case RenderListEntry::RenderableStar:
        renderStar(*rle.star,
                   rle.position,
                   static_cast<float>(rle.distance),
                   rle.irradiance,
                   observer,
                   nearPlaneDistance, farPlaneDistance,
                   m);
        break;

    case RenderListEntry::RenderableBody:
        renderPlanet(*rle.body,
                     rle.position,
                     rle.distance,
                     rle.radius,
                     rle.irradiance,
                     observer,
                     nearPlaneDistance, farPlaneDistance,
                     m);
        break;

    case RenderListEntry::RenderableRingSystem:
    case RenderListEntry::RenderableRingSystemNear:
    case RenderListEntry::RenderableRingSystemFar:
    {
        celestia::render::RingRenderHalf half = celestia::render::RingRenderHalf::Both;
        if (rle.renderableType == RenderListEntry::RenderableRingSystemNear)
            half = celestia::render::RingRenderHalf::Near;
        else if (rle.renderableType == RenderListEntry::RenderableRingSystemFar)
            half = celestia::render::RingRenderHalf::Far;
        renderRingSystem(rle,
                         observer,
                         nearPlaneDistance,
                         farPlaneDistance,
                         m,
                         half);
        break;
    }

    case RenderListEntry::RenderableAtmosphere:
        renderPlanetAtmosphere(*rle.body,
                               rle.position,
                               rle.distance,
                               observer,
                               nearPlaneDistance, farPlaneDistance,
                               m);
        break;

    case RenderListEntry::RenderableCometTail:
        renderCometTail(*rle.body,
                        rle.position,
                        observer,
                        rle.radius,
                        rle.discSizeInPixels,
                        m);
        break;

    case RenderListEntry::RenderableReferenceMark:
        renderReferenceMark(*rle.refMark,
                            rle.position,
                            static_cast<float>(rle.distance),
                            observer.getTime(),
                            nearPlaneDistance,
                            m);
        break;

    case RenderListEntry::RenderableModel:
        renderDynamicModel(rle.modelId,
                           rle.position,
                           rle.distance,
                           observer,
                           nearPlaneDistance,
                           farPlaneDistance,
                           m);
        break;

    default:
        break;
    }
}


static void withCurrentPass(Renderer& renderer, gpu::RenderPassEncoder* pass, auto draw,
                            std::unique_ptr<gpu::CommandEncoder>* batch = nullptr)
{
    if (pass)
    {
        draw(*pass);
        return;
    }

    // Release the borrowed pass between legacy draws, even when reusing the encoder.
    std::unique_ptr<gpu::CommandEncoder> local;
    auto& encoder = batch ? *batch : local;
    if (!encoder)
        encoder = renderer.createCommandEncoder();
    if (auto* current = encoder ? encoder->beginCurrentRenderPass() : nullptr)
    {
        draw(*current);
        if (current->end() && !batch)
            static_cast<void>(renderer.device().submit(encoder->finish()));
    }
}

void Renderer::renderScene(const Observer& observer,
                           const Universe& universe,
                           float faintestMagNight,
                           const Selection& sel,
                           gpu::RenderPassEncoder* pass)
{
    assert(!annotationsPending);
    shaderManager->setCameraExposure(getEffectiveCameraExposure());

    // Get the observer's time
    double now = observer.getTime();
    realTime = observer.getRealTime();

    frameCount++;
    // Advance the frame, upload finished decodes (within budget), and
    // periodically evict stale cache entries.
    m_resourceSystem->beginFrame();
    if (m_resourceSystem->currentFrame() == m_resourceSystem->firstViewFrame())
        m_galaxyRenderer->purgeStale(*m_resourceSystem);
    m_resourceSystem->drainCaches();
    m_resourceSystem->purgeIfDue();
    settingsChanged = false;

    // Compute the size of a pixel
    float zoom = observer.getZoom();
    setFieldOfView(math::radToDeg(getProjectionMode()->getFOV(zoom)));
    cosViewConeAngle = projectionMode->getViewConeAngleMax(zoom);
    pixelSize = getProjectionMode()->getPixelSize(zoom);

    // Get the displayed surface texture set to use from the observer
    displayedSurface = observer.getDisplayedSurface();

    locationFilter = observer.getLocationFilter();

    // Highlight the selected object
    highlightObject = sel;

    m_cameraOrientation = Quaterniond(m_cameraTransform) * observer.getOrientation();

    // Get the view frustum used for culling in camera space.
    math::InfiniteFrustum frustum = projectionMode->getInfiniteFrustum(MinNearPlaneDistance, zoom);

    // Get the transformed frustum, used for culling in the astrocentric coordinate
    // system.
    math::InfiniteFrustum xfrustum(frustum);
    xfrustum.transform(getCameraOrientationf().conjugate().toRotationMatrix());

    // Set up the projection and modelview matrices.
    // We'll usethem for positioning star and planet labels.
    auto [nearZ, farZ] = projectionMode->getDefaultDepthRange();
    buildProjectionMatrix(m_projMatrix, nearZ, farZ, observer.getZoom());
    m_modelMatrix = Affine3f(getCameraOrientationf()).matrix();
    m_MVPMatrix = m_projMatrix * m_modelMatrix;

    depthSortedAnnotations.clear();
    foregroundAnnotations.clear();
    backgroundAnnotations.clear();
    backgroundAnnotationBatches.clear();
    objectAnnotations.clear();
    objectAnnotationBatches.clear();
    selectionPointerPosition.reset();

    // Put all solar system bodies into the render list.  Stars close and
    // large enough to have discernible surface detail are also placed in
    // renderList.
    renderList.clear();
    orbitPathList.clear();
    planetLightingCache.clear();
    terrainEclipses.clear();
    ringLightingCache.clear();
    lightSourceList.clear();
    secondaryIlluminators.clear();
    nearStars.clear();
    systemBodies.clear();
    terrainParents.clear();
    modelCasters.clear();
    catalogEclipseCasters.clear();
    catalogEclipsePositions.clear();
    eclipseRotations.clear();

    // See if we want to use AutoMag.
    if (util::is_set(renderFlags, RenderFlags::ShowAutoMag))
    {
        autoMag(faintestMag, zoom);
    }
    else
    {
        faintestMag = faintestMagNight;
        saturationMag = saturationMagNight;
    }

    minimumPlanetIrradiance = astro::magToIrradiance(faintestMag);
    if (util::is_set(renderFlags, RenderFlags::ShowSolarSystemObjects | RenderFlags::ShowOrbits))
    {
        buildNearSystemsLists(universe, observer, xfrustum, now);
    }

    addDynamicModelsToRenderList(universe, observer, xfrustum, now);

    setupSecondaryLightSources(secondaryIlluminators, lightSourceList);

    // Scan through the render list to see if we're inside a planetary
    // atmosphere.  If so, we need to adjust the sky color as well as the
    // limiting magnitude of stars (so stars aren't visible in the daytime
    // on planets with thick atmospheres.)
    float faintestMagWithoutAtmosphere = faintestMag;
    if (util::is_set(renderFlags, RenderFlags::ShowAtmospheres))
    {
        adjustMagnitudeInsideAtmosphere(faintestMag, saturationMag, now);
    }
    starAtmosphereBrightness =
        starStyle == StarStyle::PointSpreadFunction
            ? celestia::engine::detail::psfAtmosphereBrightness(
                  faintestMag,
                  faintestMagWithoutAtmosphere)
            : 1.0f;

    // Preserve the legacy styles' logarithmic display response to irradiance.
    // Calibrate it from the magnitude-based controls once per frame, retaining
    // at least six magnitudes of range to avoid popping at dawn and dusk.
    if (faintestMag - saturationMag >= 6.0f)
        brightnessScale = 1.0f / (faintestMag -  saturationMag);
    else
        brightnessScale = 0.1667f;

    brightnessScale *= corrFac;
    if (starStyle == StarStyle::ScaledDiscStars)
        brightnessScale *= 2.0f;

    brightnessScale *= astro::LN_MAG;
    legacyLogExposure = faintestMag / astro::LN_MAG;

    ambientColor = Color(ambientLightLevel, ambientLightLevel, ambientLightLevel).linearize();

    if (m_terrainMeshShadows)
        m_terrainMeshShadows->beginFrame();
    m_preparedMeshShadows = 0;
    if (!pass)
    {
        // Avoid spilling an in-progress multisample scene on tile GPUs.
        if (gl::IsEmbedded && m_shadowFBO)
            prepareMeshShadows(observer, xfrustum);

        if (m_shadowFBO && showTerrainMesh() && lightSourceList.size() == 1 &&
            util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrain) &&
            util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrainShadows))
            prepareTerrainShadows(observer, xfrustum);

        PipelineState clearPs;
        clearPs.depthMask = true;
        setPipelineState(clearPs);

        // Clearing before a galaxy's offscreen pass forces tile GPUs to store
        // and reload an otherwise empty multisample scene. Clear at its first draw.
        m_sceneClearPending = true;
    }

    constexpr auto grids = RenderFlags::ShowCelestialSphere | RenderFlags::ShowGalacticGrid |
                           RenderFlags::ShowEclipticGrid | RenderFlags::ShowHorizonGrid | RenderFlags::ShowEcliptic;
    if (util::is_set(renderFlags, grids))
    {
        if (!pass)
            clearSceneIfNeeded();
        withCurrentPass(*this, pass, [&](auto& skyPass) { renderSkyGrids(observer, skyPass); });
    }
    if (util::is_set(renderFlags, RenderFlags::ShowDeepSpaceObjects) && universe.getDSOCatalog() != nullptr)
        renderDeepSkyObjects(universe, observer, faintestMag, pass);
    else if (!pass)
        clearSceneIfNeeded();

    m_starPipelineOwner->pass = pass;
    if (pass)
    {
        m_lodSphere->beginFrame();
        m_atmosphereRenderer->beginFrame();
        m_ringRenderer->beginFrame();
        m_referenceMarkRenderer->beginFrame(*pass);
        if (m_cometRenderer)
            m_cometRenderer->beginFrame();
        if (m_terrain)
            m_terrain->beginFrame();
        if (m_meshResources)
            m_meshResources->beginFrame();
        if (m_surfacePsf)
            m_surfacePsf->beginFrame();
    }
    // Planets also use the star buffers, even when stars are hidden.
    if (starStyle == StarStyle::PointSpreadFunction)
    {
        preparePsfStarBuffers();
    }
    else
    {
        const float scale = starStyle == StarStyle::PointStars ? static_cast<float>(screenDpi) / 96.0f : 0.0f;
        pointStarVertexBuffer->start(pass != nullptr, scale);
        glareVertexBuffer->start(pass != nullptr);
        if (!pass)
        {
            m_legacyLargeStarRenderer->start(true);
            m_legacyLargeGlareRenderer->start(true);
        }
    }

    if (util::is_set(renderFlags, RenderFlags::ShowStars) && universe.getStarCatalog() != nullptr)
    {
        renderPointStars(*universe.getStarCatalog(), faintestMag, observer);
    }

    if (util::is_set(renderFlags, RenderFlags::ShowDiagrams | RenderFlags::ShowBoundaries))
    {
        // Translate the camera before rendering the asterisms and boundaries
        // Set up the camera for star rendering; the units of this phase
        // are light years.
        Vector3f observerPosLY = -observer.getPosition().offsetFromLy(Vector3f::Zero());

        Matrix4f projection = getProjectionMatrix();
        Matrix4f modelView = getModelViewMatrix() * math::translate(observerPosLY);

        Matrices asterismMVP = { &projection, &modelView };

        float dist = observerPosLY.norm();
        withCurrentPass(*this, pass, [&](auto& skyPass)
        {
            renderAsterisms(universe, dist, asterismMVP, skyPass);
            renderBoundaries(universe, dist, asterismMVP, skyPass);
        });
    }

    // Preserve the font and ordering of background annotation batches.
    queueBackgroundAnnotations(FontStyle::Normal);
    if (util::is_set(labelMode, RenderLabels::ConstellationLabels) && universe.getAsterisms() != nullptr)
    {
        labelConstellations(*universe.getAsterisms(), observer);
        queueBackgroundAnnotations(FontStyle::Large);
    }

    if (util::is_set(renderFlags, RenderFlags::ShowMarkers))
    {
        markersToAnnotations(universe.getMarkers(), observer, now);
    }

    // Draw the selection cursor
    bool selectionVisible = false;
    if (!sel.empty() && util::is_set(renderFlags, RenderFlags::ShowMarkers))
    {
        selectionVisible = selectionToAnnotation(sel, observer, xfrustum, now);
    }

    queueBackgroundAnnotations(FontStyle::Normal);

    removeInvisibleItems(frustum, now);

    // Sort the annotations
    // Operation is reversed because -z axis points into the screen
    std::ranges::sort(depthSortedAnnotations, std::greater{},
                      [](const auto& a) { return a.position.z(); });

    // Sort the orbit paths
    // Operation is reversed because -z axis points into the screen
    std::ranges::sort(orbitPathList, std::greater{},
                      [](const auto& op) { return op.centerZ - op.radius; });

    const bool wireframe = renderMode == RenderMode::Line;
    if (!pass)
        gpu::setPolygonMode(wireframe ? gpu::PolygonMode::Line : gpu::PolygonMode::Fill);
    else if (wireframe)
        pass->setWireframe(true);

    int nIntervals = buildDepthPartitions();
    objectAnnotationBatches.resize(nIntervals);
    renderSolarSystemObjects(observer, nIntervals, now);

    if (showSelectionPointer && !selectionVisible && !sel.empty() &&
        util::is_set(renderFlags, RenderFlags::ShowMarkers))
    {
        Vector3d position = sel.getPosition(now).offsetFromKm(observer.getPosition());
        if (xfrustum.testSphere(position, sel.radius()) == math::FrustumAspect::Outside)
            selectionPointerPosition = position;
    }

    if (!pass)
    {
        gpu::setPolygonMode(gpu::PolygonMode::Fill);
        annotationsPending = true;
    }
    else if (wireframe)
    {
        pass->setWireframe(false);
    }
    m_referenceMarkRenderer->endFrame();
    m_starPipelineOwner->pass = nullptr;
    shaderManager->setCameraExposure(1.0f);
}


bool Renderer::canSampleAnnotationDepth() const
{
    // Keep the existing depth-copy path for non-cursor markers.
    auto needsSceneDepth = [](const Annotation& a)
    {
        return a.markerRep && a.markerRep->symbol() != celestia::engine::MarkerSymbol::Crosshair;
    };
    return std::ranges::none_of(depthSortedAnnotations, needsSceneDepth)
        && std::ranges::none_of(backgroundAnnotations, needsSceneDepth)
        && std::ranges::none_of(objectAnnotations, needsSceneDepth)
        && shaderManager->getShader(StaticShader::Text, StaticShaderOptions::MultisampleDepth)
        && shaderManager->getShader(StaticShader::Crosshair, StaticShaderOptions::MultisampleDepth);
}


void Renderer::renderAnnotations(const FramebufferObject* sceneDepth, gpu::RenderPassEncoder* pass,
                                 int x, int top)
{
    if (objectAnnotationBatches.empty())
        return;
    if (pass ? !sceneDepth : !annotationsPending)
        return;

    MarkerBatch markerBatch;
    m_markerBatch = &markerBatch;
    m_annotationPass = pass;
    m_crosshairOffset = 0;
    if (m_annotationText)
        m_annotationText->offset = 0;
    m_hollowMarkerRenderer->beginMarkers(pass && sceneDepth->hasMultisampleDepth());
    m_annotationDepth = sceneDepth;
    m_annotationOrigin = pass ? Eigen::Vector2f(x, top) : Eigen::Vector2f(m_viewport[0], m_viewport[1]);
    if (!pass && sceneDepth)
    {
        // The destination depth buffer still orders annotations against each other.
        sceneDepth->bindMultisampleDepth(1);
        gpu::TextureSlot::restoreDefault();
        m_annotationTextShader = shaderManager->getShader(StaticShader::Text, StaticShaderOptions::MultisampleDepth);
        m_annotationTextShader->use();
        m_annotationTextShader->vec2Param("viewOrigin") = m_annotationOrigin;
    }

    auto setRange = [&](float nearDepth, float farDepth)
    {
        if (pass)
            pass->setDepthRange(nearDepth, farDepth);
        else
            device().targets().setDepthRange(nearDepth, farDepth);
    };
    m_annotationState = { .blend = Blend::Alpha, .depthTest = true };
    if (!pass)
        setPipelineState(m_annotationState);

    // Background annotations belong behind all scene geometry, not at the
    // midpoint of the depth buffer used by their orthographic projection.
    // This preserves opaque occlusion, but not attenuation by transparent objects.
    const bool reversed = device().reversedDepth();
    const float background = reversed ? 0.0f : 1.0f;
    setRange(background, background);
    for (const auto& batch : backgroundAnnotationBatches)
        renderAnnotations(std::span(backgroundAnnotations.cbegin() + batch.start,
                                    backgroundAnnotations.cbegin() + batch.end),
                          batch.font);

    auto annotations = std::span<const Annotation>(depthSortedAnnotations);
    int nIntervals = static_cast<int>(depthPartitions.size());
    for (int interval = 0; interval < nIntervals; ++interval)
    {
        const auto range = engine::detail::partitionDepthRange(depthPartitions, interval, reversed);
        setRange(range[0], range[1]);
        m_annotationState.depthMask = true;
        if (!pass)
            setPipelineState(m_annotationState);
        const auto& partition = depthPartitions[interval];
        annotations = renderAnnotations(annotations, -partition.nearZ, -partition.farZ, FontStyle::Normal);
        const auto& objectBatch = objectAnnotationBatches[interval];
        renderAnnotations(std::span<const Annotation>(objectAnnotations)
                              .subspan(objectBatch.start, objectBatch.end - objectBatch.start),
                          -partition.nearZ,
                          -partition.farZ,
                          FontStyle::Normal);
    }

    if (!pass && sceneDepth)
    {
        m_annotationTextShader = nullptr;
        m_annotationDepth = nullptr;
        gpu::TextureSlot(1).clearMultisample();
        gpu::TextureSlot::restoreDefault();
    }
    setRange(0.0f, 1.0f);
    m_annotationState = { .blend = Blend::Alpha, .depthMask = true };
    if (!pass)
        setPipelineState(m_annotationState);
    renderAnnotations(foregroundAnnotations, FontStyle::Normal);
    m_markerBatch = nullptr;
    if (markerBatch.encoder)
        static_cast<void>(device().submit(markerBatch.encoder->finish()));
    if (selectionPointerPosition)
        withCurrentPass(*this, pass, [&](auto& overlay) { renderSelectionPointer(overlay); });

    m_annotationPass = nullptr;
    m_annotationDepth = nullptr;
    discardAnnotations();
}


bool Renderer::annotationsRequireDepth() const
{
    return annotationsWriteDepth() ||
        (annotationsPending && std::ranges::any_of(backgroundAnnotationBatches,
                                                   [](const auto& batch) { return batch.start != batch.end; }));
}

bool Renderer::annotationsWriteDepth() const
{
    return annotationsPending &&
        (!depthSortedAnnotations.empty() ||
         std::ranges::any_of(objectAnnotationBatches,
                             [](const auto& batch) { return batch.start != batch.end; }));
}


void Renderer::discardAnnotations()
{
    backgroundAnnotationBatches.clear();
    objectAnnotationBatches.clear();
    foregroundAnnotations.clear();
    depthSortedAnnotations.clear();
    backgroundAnnotations.clear();
    objectAnnotations.clear();
    selectionPointerPosition.reset();
    annotationsPending = false;
}

static Eigen::Vector3f
calculateQuadCenter(const Eigen::Quaternionf &cameraOrientation,
                    const Eigen::Vector3f &position,
                    float radius)
{
    Matrix3f m = cameraOrientation.conjugate().toRotationMatrix();

    // Offset the glare sprite so that it lies in front of the object
    Vector3f direction = position.normalized();

    // Position the sprite on the the line between the viewer and the
    // object, and on a plane normal to the view direction.
    return position + direction * (radius / (m * Vector3f::UnitZ()).dot(direction));
}

void
Renderer::calculatePointSize(float irradiance,
                             float size,
                             float &discSize,
                             float &alpha,
                             float &glareSize,
                             float &glareAlpha) const
{
    auto appearance = celestia::engine::detail::legacyPointAppearance(irradiance, size, starStyle == StarStyle::ScaledDiscStars,
                                                                      legacyLogExposure, brightnessScale, brightnessBias);
    discSize = appearance.discSize;
    alpha = appearance.alpha;
    glareSize = appearance.glareSize;
    glareAlpha = appearance.glareAlpha;
}

// If the an object occupies a pixel or less of screen space, we don't
// render its mesh at all and just display a starlike point instead.
// Switching between the particle and mesh renderings of an object is
// jarring, however . . . so we'll blend in the particle view of the
// object to smooth things out, making it dimmer as the disc size exceeds the
// max disc size.
void Renderer::renderObjectAsPoint(const PointObjectInfo& info,
                                   float irradiance,
                                   float discSizeInPixels,
                                   const Color &color,
                                   bool useHalos,
                                   bool emissive)
{
    const Vector3f& position = info.position;
    float radius = info.radius;
    // Stars and reflective bodies share the PSF point-to-disc transition.
    // The PSF path separately controls whether a resolved body gets a glow.
    if (starStyle == StarStyle::PointSpreadFunction)
    {
        float pointScale = static_cast<float>(screenDpi) / 96.0f;
        addStarAsPsfPoint(info, color, irradiance, pointScale, discSizeInPixels, emissive);
        return;
    }

    const bool useScaledDiscs = starStyle == StarStyle::ScaledDiscStars;
    float maxDiscSize = useScaledDiscs ? MaxScaledDiscStarSize : 1.0f;
    float maxBlendDiscSize = maxDiscSize + 3.0f;

    if (discSizeInPixels >= maxBlendDiscSize && !useHalos) return;

    float fade = 1.0f;
    if (discSizeInPixels > maxDiscSize)
    {
        fade = std::min(1.0f, (maxBlendDiscSize - discSizeInPixels) /
                        (maxBlendDiscSize - maxDiscSize));
    }

    float scale = static_cast<float>(screenDpi) / 96.0f;
    float pointSize, alpha, glareSize, glareAlpha;
    calculatePointSize(irradiance, BaseStarDiscSize * scale, pointSize, alpha, glareSize, glareAlpha);

    if (useScaledDiscs && discSizeInPixels > MaxScaledDiscStarSize)
        glareAlpha = std::min(glareAlpha, (MaxScaledDiscStarSize - discSizeInPixels) / MaxScaledDiscStarSize + 1.0f);

    alpha *= fade;
    if (!emissive)
        glareAlpha *= fade;

    if (glareSize != 0.0f)
        glareSize = std::max(glareSize, pointSize * discSizeInPixels / scale * 3.0f);

    Eigen::Vector3f frontPos = calculateQuadCenter(getCameraOrientationf(), position, radius);

    if (!m_starPipelineOwner->pass && pointSize > gpu::maxPointSize())
        m_legacyLargeStarRenderer->addStar(frontPos, {color, alpha}, pointSize);
    else
        pointStarVertexBuffer->addStar(frontPos, {color, alpha}, pointSize);

    // If the object is brighter than magnitude 1, add a halo around it to
    // make it appear more brilliant.  This is a hack to compensate for the
    // limited dynamic range of monitors.
    //
    // TODO: Stars look fine but planets look unrealistically bright
    // with halos.
    if (useHalos && glareAlpha > 0.0f)
    {
        if (!m_starPipelineOwner->pass && glareSize > gpu::maxPointSize())
            m_legacyLargeGlareRenderer->addStar(frontPos, {color, glareAlpha}, glareSize);
        else
            glareVertexBuffer->addStar(frontPos, {color, glareAlpha}, glareSize);
    }
}


// Alpha for the disc-pinned PSF glow: 1 at the distance where
// glowPeak == linkedGlowPeak (bloom just reaches the limb), 0 at
// the body's surface.  In the saturated regime glowPeak is roughly
// constant in d while linkedGlowPeak ∝ 1/d^2.5, so the match
// distance is d_match = d_now * (linkedGlowPeak / glowPeak)^(1/2.5).
static float
computePsfGlowAlpha(float distance, float radius,
                    float linkedGlowPeak, float glowPeak)
{
    if (radius <= 0.0f)
        return 1.0f;
    float distToSurface = distance - radius;
    float distMatch     = distance * std::pow(linkedGlowPeak / glowPeak, 0.4f);
    float distToMatch   = distMatch - radius;
    if (distToMatch <= 0.0f)
        return 0.0f;
    return std::clamp(distToSurface / distToMatch, 0.0f, 1.0f);
}


void Renderer::addStarAsPsfPoint(const PointObjectInfo &info,
                                 const Color    &color,
                                 float           irradiance,
                                 float           pointScale,
                                 float           discSizeInPixels,
                                 bool            emissive)
{
    const Vector3f& position = info.position;
    float distance = info.distance;
    float radius   = info.radius;
    // Mirrors the PSF math in PointStarRenderer::process for far stars,
    // but submits to the same psfPointBuffer / psfGlowBuffer with KM-scale
    // positions.  The buffers are drained per-interval inside
    // renderSolarSystemObjects, which uses the per-interval (km-scale)
    // projection — this is what lets close stars (e.g. Sol at 1 AU)
    // escape the ly-scale near plane of renderPointStars.

    float exposureFactor = getEffectiveStarExposure();
    float r              = std::max(starPointRadius, 1.0e-3f);
    float peakRadScale = celestia::engine::detail::psfPeakRadianceScale(r, exposureFactor, starAtmosphereBrightness);
    float dimGate = astro::LOWEST_IRRADIATION_SRGB * starDimClipFactor;

    float minimumIrradiance = celestia::engine::detail::psfMinimumIrradiance(peakRadScale, dimGate);
    const auto peaks = celestia::engine::detail::psfPeakRadiances(
        irradiance, minimumIrradiance, peakRadScale, m_meteringScene);
    if (peaks.visual <= 0.0f && peaks.meter <= 0.0f)
        return;

    float greenScale = 1.0f;
    Color linearStarColor = psfGreenNormalization(color, 0.1f, greenScale, info.referenceEmission);
    // Normalize the intrinsic color, not the reddened light reaching the observer.
    if (!info.transmission.isOnes(0.0f))
        linearStarColor *= Color(info.transmission);
    float peakRadCol = peaks.visual * greenScale;

    Eigen::Vector3f frontPos = calculateQuadCenter(getCameraOrientationf(), position, radius);

    // Fade the cone as the mesh takes over, without changing the glow's peak.
    float pointFade = celestia::engine::detail::psfPointFade(discSizeInPixels, r, pointScale);
    float visualFade = info.surfacePointWeight.value_or(pointFade);
    const bool stellarWings = emissive && usesCalibratedLighting() &&
                              util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowBodyPsf);
    if (stellarWings && bloomStrength > 0.0f)
        visualFade = celestia::engine::detail::psfStellarVisualFade(pointFade, discSizeInPixels, r, pointScale, peakRadCol);
    if (visualFade > 0.0f || (m_meteringScene && pointFade > 0.0f))
    {
        Eigen::Vector2f radiance(peakRadCol * visualFade, peaks.meter * greenScale * pointFade);
        psfPointBuffer->addStar(frontPos, linearStarColor, radiance, 0.0f, 1.0f);
    }

    // Gate on the irradiance-based peak so the linked term only
    // enhances an already-firing glow, never starts one (keeps
    // reflective bodies with large angular radius from blooming).
    // Keep the legacy halo off even below the optical transition: fading a
    // saturated halo into a smaller crescent makes approaching moons dim.
    if (!info.surfacePointWeight && peakRadCol > 1.0f && starOptimization > 0.0f)
    {
        // Peak radiance whose bloom radius (per the shader's PSF formula)
        // equals the body's angular disc.
        float a    = starOptimization / r;
        float invB = std::numbers::pi_v<float> / r - a;
        // Exact projected limb radius; discSizeInPixels undershoots up close.
        float limbDiscPixels = discSizeInPixels;
        float fadeLimbDiscPixels = limbDiscPixels;
        if (distance > radius)
        {
            float limbAngularRadius = radius / std::sqrt(distance * distance - radius * radius);
            limbDiscPixels = limbAngularRadius / pixelSize;

            // The distance-fade derivation assumes that a growing projected limb
            // means the observer moved closer. Camera zoom also grows the limb, so
            // evaluate the fade at the projection's unit zoom instead.
            fadeLimbDiscPixels = limbAngularRadius / projectionMode->getPixelSize(1.0f);
        }
        float angR = limbDiscPixels / pointScale;
        float linkedGlowPeak = std::pow(angR * (a + invB), 2.5f);
        float fadeAngR = fadeLimbDiscPixels / pointScale;
        float fadeLinkedGlowPeak = std::pow(fadeAngR * (a + invB), 2.5f);

        float glowPeak = peakRadCol;
        if (starMaxIrradiance > 0.0f)
        {
            glowPeak = (1.0f - 1.0f / (peakRadCol / starMaxIrradiance + 1.0f))
                       * starMaxIrradiance;
        }
        // Size tracks whichever peak is larger: glowPeak in the far/overflow
        // regime, linkedGlowPeak once the disc resolves so the sprite keeps
        // pace with the growing disc instead of capping at starMaxIrradiance.
        float glowPeakToUse = std::max(glowPeak, linkedGlowPeak);

        // Fade alpha 1 → 0 between d_match and the body surface so the
        // sprite vanishes smoothly as the disc takes over.  This is a
        // continuous distance-derived value, so pass it as a float to keep
        // the transition smooth.
        float alpha = computePsfGlowAlpha(distance, radius, fadeLinkedGlowPeak, glowPeak);
        if (stellarWings)
        {
            // Crossfade the foreground glow to one clipped by the mesh.
            // Moving a single sprite through the surface would pop per pixel.
            glowPeakToUse = glowPeak;
            if (pointFade == 0.0f && angR * a >= std::pow(glowPeak, 0.4f))
                return;
            alpha = 1.0f;
        }
        alpha *= celestia::engine::detail::psfGlowOnset(peakRadCol);
        if (!emissive)
            alpha *= celestia::engine::detail::psfReflectiveGlowOnset(glowPeak, linkedGlowPeak);
        if (alpha <= 0.0f)
            return;

        // Fast oversize check: avoid computing pow unless we actually
        // need sizePhys.  sizePhys > maxPointSize is equivalent to
        // glowPeak > (maxPointSize * a / (2 * pointScale))^2.5.
        const float pointLimit = m_starPipelineOwner->pass ? 0.0f : static_cast<float>(gpu::maxPointSize());
        float glowPeakLargeThreshold = std::pow(pointLimit * a / (2.0f * pointScale), 2.5f);

        auto addGlow = [&](const Vector3f& center, float limb, float weight)
        {
            if (glowPeakToUse > glowPeakLargeThreshold)
                m_psfGlowLargeRenderer->addStar(center, linearStarColor, glowPeakToUse, limb, weight);
            else
                psfGlowBuffer->addStar(center, linearStarColor, glowPeakToUse, limb, weight);
        };
        if (stellarWings)
        {
            if (pointFade > 0.0f)
                addGlow(frontPos, 0.0f, alpha * pointFade);
            if (pointFade < 1.0f)
                addGlow(2.0f * position - frontPos, 0.0f, alpha * (1.0f - pointFade));
        }
        else
        {
            addGlow(frontPos, angR, alpha);
        }
    }
}


static SurfaceDraw renderSphereUnlit(const RenderInfo& ri,
                              const math::Frustum& frustum,
                              const Matrices &m,
                              Renderer *r,
                              LODSphereMesh *lodSphere,
                              gpu::RenderPassEncoder* pass)
{
    boost::container::static_vector<Texture*, LODSphereMesh::MAX_SPHERE_MESH_TEXTURES> textures;

    ShaderProperties shadprop;
    shadprop.texUsage = TexUsage::TextureCoordTransform;

    // Set up the textures used by this object
    if (ri.baseTex != nullptr)
    {
        shadprop.texUsage |= TexUsage::DiffuseTexture;
        textures.push_back(ri.baseTex);
    }
    if (ri.nightTex != nullptr)
    {
        shadprop.texUsage |= TexUsage::NightTexture;
        if (r->usesCalibratedLighting())
            shadprop.effects = LightingEffects::SurfaceEmission;
        textures.push_back(ri.nightTex);
    }
    if (ri.overlayTex != nullptr)
    {
        shadprop.texUsage |= TexUsage::OverlayTexture;
        textures.push_back(ri.overlayTex);
    }

    if (ri.isStar)
        shadprop.lightModel = LightingModel::StarModel;
    if (ri.terrain)
    {
        shadprop.texUsage |= TexUsage::Terrain;
        const auto usage = ri.terrain->materialUsage();
        shadprop.streamedTerrain = usage.streamed && pass != nullptr;
        if (usage.surface)
            shadprop.texUsage |= TexUsage::RegionSurface;
    }

    // Get a shader for the current rendering configuration
    auto* prog = r->getShaderManager().getShader(shadprop);
    if (prog == nullptr)
        return SurfaceDraw::Rejected;
    prog->use();

    prog->setMVPMatrices(*m.projection, *m.modelview);
    prog->textureOffset = 0.0f;
    prog->uncoveredColor = ri.uncoveredColor.toVector3();
    Eigen::Vector3f emission = ri.color.toVector3() * ri.emissiveScale;
    if (ri.isStar && r->usesCalibratedLighting())
    {
        for (int channel = 0; channel < 3; ++channel)
            emission[channel] *= engine::detail::limbDarkeningNormalization(engine::detail::StarLimbDarkening[channel]);
    }
    prog->ambientColor = emission;
    prog->nightEmissiveScale = ri.nightEmissiveScale;
    prog->materialEmission = Eigen::Vector3f::Zero();
    prog->opacity = 1.0f;
    if (ri.isStar)
        prog->eyePosition = ri.eyePos_obj;

    // Version of Boost in Ubuntu 22.04 is too old to have the built-in
    // conversion to std::span. So write it manually.
    auto maps = std::span{textures.data(), textures.size()};
    if (pass)
    {
        engine::SurfaceParams params;
        params.init(*m.modelview, *m.projection, r->getEffectiveCameraExposure());
        params.ambient << emission, 1.0f;
        params.uncoveredColor << ri.uncoveredColor.toVector3(), 1.0f;
        params.nightScale = ri.nightEmissiveScale;
        params.eye << ri.eyePos_obj, 0.0f;
        LODSphereMesh::Surface surface{ *pass, r->getTransparentBackground(), &params };
        if (ri.terrain)
            ri.terrain->render(r->device(), frustum, maps, *prog, std::dynamic_extent, *lodSphere, surface);
        else
            lodSphere->render(LODSphereMesh::Normals, frustum, ri.pixWidth, maps, prog, &surface);
        return surface.result;
    }

    r->setPipelineState({ .depthTest = true, .depthMask = true });
    if (ri.terrain)
    {
        auto* current = r->device().beginImmediatePass();
        if (!current)
            return SurfaceDraw::Rejected;
        LODSphereMesh::Surface surface{ *current, r->getTransparentBackground(), nullptr };
        ri.terrain->render(r->device(), frustum, maps, *prog, std::dynamic_extent, *lodSphere, surface);
        return current->end() ? surface.result : SurfaceDraw::Rejected;
    }
    lodSphere->render(frustum, ri.pixWidth, maps, prog);
    return SurfaceDraw::Drawn;
}


static void renderCloudsUnlit(const RenderInfo& ri,
                              const math::Frustum& frustum,
                              Texture *cloudTex,
                              float cloudTexOffset,
                              const Matrices &m,
                              Renderer *r,
                              LODSphereMesh *lodSphere,
                              gpu::RenderPassEncoder* pass, bool inside, bool depthBias)
{
    ShaderProperties shadprop;
    shadprop.texUsage = TexUsage::DiffuseTexture | TexUsage::TextureCoordTransform;
    shadprop.lightModel = LightingModel::UnlitModel;

    // Get a shader for the current rendering configuration
    auto* prog = r->getShaderManager().getShader(shadprop);
    if (prog == nullptr)
        return;
    prog->use();
    prog->setMVPMatrices(*m.projection, *m.modelview);
    prog->textureOffset = cloudTexOffset;

    if (pass)
    {
        engine::SurfaceParams params;
        params.init(*m.modelview, *m.projection, r->getEffectiveCameraExposure());
        params.ambient.setOnes();
        params.eye.setZero();
        params.cloudOffset = cloudTexOffset;
        auto layer = inside ? LODSphereMesh::Layer::CloudsInside : LODSphereMesh::Layer::Clouds;
        LODSphereMesh::Surface surface{ *pass, r->getTransparentBackground(), &params, layer, depthBias };
        lodSphere->render(0, frustum, ri.pixWidth, std::span{&cloudTex, 1}, prog, &surface);
        return;
    }

    Renderer::PipelineState ps;
    ps.blend = Renderer::Blend::Alpha;
    ps.depthTest = true;
    r->setPipelineState(ps);

    lodSphere->render(frustum, ri.pixWidth, std::span{&cloudTex, 1}, prog);
}

void
Renderer::locationsToAnnotations(const Body& body,
                                 const Vector3d& bodyPosition,
                                 const Quaterniond& bodyOrientation)
{
    assert(GetBodyFeaturesManager()->hasLocations(&body));
    auto locations = GetBodyFeaturesManager()->getLocations(&body);

    Vector3f semiAxes = body.getSemiAxes();

    float nearDist = getNearPlaneDistance();
    double boundingRadius = semiAxes.maxCoeff();

    Vector3d bodyCenter = bodyPosition;
    Vector3d viewRayOrigin = bodyOrientation * -bodyCenter;
    double labelOffset = 0.0001;

    Vector3f vn  = getCameraOrientationf().conjugate() * -Vector3f::UnitZ();
    Vector3d viewNormal = vn.cast<double>();

    math::Ellipsoidd bodyEllipsoid(semiAxes.cast<double>());

    Matrix3d bodyMatrix = bodyOrientation.conjugate().toRotationMatrix();
    float minFeaturePixelSize = minFeatureSize * static_cast<float>(getScreenDpi()) / 96.0f;

    for (const auto location : *locations)
    {
        auto featureType = location->getFeatureType();
        if ((featureType & locationFilter) == 0)
            continue;

        // Get the position of the location with respect to the planet center
        Vector3f ppos = location->getPosition();

        // Compute the bodycentric position of the location
        Vector3d locPos = ppos.cast<double>();

        // Get the planetocentric position of the label.  Add a slight scale factor
        // to keep the point from being exactly on the surface.
        Vector3d pcLabelPos = locPos * (1.0 + labelOffset);

        // Get the camera space label position
        Vector3d labelPos = bodyCenter + bodyMatrix * locPos;

        float effSize = location->getImportance();
        if (effSize < 0.0f)
            effSize = location->getSize();

        if (float pixSize = effSize / static_cast<float>(labelPos.norm() * pixelSize);
            pixSize <= minFeaturePixelSize || labelPos.dot(viewNormal) <= 0.0)
        {
            continue;
        }

        // Labels on non-ellipsoidal bodies need special handling; the
        // ellipsoid visibility test will always fail for them, since they
        // will lie on the surface of the mesh, which is inside the
        // the bounding ellipsoid. The following code projects location positions
        // onto the bounding sphere.
        if (!body.isEllipsoid())
        {
            double r = locPos.norm();
            if (r < boundingRadius)
                pcLabelPos = locPos * (boundingRadius * 1.01 / r);
        }

        double t = 0.0;

        // Test for an intersection of the eye-to-location ray with
        // the planet ellipsoid.  If we hit the planet first, then
        // the label is obscured by the planet.  An exact calculation
        // for irregular objects would be too expensive, and the
        // ellipsoid approximation works reasonably well for them.
        Eigen::ParametrizedLine<double, 3> testRay(viewRayOrigin, pcLabelPos - viewRayOrigin);

        if (bool hit = testIntersection(testRay, bodyEllipsoid, t);
            hit && t < 1.0)
        {
            continue;
        }

        // Calculate the intersection of the eye-to-label ray with the plane perpendicular to
        // the view normal that touches the front of the object's bounding sphere
        double planetZ = std::max(viewNormal.dot(bodyCenter) - boundingRadius, -nearDist * 1.001);
        double z = viewNormal.dot(labelPos);
        labelPos *= planetZ / z;

        const celestia::engine::MarkerRepresentation* locationMarker = nullptr;
        if (featureType & Location::City)
            locationMarker = &cityRep;
        else if (featureType & (Location::LandingSite | Location::Observatory))
            locationMarker = &observatoryRep;
        else if (featureType & (Location::Crater | Location::Patera))
            locationMarker = &craterRep;
        else if (featureType & (Location::Mons | Location::Tholus))
            locationMarker = &mountainRep;
        else if (featureType & (Location::EruptiveCenter))
            locationMarker = &genericLocationRep;

        Color labelColor = location->isLabelColorOverridden()
            ? location->getLabelColor()
            : colors.LocationLabel;

        addObjectAnnotation(locationMarker,
                            location->getName(true),
                            labelColor,
                            labelPos.cast<float>(),
                            LabelHorizontalAlignment::Start,
                            LabelVerticalAlignment::Bottom);
    }
}


// Estimate the fraction of light reflected from a sphere that
// reaches an object at the specified position relative to that
// sphere.
//
// This is function is just a rough approximation to the actual
// lighting integral, but it reproduces the important features
// of the way that phase and distance affect reflected light:
//    - Higher phase angles mean less reflected light
//    - The closer an object is to the reflector, the less
//      area of the reflector that is visible.
//
// We approximate the reflected light by taking a weighted average
// of the reflected light at three points on the reflector: the
// light receiver's sub-point, and the two horizon points in the
// plane of the light vector and receiver-to-reflector vector.
//
// The reflecting object is assumed to be spherical and perfectly
// Lambertian.
static float
estimateReflectedLightFraction(const Vector3d& toSun,
                               const Vector3d& toObject,
                               float radius)
{
    // Theta is half the arc length visible to the reflector
    double d = toObject.norm();
    float cosTheta = std::min((float) (radius / d), 0.999f);

    // Phi is the angle between the light vector and receiver-to-reflector vector.
    // cos(phi) is thus the illumination at the sub-point. The horizon points are
    // at phi+theta and phi-theta.
    float cosPhi = (float) (toSun.dot(toObject) / (d * toSun.norm()));

    // Use a trigonometric identity to compute cos(phi +/- theta):
    //   cos(phi + theta) = cos(phi) * cos(theta) - sin(phi) * sin(theta)

    // s = sin(phi) * sin(theta)
    float s = std::sqrt((1.0f - cosPhi * cosPhi) * (1.0f - cosTheta * cosTheta));

    float cosPhi1 = cosPhi * cosTheta - s;  // cos(phi + theta)
    float cosPhi2 = cosPhi * cosTheta + s;  // cos(phi - theta)

    // Calculate a weighted average of illumination at the three points
    return (2.0f * std::max(cosPhi, 0.0f) + std::max(cosPhi1, 0.0f) + std::max(cosPhi2, 0.0f)) * 0.25f;
}


bool
Renderer::usesCalibratedPlanetshine() const
{
    return usesCalibratedLighting() && lightSourceList.size() == 1 &&
           util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowPlanetshineScattering);
}

static void
setupObjectLighting(const vector<LightSource>& suns,
                    std::span<const SecondaryIlluminator> secondaryIlluminators,
                    const Quaternionf& objOrientation,
                    const Vector3f& objScale,
                    const Vector3d& objPosition_eye,
                    bool clampEyeDistance,
                    float logicalPixelAngularWidth,
                    bool calibrated,
                    bool calibratedPhase,
                    const Body* receiver,
                    LightingState& ls)
{
    ls.calibrated = calibrated;
    unsigned int nLights = min(MaxLights, (unsigned int) suns.size());
    if (nLights == 0)
        return;

    unsigned int i;
    for (i = 0; i < nLights; i++)
    {
        const Vector3d dir = suns[i].position - objPosition_eye;
        const double distanceKm = dir.norm();

        ls.lights[i].direction_eye = dir.cast<float>();
        float distance = ls.lights[i].direction_eye.norm();
        ls.lights[i].direction_eye *= 1.0f / distance;
        distance = astro::kilometersToAU(static_cast<float>(distanceKm));
        ls.lights[i].irradiance = suns[i].luminosity / (distance * distance);
        ls.lights[i].color = suns[i].color;

        // Store the position and apparent size because we'll need them for
        // testing for eclipses.
        ls.lights[i].position = dir;
        ls.lights[i].observerRelativePosition = suns[i].position;
        ls.lights[i].apparentSize = static_cast<float>(suns[i].radius / distanceKm);
        ls.lights[i].castsShadows = true;
        ls.lights[i].sourceIndex = i;
    }

    // Include effects of secondary illumination (i.e. planetshine)
    if (!secondaryIlluminators.empty() && i < MaxLights - 1)
    {
        float maxIrr = 0.0f;
        const SecondaryIlluminator* brightest = nullptr;

        // Only account for light from the brightest secondary source
        for (const auto& illuminator : secondaryIlluminators)
        {
            // At high zoom the float receiver position can miss its own double-precision center.
            if ((receiver && receiver->isTerrainMesh() && illuminator.body == ls.atmosphereParent) ||
                (calibratedPhase && illuminator.body == receiver))
                continue;

            Vector3d toIllum = illuminator.position_v - objPosition_eye;
            float distSquared = (float) toIllum.squaredNorm() / math::square(illuminator.radius);
            if (distSquared <= 0.01f)
                continue;

            // A receiver above an oblate pole may be inside the bounding sphere.
            if (calibratedPhase)
                distSquared = std::max(1.0f, distSquared);

            // A nearby disc can exceed its distant full-phase mean. Both
            // normalized scattering laws are bounded by twice that mean.
            float irr = illuminator.reflectedIrradiance / distSquared;
            if (irr * (calibratedPhase ? 2.0f : 1.0f) <= maxIrr)
                continue;

            if (calibratedPhase)
            {
                const Vector3d fromSun = illuminator.position_v - suns[0].position;
                irr *= engine::detail::planetshinePhase(1.0 / std::sqrt(static_cast<double>(distSquared)),
                                                        fromSun.normalized().dot(toIllum.normalized()),
                                                        illuminator.lunarLambert);
            }
            else
            {
                irr *= estimateReflectedLightFraction(objPosition_eye - suns[0].position, toIllum, illuminator.radius);
            }
            if (irr > maxIrr)
            {
                maxIrr = irr;
                brightest = &illuminator;
            }
        }

        if (brightest != nullptr)
        {
#if DEBUG_SECONDARY_ILLUMINATION
            clog << "maxIrr = " << maxIrr << ", " << brightest->body->getName() << ", "
                 << brightest->reflectedIrradiance << endl;
#endif
            Vector3d toIllum = brightest->position_v - objPosition_eye;

            ls.secondaryIlluminator = brightest->body;
            ls.lights[i].direction_eye = toIllum.cast<float>();
            ls.lights[i].direction_eye.normalize();
            ls.lights[i].irradiance = maxIrr;
            ls.lights[i].color = brightest->color;
            ls.lights[i].apparentSize = 0.0f;
            ls.lights[i].castsShadows = false;
            i++;
            nLights++;
        }
    }

    // Sort by brightness, except that calibrated planetshine shaders require
    // the star in slot zero even when a nearby reflector is brighter.
    if (nLights == 2)
    {
        if (!calibratedPhase && ls.lights[0].irradiance < ls.lights[1].irradiance)
            swap(ls.lights[0], ls.lights[1]);
    }
    else if (nLights > 2)
    {
        std::sort(ls.lights.begin(), ls.lights.begin() + nLights,
                  [](const auto &l0, const auto &l1) { return l0.irradiance > l1.irradiance; });
    }

    // Compute the total irradiance
    float totalIrradiance = 0.0f;
    for (i = 0; i < nLights; i++)
        totalIrradiance += ls.lights[i].irradiance;

    Matrix3f m = objOrientation.toRotationMatrix();

    ls.radianceScale = ls.calibrated ? engine::detail::reflectedRadianceScale(logicalPixelAngularWidth) : 1.0f;
    ls.nLights = nLights;
    for (i = 0; i < nLights; i++)
    {
        if (!ls.calibrated)
            ls.lights[i].irradiance /= totalIrradiance;

        // Compute the direction of the light in object space
        ls.lights[i].direction_obj = m * ls.lights[i].direction_eye;
    }

    Matrix3f invScale = objScale.cwiseInverse().asDiagonal();
    ls.eyePos_obj = invScale * m * -objPosition_eye.cast<float>();
    ls.eyeDir_obj = (m * -objPosition_eye.cast<float>()).normalized();

    // When the camera is very far from the object, some view-dependent
    // calculations in the shaders can exhibit precision problems. This
    // occurs with atmospheres, where the scale height of the atmosphere
    // is very small relative to the planet radius. To address the problem,
    // we'll clamp the eye distance to some maximum value. The effect of the
    // adjustment should be impercetible, since at large distances rays from
    // the camera to object vertices are all nearly parallel to each other.
    float eyeFromCenterDistance = ls.eyePos_obj.norm();
    if (eyeFromCenterDistance > 100.0f && clampEyeDistance)
    {
        ls.eyePos_obj *= 100.0f / eyeFromCenterDistance;
    }

    ls.ambientColor = Vector3f::Zero();
}


static Vector3f normalizedAxes(const Renderer::RenderProperties& obj)
{
    if (obj.terrainCamera)
        return obj.terrainCamera->axes;
    if (obj.body && obj.body->isTerrainMesh())
        return obj.body->getSemiAxes();
    return obj.radius * obj.semiAxes;
}

static float meshLodScale(double distance, float depth, float scale, float radius,
                          float pixelSize, const FramebufferObject* shadow)
{
    float units = cmod::meshUnitsPerPixel(static_cast<float>(distance) / scale, depth / scale, radius, pixelSize);
    // Keep the caster and receiver identical at the finer of the two resolutions.
    if (shadow && shadow->isValid())
        units = std::min(units, 2.0f * radius / shadow->width());
    return units;
}

FramebufferObject* Renderer::meshShadowMap(const Body* body) const
{
    if (body && body->isTerrainMesh() &&
        !util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrainShadows))
        return nullptr;
    return m_shadowFBO.get();
}

void Renderer::prepareMeshShadows(const Observer& observer, const math::InfiniteFrustum& frustum)
{
    // Retain spare maps briefly across visibility changes, not for the lifetime of the renderer.
    while (!m_meshShadows.empty() && frameCount - m_meshShadows.back().lastUsed > 120)
        m_meshShadows.pop_back();

    // Keep the original target available for inline draws. Bound extra depth storage to
    // nine 1024-square maps (36 MiB at four bytes/texel), even with larger user settings.
    const auto limit = std::min(16u, 9u * 1024 * 1024 / m_shadowMapSize / m_shadowMapSize);
    if (limit == 0 || lightSourceList.empty() || device().targets().currentSamples() <= 1)
        return;

    const double now = observer.getTime();
    const double time = astro::daysToSecs(now - astro::J2000);
    const float minSize = starStyle == StarStyle::ScaledDiscStars ? MaxScaledDiscStarSize : 1.0f;
    const bool terrain = util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrain);
    auto& targets = device().targets();
    std::array<int, 4> viewport;
    std::array<float, 2> depthRange;
    bool started = false;
    for (const auto& entry : renderList)
    {
        if (entry.renderableType != RenderListEntry::RenderableBody || entry.body->isEllipsoid())
            continue;

        Body& body = *entry.body;
        const float altitude = static_cast<float>(entry.distance - body.getRadius());
        if (!meshShadowMap(&body) || (terrain && body.isTerrainMesh()))
            continue;
        if (!body.hasVisibleGeometry() ||
            entry.radius / (std::max(MinNearPlaneDistance, altitude) * pixelSize) < minSize ||
            frustum.testSphere(entry.position, std::max(body.getRestBoundingRadius(), entry.radius)) ==
                math::FrustumAspect::Outside)
            continue;
        RenderProperties rp;
        rp.surface = displayedBodySurface(body);
        if (rp.surface->baseTexture != util::TextureHandle::Invalid ||
            util::is_set(rp.surface->appearanceFlags, Surface::Flags::Emissive))
            continue;
        auto* geometry = m_geometryManager->find(body.getGeometry());
        if (!geometry || !geometry->canPrepassShadow())
            continue;

        LightingState lights;
        Quaterniond q;
        const auto receiver = catalogReceiver(body, *rp.surface, observer, PlanetLighting::ShadowPrepass);
        setupPlanetLighting(body, entry.position, now, MinNearPlaneDistance, altitude, rp, lights, q,
                            receiver, PlanetLighting::ShadowPrepass);
        if (lights.nLights == 0)
            continue;

        if (m_preparedMeshShadows == m_meshShadows.size())
        {
            auto& slot = m_meshShadows.emplace_back();
            slot.target = device().createRenderTarget(m_shadowMapSize, m_shadowMapSize, gpu::Attachment::Depth);
        }
        auto& slot = m_meshShadows[m_preparedMeshShadows];
        slot.lastUsed = frameCount;
        if (!slot.target || !slot.target->isValid())
            break;
        if (!started)
        {
            getViewport(viewport);
            depthRange = targets.depthRange();
            targets.setDepthRange(0.0f, 1.0f);
            started = true;
        }
        RenderInfo ri;
        const Vector3f scale = geometry->isNormalized() ? normalizedAxes(rp) : Vector3f::Constant(rp.geometryScale);
        const Affine3f transform = Translation3f(entry.position) * rp.orientation.conjugate();
        const Matrix4f mv = m_modelMatrix * (transform * Scaling(scale)).matrix();
        ri.meshUnitsPerPixel = meshLodScale(entry.distance, -mv(2, 3), scale.cwiseAbs().maxCoeff(),
                                            geometry->poseRadius(time), pixelSize, m_shadowFBO.get());
        if (!prepareMeshShadow_GLSL(geometry, ri, slot.target.get(), lights, time, this, slot.matrix))
            break;
        slot.body = &body;
        slot.direction = lights.lights[0].direction_obj;
        slot.unitsPerPixel = ri.meshUnitsPerPixel;
        if (++m_preparedMeshShadows == limit)
            break;
    }
    if (started)
    {
        setViewport(viewport);
        targets.setDepthRange(depthRange[0], depthRange[1]);
        gpu::TextureSlot::restoreDefault();
    }
}

void Renderer::prepareTerrainShadows(const Observer& observer, const math::InfiniteFrustum& frustum)
{
    if (device().targets().currentSamples() <= 1)
        return;

    auto mesh = std::ranges::find_if(renderList, [&](const RenderListEntry& entry)
    {
        return entry.renderableType == RenderListEntry::RenderableBody &&
               entry.distance <= engine::TerrainMeshShadows::MaxMeshDistance &&
               entry.discSizeInPixels > 1.0f && entry.body->isTerrainMesh() && !entry.body->isEllipsoid() &&
               frustum.testSphere(entry.position, entry.radius) != math::FrustumAspect::Outside;
    });
    if (mesh == renderList.end() && terrainModels.empty())
        return;

    const Body* planet = mesh == renderList.end() ? terrainModels.front().parent
                                                 : mesh->body->getSystem()->getPrimaryBody();
    if (!planet || !planet->isEllipsoid() || !planet->hasVisibleGeometry())
        return;
    auto entry = std::ranges::find_if(renderList, [planet](const RenderListEntry& item)
    {
        return item.renderableType == RenderListEntry::RenderableBody && item.body == planet;
    });
    if (entry == renderList.end() || entry->discSizeInPixels <= 1.0f)
        return;

    RenderProperties rp;
    rp.surface = displayedBodySurface(*planet);
    if (rp.surface->heightTexture == util::TextureHandle::Invalid)
        return;

    // Depth partitions aren't built yet. Request tiles with a conservative camera frustum.
    const double now = observer.getTime();
    LightingState lights;
    Quaterniond q;
    setupPlanetLighting(*entry->body, entry->position, now, MinNearPlaneDistance,
                        static_cast<float>(entry->distance - planet->getRadius()),
                        rp, lights, q, std::nullopt, PlanetLighting::ShadowPrepass);
    rp.terrainCamera.emplace(*planet, q, observer.getPosition().offsetFromKm(planet->getPosition(now)));
    renderObject(entry->position, entry->distance, observer, MinNearPlaneDistance,
                 static_cast<float>(entry->distance) + 2.0f * rp.radius, rp, lights,
                 { &m_projMatrix, &m_modelMatrix }, true);
}

Renderer::ObjectRenderResult
Renderer::renderObject(const Vector3f& pos,
                       double distance,
                       const Observer& observer,
                       float nearPlaneDistance,
                       float farPlaneDistance,
                       const RenderProperties& obj,
                       const LightingState& ls,
                       const Matrices &m, bool shadowsOnly)
{
    RenderInfo ri;
    double now = observer.getTime();

    float altitude = static_cast<float>(distance - obj.radius);
    float discSizeInPixels = obj.radius / (max(nearPlaneDistance, altitude) * pixelSize);

    // Get the object's geometry; nullptr indicates that object is an
    // ellipsoid.
    RenderGeometry* geometry = nullptr;
    if (obj.geometry != engine::GeometryHandle::Invalid)
    {
        // This is a model loaded from a file
        geometry = m_geometryManager->find(obj.geometry);
    }

    // Get the textures . . .
    if (usesCalibratedLighting())
        ri.textureCalibrationScale = obj.surface->textureCalibrationScale;
    const auto baseTexture = obj.geometry == engine::GeometryHandle::Invalid
        ? obj.surface->baseTexture : m_textureManager->meshHandle(obj.surface->baseTexture);
    if (baseTexture != util::TextureHandle::Invalid)
        ri.baseTex = m_textureManager->find(baseTexture);
    resolveSurfaceTextures(ri, *obj.surface, obj.geometry != engine::GeometryHandle::Invalid);

    // Scaling will be nonuniform for nonspherical planets. As long as the
    // deviation from spherical isn't too large, the nonuniform scale factor
    // shouldn't mess up the lighting calculations enough to be noticeable
    // (and we turn on renormalization anyhow, which most graphics cards
    // support.)
    float radius = obj.radius;
    Vector3f scaleFactors;
    Matrix4f invMV;
    if (geometry == nullptr || geometry->isNormalized())
    {
        scaleFactors = normalizedAxes(obj);
        ri.planetRadius = scaleFactors.maxCoeff();
        ri.pointScale = 2.0f * obj.radius / pixelSize;
        // Compute the inverse model/view matrix
        Affine3f invModelView = Scaling(obj.semiAxes).inverse() *
                                obj.orientation *
                                Translation3f(-pos / obj.radius) *
                                getCameraOrientationf().conjugate();
        invMV = invModelView.matrix();
    }
    else
    {
        scaleFactors = Vector3f::Constant(obj.geometryScale);
        // Rings and atmosphere use the body radius, not MeshScale.
        ri.planetRadius = radius;
        ri.pointScale = 2.0f * obj.geometryScale / pixelSize;
        // Compute the inverse model/view matrix
        Affine3f invModelView = obj.orientation *
                                Translation3f(-pos / obj.radius) *
                                getCameraOrientationf().conjugate();
        invMV = invModelView.matrix();
    }
    // Apply the modelview transform for the object
    Affine3f transform = Translation3f(pos) * obj.orientation.conjugate();
    Matrix4f planetMV  = (*m.modelview) * (transform * Scaling(scaleFactors)).matrix();
    Matrices planetMVP = { m.projection, &planetMV };

    Matrices ringsMVP;
    Matrix4f ringsMV;
    // Draw rings inline only from inside; otherwise they are transparent
    // entries (split around the atmosphere when it hides them).
    bool showRings =
        obj.rings != nullptr &&
        util::is_set(renderFlags, RenderFlags::ShowPlanetRings) &&
        distance <= obj.rings->innerRadius;
    if (showRings)
    {
        ringsMV  = (*m.modelview) * (transform * Scaling(ri.planetRadius)).matrix();
        ringsMVP = { m.projection, &ringsMV };
    }

    Matrix3f planetRotation = obj.orientation.toRotationMatrix();

    if (obj.isStar)
        ri.eyePos_obj = -(planetRotation * (pos.cwiseQuotient(scaleFactors)));
    else
        ri.eyePos_obj = ls.eyePos_obj;

    bool insidePlanet =
        obj.geometry == engine::GeometryHandle::Invalid &&
        (scaleFactors.x() == scaleFactors.y() && scaleFactors.x() == scaleFactors.z()
             ? distance < static_cast<double>(scaleFactors.x())
             : (planetRotation * pos).cwiseQuotient(scaleFactors).squaredNorm() < 1.0f);

    ri.pixWidth = discSizeInPixels;

    // Set up the colors
    if (ri.baseTex == nullptr ||
        util::is_set(obj.surface->appearanceFlags, Surface::Flags::BlendTexture))
    {
        // Calibrated star tints are already linear; preserve the original conversion in Legacy.
        ri.color = obj.isStar && usesCalibratedLighting()
            ? obj.surface->color
            : obj.surface->color.linearize();
    }

    ri.emissiveScale = obj.emissiveScale;
    if (usesCalibratedLighting())
    {
        float angularWidth = getLogicalPixelAngularWidth();
        ri.nightEmissiveScale = engine::detail::luminanceToSceneRadiance(obj.surface->nightLuminance, angularWidth);
        ri.materialEmissiveScale = engine::detail::luminanceToSceneRadiance(obj.surface->emissiveLuminance, angularWidth);
        if (!obj.isStar && util::is_set(obj.surface->appearanceFlags, Surface::Flags::Emissive))
            ri.emissiveScale = ri.materialEmissiveScale * obj.emissiveScale;
    }
    ri.isStar = obj.isStar;
    ri.ambientColor = ambientColor;
    ri.specularColor = obj.surface->specularColor.linearize();
    ri.specularPower = obj.surface->specularPower;
    ri.lunarLambert = obj.surface->lunarLambert;

    // See if the surface should be lit
    bool lit = !util::is_set(obj.surface->appearanceFlags, Surface::Flags::Emissive);

    const bool multipleScattering = usesMultipleScattering(obj.atmosphere, renderFlags);
    ri.hasAtmosphereShell = multipleScattering &&
                            hasVisibleAtmosphereShell(*obj.atmosphere, distance - obj.radius, pixelSize);
    if (obj.terrainCamera)
    {
        // Keep the same view columns when subpixel relief falls back to a sphere.
        ri.terrainScattering = true;
        const Vector3f eye = obj.terrainCamera->eye.cast<float>();
        ri.terrain = engine::TerrainRenderer::prepare(m_terrain, *m_textureManager, *m_resourceSystem,
                                                      observer, *obj.surface, ri,
                                                      scaleFactors, pixelSize, eye, std::max(viewportWidth, viewportHeight));
        float inner = engine::terrainInnerRadius(*obj.surface, scaleFactors);
        // If the terrain draw falls back, lower the datum only enough to
        // clear the actual near plane, never beyond the inner envelope.
        float fallback = 1.0f;
        float outerRadius = radius + std::max(0.0f, obj.surface->heightMaxElevation);
        if (!ri.terrain && inner < 1.0f && distance - outerRadius < outerRadius * engine::TerrainNearFraction)
        {
            const auto& projection = *m.projection;
            float gap = nearPlaneDistance / scaleFactors.minCoeff();
            gap *= std::hypot(1.0f, 1.0f / projection(0, 0), 1.0f / projection(1, 1));
            fallback = std::clamp(eye.norm() - gap - 2.0e-6f, inner, 1.0f);
            planetMV.leftCols<3>() *= fallback;
            invMV.topRows<3>() /= fallback;
            scaleFactors *= fallback;
            ri.eyePos_obj /= fallback;
        }
        if (ri.terrain || fallback < 1.0f)
        {
            ri.terrainInnerRadius = ri.terrain ? std::min(inner, 1.0f) : fallback;
            insidePlanet = eye.squaredNorm() < inner * inner;
        }
        if (ri.terrain && (!lit || !insidePlanet))
        {
            // Terrain vertices already subtract the float eye. Restore the
            // remaining sub-meter camera motion in the model-view translation.
            const Vector3f correction = (eye.cast<double>() - obj.terrainCamera->eye).cast<float>();
            planetMV.topRightCorner<3, 1>() = planetMV.topLeftCorner<3, 3>() * correction;
        }
    }

    // The sphere rendering code uses the view frustum to determine which
    // patches are visible. In order to avoid rendering patches that can't
    // be seen, make the far plane of the frustum as close to the viewer
    // as possible.
    float frustumFarPlane = farPlaneDistance;
    if (obj.geometry == engine::GeometryHandle::Invalid && !ri.terrain)
    {
        // Only adjust the far plane for ellipsoidal objects
        float d = pos.norm();

        // Account for non-spherical objects
        float eradius = scaleFactors.minCoeff();

        if (d > eradius)
        {
            // Include a fudge factor to eliminate overaggressive clipping
            // due to limited floating point precision
            frustumFarPlane = std::sqrt(math::square(d) - math::square(eradius)) * 1.1f;
        }
        else
        {
            // We're inside the bounding sphere; leave the far plane alone
        }

        if (obj.atmosphere != nullptr)
        {
            float atmosphereHeight = max(obj.atmosphere->cloudHeight,
                                         getAtmosphereShellHeight(*obj.atmosphere));
            if (atmosphereHeight > 0.0f)
            {
                // If there's an atmosphere, we need to move the far plane
                // out so that the clouds and atmosphere shell aren't clipped.
                float atmosphereRadius = eradius + atmosphereHeight;
                frustumFarPlane += std::sqrt(math::square(atmosphereRadius) - math::square(eradius));
            }
        }
    }

    // Transform the frustum into object coordinates using the
    // inverse model/view matrix. The frustum is scaled to a
    // normalized coordinate system where the 1 unit = 1 planet
    // radius (for an ellipsoidal planet, radius is taken to be
    // largest semiaxis.)
    auto viewFrustum = projectionMode->getFrustum(nearPlaneDistance / radius, frustumFarPlane / radius, observer.getZoom());
    viewFrustum.transform(invMV);

    const Body* shadowBody = nullptr;
    if (m_shadowFBO && showTerrainMesh())
    {
        if (obj.dynamicModelId)
        {
            auto it = std::ranges::lower_bound(terrainModels, obj.dynamicModelId, {}, &TerrainModel::id);
            if (it != terrainModels.end() && it->id == obj.dynamicModelId)
                shadowBody = it->parent;
        }
        else if (obj.body && obj.body->isTerrainMesh())
        {
            shadowBody = obj.body;
        }
        else if (obj.body && obj.surface && obj.surface->heightTexture != util::TextureHandle::Invalid)
        {
            const auto* satellites = obj.body->getSatellites();
            if ((satellites && satellites->mayHaveTerrainMeshes()) ||
                std::ranges::find(terrainModels, obj.body, &TerrainModel::parent) != terrainModels.end())
                shadowBody = obj.body;
        }
    }
    if (shadowBody)
    {
        if (!m_terrainMeshShadows)
            m_terrainMeshShadows = std::make_unique<engine::TerrainMeshShadows>();
        m_terrainMeshShadows->prepare(
            *this,
            *m_resourceSystem,
            *shadowBody,
            obj.dynamicModelId,
            observer,
            ls,
            ri,
            obj.orientation,
            scaleFactors,
            std::max(viewportWidth, viewportHeight),
            viewFrustum);
    }

    if (shadowsOnly)
        return { SurfaceDraw::Culled, ri.terrainInnerRadius };

    // Get cloud layer parameters
    float cloudTexOffset    = 0.0f;
    const Atmosphere* atmosphere = obj.atmosphere;

    if (atmosphere != nullptr && atmosphere->cloudSpeed != 0.0f)
        cloudTexOffset = static_cast<float>(-math::pfmod(now * atmosphere->cloudSpeed * 0.5 * std::numbers::inv_pi, 1.0));

    auto status = SurfaceDraw::Drawn;
    if (obj.geometry == engine::GeometryHandle::Invalid)
    {
        // The body's color fills in around regional photos, but doesn't tint them.
        const bool regional = ri.terrain && ri.terrain->materialUsage().surface && ri.baseTex == nullptr &&
                              !util::is_set(obj.surface->appearanceFlags, Surface::Flags::BlendTexture);
        if (regional)
            std::swap(ri.color, ri.uncoveredColor);
        // A null model indicates that this body is a sphere
        if (lit)
        {
            status = SurfaceDraw::Rejected;
            withCurrentPass(*this, m_starPipelineOwner->pass, [&](auto& pass)
            {
                status = renderEllipsoid_GLSL(ri, ls, atmosphere, cloudTexOffset, scaleFactors,
                                             renderFlags, obj.orientation, insidePlanet, viewFrustum,
                                             planetMVP, this, m_lodSphere.get(), pass);
            });
        }
        else
        {
            auto* pass = m_starPipelineOwner->pass;
            status = renderSphereUnlit(ri, viewFrustum, planetMVP, this, m_lodSphere.get(), pass);
        }
        if (regional)
            std::swap(ri.color, ri.uncoveredColor);
    }
    else if (geometry != nullptr)
    {
        const double meshTime = obj.meshTime.value_or(astro::daysToSecs(now - astro::J2000));
        if (lit && !ri.localShadowMap && ls.nLights > 0)
            ri.meshShadowMap = meshShadowMap(obj.body);
        if (ri.meshShadowMap && obj.body)
        {
            for (const auto& slot : std::span(m_meshShadows).first(m_preparedMeshShadows))
            {
                if (slot.body == obj.body && slot.direction == ls.lights[0].direction_obj)
                {
                    ri.meshShadowMap = slot.target.get();
                    ri.preparedShadowMatrix = &slot.matrix;
                    // Use the caster's exact LOD, including the full-detail sentinel.
                    ri.meshUnitsPerPixel = slot.unitsPerPixel;
                    break;
                }
            }
        }
        // A shared terrain shadow map has already chosen the resolution of its casters.
        if (!ri.preparedShadowMatrix && !ri.localShadowMap && ri.meshUnitsPerPixel < 0.0f)
        {
            const float scale = scaleFactors.cwiseAbs().maxCoeff();
            const float radius = geometry->poseRadius(meshTime);
            ri.meshUnitsPerPixel = meshLodScale(distance, -planetMV(2, 3), scale, radius, pixelSize,
                                                ri.meshShadowMap);
        }
        std::optional<engine::MeshPass> meshPass;
        if (auto* pass = m_starPipelineOwner->pass)
        {
            if (!m_meshResources)
                m_meshResources = std::make_unique<engine::MeshResources>();
            meshPass.emplace(engine::MeshPass{ *pass, *m_meshResources, { .depthTest = true, .depthMask = true }, {} });
        }
        if (lit)
        {
            const Atmosphere* atmosphere = obj.atmosphere;
            if (const Body* parent = ls.atmosphereParent)
            {
                atmosphere = GetBodyFeaturesManager()->getAtmosphere(parent);
                ri.terrainScattering = true;
                const auto center = parent->getPosition(now);
                const auto rotation = parent->getGeometryOrientationDouble() * parent->getOrientation(now);
                const auto axes = parent->getSemiAxes();
                const Matrix3d toParent = (rotation * obj.orientation.cast<double>().normalized().conjugate()).toRotationMatrix();
                const auto* terrain = util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrain)
                    ? engine::terrainSurface(*parent, observer.getDisplayedSurface()) : nullptr;
                // Match normalizedAxes exactly: the LUT cache compares radii bit for bit.
                const float radius = parent->getRadius();
                ri.planetRadius = terrain ? axes.maxCoeff() : (radius * (axes * (1.0f / radius))).maxCoeff();
                // Normalize both endpoints in the parent ellipsoid, but keep the light and material in mesh axes.
                ri.eyePos_obj = planetRotation * -pos / ri.planetRadius;
                ri.atmosphereOrigin = (toParent.transpose() * (rotation * ls.atmosphereOffset).cwiseQuotient(axes.cast<double>())).cast<float>();
                ri.atmosphereScale = (toParent.transpose() * (ri.planetRadius * axes.cast<double>().cwiseInverse()).asDiagonal() * toParent).cast<float>();
                const double altitude = observer.getPosition().offsetFromKm(center).norm() - radius;
                ri.hasAtmosphereShell = hasVisibleAtmosphereShell(*atmosphere, altitude, pixelSize);
                if (auto it = planetLightingCache.find(parent); it != planetLightingCache.end())
                    ri.terrainInnerRadius = it->second.terrainInnerRadius;
            }
            renderGeometry_GLSL(geometry,
                                ri,
                                baseTexture,
                                ls,
                                atmosphere,
                                scaleFactors,
                                renderFlags,
                                obj.orientation,
                                meshTime,
                                planetMVP, this, meshPass ? &*meshPass : nullptr);
        }
        else
        {
            renderGeometry_GLSL_Unlit(geometry,
                                      ri,
                                      baseTexture,
                                      meshTime,
                                      planetMVP, this, meshPass ? &*meshPass : nullptr);
        }
        if (!meshPass)
            gpu::TextureSlot::restoreDefault();
        else if (!meshPass->drawn || meshPass->incomplete)
            status = SurfaceDraw::Rejected;
    }
    else
    {
        status = SurfaceDraw::Rejected;
    }

    if (!m_starPipelineOwner->pass)
        status = SurfaceDraw::Drawn;
    if (showRings && status != SurfaceDraw::Rejected)
    {
        // calculate ring segment size in pixels, actual size is segmentSizeInPixels * tan(segmentAngle)
        float segmentSizeInPixels = 2.0f * obj.rings->outerRadius / (max(nearPlaneDistance, altitude) * pixelSize);
        ri.eyePos_obj = geometry != nullptr && !geometry->isNormalized() ? Vector3f(obj.orientation * -pos / radius) : ls.eyePos_obj;
        m_ringRenderer->renderRings(*obj.rings, ri, ls,
                                    radius, 1.0f - obj.semiAxes.y(),
                                    util::is_set(renderFlags, RenderFlags::ShowRingShadows) && lit,
                                    segmentSizeInPixels,
                                    ringsMVP, distance <= obj.rings->innerRadius,
                                    celestia::render::RingRenderHalf::Both,
                                    0.0f,
                                    nearPlaneDistance, farPlaneDistance, false, m_starPipelineOwner->pass);
    }
    return { status, ri.terrainInnerRadius };
}


// Draws a planet's atmosphere and cloud layer.
void Renderer::renderAtmosphere(const Atmosphere* atmosphere, // NOSONAR(cpp:S107)
                                const RenderInfo& ri,
                                const LightingState& ls,
                                const RenderProperties& obj,
                                const Vector3f& pos,
                                double distance,
                                float radius,
                                const Vector3f& scaleFactors,
                                bool lit,
                                Texture* cloudTex,
                                Texture* cloudNormalMap,
                                float cloudTexOffset,
                                const math::Frustum& viewFrustum,
                                const Matrix4f& planetMV,
                                const Matrices& m)
{
    Matrices planetMVP = { m.projection, &planetMV };

    // Compute the apparent thickness in pixels of the atmosphere.
    // If it's only one pixel thick, it can look quite unsightly
    // due to aliasing.  To avoid popping, we gradually fade in the
    // atmosphere as it grows from two to three pixels thick.
    auto* pass = m_starPipelineOwner->pass;
    if (ri.hasAtmosphereShell)
    {
        // Only use new atmosphere code in OpenGL 2.0 path when new style parameters are defined.
        // TODO: convert old style atmopshere parameters
        if (atmosphere->mieScaleHeight > 0.0f)
        {
            m_atmosphereRenderer->render(
                ri,
                *atmosphere,
                ls,
                obj.orientation,
                scaleFactors,
                viewFrustum,
                planetMVP, pass);
        }
        else
        {
            Eigen::Matrix4f modelView = math::rotate(getCameraOrientationf());
            Matrices mvp = { m.projection, &modelView };
            float thicknessInPixels = distance > radius
                ? static_cast<float>(atmosphere->height / ((distance - radius) * pixelSize)) : 0.0f;
            m_atmosphereRenderer->renderLegacy(
                *atmosphere,
                ls,
                pos,
                obj.orientation,
                scaleFactors,
                ls.nLights > 0 ? ls.lights[0].direction_eye : Vector3f::UnitY(),
                thicknessInPixels,
                lit,
                mvp, pass);
        }
    }

    // If there's a cloud layer, we'll render it now.
    if (cloudTex != nullptr)
    {
        const bool useAtmosphericLighting = usesMultipleScattering(atmosphere, renderFlags);
        const float bodyRadius = scaleFactors.maxCoeff();
        const float cloudScale = useAtmosphericLighting
            ? (bodyRadius + atmosphere->cloudHeight) / bodyRadius
            : 1.0f + atmosphere->cloudHeight / radius;
        Matrix4f cmv = math::scale(planetMV, cloudScale);
        Matrices mvp = { m.projection, &cmv };

        // If we're beneath the cloud level, render the interior of
        // the cloud sphere.
        const bool insideCloudLayer = useAtmosphericLighting
            ? (obj.orientation * pos).cwiseQuotient(scaleFactors).squaredNorm() < cloudScale * cloudScale
            : distance - radius < atmosphere->cloudHeight;
        if (!pass && insideCloudLayer)
            gpu::setFrontFace(gpu::Winding::Clockwise);

        if (!pass)
            cloudTex->bind();

        // Cloud layers can be trouble for the depth buffer, since they tend
        // to be very close to the surface of a planet relative to the radius
        // of the planet. We'll help out by offsetting the cloud layer toward
        // the viewer.
        const bool depthBias = distance > radius * 1.1f;
        if (!pass && depthBias)
        {
            const float bias = device().reversedDepth() ? 1.0f : -1.0f;
            gpu::setDepthBias(bias, bias);
        }

        if (lit)
        {
            renderClouds_GLSL(ri, ls,
                              atmosphere,
                              cloudTex,
                              cloudNormalMap,
                              cloudTexOffset,
                              scaleFactors,
                              renderFlags,
                              insideCloudLayer,
                              obj.orientation,
                              viewFrustum,
                              mvp,
                              this,
                              m_lodSphere.get(), pass, depthBias);
        }
        else
        {
            renderCloudsUnlit(ri, viewFrustum, cloudTex, cloudTexOffset, mvp, this, m_lodSphere.get(),
                              pass, insideCloudLayer, depthBias);
        }

        if (!pass)
        {
            gpu::disableDepthBias();
            gpu::setFrontFace(gpu::Winding::CounterClockwise);
        }
    }
}


// Renders a planet's atmosphere and clouds as a sortable transparent pass.
// Rebuilds the per-object state from renderObject and takes lighting from
// setupPlanetLighting, so cloud eclipse and ring shadows match the surface.
void Renderer::renderPlanetAtmosphere(Body& body,
                                      const Vector3f& pos,
                                      double distance,
                                      const Observer& observer,
                                      float nearPlaneDistance,
                                      float farPlaneDistance,
                                      const Matrices& m)
{
    const BodyFeaturesManager* bodyFeaturesManager = GetBodyFeaturesManager();
    const Atmosphere* atmosphere = bodyFeaturesManager->getAtmosphere(&body);
    if (atmosphere == nullptr)
        return;
    const bool showClouds = util::is_set(renderFlags, RenderFlags::ShowCloudMaps) &&
                            atmosphere->cloudTexture != util::TextureHandle::Invalid;
    RenderInfo ri;
    ri.hasAtmosphereShell = util::is_set(renderFlags, RenderFlags::ShowAtmospheres) &&
                            hasVisibleAtmosphereShell(*atmosphere, distance - body.getRadius(), pixelSize);
    if (m_starPipelineOwner->pass && !showClouds && !ri.hasAtmosphereShell)
        return;

    double now = observer.getTime();
    float radius = body.getRadius();
    float altitude = static_cast<float>(distance - radius);
    float discSizeInPixels = radius / (max(nearPlaneDistance, altitude) * pixelSize);

    RenderProperties rp;
    // Use optional to avoid unnecessary initialization if we load from the cache
    std::optional<LightingState> lsOpt;
    Quaterniond q;
    // Reuse the surface pass's lighting if it ran this frame; otherwise compute
    // it (the body disc may have been too small for renderPlanet to draw, e.g.
    // under the ScaledDiscStars star style).
    if (auto it = planetLightingCache.find(&body); it != planetLightingCache.end())
    {
        if (it->second.surfaceRejected)
            return;

        rp = it->second.rp;
        ri.terrainInnerRadius = it->second.terrainInnerRadius;
        lsOpt = it->second.lights;
        q = it->second.q;
    }
    else
    {
        rp.surface = displayedBodySurface(body);
        setupPlanetLighting(body, pos, now, nearPlaneDistance, altitude, rp, lsOpt.emplace(), q,
                            catalogReceiver(body, *rp.surface, observer));
    }

    // At this point we know the optional is initialized, so the following is safe
    LightingState& ls = *lsOpt;

    ri.isMesh = rp.geometry != engine::GeometryHandle::Invalid;
    ri.planetRadius = radius;
    ri.terrainScattering = util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrain) &&
                           !ri.isMesh && rp.surface->heightTexture != util::TextureHandle::Invalid;

    const RenderGeometry* geometry = nullptr;
    if (rp.geometry != engine::GeometryHandle::Invalid)
        geometry = m_geometryManager->find(rp.geometry);

    Vector3f scaleFactors;
    Matrix4f invMV;
    if (geometry == nullptr || geometry->isNormalized())
    {
        scaleFactors = radius * rp.semiAxes;
        Affine3f invModelView = Scaling(rp.semiAxes).inverse() *
                                rp.orientation *
                                Translation3f(-pos / radius) *
                                getCameraOrientationf().conjugate();
        invMV = invModelView.matrix();
    }
    else
    {
        scaleFactors = Vector3f::Constant(usesMultipleScattering(atmosphere, renderFlags) ? radius : rp.geometryScale);
        Affine3f invModelView = rp.orientation *
                                Translation3f(-pos / radius) *
                                getCameraOrientationf().conjugate();
        invMV = invModelView.matrix();
    }

    Affine3f transform = Translation3f(pos) * rp.orientation.conjugate();
    Matrix4f planetMV  = (*m.modelview) * (transform * Scaling(scaleFactors)).matrix();

    Matrix3f planetRotation = rp.orientation.toRotationMatrix();
    ri.eyePos_obj = -(planetRotation * (pos.cwiseQuotient(scaleFactors)));

    bool insidePlanet =
        !ri.isMesh &&
        (scaleFactors.x() == scaleFactors.y() && scaleFactors.x() == scaleFactors.z()
             ? distance < static_cast<double>(scaleFactors.x())
             : (planetRotation * pos).cwiseQuotient(scaleFactors).squaredNorm() < 1.0f);

    if (insidePlanet && ri.terrainScattering)
    {
        float inner = engine::terrainInnerRadius(*rp.surface, scaleFactors);
        insidePlanet = (planetRotation * pos).cwiseQuotient(scaleFactors).squaredNorm() < inner * inner;
    }
    if (insidePlanet)
        return;

    ri.pixWidth = discSizeInPixels;

    const bool lit = !util::is_set(rp.surface->appearanceFlags, Surface::Flags::Emissive);
    Texture* cloudTex = nullptr;
    Texture* cloudNormalMap = nullptr;
    if (showClouds)
    {
        cloudTex = m_textureManager->find(atmosphere->cloudTexture);
        const bool available = cloudTex != nullptr || m_textureManager->isLoading(atmosphere->cloudTexture);
        if (!available && !ri.hasAtmosphereShell && m_starPipelineOwner->pass)
            return;
        if (available && lit && atmosphere->cloudNormalMap != util::TextureHandle::Invalid)
            cloudNormalMap = m_textureManager->find(atmosphere->cloudNormalMap);
    }

    // Only resolve the ground map if its availability can change the tint.
    if (((lit && cloudTex) || !m_starPipelineOwner->pass) && rp.surface->color != ri.color)
    {
        if (!util::is_set(rp.surface->appearanceFlags, Surface::Flags::BlendTexture) &&
            rp.surface->baseTexture != util::TextureHandle::Invalid)
        {
            ri.baseTex = m_textureManager->find(ri.isMesh ? m_textureManager->meshHandle(rp.surface->baseTexture)
                                                         : rp.surface->baseTexture);
        }
        if (ri.baseTex == nullptr)
            ri.color = rp.surface->color.linearize();
    }
    ri.ambientColor = ambientColor;
    ri.specularColor = rp.surface->specularColor.linearize();
    ri.specularPower = rp.surface->specularPower;
    ri.lunarLambert = rp.surface->lunarLambert;

    // Match renderObject's far plane so the atmosphere and clouds aren't clipped.
    float frustumFarPlane = farPlaneDistance;
    if (rp.geometry == engine::GeometryHandle::Invalid)
    {
        float d = pos.norm();
        float eradius = scaleFactors.minCoeff();
        if (d > eradius)
            frustumFarPlane = std::sqrt(math::square(d) - math::square(eradius)) * 1.1f;

        float atmosphereHeight = max(atmosphere->cloudHeight,
                                     getAtmosphereShellHeight(*atmosphere));
        if (atmosphereHeight > 0.0f)
        {
            float atmosphereRadius = eradius + atmosphereHeight;
            frustumFarPlane += std::sqrt(math::square(atmosphereRadius) - math::square(eradius));
        }
    }

    auto viewFrustum = projectionMode->getFrustum(nearPlaneDistance / radius, frustumFarPlane / radius, observer.getZoom());
    viewFrustum.transform(invMV);

    float cloudTexOffset = 0.0f;
    if (atmosphere->cloudSpeed != 0.0f)
        cloudTexOffset = static_cast<float>(-math::pfmod(now * atmosphere->cloudSpeed * 0.5 * std::numbers::inv_pi, 1.0));

    renderAtmosphere(atmosphere, ri, ls, rp, pos, distance, radius,
                     scaleFactors, lit,
                     cloudTex, cloudNormalMap, cloudTexOffset,
                     viewFrustum, planetMV, m);
}


static bool showRingShadows(RenderFlags flags)
{
    return util::is_set(flags, RenderFlags::ShowPlanetRings) && util::is_set(flags, RenderFlags::ShowRingShadows);
}

static bool needsModelCasters(RenderFlags flags)
{
    return util::is_set(flags, RenderFlags::ShowAtmospheres | RenderFlags::ShowEclipseShadows) ||
           showRingShadows(flags);
}

static bool isEclipseCaster(const Body& body, const Renderer& renderer)
{
    return body.isEllipsoid() && body.getClassification() != BodyClassification::Diffuse &&
           renderer.isVisibleBody(body);
}

void Renderer::testEclipse(const Vector3d& posReceiver,
                           float receiverRadius,
                           float receiverShadowRadius,
                           const Body& caster,
                           const Vector3d& posCaster,
                           LightingState& lightingState,
                           unsigned int lightIndex,
                           double now,
                           ModelLighting mode)
{
    // Shadows from casters much smaller than the receiver are unlikely to be relevant.
    if (caster.getRadius() >= receiverRadius * MinRelativeOccluderRadius)
    {
        const DirectionalLight& light = lightingState.lights[lightIndex];
        LightingState::EclipseShadowVector& shadows = *lightingState.shadows[lightIndex];

        float appSunRadius = light.apparentSize;

        Vector3d dir = posCaster - posReceiver;
        const double separation = dir.norm();
        // Parent-centered surveys can enclose the caster in their bounding sphere.
        if (separation <= receiverRadius && lightingState.atmosphereParent != &caster)
            return;

        EclipseShadow eclipse;
        std::pair<double, double> projection;
        double shadowSeparation = separation;
        double shadowRadius = receiverShadowRadius;
        if (mode == ModelLighting::Planet)
        {
            projection = eclipse.setAxis(dir, (dir - light.position).normalized());
        }
        else
        {
            if (dir.dot(light.position) >= light.position.squaredNorm())
                return;
            projection = eclipse.setModelAxis(dir, light.position);
        }
        if (mode != ModelLighting::Planet && !caster.isSphere() && caster.getSemiAxes().minCoeff() > 0.0f)
        {
            auto [it, inserted] = eclipseRotations.try_emplace(&caster);
            if (inserted)
                it->second = caster.getGeometryOrientation().cast<double>() * caster.getEclipticToBodyFixed(now);
            projection = eclipse.projectLimb(caster.getSemiAxes().cast<double>(), it->second, dir,
                                             -light.position.normalized(), appSunRadius);
            appSunRadius *= eclipse.angularScale;
            shadowSeparation = std::hypot(projection.first, projection.second);
            shadowRadius *= static_cast<double>(caster.getRadius()) / caster.getSemiAxes().minCoeff();
        }
        const auto [axialDistance, shadowOffset] = projection;
        const auto* features = GetBodyFeaturesManager();
        const bool angular = mode != ModelLighting::Planet && appSunRadius > 0.0f;
        const double spread = (shadowSeparation + shadowRadius) * appSunRadius;
        // The solid horizon is independent of external eclipses. Multiple
        // scattering already accounts for it in the primary beam and skylight.
        const bool castShadow = lightingState.atmosphereParent == &caster
            ? lightIndex != 0 || !features->getAtmosphere(&caster)->multipleScattering
            : util::is_set(renderFlags, RenderFlags::ShowEclipseShadows);
        // Reject tiny transits before requesting an atmospheric profile.
        if (castShadow &&
            axialDistance > (angular ? -spread - shadowRadius : 0.0) &&
                 (axialDistance - shadowRadius) * appSunRadius < 16 * caster.getRadius())
        {
            eclipse.setRadii(caster.getRadius(), axialDistance, appSunRadius);
            const auto* atmosphere = features->getAtmosphere(&caster);
            // A low orbiter can be outside the atmosphere even when its
            // projection on the shadow axis is shorter than the caster radius.
            // Unresolved sprites use direct beam extinction and geometric
            // visibility. During crossfade both draws share the mesh profile.
            if (axialDistance > 0.0 && mode != ModelLighting::Point &&
                atmosphere != nullptr && atmosphere->refractivity > 0.0f &&
                (mode == ModelLighting::Planet ||
                 (util::is_set(renderFlags, RenderFlags::ShowAtmospheres) && eclipse.modelProfileFits())) &&
                shadowSeparation > caster.getRadius() + engine::EclipseAtmosphereHeight(*atmosphere))
            {
                const auto extinction = mode == ModelLighting::Planet ? *atmosphere :
                    atmosphere->modelExtinction();
                eclipse.profile = m_eclipseProfiles.find(
                    *m_resourceSystem, extinction, caster.getRadius(), axialDistance, appSunRadius,
                    shadowOffset - shadowRadius, shadowOffset + shadowRadius);
            }

            // The geometric penumbra is a cone; profiles use a fixed receiver plane.
            double clearance = shadowOffset - axialDistance * appSunRadius;
            double limit = eclipse.casterRadius + shadowRadius * std::hypot(1.0, appSunRadius);
            if (eclipse.profile)
            {
                clearance = shadowOffset;
                limit = eclipse.profile->radius + shadowRadius;
            }
            else if (angular)
            {
                // Test the nearest solar ray before consuming a limited shadow slot.
                const double sine = std::min(1.0, static_cast<double>(appSunRadius));
                const double cosine = std::sqrt(1.0 - sine * sine);
                clearance = axialDistance * cosine + shadowOffset * sine > 0.0
                    ? shadowOffset * cosine - axialDistance * sine : shadowSeparation;
                limit = eclipse.casterRadius + shadowRadius;
            }
            if (clearance < limit)
            {
                eclipse.caster = &caster;
                if (angular && !eclipse.profile)
                {
                    eclipse.angularVisibility = true;
                    eclipse.limbOffset = static_cast<float>(shadowOffset - caster.getRadius());
                }
                shadows.push_back(eclipse);
            }
        }

        if (mode == ModelLighting::Point || mode == ModelLighting::BlendedPoint || !showRingShadows(renderFlags))
            return;

        if (auto rings = features->getRings(&caster); rings != nullptr)
        {
            const Vector3d shadowDirection = (dir - light.position).normalized();
            const auto [ringAxialDistance, dist] = eclipse.setAxis(dir, shadowDirection);
            // The shadow volume of the rings is an oblique circular cylinder
            if (dist < rings->outerRadius + receiverShadowRadius &&
                shadowDirection.dot(light.position) < 0.0)
            {
                if (ringAxialDistance <= -(rings->outerRadius + receiverShadowRadius))
                    return;
                RingShadow& shadow = lightingState.ringShadows[lightIndex];
                if (shadow.ringSystem == nullptr ||
                    dir.squaredNorm() < shadow.origin.cast<double>().squaredNorm())
                {
                    shadow.origin = dir.cast<float>();
                    shadow.direction = shadowDirection.cast<float>();
                    shadow.ringSystem = rings;
                    shadow.casterOrientation = caster.getOrientation(now).cast<float>();
                }
            }
        }
    }
}


void Renderer::CatalogCasters::clear()
{
    bodies.clear();
    atmospheres.clear();
    nodes.clear();
    extended.clear();
}

void Renderer::CatalogCasters::index()
{
    // Store each subtree's bounding sphere at its median. Splitting along
    // the widest axis keeps the same index usable for every light direction.
    nodes.reserve(bodies.size());
    for (std::size_t i = 0; i < bodies.size(); ++i)
    {
        // Ring shadows and refracted profiles can extend beyond the geometric cone.
        if (bodies[i].extended)
            extended.push_back(i);
        else
            nodes.emplace_back().caster = i;
    }
    auto build = [&](auto&& self, std::size_t first, std::size_t last) -> void
    {
        if (first == last)
            return;
        Eigen::AlignedBox3d bounds;
        double largest = 0.0;
        double stretch = 1.0;
        for (auto i = first; i < last; ++i)
        {
            const auto& caster = bodies[nodes[i].caster];
            bounds.extend(caster.position);
            largest = std::max(largest, static_cast<double>(caster.body->getRadius()));
            stretch = std::max(stretch, caster.stretch);
        }
        Eigen::Index axis;
        bounds.sizes().maxCoeff(&axis);
        const auto mid = std::midpoint(first, last);
        std::nth_element(nodes.begin() + first, nodes.begin() + mid, nodes.begin() + last,
                         [&](const Node& a, const Node& b)
                         { return bodies[a.caster].position[axis] < bodies[b.caster].position[axis]; });
        nodes[mid].center = bounds.center();
        nodes[mid].radius = bounds.sizes().norm() * 0.5 + largest;
        nodes[mid].stretch = stretch;
        self(self, first, mid);
        self(self, mid + 1, last);
    };
    build(build, 0, nodes.size());
}

void Renderer::CatalogCasters::candidates(const Vector3d& receiver, const DirectionalLight& light,
                                         float radius, std::vector<std::size_t>& result) const
{
    const Vector3d direction = light.position.normalized();
    auto intersects = [&](const Vector3d& center, double extent, double stretch)
    {
        const Vector3d delta = center - receiver;
        // Ellipsoid projection can stretch both separation and angular radius.
        const double reach = extent + radius * stretch +
                             (delta.norm() + extent + radius) * light.apparentSize * stretch * stretch;
        return delta.cross(direction).squaredNorm() <= reach * reach;
    };
    if (nodes.empty())
    {
        result.clear();
        for (std::size_t i = 0; i < bodies.size(); ++i)
        {
            const auto& caster = bodies[i];
            if (caster.extended || intersects(caster.position, caster.body->getRadius(), caster.stretch))
                result.push_back(i);
        }
        return;
    }
    result = extended;
    auto visit = [&](auto&& self, std::size_t first, std::size_t last) -> void
    {
        if (first == last)
            return;
        const auto mid = std::midpoint(first, last);
        const auto& node = nodes[mid];
        if (!intersects(node.center, node.radius, node.stretch))
            return;
        const auto& caster = bodies[node.caster];
        if (intersects(caster.position, caster.body->getRadius(), caster.stretch))
            result.push_back(node.caster);
        self(self, first, mid);
        self(self, mid + 1, last);
    };
    visit(visit, 0, nodes.size());
    // Preserve catalog order when more shadows intersect than the shader supports.
    std::ranges::sort(result);
}

void Renderer::setupModelEclipses(const Vector3d& receiver, float radius, float shadowReceiverRadius,
                                  LightingState& lights, double now, ModelLighting mode)
{
    // Models can pass through a shadow unrelated to their orbit frame.
    std::vector<std::size_t> candidates;
    for (unsigned int li = 0; li < lights.nLights; ++li)
    {
        if (!lights.lights[li].castsShadows)
            continue;
        modelCasters.candidates(receiver, lights.lights[li], shadowReceiverRadius, candidates);
        for (auto i : candidates)
        {
            const auto& caster = modelCasters.bodies[i];
            if (caster.body == lights.atmosphereParent)
                continue; // The solid horizon already has priority over external eclipses.
            testEclipse(receiver, radius, shadowReceiverRadius, *caster.body, caster.position, lights, li, now, mode);
        }
    }
}

void Renderer::setupCatalogEclipses(const Body& body, float shadowReceiverRadius,
                                    LightingState& lights, double now, ModelLighting mode, bool drawMesh)
{
    auto castsShadow = [this](const Body& caster)
    {
        return (util::is_set(renderFlags, RenderFlags::ShowEclipseShadows) ||
                GetBodyFeaturesManager()->getRings(&caster) != nullptr) && isEclipseCaster(caster, *this);
    };
    auto position = [&](const Body& object) -> const Vector3d&
    {
        auto [it, inserted] = catalogEclipsePositions.try_emplace(&object);
        if (inserted)
            it->second = object.getAstrocentricPosition(now);
        return it->second;
    };
    const auto& receiver = position(body);
    auto testCaster = [&](const Body& caster, const Vector3d& center)
    {
        for (unsigned int li = 0; li < lights.nLights; ++li)
            if (lights.lights[li].castsShadows)
                testEclipse(receiver, body.getRadius(), shadowReceiverRadius,
                            caster, center, lights, li, now, mode);
    };

    // Check direct satellites and parents along the active frame chain.
    const Body* current = &body;
    const Body* previous = nullptr;
    while (current)
    {
        // Meshless points use ancestor eclipses only, avoiding all-pairs sibling tests.
        if (const FrameTree* tree = current->getFrameTree(); drawMesh && tree && tree->childCount() != 0)
        {
            auto [it, inserted] = catalogEclipseCasters.try_emplace(tree);
            if (inserted)
            {
                for (unsigned int i = 0; i < tree->childCount(); ++i)
                {
                    const auto* phase = tree->getChild(i);
                    if (phase->includes(now) && castsShadow(*phase->body()))
                        it->second.push_back({ phase->body(), position(*phase->body()) });
                }
            }
            for (const auto& caster : it->second)
                if (caster.body != previous)
                    testCaster(*caster.body, caster.position);
        }
        previous = current;
        current = current->getTimeline()->findPhase(now).getFrameTree()->getOwner().body();
        if (current && current->extant(now) && castsShadow(*current))
            testCaster(*current, position(*current));
    }
}

static float bodyPoseRadius(const Body& body, RenderGeometry& geometry, double now)
{
    float scale = geometry.isNormalized() ? body.getRadius() : std::abs(body.getGeometryScale());
    return std::max(body.getRadius(), scale * geometry.poseRadius(astro::daysToSecs(now - astro::J2000)));
}

const Surface* Renderer::displayedBodySurface(const Body& body) const
{
    if (!displayedSurface.empty())
    {
        if (auto* surface = GetBodyFeaturesManager()->getAlternateSurface(&body, displayedSurface))
            return surface;
    }
    return &body.getSurface();
}

std::optional<Vector3d> Renderer::catalogReceiver(const Body& body, const Surface& surface, const Observer& observer,
                                                  PlanetLighting mode)
{
    if (body.isEllipsoid() ||
        util::is_set(surface.appearanceFlags, Surface::Flags::Emissive) ||
        !needsModelCasters(renderFlags))
        return std::nullopt;

    // Index eclipse casters only after camera culling has counted the visible receivers.
    if (mode != PlanetLighting::ShadowPrepass)
        collectModelCasters(observer);
    return body.getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
}

const Body* Renderer::modelAtmosphere(const Vector3d& position, float radius) const
{
    for (const auto& air : modelCasters.atmospheres)
    {
        const auto& caster = modelCasters.bodies[air.caster];
        const Vector3d offset = position - caster.position;
        const double outer = static_cast<double>(air.medium.radius) + air.medium.height;
        if (offset.squaredNorm() > math::square(outer + radius) || air.axes.minCoeff() <= 0.0 ||
            !engine::ScatteringCache::validShell(air.medium.radius, air.medium.height) ||
            GetBodyFeaturesManager()->getAtmosphere(caster.body)->mieScaleHeight <= 0.0f)
            continue;

        // Match the shader's ellipsoid space, conservatively stretching the pose sphere.
        const double distance = (air.rotation * offset).cwiseQuotient(air.axes).norm();
        if (distance <= outer / air.medium.radius + radius / air.axes.minCoeff())
            return caster.body;
    }
    return nullptr;
}

bool Renderer::opaqueForScattering(const RenderGeometry* geometry, const Surface* surface) const
{
    // Only depth-writing surfaces can replace the parent sky like terrain.
    if (!geometry || !geometry->isOpaque() ||
        (surface && util::is_set(surface->appearanceFlags, Surface::Flags::Emissive)))
        return false;
    if (surface && surface->baseTexture != util::TextureHandle::Invalid)
        return !m_textureManager->mayHaveAlpha(m_textureManager->meshHandle(surface->baseTexture));
    return !geometry->blendsDiffuse(*m_textureManager);
}

bool Renderer::deferForTerrain(const RenderListEntry& entry, const Observer& observer)
{
    const bool dynamic = entry.renderableType == RenderListEntry::RenderableModel;
    if (!dynamic && (entry.renderableType != RenderListEntry::RenderableBody || entry.body->isEllipsoid() ||
                     GetBodyFeaturesManager()->getAtmosphere(entry.body)))
        return false;

    collectModelCasters(observer);
    const auto* parent = modelAtmosphere(entry.position.cast<double>(), entry.radius);
    if (!parent || planetLightingCache.contains(parent))
        return false;
    const auto* terrain = engine::terrainSurface(*parent, observer.getDisplayedSurface());
    if (!terrain || terrain->heightMinElevation >= 0.0f)
        return false;

    if (dynamic)
    {
        const auto* model = getDynamicModel(entry.modelId);
        return model && opaqueForScattering(m_geometryManager->find(model->geometry));
    }
    return opaqueForScattering(m_geometryManager->find(entry.body->getGeometry()), displayedBodySurface(*entry.body));
}

// Both passes supply the displayed surface. Return the physical mesh radius
// before expanding the eclipse receiver to include atmosphere and clouds.
float Renderer::setupPlanetLighting(Body& body, // NOSONAR(cpp:S107,cpp:S3776)
                                   const Vector3f& pos,
                                   double now,
                                   float nearPlaneDistance,
                                   float altitude,
                                   RenderProperties& rp,
                                   LightingState& lights,
                                   Quaterniond& q,
                                   const std::optional<Vector3d>& modelPosition,
                                   PlanetLighting mode)
{
    auto bodyFeaturesManager = GetBodyFeaturesManager();
    const bool drawMesh = mode != PlanetLighting::Point;

        rp.body = &body;
        rp.atmosphere = bodyFeaturesManager->getAtmosphere(&body);
        rp.rings = bodyFeaturesManager->getRings(&body);
        rp.radius = body.getRadius();
        rp.geometry = body.getGeometry();
        rp.semiAxes = body.getSemiAxes() * (1.0f / rp.radius);
        rp.geometryScale = body.getGeometryScale();

        q = body.getRotationModel(now)->spin(now) *
                        body.getEclipticToEquatorial(now);

        rp.orientation = body.getGeometryOrientation() * q.cast<float>();

        if (mode == PlanetLighting::Surface && util::is_set(labelMode, RenderLabels::LocationLabels))
            bodyFeaturesManager->computeLocations(&body, *m_geometryManager->geometryManager());

        Vector3f scaleFactors;
        bool isNormalized = false;
        RenderGeometry* geometry = nullptr;
        if (rp.geometry != engine::GeometryHandle::Invalid)
            geometry = m_geometryManager->find(rp.geometry);
        if (geometry == nullptr || geometry->isNormalized())
        {
            scaleFactors = rp.semiAxes * rp.radius;
            isNormalized = true;
        }
        else
        {
            // Raw meshes use body radii for atmospheric lighting and the observer distance clamp.
            isNormalized = usesMultipleScattering(rp.atmosphere, renderFlags);
            scaleFactors = Vector3f::Constant(isNormalized ? rp.radius : rp.geometryScale);
        }

        const float lightingRadius = geometry ? bodyPoseRadius(body, *geometry, now) : rp.radius;
        auto shadowRadius = [&](float radius, const Atmosphere* air)
        {
            if (!air)
                return radius;
            float shellHeight = 0.0f;
            if (util::is_set(renderFlags, RenderFlags::ShowAtmospheres))
            {
                shellHeight = air->mieScaleHeight > 0.0f ? getAtmosphereShellHeight(*air) : air->height;
            }
            if (util::is_set(renderFlags, RenderFlags::ShowCloudMaps) &&
                air->cloudTexture != util::TextureHandle::Invalid)
            {
                shellHeight = std::max(shellHeight, air->cloudHeight);
            }
            return radius + std::max(0.0f, shellHeight);
        };

        if (mode == PlanetLighting::Surface && modelPosition && geometry && !rp.atmosphere &&
            !lightSourceList.empty() && scaleFactors.cwiseAbs().minCoeff() > 0.0f)
        {
            const auto* parent = modelAtmosphere(*modelPosition, lightingRadius);
            if (parent && opaqueForScattering(geometry, rp.surface))
            {
                lights.atmosphereParent = parent;
                lights.atmosphereOffset = body.getPosition(now).offsetFromKm(parent->getPosition(now));
            }
        }

        setupObjectLighting(lightSourceList,
                            drawMesh ? std::span(secondaryIlluminators) : std::span<SecondaryIlluminator>{},
                            rp.orientation,
                            scaleFactors,
                            modelPosition.value_or(pos.cast<double>()),
                            isNormalized && body.getAnimationRadius() == 0.0f,
                            pixelSize * static_cast<float>(screenDpi) / 96.0f,
                            usesCalibratedLighting(),
                            usesCalibratedPlanetshine(),
                            &body,
                            lights);
        assert(lights.nLights <= MaxLights);

        if (mode == PlanetLighting::ShadowPrepass)
            return lightingRadius;

        if (lights.calibrated)
            lights.surfaceReflectanceScale = engine::detail::geometricAlbedoScale(body.getGeomAlbedo(),
                                                                                  rp.surface->lunarLambert);
        lights.ambientColor = ambientColor.toVector3();

        // Clear out the list of eclipse shadows
        for (unsigned int li = 0; li < lights.nLights; li++)
        {
            eclipseShadows[li].clear();
            lights.shadows[li] = &eclipseShadows[li];
        }


        // Add ring shadow records for each light
        if (rp.rings != nullptr && showRingShadows(renderFlags))
        {
            for (unsigned int li = 0; li < lights.nLights; li++)
            {
                lights.ringShadows[li].ringSystem = rp.rings;
                lights.ringShadows[li].casterOrientation = q.cast<float>();
                lights.ringShadows[li].origin = Vector3f::Zero();
                lights.ringShadows[li].direction = -lights.lights[li].position.normalized().cast<float>();
            }
        }

        // Calculate eclipse circumstances
        const bool searchShadows = util::is_set(renderFlags, RenderFlags::ShowEclipseShadows) || showRingShadows(renderFlags);
        const bool terrainMesh = lights.atmosphereParent && body.isTerrainMesh();
        if (modelPosition)
            applyModelLighting(*modelPosition, { body.getRadius(), lightingRadius, shadowRadius(lightingRadius, rp.atmosphere) },
                               now, lights, terrainMesh ? ModelLighting::TerrainMesh : ModelLighting::Mesh);
        if (terrainMesh)
        {
            const Body* parent = lights.atmosphereParent;
            const auto& offset = lights.atmosphereOffset;

            if (searchShadows)
            {
                // Mesh lights are sorted by local brightness. Cache the parent
                // search in source order so all surveys can share it.
                auto [it, inserted] = terrainEclipses.try_emplace(parent);
                auto& eclipses = it->second;
                if (inserted)
                {
                    LightingState planet;
                    planet.nLights = std::min(MaxLights, static_cast<unsigned int>(lightSourceList.size()));
                    eclipses.resize(planet.nLights);
                    const Vector3d center = modelPosition.value_or(pos.cast<double>()) - offset;
                    for (unsigned int i = 0; i < planet.nLights; ++i)
                    {
                        auto& light = planet.lights[i];
                        light.position = lightSourceList[i].position - center;
                        light.apparentSize = static_cast<float>(lightSourceList[i].radius / light.position.norm());
                        light.castsShadows = true;
                        planet.shadows[i] = &eclipses[i].shadows;
                    }
                    const float radius = shadowRadius(parent->getRadius(), bodyFeaturesManager->getAtmosphere(parent));
                    setupCatalogEclipses(*parent, radius, planet, now, ModelLighting::Planet, true);
                    for (unsigned int i = 0; i < planet.nLights; ++i)
                        eclipses[i].ring = planet.ringShadows[i];
                }
                const Vector3f origin = offset.cast<float>();
                for (unsigned int i = 0; i < lights.nLights; ++i)
                {
                    if (!lights.lights[i].castsShadows)
                        continue;
                    const auto& source = eclipses[lights.lights[i].sourceIndex];
                    auto& rows = *lights.shadows[i];
                    for (const auto& eclipse : source.shadows)
                    {
                        if (rows.size() >= MaxShaderEclipseShadows)
                            break;
                        auto& shadow = rows.emplace_back(eclipse);
                        shadow.origin -= origin;
                        shadow.sourceRadius += shadow.direction.dot(origin) * shadow.sunAngularRadius;
                    }
                    if (source.ring.ringSystem && !lights.ringShadows[i].ringSystem)
                    {
                        lights.ringShadows[i] = source.ring;
                        lights.ringShadows[i].origin -= origin;
                    }
                }
            }
        }
        else if (!modelPosition && searchShadows)
        {
            setupCatalogEclipses(body, shadowRadius(lightingRadius, rp.atmosphere), lights, now,
                                 body.isEllipsoid() ? ModelLighting::Planet : ModelLighting::Mesh, drawMesh);
        }
        if (showRingShadows(renderFlags))
            setupRingShadows(lights, rp.orientation, max(nearPlaneDistance, altitude) * pixelSize);

    return lightingRadius;
}

void Renderer::setupRingShadows(LightingState& lights, const Quaternionf& orientation, float pixelFootprint)
{
    for (unsigned int li = 0; li < lights.nLights; ++li)
    {
        auto& shadow = lights.ringShadows[li];
        const auto* rings = shadow.ringSystem;
        if (!rings)
            continue;

        // The shader supports one ring system, selected by the brightest shadowed light.
        if (!lights.shadowingRingSystem)
        {
            lights.shadowingRingSystem = rings;
            lights.ringPlaneNormal = (orientation * shadow.casterOrientation.conjugate()) * Vector3f::UnitY();
            lights.ringCenter = orientation * shadow.origin;
        }

        const auto* texture = m_textureManager->find(rings->texture);
        if (!texture)
        {
            shadow.texLod = 0.0f;
            continue;
        }

        // Avoid the 1x1 mipmap, which bleeds across the ring edges at grazing angles.
        const float width = texture->getWidth();
        float maxLod = std::log2(width);
        if (maxLod > 1.0f)
            maxLod -= 1.0f;

        const auto& light = lights.lights[li];
        const float cosine = std::abs(light.direction_obj.dot(lights.ringPlaneNormal));
        const float projectedSize = cosine * (rings->outerRadius - rings->innerRadius);
        if (projectedSize <= 0.0f)
        {
            shadow.texLod = maxLod;
            continue;
        }

        float distance = rings->innerRadius;
        if (cosine < 0.99999f)
            distance = std::abs(lights.ringPlaneNormal.dot(lights.ringCenter)) / cosine;
        distance = max(distance, rings->innerRadius - lights.ringCenter.norm());

        // Use the coarser of the finite light source and screen pixel footprints.
        const float footprint = max(light.apparentSize * max(distance, 1e-6f), pixelFootprint);
        shadow.texLod = min(std::log2(max(width * footprint / projectedSize, 1.0f)), maxLod);
    }
}

Renderer::RenderProperties::TerrainCamera::TerrainCamera(const Body& body, const Quaterniond& bodyOrientation,
                                                        const Vector3d& offset) :
    axes(body.getSemiAxes())
{
    const Quaterniond orientation = body.getGeometryOrientationDouble() * bodyOrientation;
    eye = (orientation * offset).cwiseQuotient(axes.cast<double>());
}

void Renderer::renderPlanet(Body& body,
                            const Vector3f& pos,
                            double distance,
                            float poseRadius,
                            float irradiance,
                            const Observer& observer,
                            float nearPlaneDistance,
                            float farPlaneDistance,
                            const Matrices &m)
{
    double now = observer.getTime();
    float altitude = static_cast<float>(distance - body.getRadius());
    float discSizeInPixels = poseRadius / (max(nearPlaneDistance, altitude) * pixelSize);
    auto* meshSurface = displayedBodySurface(body);
    const bool calibrated = usesCalibratedLighting();
    const Surface* pointSurface = calibrated ? meshSurface : &body.getSurface();
    const bool emissive = calibrated && util::is_set(pointSurface->appearanceFlags, Surface::Flags::Emissive);
    auto surfaceColor = pointSurface->color.linearize();
    if (emissive && pointSurface->baseTexture != util::TextureHandle::Invalid &&
        !util::is_set(pointSurface->appearanceFlags, Surface::Flags::BlendTexture))
        surfaceColor = Color::White;
    float maxCoeff = surfaceColor.toVector3().maxCoeff();
    bool visibleAsPoint = body.isVisibleAsPoint() && maxCoeff > 0.0f; // Black suppresses points in old addons.

    float maxDiscSize = (starStyle == StarStyle::ScaledDiscStars) ? MaxScaledDiscStarSize : 1.0f;
    PointObjectInfo point{pos, static_cast<float>(distance), body.getRadius(), emissive};
    auto* filter = visibleAsPoint ? getSurfacePsf(body, *pointSurface, pos, discSizeInPixels, point.surfacePointWeight) : nullptr;
    if (filter && m_starPipelineOwner->pass && !filter->prepare(*this, *m_starPipelineOwner->pass))
        filter = nullptr;
    float pointIrradiance = irradiance;
    const bool drawMesh = discSizeInPixels >= maxDiscSize && body.hasVisibleGeometry();
    const bool filterSprite = visibleAsPoint && irradiance > 0.0f &&
                              util::is_set(renderFlags, RenderFlags::ShowAtmospheres | RenderFlags::ShowEclipseShadows) &&
                              (starStyle == StarStyle::PointSpreadFunction || discSizeInPixels < maxDiscSize + 3.0f);
    const auto receiver = drawMesh || filterSprite ? catalogReceiver(body, *meshSurface, observer) : std::nullopt;
    auto filterPoint = [&](float lightingRadius)
    {
        if (receiver && filterSprite)
        {
            // Keep the sprite's catalog radius stable when the animated pose
            // first loads. Fade in its physical extent and refraction together.
            const float profileWeight = body.hasVisibleGeometry()
                ? std::clamp((discSizeInPixels - maxDiscSize) / 3.0f, 0.0f, 1.0f) : 0.0f;
            Vector3f tint = Vector3f::Zero();
            if (profileWeight < 1.0f)
                tint = (1.0f - profileWeight) * catalogPointTint(body, *receiver, body.getRadius(), now,
                                                                 *pointSurface, ModelLighting::Point);
            if (profileWeight > 0.0f)
                tint += profileWeight * catalogPointTint(body, *receiver, lightingRadius, now, *pointSurface,
                                                        ModelLighting::BlendedPoint);
            const float peak = tint.maxCoeff();
            pointIrradiance *= peak;
            if (peak > 0.0f)
                point.transmission = tint / peak;
        }
    };
    if (drawMesh || filter != nullptr)
    {
        auto bodyFeaturesManager = GetBodyFeaturesManager();

        RenderProperties rp;
        rp.surface = meshSurface;
        LightingState lights;
        Quaterniond q;
        const float lightingRadius = setupPlanetLighting(body, pos, now, nearPlaneDistance, altitude,
                                                         rp, lights, q, receiver,
                                                         drawMesh ? PlanetLighting::Surface : PlanetLighting::Point);
        filterPoint(lightingRadius);
        if (lights.nLights == 0)
            filter = nullptr;
        if (filter != nullptr)
        {
            filter->prepareLighting(lights, body.getRadius(), discSizeInPixels, pos, pointSurface->lunarLambert);
            point.surfacePointWeight = filter->weights.point;
            lights.meshWeights.x() = filter->weights.mesh;
        }
        if (drawMesh && util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrain) &&
            rp.geometry == engine::GeometryHandle::Invalid && rp.surface->heightTexture != util::TextureHandle::Invalid)
        {
            // Reconstructing the axes from normalized floats can shift the ground by half a meter.
            rp.terrainCamera.emplace(body, q, observer.getPosition().offsetFromKm(body.getPosition(now)));
        }

        if (lights.calibrated && starStyle == StarStyle::PointSpreadFunction && visibleAsPoint)
        {
            float pointRadius = std::max(starPointRadius, 1.0e-3f);
            float pointScale = static_cast<float>(screenDpi) / 96.0f;
            float pointFade = engine::detail::psfPointFade(discSizeInPixels, pointRadius, pointScale);
            if (pointFade > 0.0f)
            {
                float peakScale = engine::detail::psfPeakRadianceScale(pointRadius, getEffectiveCameraExposure(),
                                                                       starAtmosphereBrightness);
                float minimum = engine::detail::psfMinimumIrradiance(peakScale,
                                                                     astro::LOWEST_IRRADIATION_SRGB * starDimClipFactor);
                auto pointAttenuation = [&](float flux)
                {
                    const float dimming = flux > 0.0f ? engine::detail::psfSoftClip(flux, minimum) / flux
                                                       : (irradiance > 0.0f ? 0.0f : 1.0f);
                    return std::lerp(1.0f, dimming * starAtmosphereBrightness, pointFade);
                };
                const float attenuation = pointAttenuation(irradiance);
                const float discScale = (1.0f - pointFade) * attenuation;
                if (pointIrradiance != irradiance && discScale > 0.0f)
                {
                    // The filtered point represents direct sunlight only.
                    const float directScale = pointAttenuation(pointIrradiance) / attenuation;
                    for (unsigned int i = 0; i < lights.nLights; ++i)
                        if (lights.lights[i].castsShadows)
                            lights.lights[i].atmosphericTint *= directScale;
                }
                // Keep the original point/mesh split for metering in the same draw.
                if (point.surfacePointWeight)
                {
                    lights.radianceScale *= attenuation;
                    lights.meshWeights.y() = 1.0f - pointFade;
                }
                else
                {
                    lights.radianceScale *= discScale;
                }
                if (emissive)
                    rp.emissiveScale = discScale;
            }
        }

        ObjectRenderResult result{ SurfaceDraw::Culled, 0.0f };
        if (drawMesh)
            result = renderObject(pos, distance, observer, nearPlaneDistance, farPlaneDistance,
                                  rp, lights, m);
        if (filter != nullptr && filter->weights.filtered > 0.0f)
        {
            withCurrentPass(*this, m_starPipelineOwner->pass, [&](auto& pass)
            {
                filter->composite(*this, pass, lights, *pointSurface, body, pos, m);
            });
        }

        // Separate ring and atmosphere entries depend on the surface for occlusion.
        if (result.status == SurfaceDraw::Rejected && (rp.rings || rp.atmosphere))
        {
            planetLightingCache[&body].surfaceRejected = true;
        }
        else if (rp.atmosphere != nullptr)
        {
            // Copy the eclipse shadows for the atmosphere; lights.shadows aliases shared scratch.
            PlanetLightingCacheEntry& cache = planetLightingCache[&body];
            cache.rp = rp;
            cache.terrainInnerRadius = result.terrainInnerRadius;
            cache.q = q;
            cache.lights = lights;
            for (unsigned int li = 0; li < lights.nLights; ++li)
            {
                cache.eclipseShadows[li] = eclipseShadows[li];
                cache.lights.shadows[li] = &cache.eclipseShadows[li];
            }
        }

        if (result.status == SurfaceDraw::Drawn && bodyFeaturesManager->hasLocations(&body) &&
            util::is_set(labelMode, RenderLabels::LocationLabels))
        {
            // Set up location markers for this body
            using enum MarkerSymbol;
            mountainRep    =     MarkerRepresentation(Triangle, 8.0f, colors.LocationLabel);
            craterRep      =     MarkerRepresentation(Circle,   8.0f, colors.LocationLabel);
            observatoryRep =     MarkerRepresentation(Plus,     8.0f, colors.LocationLabel);
            cityRep        =     MarkerRepresentation(X,        3.0f, colors.LocationLabel);
            genericLocationRep = MarkerRepresentation(Square,   8.0f, colors.LocationLabel);

            // We need a double precision body-relative position of the
            // observer, otherwise location labels will tend to jitter.
            Vector3d posd = body.getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
            locationsToAnnotations(body, posd, q);
        }
    }
    else
    {
        filterPoint(poseRadius);
    }

    if (visibleAsPoint && pointIrradiance > 0.0f && (point.surfacePointWeight.value_or(1.0f) > 0.0f || m_meteringScene))
    {
        Color color = surfaceColor * (1.0f / maxCoeff);
        if (starStyle != StarStyle::PointSpreadFunction)
            color *= Color(point.transmission);
        renderObjectAsPoint(point, pointIrradiance, discSizeInPixels, color, false, false);
    }
}


void Renderer::setRingStencilEnabled(bool enabled)
{
    ringStencilEnabled = enabled;
    m_ringRenderer->invalidateCoverage();
}

void Renderer::renderRingSystem(const RenderListEntry& rle,
                                const Observer& observer,
                                float nearPlaneDistance,
                                float farPlaneDistance,
                                const Matrices &m,
                                celestia::render::RingRenderHalf renderHalf)
{
    Body& body = *rle.body;
    const Vector3f& pos = rle.position;
    float distance = static_cast<float>(rle.distance);
    const BodyFeaturesManager* bodyFeaturesManager = GetBodyFeaturesManager();

    const RingSystem* rings = bodyFeaturesManager->getRings(&body);
    if (rings == nullptr || !util::is_set(renderFlags, RenderFlags::ShowPlanetRings))
        return;
    if (auto it = planetLightingCache.find(&body); it != planetLightingCache.end() && it->second.surfaceRejected)
        return;

    double now = observer.getTime();
    float radius = body.getRadius();
    float altitude = distance - radius;

    // Replicate the subset of renderPlanet's setup needed for ring shading:
    // orientation, scale factors, and a LightingState.
    const Surface* surface = displayedBodySurface(body);

    Vector3f semiAxes = body.getSemiAxes() / radius;
    Quaterniond q = body.getRotationModel(now)->spin(now) *
                    body.getEclipticToEquatorial(now);
    Quaternionf bodyOrientation = body.getGeometryOrientation() * q.cast<float>();

    // Determine geometry scale and ring scale factor (matches renderObject).
    engine::GeometryHandle geomHandle = body.getGeometry();
    const RenderGeometry* geometry = nullptr;
    if (geomHandle != engine::GeometryHandle::Invalid)
        geometry = m_geometryManager->find(geomHandle);

    Vector3f scaleFactors;
    float ringsScaleFactor;
    bool isNormalized = false;
    if (geometry == nullptr || geometry->isNormalized())
    {
        scaleFactors = radius * semiAxes;
        ringsScaleFactor = radius * semiAxes.maxCoeff();
        isNormalized = true;
    }
    else
    {
        float geometryScale = body.getGeometryScale();
        scaleFactors = Vector3f::Constant(geometryScale);
        ringsScaleFactor = radius;
    }

    // Reuse frame-local ring lighting across halves and depth intervals.
    LightingState lights;
    if (auto it = ringLightingCache.find(&body); it != ringLightingCache.end())
    {
        lights = it->second;
    }
    else
    {
        setupObjectLighting(lightSourceList,
                            secondaryIlluminators,
                            bodyOrientation,
                            scaleFactors,
                            pos.cast<double>(),
                            isNormalized,
                            pixelSize * static_cast<float>(screenDpi) / 96.0f,
                            usesCalibratedLighting(),
                            usesCalibratedPlanetshine(),
                            &body,
                            lights);
        assert(lights.nLights <= MaxLights);
        lights.ambientColor = ambientColor.toVector3();
        ringLightingCache[&body] = lights;
    }

    // Build the rings model-view matrix.
    Affine3f transform = Translation3f(pos) * bodyOrientation.conjugate();
    Matrix4f ringsMV = (*m.modelview) * (transform * Scaling(ringsScaleFactor)).matrix();
    Matrices ringsMVP = { m.projection, &ringsMV };

    // Populate only the RenderInfo fields read by RingRenderer::renderRings:
    // eye position and material colors. Mirror renderObject's color rule so
    // the ring tint stays consistent for textured vs untextured bodies.
    RenderInfo ri;
    ri.eyePos_obj = isNormalized ? lights.eyePos_obj : Vector3f(bodyOrientation * -pos / radius);
    const Texture* baseTex = nullptr;
    if (surface->baseTexture != util::TextureHandle::Invalid)
        baseTex = m_textureManager->find(geomHandle == engine::GeometryHandle::Invalid
                                            ? surface->baseTexture : m_textureManager->meshHandle(surface->baseTexture));
    if (baseTex == nullptr || util::is_set(surface->appearanceFlags, Surface::Flags::BlendTexture))
        ri.color = surface->color.linearize();
    ri.ambientColor = ambientColor;
    ri.specularColor = surface->specularColor.linearize();

    // Self-shadow of the body on the rings requires at least one lit light
    // source and the user setting.
    bool lit = !util::is_set(surface->appearanceFlags, Surface::Flags::Emissive);
    bool renderShadow = lit && util::is_set(renderFlags, RenderFlags::ShowRingShadows);

    const bool sharedFar = currentIntervalIndex > 0 && rle.farZ < -farPlaneDistance;

    // Adjacent draws must use the same ring mesh for complementary coverage.
    float segmentSizeInPixels = 2.0f * rings->outerRadius / (max(MinNearPlaneDistance, altitude) * pixelSize);

    const Atmosphere* atmosphere = bodyFeaturesManager->getAtmosphere(&body);
    float atmosphereRadius =
        getRingObscuringShellRadius(atmosphere, renderFlags, radius);

    m_ringRenderer->renderRings(*rings, ri, lights,
                                radius, 1.0f - semiAxes.y(),
                                renderShadow,
                                segmentSizeInPixels,
                                ringsMVP,
                                false,
                                renderHalf,
                                atmosphereRadius,
                                nearPlaneDistance, farPlaneDistance, sharedFar, m_starPipelineOwner->pass);
}


void Renderer::renderStar(const Star& star,
                          const Vector3f& pos,
                          float distance,
                          float irradiance,
                          const Observer& observer,
                          float nearPlaneDistance,
                          float farPlaneDistance,
                          const Matrices &m)
{
    if (!star.getVisibility())
        return;

    Color color = starColors.lookupColor(star.getTemperature());
    float radius = star.getRadius();
    float discSizeInPixels = radius / (distance * pixelSize);

    if (discSizeInPixels > 1)
    {
        Surface surface;
        RenderProperties rp;

        surface.color = color;

        if (auto mtex = star.getTexture(); mtex != util::TextureHandle::Invalid)
            surface.baseTexture = mtex;
        else
            surface.baseTexture = util::TextureHandle::Invalid;
        surface.appearanceFlags |= Surface::Flags::ApplyBaseTexture;
        surface.appearanceFlags |= Surface::Flags::Emissive;

        if (usesCalibratedLighting())
        {
            float greenScale = 1.0f;
            surface.color = psfGreenNormalization(color, 0.1f, greenScale, false);
            surface.appearanceFlags |= Surface::Flags::BlendTexture;
            float pointScale = static_cast<float>(screenDpi) / 96.0f;
            float discFraction = 1.0f;
            float surfaceIrradiance = irradiance;
            if (starStyle == StarStyle::PointSpreadFunction)
            {
                float pointRadius = std::max(starPointRadius, 1.0e-3f);
                float pointFade = engine::detail::psfPointFade(discSizeInPixels, pointRadius, pointScale);
                if (pointFade > 0.0f)
                {
                    float peakScale = engine::detail::psfPeakRadianceScale(pointRadius, getEffectiveCameraExposure(),
                                                                          starAtmosphereBrightness);
                    float minimum = engine::detail::psfMinimumIrradiance(peakScale,
                                                                         astro::LOWEST_IRRADIATION_SRGB * starDimClipFactor);
                    float clipped = engine::detail::psfSoftClip(irradiance, minimum) * starAtmosphereBrightness;
                    surfaceIrradiance = std::lerp(irradiance, clipped, pointFade);
                    discFraction = 1.0f - pointFade;
                }
            }
            rp.emissiveScale = engine::detail::discMeanRadiance(surfaceIrradiance, discSizeInPixels / pointScale)
                              * greenScale * discFraction;
        }

        rp.isStar = true;
        rp.surface = &surface;
        rp.rings = nullptr;
        rp.radius = star.getRadius();
        rp.semiAxes = star.getEllipsoidSemiAxes();
        rp.geometry = star.getGeometry();

#if 0 // disabled for limb darkening
        Atmosphere atmosphere;

        // Use atmosphere effect to give stars a fuzzy fringe
        if (starStyle != StarStyle::PointSpreadFunction && star.hasCorona() && rp.geometry == engine::GeometryHandle::Invalid)
        {
            Color atmColor(color.red() * 0.5f, color.green() * 0.5f, color.blue() * 0.5f);
            atmosphere.height = radius * 0.2f /* CoronaHeight */;
            atmosphere.lowerColor = atmColor;
            atmosphere.upperColor = atmColor;
            atmosphere.skyColor = atmColor;

            rp.atmosphere = &atmosphere;
        }
        else
        {
            rp.atmosphere = nullptr;
        }
#else
        rp.atmosphere = nullptr;
#endif

        rp.orientation = star.getRotationModel()->orientationAtTime(observer.getTime()).cast<float>();

        renderObject(pos, distance, observer,
                     nearPlaneDistance, farPlaneDistance,
                     rp, LightingState(), m);
    }

    renderObjectAsPoint(PointObjectInfo{pos, distance, star.getRadius()},
                        irradiance,
                        discSizeInPixels,
                        color,
                        star.hasCorona(), true);
}


// Compute a rough estimate of the visible length of the dust tail.
// TODO: This is old code that needs to be rewritten. For one thing,
// the length is inversely proportional to the distance from the sun,
// whereas the 1/distance^2 is probably more realistic. There should
// also be another parameter that specifies how active the comet is.
static float cometDustTailLength(float distanceToSun,
                                 float radius)
{
    // To avoid absurdly huge comet sizes for sungrazers, use an arbitrary
    // minimum value of 1e7 km for the distance.
    return (1.0e8f / std::max(distanceToSun, 1.0e7f)) * (radius / 5.0f) * 1.0e7f;
}


void Renderer::renderCometTail(const Body& body,
                               const Vector3f& pos,
                               const Observer& observer,
                               float dustTailLength,
                               float discSizeInPixels,
                               const Matrices &m)
{
    if (!m_cometRenderer)
        m_cometRenderer = std::make_unique<CometRenderer>(*this);
    m_cometRenderer->render(body, observer, pos, dustTailLength, discSizeInPixels, m, m_starPipelineOwner->pass);
}


// Render a reference mark
void Renderer::renderReferenceMark(const ReferenceMark& refMark,
                                   const Vector3f& pos,
                                   float distance,
                                   double now,
                                   float nearPlaneDistance,
                                   const Matrices &m) const
{
    float altitude = distance - refMark.boundingSphereRadius();
    float discSizeInPixels = refMark.boundingSphereRadius() /
        (max(nearPlaneDistance, altitude) * pixelSize);

    if (discSizeInPixels <= 1)
        return;

    refMark.render(m_referenceMarkRenderer.get(), pos, discSizeInPixels, now, m);
}


void Renderer::renderAsterisms(const Universe& universe, float dist, const Matrices& mvp,
                               gpu::RenderPassEncoder& pass)
{
    auto *asterisms = universe.getAsterisms();

    //*** Asterism fading parameters

    //   The two values are for distances from centre where the asterism begins fading and finish fading, respectively.
    const float RenderAsterismsFadeStartDist = detailOptions.renderAsterismsFadeStartDist;
    const float RenderAsterismsFadeEndDist   = detailOptions.renderAsterismsFadeEndDist;

    if (!util::is_set(renderFlags, RenderFlags::ShowDiagrams) || asterisms == nullptr)
        return;

    if (m_asterismRenderer == nullptr || !m_asterismRenderer->sameAsterisms(asterisms))
    {
        m_asterismRenderer = std::make_unique<AsterismRenderer>(*this, asterisms);
    }

    float opacity = 1.0f;
    if (dist > RenderAsterismsFadeStartDist)
    {
        opacity = std::clamp((RenderAsterismsFadeStartDist - dist)
                             / (RenderAsterismsFadeEndDist - RenderAsterismsFadeStartDist) + 1.0f,
                             0.0f,
                             1.0f);
    }

    m_asterismRenderer->render(Color(colors.Constellation, opacity), mvp, pass);
}


void Renderer::renderBoundaries(const Universe& universe, float dist, const Matrices& mvp,
                                gpu::RenderPassEncoder& pass)
{
    auto boundaries = universe.getBoundaries();

    //*** Boundaries fading parameters

    //   The two values are for distances from centre where the boundaries begins fading and finish fading, respectively.
    const float RenderBoundariesFadeStartDist = detailOptions.renderBoundariesFadeStartDist;
    const float RenderBoundariesFadeEndDist   = detailOptions.renderBoundariesFadeEndDist;

    if (!util::is_set(renderFlags, RenderFlags::ShowBoundaries) || boundaries == nullptr)
        return;

    if (m_boundariesRenderer == nullptr || !m_boundariesRenderer->sameBoundaries(boundaries))
    {
        m_boundariesRenderer = std::make_unique<BoundariesRenderer>(*this, boundaries);
    }

    /* We'll linearly fade the boundaries as a function of the
       observer's distance to the origin of coordinates: */
    float opacity = 1.0f;
    if (dist > RenderBoundariesFadeStartDist)
    {
        opacity = std::clamp((RenderBoundariesFadeStartDist - dist)
                             / (RenderBoundariesFadeEndDist - RenderBoundariesFadeStartDist) + 1.0f,
                             0.0f,
                             1.0f);
    }

    m_boundariesRenderer->render(Color(colors.Boundary, opacity), mvp, pass);
}


// Helper function to compute the luminosity of a perfectly
// reflective disc with the specified radius. This is used as an upper
// bound for the apparent brightness of an object when culling
// invisible objects.
static float luminosityAtOpposition(float sunLuminosity,
                                    float distanceFromSun,
                                    float objRadius)
{
    // Compute the total power of the star in Watts
    double power = astro::SOLAR_POWER * sunLuminosity;

    // Compute the irradiance at the body's distance from the star
    double irradiance = power / math::sphereArea(distanceFromSun * 1000);

    // Compute the total energy hitting the planet; assume an albedo of 1.0, so
    // reflected energy = incident energy.
    double incidentEnergy = irradiance * math::circleArea(objRadius * 1000);

    // Compute the luminosity (i.e. power relative to solar power)
    return (float) (incidentEnergy / astro::SOLAR_POWER);
}


static bool isBodyVisible(const Body* body, BodyClassification bodyVisibilityMask)
{
    BodyClassification bodyClassification = body->getClassification();
    switch (bodyClassification)
    {
    // Diffuse objects don't have controls to show/hide visibility
    case BodyClassification::Diffuse:
        return body->isVisible();

    // SurfaceFeature and Component inherit visibility of its parent body
    case BodyClassification::Component:
    case BodyClassification::SurfaceFeature:
        for (const PlanetarySystem* system = body->getSystem(); system != nullptr;)
        {
            auto primaryBody = system->getPrimaryBody();
            if (primaryBody == nullptr)
            {
                // TODO figure out what to do about components/features of stars/barycenters
                return false;
            }

            if (auto primaryClassification = primaryBody->getClassification();
                !util::is_set(primaryClassification, BodyClassification::SurfaceFeature | BodyClassification::Component))
            {
                return primaryBody->isVisible() && util::is_set(primaryClassification, bodyVisibilityMask);
            }

            system = primaryBody->getSystem();
        }

    default:
        return body->isVisible() && util::is_set(bodyClassification, bodyVisibilityMask);
    }
}

static bool hiddenTerrainMesh(const Body& body, const Renderer& renderer)
{
    return body.isTerrainMesh() && !renderer.showTerrainMesh();
}

bool
Renderer::isVisibleBody(const Body &body) const
{
    return body.hasVisibleGeometry() && !hiddenTerrainMesh(body, *this) &&
           isBodyVisible(&body, bodyVisibilityMask);
}

void
Renderer::resolveSurfaceTextures(RenderInfo& ri, const Surface& surface, bool mesh) const
{
    if (util::is_set(surface.appearanceFlags, Surface::Flags::ApplyBumpMap) &&
        surface.bumpTexture != util::TextureHandle::Invalid)
        ri.bumpTex = m_textureManager->find(surface.bumpTexture);
    if (util::is_set(surface.appearanceFlags, Surface::Flags::ApplyNightMap) &&
        util::is_set(renderFlags, RenderFlags::ShowNightMaps))
        ri.nightTex = m_textureManager->find(surface.nightTexture);
    if (util::is_set(surface.appearanceFlags, Surface::Flags::SeparateSpecularMap))
        ri.glossTex = m_textureManager->find(surface.specularTexture);
    if (util::is_set(surface.appearanceFlags, Surface::Flags::ApplyOverlay))
        ri.overlayTex = m_textureManager->find(surface.overlayTexture);
    if (!mesh && !util::is_set(surface.appearanceFlags, Surface::Flags::Emissive) &&
        surface.emissiveTexture != util::TextureHandle::Invalid)
        ri.emissiveTex = m_textureManager->find(surface.emissiveTexture);
}

void Renderer::addRenderListEntries(RenderListEntry& rle, // NOSONAR(cpp:S3776)
                                    Body& body,
                                    bool isLabeled, double now)
{
    bool visibleAsPoint = rle.irradiance > minimumPlanetIrradiance && body.isVisibleAsPoint();
    const BodyFeaturesManager* bodyFeaturesManager = GetBodyFeaturesManager();

    if (rle.discSizeInPixels > 1 || visibleAsPoint || isLabeled)
    {
        rle.renderableType = RenderListEntry::RenderableBody;
        rle.body = &body;
        rle.radius = body.getRadius();

        if (body.getGeometry() != engine::GeometryHandle::Invalid && rle.discSizeInPixels > 1)
        {
            RenderGeometry* geometry = m_geometryManager->find(body.getGeometry());
            rle.isOpaque = !geometry || geometry->isOpaque();
            if (geometry && body.getAnimationRadius() > 0.0f)
            {
                rle.radius = bodyPoseRadius(body, *geometry, now);
                rle.discSizeInPixels = rle.radius / (static_cast<float>(rle.distance) * pixelSize);
            }
        }
        else
        {
            rle.isOpaque = true;
        }
        renderList.push_back(rle);
    }

    // Rings, atmosphere and clouds are transparent entries sorted with other
    // geometry. When the atmosphere hides the rings, the disc splits into far
    // and near halves so the order is far ring, atmosphere, near ring.
    const Atmosphere* atmosphere = bodyFeaturesManager->getAtmosphere(&body);
    const RingSystem* rings = bodyFeaturesManager->getRings(&body);
    bool showRings = rings != nullptr && util::is_set(renderFlags, RenderFlags::ShowPlanetRings);
    float ringDiscSize = showRings
        ? static_cast<float>((rings->outerRadius / rle.distance) / pixelSize)
        : 0.0f;

    // Inside the rings they are drawn inline, so only add entries from outside.
    bool outsideRings = showRings && ringDiscSize > 1 && rle.distance > rings->innerRadius;

    bool showClouds =
        atmosphere != nullptr &&
        util::is_set(renderFlags, RenderFlags::ShowCloudMaps) &&
        atmosphere->cloudTexture != util::TextureHandle::Invalid;
    bool splitAroundAtmosphere =
        outsideRings &&
        ((util::is_set(renderFlags, RenderFlags::ShowAtmospheres) &&
          atmosphereObscuresRings(atmosphere,
                                  static_cast<float>(rle.distance - body.getRadius()),
                                  pixelSize)) ||
         showClouds);

    if (atmosphere != nullptr &&
        (atmosphere->height > 0.0f || atmosphere->cloudTexture != util::TextureHandle::Invalid) &&
        rle.discSizeInPixels > 1)
    {
        float atmosphereHeight = atmosphere->mieScaleHeight > 0.0f
            ? getAtmosphereShellHeight(*atmosphere)
            : atmosphere->height;
        if (showClouds)
            atmosphereHeight = std::max(atmosphereHeight, atmosphere->cloudHeight);
        float atmosphereRadius = body.getRadius() + atmosphereHeight;

        rle.renderableType = RenderListEntry::RenderableAtmosphere;
        rle.body = &body;
        rle.isOpaque = false;
        rle.radius = atmosphereRadius;
        rle.renderOrder = 0;
        rle.discSizeInPixels = static_cast<float>((atmosphereRadius / rle.distance) / pixelSize);

        // Rank behind the near half, sharing the ring radius as the sort key.
        if (splitAroundAtmosphere)
        {
            rle.radius = rings->outerRadius;
            rle.renderOrder = 1;
        }

        renderList.push_back(rle);
        rle.renderOrder = 0;
    }

    if (outsideRings)
    {
        rle.body = &body;
        rle.isOpaque = false;
        rle.radius = rings->outerRadius;
        rle.discSizeInPixels = ringDiscSize;

        if (splitAroundAtmosphere)
        {
            // Far half behind the atmosphere, near half in front.
            rle.renderableType = RenderListEntry::RenderableRingSystemFar;
            rle.renderOrder = 2;
            renderList.push_back(rle);

            rle.renderableType = RenderListEntry::RenderableRingSystemNear;
            rle.renderOrder = 0;
            renderList.push_back(rle);
        }
        else
        {
            rle.renderableType = RenderListEntry::RenderableRingSystem;
            rle.renderOrder = 0;
            renderList.push_back(rle);
        }
    }

    if (body.getClassification() == BodyClassification::Comet && util::is_set(renderFlags, RenderFlags::ShowCometTails))
    {
        float radius = cometDustTailLength(rle.sun.norm(), body.getRadius());
        float discSize = static_cast<float>((radius / rle.distance) / pixelSize);
        if (discSize > 1)
        {
            rle.renderableType = RenderListEntry::RenderableCometTail;
            rle.body = &body;
            rle.isOpaque = false;
            rle.radius = radius;
            rle.discSizeInPixels = discSize;
            renderList.push_back(rle);
        }
    }

    bodyFeaturesManager->processReferenceMarks(&body,
                                               [this, &rle](const ReferenceMark* rm)
                                               {
                                                   rle.renderableType = RenderListEntry::RenderableReferenceMark;
                                                   rle.refMark = rm;
                                                   rle.isOpaque = rm->isOpaque();
                                                   rle.radius = rm->boundingSphereRadius();
                                                   renderList.push_back(rle);
                                               });
}


const Surface* Renderer::getLightingSurface(const Body& body) const
{
    return usesCalibratedLighting() ? displayedBodySurface(body) : &body.getSurface();
}

void Renderer::addSecondaryIlluminator(const Body& body, const FrameTree& tree,
                                      const Vector3d& position, const Vector3d& fromParent)
{
    const bool calibrated = usesCalibratedPlanetshine();
    const auto* surface = calibrated ? getLightingSurface(body) : &body.getSurface();
    auto& illum = secondaryIlluminators.emplace_back();
    illum.body = &body;
    illum.position_v = position;
    illum.radius = body.getRadius();
    illum.lunarLambert = surface->lunarLambert;
    if (!calibrated)
    {
        illum.color = surface->color.linearize();
        return;
    }

    const auto& star = lightSourceList.front();
    illum.illuminationScale = engine::detail::planetshineTint(
        surface->color, star.color, illum.color);
    const Body* parent = tree.getOwner().body();
    if (parent && util::is_set(renderFlags, RenderFlags::ShowEclipseShadows) &&
        isEclipseCaster(*parent, *this))
        illum.illuminationScale *= engine::detail::planetshineVisibility(
            fromParent, position - star.position, illum.radius, parent->getRadius(), star.radius);
}

void Renderer::buildRenderLists(const Vector3d& astrocentricObserverPos,
                                const math::InfiniteFrustum& viewFrustum,
                                const Vector3d& viewPlaneNormal,
                                const Vector3d& frameCenter,
                                const FrameTree* tree,
                                const Observer& observer,
                                double now)
{
    BodyClassification labelClassMask = translateLabelModeToClassMask(labelMode);

    Matrix3f viewMat = getCameraOrientationf().toRotationMatrix();
    Vector3f viewMatZ = viewMat.row(2);
    double invCosViewAngle = 1.0 / cosViewConeAngle;
    double sinViewAngle = sqrt(1.0 - math::square(cosViewConeAngle));

    const bool calibratedPlanetshine = usesCalibratedPlanetshine();
    unsigned int nChildren = tree != nullptr ? tree->childCount() : 0;
    const bool collectRoots = tree && tree->getOwner().star() && needsModelCasters(renderFlags);
    for (unsigned int i = 0; i < nChildren; i++)
    {
        const TimelinePhase* phase = tree->getChild(i);

        // No need to do anything if the phase isn't active now
        if (!phase->includes(now))
            continue;

        Body* body = phase->body();

        // pos_s: sun-relative position of object
        // pos_v: viewer-relative position of object

        // Get the position of the body relative to the sun.
        Vector3d p = phase->orbit()->positionAtTime(now);
        Vector3d pos_s = frameCenter + phase->orbitFrame()->getOrientation(now).conjugate() * p;

        // We now have the positions of the observer and the planet relative
        // to the sun.  From these, compute the position of the body
        // relative to the observer.
        Vector3d pos_v = pos_s - astrocentricObserverPos;

        // Root catalogs (notably asteroids) are already visited in full.
        if (collectRoots)
            systemBodies.push_back({ body, pos_v });

        // A ridge outside the view can still shadow a model above the horizon.
        constexpr double terrainReach = 2.0 * engine::TerrainMeshShadows::MaxMeshDistance;
        if (collectTerrainParents && pos_v.squaredNorm() <= math::square(body->getCullingRadius() + terrainReach) &&
            body->isEllipsoid() && isVisibleBody(*body))
        {
            const auto* surface = displayedBodySurface(*body);
            if (surface->heightTexture != util::TextureHandle::Invalid)
                terrainParents.push_back({ body, surface, pos_v,
                                           body->getGeometryOrientationDouble() * body->getOrientation(now) });
        }

        // dist_vn: distance along view normal from the viewer to the
        // projection of the object's center.
        double dist_vn = viewPlaneNormal.dot(pos_v);

        // Vector from object center to its projection on the view normal.
        Vector3d toViewNormal = pos_v - dist_vn * viewPlaneNormal;

        float cullingRadius = body->getCullingRadius();

        // The result of the planetshine test can be reused for the view cone
        // test, but only when the object's light influence sphere is larger
        // than the geometry. This is not
        bool viewConeTestFailed = hiddenTerrainMesh(*body, *this);
        if (!viewConeTestFailed && body->isSecondaryIlluminator())
        {
            float range = PLANETSHINE_DISTANCE_LIMIT_FACTOR;
            if (calibratedPlanetshine)
                range = std::max(range, engine::detail::planetshineRange(body->getGeomAlbedo()));
            float influenceRadius = body->getBoundingRadius() + (body->getRadius() * range);
            if (dist_vn > -influenceRadius)
            {
                double maxPerpDist = (influenceRadius + dist_vn * sinViewAngle) * invCosViewAngle;
                double perpDistSq = toViewNormal.squaredNorm();
                if (perpDistSq < maxPerpDist * maxPerpDist)
                {
                    // A subpixel moon can still light a resolved nearby planet.
                    if (calibratedPlanetshine ||
                        (body->getRadius() / (float) pos_v.norm()) / pixelSize > PLANETSHINE_PIXEL_SIZE_LIMIT)
                    {
#if DEBUG_SECONDARY_ILLUMINATION
                        clog << "Planetshine: " << body->getName()
                             << ", " << body->getRadius() / (float) pos_v.length() / pixelSize << endl;
#endif
                        addSecondaryIlluminator(*body, *tree, pos_v, pos_s - frameCenter);
                    }
                }
                else
                {
                    viewConeTestFailed = influenceRadius > cullingRadius;
                }
            }
            else
            {
                viewConeTestFailed = influenceRadius > cullingRadius;
            }
        }

        bool insideViewCone = false;
        if (!viewConeTestFailed)
        {
            float radius = body->getCullingRadius();
            if (dist_vn > -radius)
            {
                double maxPerpDist = (radius + dist_vn * sinViewAngle) * invCosViewAngle;
                double perpDistSq = toViewNormal.squaredNorm();
                insideViewCone = perpDistSq < maxPerpDist * maxPerpDist;
            }
        }

        if (insideViewCone)
        {
            // Calculate the distance to the viewer
            double dist_v = pos_v.norm();

            // Calculate the size of the planet/moon disc in pixels
            float discSize = (body->getCullingRadius() / (float) dist_v) / pixelSize;

            // Calibrated modes sum sources; Legacy uses the brightest source.
            float irradiance = 0.0f;
            const Surface* surface = getLightingSurface(*body);
            if (usesCalibratedLighting() &&
                util::is_set(surface->appearanceFlags, Surface::Flags::Emissive))
            {
                float modulation = surface->baseTexture != util::TextureHandle::Invalid &&
                    !util::is_set(surface->appearanceFlags, Surface::Flags::BlendTexture)
                    ? 1.0f : surface->color.linearize().toVector3().maxCoeff();
                irradiance = engine::detail::emittedDiscIrradiance(
                    surface->emissiveLuminance, body->getRadius(), dist_v) * modulation;
            }
            else
            {
                for (const auto &lightSource : lightSourceList)
                {
                    Eigen::Vector3d sunPos = pos_v - lightSource.position;
                    float reflected = body->getApparentIrradiance(lightSource.luminosity, sunPos, pos_v,
                                                                  usesCalibratedLighting(),
                                                                  surface->lunarLambert);
                    irradiance = usesCalibratedLighting()
                        ? irradiance + reflected
                        : std::max(irradiance, reflected);
                }
            }

            bool visibleAsPoint = irradiance > minimumPlanetIrradiance && body->isVisibleAsPoint();
            bool isLabeled = util::is_set(body->getOrbitClassification(), labelClassMask);

            if ((discSize > 1 || visibleAsPoint || isLabeled) && isBodyVisible(body, bodyVisibilityMask))
            {
                RenderListEntry rle;

                rle.position = pos_v.cast<float>();
                rle.distance = dist_v;
                rle.centerZ = pos_v.cast<float>().dot(viewMatZ);
                rle.irradiance = irradiance;
                rle.discSizeInPixels = std::max(body->getRadius(), body->getAnimationRadius()) / ((float) dist_v * pixelSize);

                // TODO: Remove this. It's only used in two places: for calculating comet tail
                // length, and for calculating sky brightness to adjust the limiting magnitude.
                // In both cases, it's the wrong quantity to use (e.g. for objects with orbits
                // defined relative to the SSB.)
                rle.sun = -pos_s.cast<float>();

                addRenderListEntries(rle, *body, isLabeled, now);
            }
        }

        const FrameTree* subtree = body->getFrameTree();
        if (subtree != nullptr)
        {
            double dist_v = pos_v.norm();
            bool traverseSubtree = false;

            // There are two different tests available to determine whether we can reject
            // the object's subtree. If the subtree contains no light reflecting objects,
            // then render the subtree only when:
            //    - the subtree bounding sphere intersects the view frustum, and
            //    - the subtree contains an object bright or large enough to be visible.
            // Otherwise, render the subtree when any of the above conditions are
            // true or when a subtree object could potentially illuminate something
            // in the view cone.
            auto minPossibleDistance = (float) (dist_v - subtree->boundingSphereRadius());
            float brightestPossible = 0.0f;
            float largestPossible = 0.0f;

            // If the viewer is not within the subtree bounding sphere, see if we can cull it because
            // it contains no objects above the irradiance threshold and no objects that will
            // be larger than one pixel in size.
            if (minPossibleDistance > 1.0f)
            {
                // Figure out the irradiance of the brightest possible object in the subtree.

                // Compute the luminosity from reflected light of the largest object in the subtree
                float lum = 0.0f;
                for (const auto &lightSource : lightSourceList)
                {
                    Eigen::Vector3d sunPos = pos_v - lightSource.position;
                    lum += usesCalibratedLighting()
                        ? engine::detail::reflectedLuminosity(lightSource.luminosity, static_cast<float>(sunPos.norm()), static_cast<float>(subtree->maxChildRadius()), 1.0f)
                        : luminosityAtOpposition(lightSource.luminosity, static_cast<float>(sunPos.norm()), static_cast<float>(subtree->maxChildRadius()));
                }
                brightestPossible = astro::lumToIrradiance(lum, minPossibleDistance);
                if (usesCalibratedLighting() && subtree->maxEmissiveLuminance() > 0.0f)
                {
                    float emitted = engine::detail::emittedDiscIrradiance(subtree->maxEmissiveLuminance(), static_cast<float>(subtree->maxChildRadius()), minPossibleDistance);
                    brightestPossible = std::max(brightestPossible, emitted);
                }
                largestPossible = (float) subtree->maxChildRadius() / minPossibleDistance / pixelSize;
            }
            else
            {
                // Viewer is within the bounding sphere, so the object could be very close.
                // Assume that an object in the subree could be very bright or large,
                // so no culling will occur.
                brightestPossible = std::numeric_limits<float>::infinity();
                largestPossible = 100.0f;
            }

            if (brightestPossible > minimumPlanetIrradiance || largestPossible > 1.0f)
            {
                // See if the object or any of its children are within the view frustum
                if (viewFrustum.testSphere(pos_v.cast<float>(), (float) subtree->boundingSphereRadius()) != math::FrustumAspect::Outside)
                {
                    traverseSubtree = true;
                }
            }

            // If the subtree contains secondary illuminators, do one last check if it hasn't
            // already been determined if we need to traverse the subtree: see if something
            // in the subtree could possibly contribute significant illumination to an
            // object in the view cone.
            if (subtree->containsSecondaryIlluminators() &&
                !traverseSubtree                         &&
                (calibratedPlanetshine || largestPossible > PLANETSHINE_PIXEL_SIZE_LIMIT))
            {
                // A subtree has no albedo bound. Check individual reflectors before
                // rejecting a potentially bright reflector outside the view.
                if (calibratedPlanetshine)
                {
                    traverseSubtree = true;
                }
                else
                {
                    auto influenceRadius = static_cast<float>(subtree->boundingSphereRadius() +
                        (subtree->maxChildRadius() * PLANETSHINE_DISTANCE_LIMIT_FACTOR));
                    if (dist_vn > -influenceRadius)
                    {
                        double maxPerpDist = (influenceRadius + dist_vn * sinViewAngle) * invCosViewAngle;
                        traverseSubtree = toViewNormal.squaredNorm() < maxPerpDist * maxPerpDist;
                    }
                }
            }

            if (traverseSubtree || (collectTerrainParents && minPossibleDistance <= terrainReach))
            {
                buildRenderLists(astrocentricObserverPos,
                                 viewFrustum,
                                 viewPlaneNormal,
                                 pos_s,
                                 subtree,
                                 observer,
                                 now);
            }
        } // end subtree traverse
    }
}


void Renderer::buildOrbitLists(const Vector3d& astrocentricObserverPos,
                               const Quaterniond& observerOrientation,
                               const math::InfiniteFrustum& viewFrustum,
                               const FrameTree* tree,
                               double now)
{
    Matrix3d viewMat = observerOrientation.toRotationMatrix();
    Vector3d viewMatZ = viewMat.row(2);

    unsigned int nChildren = tree != nullptr ? tree->childCount() : 0;
    for (unsigned int i = 0; i < nChildren; i++)
    {
        const TimelinePhase* phase = tree->getChild(i);

        // No need to do anything if the phase isn't active now
        if (!phase->includes(now))
            continue;

        Body* body = phase->body();

        // pos_s: sun-relative position of object
        // pos_v: viewer-relative position of object

        // Get the position of the body relative to the sun.
        Vector3d pos_s = body->getAstrocentricPosition(now);

        // We now have the positions of the observer and the planet relative
        // to the sun.  From these, compute the position of the body
        // relative to the observer.
        Vector3d pos_v = pos_s - astrocentricObserverPos;

        // Only show orbits for major bodies or selected objects.
        Body::VisibilityPolicy orbitVis = body->getOrbitVisibility();

        if (body->isVisible() && !hiddenTerrainMesh(*body, *this) &&
            (body == highlightObject.body() ||
             orbitVis == Body::AlwaysVisible ||
             (orbitVis == Body::UseClassVisibility && util::is_set(body->getOrbitClassification(), orbitMask))))
        {
            Vector3d orbitOrigin = Vector3d::Zero();
            Selection centerObject = phase->getFrameTree()->getOwner();
            if (const Body* centerBody = centerObject.body(); centerBody)
                orbitOrigin = centerBody->getAstrocentricPosition(now);

            // Calculate the origin of the orbit relative to the observer
            Vector3d relOrigin = orbitOrigin - astrocentricObserverPos;

            // Compute the size of the orbit in pixels
            double originDistance = pos_v.norm();
            double boundingRadius = body->getOrbit(now)->getBoundingRadius();
            auto orbitRadiusInPixels = (float) (boundingRadius / (originDistance * pixelSize));

            if (orbitRadiusInPixels > minOrbitSize)
            {
                // Add the orbit of this body to the list of orbits to be rendered
                OrbitPathListEntry path;
                path.body = body;
                path.star = nullptr;
                path.centerZ = (float) relOrigin.dot(viewMatZ);
                path.radius = (float) boundingRadius;
                path.origin = relOrigin;
                path.opacity = sizeFade(orbitRadiusInPixels, minOrbitSize, 2.0f);
                orbitPathList.push_back(path);
            }
        }

        const FrameTree* subtree = body->getFrameTree();
        if (subtree != nullptr)
        {
            // Only try to render orbits of child objects when:
            //   - The apparent size of the subtree bounding sphere is large enough that
            //     orbit paths will be visible, and
            //   - The subtree bounding sphere isn't outside the view frustum
            double dist_v = pos_v.norm();
            auto distanceToBoundingSphere = (float) (dist_v - subtree->boundingSphereRadius());
            bool traverseSubtree = false;
            if (distanceToBoundingSphere > 0.0f)
            {
                // We're inside the subtree's bounding sphere
                traverseSubtree = true;
            }
            else
            {
                float maxPossibleOrbitSize = (float) subtree->boundingSphereRadius() / ((float) dist_v * pixelSize);
                if (maxPossibleOrbitSize > minOrbitSize)
                    traverseSubtree = true;
            }

            if (traverseSubtree)
            {
                // See if the object or any of its children are within the view frustum
                if (viewFrustum.testSphere(pos_v.cast<float>(), (float) subtree->boundingSphereRadius()) != math::FrustumAspect::Outside)
                {
                    buildOrbitLists(astrocentricObserverPos,
                                    observerOrientation,
                                    viewFrustum,
                                    subtree,
                                    now);
                }
            }
        } // end subtree traverse
    }
}


static Color getBodyLabelColor(BodyClassification classification,
                               const celestia::engine::RendererColors& colors)
{
    switch (classification)
    {
    case BodyClassification::Planet:
        return colors.PlanetLabel;
    case BodyClassification::DwarfPlanet:
        return colors.DwarfPlanetLabel;
    case BodyClassification::Moon:
        return colors.MoonLabel;
    case BodyClassification::MinorMoon:
        return colors.MinorMoonLabel;
    case BodyClassification::Asteroid:
        return colors.AsteroidLabel;
    case BodyClassification::Comet:
        return colors.CometLabel;
    case BodyClassification::Spacecraft:
        return colors.SpacecraftLabel;
    default:
        return Color::Black;
    }
}

void Renderer::buildLabelLists(const math::InfiniteFrustum& viewFrustum,
                               double now)
{
    BodyClassification labelClassMask = translateLabelModeToClassMask(labelMode);
    const Body* lastPrimary = nullptr;
    math::Sphered primarySphere;

    for (const auto &ri : renderList)
    {
        if (ri.renderableType != RenderListEntry::RenderableBody)
            continue;

        if (!util::is_set(ri.body->getOrbitClassification(), labelClassMask))
            continue;

        if (viewFrustum.testSphere(ri.position, ri.radius) == math::FrustumAspect::Outside)
            continue;

        const Body* body = ri.body;
        auto boundingRadiusSize = (float) (body->getOrbit(now)->getBoundingRadius() / ri.distance) / pixelSize;
        if (boundingRadiusSize <= minOrbitSize)
            continue;

        if (body->getName().empty())
            continue;

        const TimelinePhase& phase = body->getTimeline()->findPhase(now);
        const Body* primary = phase.getFrameTree()->getOwner().body();

        // Position the label slightly in front of the object along a line from
        // object center to viewer.
        Vector3f pos = ri.position;
        pos = pos * (1.0f - body->getRestBoundingRadius() * 1.01f / pos.norm());

        // Try and position the label so that it's not partially
        // occluded by other objects. We'll consider just the object
        // that the labeled body is orbiting (its primary) as a
        // potential occluder. If a ray from the viewer to labeled
        // object center intersects the occluder first, skip
        // rendering the object label. Otherwise, ensure that the
        // label is completely in front of the primary by projecting
        // it onto the plane tangent to the primary at the
        // viewer-primary intersection point. Whew. Don't do any of
        // this if the primary isn't an ellipsoid.
        //
        // This only handles the problem of partial label occlusion
        // for low orbiting and surface positioned objects, but that
        // case is *much* more common than other possibilities.
        if (primary != nullptr && primary->isEllipsoid() && !hiddenTerrainMesh(*primary, *this))
        {
            // In the typical case, we're rendering labels for many
            // objects that orbit the same primary. Avoid repeatedly
            // calling getPosition() by caching the last primary
            // position.
            if (primary != lastPrimary)
            {
                Vector3d p = phase.orbitFrame()->getOrientation(now).conjugate() *
                             phase.orbit()->positionAtTime(now);
                Vector3d v = ri.position.cast<double>() - p;

                primarySphere = math::Sphered(v, primary->getRadius());
                lastPrimary = primary;
            }

            Eigen::ParametrizedLine<double, 3> testRay(Vector3d::Zero(), pos.cast<double>());

            // Test the viewer-to-labeled object ray against
            // the primary sphere (TODO: handle ellipsoids)
            double t = 0.0;
            bool isBehindPrimary = false;
            if (testIntersection(testRay, primarySphere, t))
            {
                // Center of labeled object is behind primary
                // sphere; mark it for rejection.
                isBehindPrimary = t < 1.0;
            }

            if (!isBehindPrimary)
            {
                // Not rejected. Compute the plane tangent to
                // the primary at the viewer-to-primary
                // intersection point.
                Vector3d primaryVec = primarySphere.center;
                double distToPrimary = primaryVec.norm();
                double t = 1.0 - primarySphere.radius / distToPrimary;
                double distance = primaryVec.dot(primaryVec * t);

                // Compute the intersection of the viewer-to-labeled
                // object ray with the tangent plane.
                Vector3d posd = pos.cast<double>();
                float u = (float)(distance / primaryVec.dot(posd));

                // If the intersection point is closer to the viewer
                // than the label, then project the label onto the
                // tangent plane.
                if (u < 1.0f && u > 0.0f)
                    pos = pos * u;
            }
        }

        Color labelColor = getBodyLabelColor(ri.body->getOrbitClassification(), colors);
        float opacity = sizeFade(boundingRadiusSize, minOrbitSize, 2.0f);
        labelColor.alpha(opacity * labelColor.alpha());
        addSortedAnnotation(nullptr, body->getName(true), labelColor, pos);
    } // for each render list entry
}


// Add a star orbit to the render list
void Renderer::addStarOrbitToRenderList(const Star& star,
                                        const Observer& observer,
                                        double now)
{
    // If the star isn't fixed, add its orbit to the render list
    if (!util::is_set(renderFlags, RenderFlags::ShowOrbits))
        return;
    if (!util::is_set(orbitMask, BodyClassification::Stellar) && highlightObject.star() != &star)
        return;
    if (star.getOrbit() == nullptr)
        return;

    Matrix3d viewMat = getCameraOrientation().toRotationMatrix();
    Vector3d viewMatZ = viewMat.row(2);

    // Get orbit origin relative to the observer
    Vector3d orbitOrigin = star.getOrbitBarycenterPosition(now).offsetFromKm(observer.getPosition());

    // Compute the size of the orbit in pixels
    double originDistance = orbitOrigin.norm();
    double boundingRadius = star.getOrbit()->getBoundingRadius();
    auto orbitRadiusInPixels = (float)(boundingRadius / (originDistance * pixelSize));

    if (orbitRadiusInPixels > minOrbitSize)
    {
        // Add the orbit of this body to the list of orbits to be rendered
        OrbitPathListEntry path;
        path.star = &star;
        path.body = nullptr;
        path.centerZ = (float)orbitOrigin.dot(viewMatZ);
        path.radius = (float)boundingRadius;
        path.origin = orbitOrigin;
        path.opacity = sizeFade(orbitRadiusInPixels, minOrbitSize, 2.0f);
        orbitPathList.push_back(path);
    }
}


// Calculate the maximum field of view (from top left corner to bottom right) of
// a frustum with the specified aspect ratio (width/height) and vertical field of
// view. We follow the convention used elsewhere and use units of degrees for
// the field of view angle.
static float calcMaxFOV(float fovY_degrees, float aspectRatio)
{
    float l = 1.0f / std::tan(math::degToRad(fovY_degrees * 0.5f));
    return math::radToDeg(std::atan(std::sqrt(aspectRatio * aspectRatio + 1.0f) / l)) * 2.0f;
}


void Renderer::preparePsfStarBuffers()
{
    float scale = static_cast<float>(screenDpi) / 96.0f;

    psfPointBuffer->setPointScale(scale);
    psfPointBuffer->setPointRadius(starPointRadius);
    psfPointBuffer->setOptimization(starOptimization);
    psfGlowBuffer->setPointScale(scale);
    psfGlowBuffer->setPointRadius(starPointRadius);
    psfGlowBuffer->setOptimization(starOptimization);
    m_psfGlowLargeRenderer->setPointScale(scale);
    m_psfGlowLargeRenderer->setPointRadius(starPointRadius);
    m_psfGlowLargeRenderer->setOptimization(starOptimization);

    psfPointBuffer->start(PsfStarVertexBuffer::Mode::Point);
    psfGlowBuffer->start(PsfStarVertexBuffer::Mode::Glow);
    m_psfGlowLargeRenderer->start(PsfStarVertexBuffer::Mode::LargeGlow);
}


void Renderer::renderPointStars(const StarDatabase& starDB,
                                float faintestMagNight,
                                const Observer& observer)
{
    // Disable multisample rendering when drawing point stars
    bool toggleAA = !m_starPipelineOwner->pass && starStyle == StarStyle::PointStars && isMSAAEnabled();
    if (toggleAA)
        disableMSAA();

    Vector3d obsPos = observer.getPosition().toLy();

    PointStarRenderer starRenderer;

    starRenderer.renderer          = this;
    starRenderer.starDB            = &starDB;
    starRenderer.observer          = &observer;
    starRenderer.obsPos            = obsPos;
    starRenderer.viewNormal        = getCameraOrientationf().conjugate() * -Vector3f::UnitZ();
    starRenderer.renderList        = &renderList;
    starRenderer.starVertexBuffer  = pointStarVertexBuffer.get();
    starRenderer.glareVertexBuffer = glareVertexBuffer.get();
    starRenderer.psf.pointBuffer       = psfPointBuffer.get();
    starRenderer.psf.glowBuffer        = psfGlowBuffer.get();
    starRenderer.psf.glowLargeRenderer = m_psfGlowLargeRenderer.get();
    starRenderer.psf.proj              = &getCurrentProjectionMatrix();
    starRenderer.psf.modelView         = &getModelViewMatrix();
    starRenderer.cosFOV            = std::cos(math::degToRad(calcMaxFOV(fov, getAspectRatio())) / 2.0f);

    starRenderer.pixelSize         = pixelSize;
    starRenderer.distanceLimit     = distanceLimit;
    starRenderer.labelMode         = labelMode;
    starRenderer.SolarSystemMaxDistance = SolarSystemMaxDistance;
    starRenderer.starStyle         = starStyle;
    starRenderer.legacyBaseDiscSize = BaseStarDiscSize * static_cast<float>(screenDpi) / 96.0f;
    starRenderer.legacyLogExposure  = legacyLogExposure;
    starRenderer.legacyResponseScale = brightnessScale;
    starRenderer.legacyBrightnessBias = brightnessBias;
    starRenderer.psf.pointRadius   = starPointRadius;
    starRenderer.psf.pointScale    = static_cast<float>(screenDpi) / 96.0f;
    starRenderer.psf.optimization  = starOptimization;
    starRenderer.psf.maxIrradiance = starMaxIrradiance;
    starRenderer.psf.exposure      = getEffectiveStarExposure();

    // = 1.0 at startup
    float effDistanceToScreen = mmToInches((float) REF_DISTANCE_TO_SCREEN) * pixelSize * getScreenDpi();
    float labelThresholdMag = 1.2f * std::max(1.0f, (faintestMag - 4.0f) * (1.0f - 0.5f * std::log10(effDistanceToScreen)));
    starRenderer.labelThresholdIrradiance = astro::magToIrradiance(labelThresholdMag);
    starRenderer.labelResponseScale = 3.5f * astro::LN_MAG / labelThresholdMag;

    starRenderer.colorTemp = &starColors;

    float scale = static_cast<float>(screenDpi) / 96.0f;

    float minimumStarIrradiance = astro::magToIrradiance(faintestMagNight);
    DistantStarFilter distantFilter;
    starRenderer.psf.minimumMeterIrradiance = minimumStarIrradiance;
    if (starStyle == StarStyle::PointSpreadFunction)
    {
        // Precompute per-frame PSF constants once instead of recomputing
        // them per-star inside PointStarRenderer::process.
        //   peakRad = psfPeakRadianceScale(...) * irradiance
        //   minimumIrradiance = dimGate / peakRadScale, in source units
        //   a       = optimization / r  (Spencer eye-PSF coefficient)
        //   sizePhys > maxPointSize  <=>  glowPeak > (maxPointSize*a/(2*pointScale))^2.5
        float exposureFactor = getEffectiveStarExposure();
        float rLog           = std::max(starPointRadius, 1.0e-3f);
        float dimGate        = astro::LOWEST_IRRADIATION_SRGB * starDimClipFactor;
        float glowA = starOptimization / rLog;
        const float pointLimit = m_starPipelineOwner->pass ? 0.0f : static_cast<float>(gpu::maxPointSize());
        float glowPeakLargeThreshold = std::pow(pointLimit * glowA / (2.0f * scale), 2.5f);

        starRenderer.psf.peakRadScale = celestia::engine::detail::psfPeakRadianceScale(rLog, exposureFactor, starAtmosphereBrightness);
        starRenderer.psf.minimumIrradiance = celestia::engine::detail::psfMinimumIrradiance(starRenderer.psf.peakRadScale, dimGate);
        starRenderer.psf.glowA                 = glowA;
        starRenderer.psf.glowPeakLargeThreshold = glowPeakLargeThreshold;

        // Extend the iteration cutoff to the soft-clip's natural fade-in
        // threshold. peakRadScale includes atmospheric eye adaptation, so
        // daylight shifts this threshold brighter instead of restoring the
        // night-sky cutoff.
        minimumStarIrradiance = std::min(minimumStarIrradiance, starRenderer.psf.minimumIrradiance);
        // Nearby stars can become resolved discs instead of PSF points.
        if (!isMeteringScene())
            distantFilter = { SolarSystemMaxDistance, starRenderer.psf.minimumIrradiance };
    }

    starDB.findVisibleStars(starRenderer,
                            obsPos.cast<float>(),
                            getCameraOrientationf(),
                            math::degToRad(fov),
                            getAspectRatio(),
                            minimumStarIrradiance,
                            distantFilter);

    if (starStyle == StarStyle::PointSpreadFunction)
    {
        starRenderer.psf.pointBuffer->finish();
        starRenderer.psf.glowBuffer->finish();
        m_psfGlowLargeRenderer->finish();
    }
    else
    {
        starRenderer.starVertexBuffer->finish();
        starRenderer.glareVertexBuffer->finish();
    }

    if (toggleAA)
        enableMSAA();
}

gpu::PassLoad Renderer::scenePassLoad(bool meterScene) const
{
    auto clear = gpu::Attachment::Color | gpu::Attachment::Depth | gpu::Attachment::Stencil;
    if (meterScene)
        clear |= gpu::Attachment::Meter;
    return { .clear = clear, .color = { 0.0f, 0.0f, 0.0f, transparentBackground ? 0.0f : 1.0f } };
}

void Renderer::clearSceneIfNeeded()
{
    if (!m_sceneClearPending)
        return;

    // The galaxy composite disables depth writes, which also masks glClear.
    const bool depthMask = m_pipelineState.depthMask();
    m_pipelineState.setDepthMask(true);
    auto load = scenePassLoad(m_meteringScene);
    device().targets().clearAttachments(load.clear, load.color);
    m_pipelineState.setDepthMask(depthMask);
    m_sceneClearPending = false;
}

void Renderer::renderDeepSkyObjects(const Universe& universe,
                                    const Observer& observer,
                                    const float     faintestMagNight,
                                    gpu::RenderPassEncoder* pass)
{
    constexpr auto labels = RenderLabels::GalaxyLabels | RenderLabels::GlobularLabels |
                            RenderLabels::NebulaLabels | RenderLabels::OpenClusterLabels;
    const auto geometry = pass ? renderFlags & (RenderFlags::ShowGalaxies | RenderFlags::ShowGlobulars |
                                                RenderFlags::ShowNebulae) : renderFlags;
    if (pass && geometry == RenderFlags::ShowNothing && !util::is_set(labelMode, labels))
        return;

    DSORenderer dsoRenderer;

    auto cameraOrientation = getCameraOrientationf();

    m_galaxyRenderer->update(cameraOrientation, pixelSize, fov, observer.getZoom());
    dsoRenderer.galaxyRenderer = m_galaxyRenderer.get();

    m_globularRenderer->update(cameraOrientation, pixelSize, observer.getZoom());
    dsoRenderer.globularRenderer = m_globularRenderer.get();

    m_nebulaRenderer->update(cameraOrientation, pixelSize, fov, observer.getZoom());
    dsoRenderer.nebulaRenderer = m_nebulaRenderer.get();

    m_openClusterRenderer->update(cameraOrientation, pixelSize, fov, observer.getZoom());
    dsoRenderer.openClusterRenderer = m_openClusterRenderer.get();

    Vector3d obsPos     = observer.getPosition().toLy();

    DSODatabase* dsoDB  = universe.getDSOCatalog();

    dsoRenderer.renderer         = this;
    dsoRenderer.dsoDB            = dsoDB;
    dsoRenderer.orientationMatrixT = cameraOrientation.toRotationMatrix();
    dsoRenderer.observer         = &observer;
    dsoRenderer.obsPos           = obsPos;
    // size/pixelSize =0.86 at 120deg, 1.43 at 45deg and 1.6 at 0deg.
    dsoRenderer.pixelSize        = pixelSize;
    dsoRenderer.averageLogIrradiance = -static_cast<double>(dsoDB->getAverageAbsoluteMagnitude()) / astro::LN_MAG;
    dsoRenderer.minimumLogIrradiance = -static_cast<double>(faintestMag) / astro::LN_MAG;
    dsoRenderer.brightnessCorrection = 2.3f * (faintestMag - 4.75f) / getFaintestAM45deg();
    dsoRenderer.renderFlags      = geometry;
    dsoRenderer.labelMode        = labelMode;

    dsoRenderer.frustum = projectionMode->getInfiniteFrustum(MinNearPlaneDistance, observer.getZoom());
    // Use pixelSize * screenDpi instead of FoV, to eliminate viewportHeight dependence.
    // = 1.0 at startup
    float effDistanceToScreen = mmToInches((float) REF_DISTANCE_TO_SCREEN) * pixelSize * getScreenDpi();

    float labelThresholdMag = 2.0f * std::max(1.0f, (faintestMag - 4.0f) * (1.0f - 0.5f * log10(effDistanceToScreen)));
    dsoRenderer.labelThresholdIrradiance = astro::magToIrradiance(labelThresholdMag);
    dsoRenderer.labelResponseScale = astro::LN_MAG / labelThresholdMag;

    galaxyRep      = MarkerRepresentation(MarkerSymbol::Triangle, 8.0f, colors.GalaxyLabel);
    nebulaRep      = MarkerRepresentation(MarkerSymbol::Square,   8.0f, colors.NebulaLabel);
    openClusterRep = MarkerRepresentation(MarkerSymbol::Circle,   8.0f, colors.OpenClusterLabel);
    globularRep    = MarkerRepresentation(MarkerSymbol::Circle,   8.0f, colors.GlobularLabel);

    // Include calibrated sprites that overlap the viewport with their center outside it.
    float searchFov = math::degToRad(fov);
    if (usesCalibratedLighting() && util::is_set(renderFlags, RenderFlags::ShowGalaxies | RenderFlags::ShowGlobulars))
    {
        float radius = util::is_set(renderFlags, RenderFlags::ShowGlobulars)
            ? GlobularRenderer::spritePadding(getScaleFactor()) : 2.f;
        float padding = radius * std::max(getPointWidth(), getPointHeight());
        searchFov = 2.f * std::atan(std::tan(searchFov * 0.5f) * (1.f + padding));
    }
    dsoDB->findVisibleDSOs(dsoRenderer,
                           obsPos,
                           cameraOrientation,
                           searchFov,
                           getAspectRatio(),
                           astro::magToIrradiance(2 * faintestMagNight));

    if (m_galaxyRenderer->prepareSprites(*m_resourceSystem, pass))
        withCurrentPass(*this, pass, [&](auto& skyPass) { m_galaxyRenderer->renderSprites(skyPass); });
    withCurrentPass(*this, pass, [&](auto& skyPass) { m_globularRenderer->render(skyPass); });
    withCurrentPass(*this, pass, [&](auto& skyPass) { m_nebulaRenderer->render(skyPass); });
    m_openClusterRenderer->render();

    // clog << "DSOs processed: " << dsoRenderer.dsosProcessed << endl;
}


static Vector3d toStandardCoords(const Vector3d& v)
{
    return Vector3d(v.x(), -v.z(), v.y());
}


void Renderer::renderSkyGrids(const Observer& observer, gpu::RenderPassEncoder& pass)
{
    using engine::SkyGrid;
    // Each grid needs its own vertex and uniform storage until the pass is submitted.
    auto drawGrid = [&](std::size_t index, const SkyGrid& grid)
    {
        auto& renderer = m_skyGridRenderers[index];
        if (!renderer)
            renderer = std::make_unique<SkyGridRenderer>(*this);
        renderer->render(grid, observer.getZoom(), pass);
    };

    if (util::is_set(renderFlags, RenderFlags::ShowCelestialSphere))
    {
        SkyGrid grid;
        grid.orientation = Quaterniond(AngleAxis<double>(astro::J2000Obliquity, Vector3d::UnitX()));
        grid.lineColor = colors.EquatorialGrid;
        grid.labelColor = colors.EquatorialGridLabel;
        drawGrid(0, grid);
    }

    if (util::is_set(renderFlags, RenderFlags::ShowGalacticGrid))
    {
        SkyGrid galacticGrid;
        galacticGrid.orientation = (astro::eclipticToEquatorial() * astro::equatorialToGalactic()).conjugate();
        galacticGrid.lineColor = colors.GalacticGrid;
        galacticGrid.labelColor = colors.GalacticGridLabel;
        galacticGrid.longitudeUnits = SkyGrid::LongitudeDegrees;
        drawGrid(1, galacticGrid);
    }

    if (util::is_set(renderFlags, RenderFlags::ShowEclipticGrid))
    {
        SkyGrid grid;
        grid.orientation = Quaterniond::Identity();
        grid.lineColor = colors.EclipticGrid;
        grid.labelColor = colors.EclipticGridLabel;
        grid.longitudeUnits = SkyGrid::LongitudeDegrees;
        drawGrid(2, grid);
    }

    if (util::is_set(renderFlags, RenderFlags::ShowHorizonGrid))
    {
        double tdb = observer.getTime();
        auto frame = observer.getFrame();
        const Body* body = frame->getRefObject().body();

        if (body != nullptr)
        {
            SkyGrid grid;
            grid.lineColor = colors.HorizonGrid;
            grid.labelColor = colors.HorizonGridLabel;
            grid.longitudeUnits = SkyGrid::LongitudeDegrees;
            grid.longitudeDirection = SkyGrid::IncreasingClockwise;

            Vector3d zenithDirection = observer.getPosition().offsetFromKm(body->getPosition(tdb)).normalized();

            Vector3d northPole = body->getEclipticToEquatorial(tdb).conjugate() * Vector3d::UnitY();
            zenithDirection = toStandardCoords(zenithDirection);
            northPole = toStandardCoords(northPole);

            Vector3d v = zenithDirection.cross(northPole);

            // Horizontal coordinate system not well defined when observer
            // is at a pole.
            double tolerance = 1.0e-10;
            if (v.norm() > tolerance && v.norm() < 1.0 - tolerance)
            {
                v.normalize();
                Vector3d u = v.cross(zenithDirection);

                Matrix3d m;
                m.row(0) = u;
                m.row(1) = v;
                m.row(2) = zenithDirection;
                grid.orientation = Quaterniond(m);

                drawGrid(3, grid);
            }
        }
    }

    if (util::is_set(renderFlags, RenderFlags::ShowEcliptic))
        m_eclipticLineRenderer->render(pass);
}

void Renderer::labelConstellations(const AsterismList& asterisms,
                                   const Observer& observer)
{
    Vector3f observerPos = observer.getPosition().toLy().cast<float>();

    //*** Constellation label fading parameters

    //   The two values are for distances from centre where the labels begins fading and finish fading, respectively.
    const float LabelConstellationsFadeStartDist = detailOptions.labelConstellationsFadeStartDist;
    const float LabelConstellationsFadeEndDist   = detailOptions.labelConstellationsFadeEndDist;

    for (const auto& ast : asterisms)
    {
        if (!ast.getActive())
            continue;

        // The constellation label is positioned at the average
        // position of all stars in the first chain.  This usually
        // gives reasonable results.

        // Draw all constellation labels at the same distance.
        // Asterism.averagePosition() is normalized
        Eigen::Vector3f rpos = ast.averagePosition() * 1.0e4f - observerPos;

        if ((getCameraOrientationf() * rpos).z() < 0)
        {
            // We'll linearly fade the labels as a function of the
            // observer's distance to the origin of coordinates:
            float opacity = 1.0f;
            if (float dist = observerPos.norm(); dist > LabelConstellationsFadeStartDist)
            {
                opacity = std::clamp((LabelConstellationsFadeStartDist - dist)
                                     / (LabelConstellationsFadeEndDist - LabelConstellationsFadeStartDist) + 1.0f,
                                     0.0f,
                                     1.0f);
            }

            // Use the default label color unless the constellation has an
            // override color set.
            Color labelColor = colors.ConstellationLabel;
            if (ast.isColorOverridden())
                labelColor = ast.getOverrideColor();

            addBackgroundAnnotation(nullptr,
                                    ast.getName(util::is_set(labelMode, RenderLabels::I18nConstellationLabels)),
                                    Color(labelColor, opacity),
                                    rpos,
                                    LabelHorizontalAlignment::Center, LabelVerticalAlignment::Center);
        }
    }
}


void
Renderer::renderMarker(celestia::engine::MarkerSymbol symbol, float size,
                       const Color &color, const Matrices &m)
{
    if (m_markerBatch)
    {
        queueMarker(*m_markerBatch, symbol, size, color, m);
        return;
    }
    MarkerBatch batch;
    queueMarker(batch, symbol, size, color, m);
    flushMarkers(batch);
}

void
Renderer::flushMarkers(MarkerBatch& batch)
{
    if (batch.count == 0)
        return;
    withCurrentPass(*this, m_annotationPass, [&](auto& pass) { drawMarkers(batch, pass); },
                    m_markerBatch ? &batch.encoder : nullptr);
    batch.count = 0;
}

void Renderer::drawAnnotationText(gpu::VertexObject& glyphs, int count, Texture& atlas,
                                  AnnotationTextParams& params) const
{
    // Lua hooks can measure text before the renderer has initialized its passes.
    if (!m_annotationText || !m_annotationText->sampler)
        return;

    auto* encoder = m_annotationPass ? m_annotationPass : m_overlayRenderer->pass();
    if (!encoder)
        return;

    auto& pass = *encoder;
    auto& text = *m_annotationText;
    auto& pipeline = m_annotationDepth ? text.pipeline : text.overlayPipeline;
    const auto target = pass.targetLayout();
    const bool transparent = getTransparentBackground();
    auto options = m_annotationDepth ? StaticShaderOptions::PreserveDepth : StaticShaderOptions::None;
    if (m_annotationDepth && m_annotationDepth->hasMultisampleDepth())
        options |= StaticShaderOptions::MultisampleDepth;
    auto* prog = shaderManager->getShader(StaticShader::Text, options);
    if (!prog)
        return;
    if (!pipeline || pipeline->target != target || pipeline->transparentBackground != transparent ||
        &pipeline->program != &prog->shaderProgram())
    {
        pipeline = device().createRenderPipeline({
            prog->shaderProgram(), glyphs.layout(), target, { .blend = Blend::Alpha }, transparent });
    }
    const auto* texture = atlas.getTile(0, 0, 0).texture;
    if (!texture || !pipeline || !pass.setPipeline(*pipeline) ||
        !pass.setTexture(0, *texture, *text.sampler) || (m_annotationDepth && !pass.setDepthTexture(*m_annotationDepth)))
        return;

    // Recorded batches need distinct ranges. Upload only the glyphs used by this draw.
    const auto alignment = device().uniformBufferOffsetAlignment();
    const auto stride = (sizeof(params) + alignment - 1) / alignment * alignment;
    if (text.offset == text.capacity)
    {
        if (text.growthFailed)
            return;
        auto capacity = std::max(2 * stride, 2 * text.capacity);
        auto paramsBuffer = device().createBuffer(gpu::Buffer::Type::Uniform, capacity, gpu::Buffer::Usage::Stream);
        if (!paramsBuffer)
        {
            text.growthFailed = true;
            return;
        }
        text.capacity = capacity;
        text.params = std::move(paramsBuffer);
    }
    params.viewOrigin = { m_annotationOrigin.x(), m_annotationOrigin.y(), m_annotationState.depthTest ? 1.f : 0.f, 0.f };
    const auto size = offsetof(AnnotationTextParams, glyphs) + count * sizeof(FontInstance);
    text.params->setSubData(text.offset, std::as_bytes(std::span{ &params, 1 }).first(size));
    if (pass.setUniformBuffer(AnnotationTextParams::Slot, *text.params, text.offset))
        static_cast<void>(pass.draw(glyphs, count));
    text.offset += stride;
}

void
Renderer::renderAnnotationMarker(const Annotation &a,
                                 TextLayout &layout,
                                 float depth,
                                 const Matrices &m)
{
    const celestia::engine::MarkerRepresentation& markerRep = *a.markerRep;
    float size = a.size > 0.0f ? a.size : markerRep.size();

    Matrix4f mv = math::translate(*m.modelview, (float)(int)a.position.x(), (float)(int)a.position.y(), depth);
    Matrices mm = { m.projection, &mv };

    const auto color = markerRep.symbol() == celestia::engine::MarkerSymbol::Crosshair ? a.color : markerRep.color();
    renderMarker(markerRep.symbol(), size, color, mm);

    if (!markerRep.label().empty())
    {
        flushMarkers(*m_markerBatch);
        layout.setColor(color);
        layout.setHorizontalAlignment(rtl ? TextLayout::HorizontalAlignment::Left : TextLayout::HorizontalAlignment::Right);
        layout.begin(*m.projection, mv);
        float labelOffset = markerRep.size() / 2.0f;
        float x = labelOffset + PixelOffset;
        if (rtl)
            x = -x;
        float y = -labelOffset - static_cast<float>(layout.getLineHeight()) + PixelOffset;
        layout.moveAbsolute(x, y);
        layout.render(markerRep.label());
        layout.end();
    }
}

void
Renderer::renderAnnotationLabel(const Annotation &a,
                                TextLayout &layout,
                                float hOffset,
                                float vOffset,
                                float depth,
                                const Matrices &m)
{
    layout.setColor(a.color);

    Matrix4f mv = math::translate(*m.modelview,
                                     std::trunc(a.position.x()) + hOffset + PixelOffset,
                                     std::trunc(a.position.y()) + vOffset + PixelOffset,
                                     depth);

    layout.begin(*m.projection, mv);
    layout.moveAbsolute(0.0f, 0.0f);
    layout.render(a.labelText);
    layout.end();
}

// stars and constellations. DSOs
void Renderer::renderAnnotations(std::span<const Annotation> annotations,
                                 FontStyle fs)
{
    auto font = getFont(fs);
    if (font == nullptr && !m_annotationPass)
        return;

    TextLayout layout{ screenDpi };
    layout.setFont(font);

    Matrix4f mv = Matrix4f::Identity();
    Matrices m = { &m_orthoProjMatrix, &mv };
    bool textActive = false;

    for (const auto &annotation : annotations)
    {
        if (annotation.markerRep)
        {
            layout.end();
            textActive = false;
            renderAnnotationMarker(annotation, layout, 0.0f, m);
        }

        if (font && !annotation.labelText.empty())
        {
            flushMarkers(*m_markerBatch);
            if (!textActive)
            {
                layout.begin(*m.projection, *m.modelview);
                textActive = true;
            }
            font->setColor(annotation.color);

            TextLayout::HorizontalAlignment alignment = TextLayout::HorizontalAlignment::Left;
            float hOffset = 0.0f;
            float vOffset = 0.0f;

            getLabelAlignmentInfo(annotation, font.get(), alignment, hOffset, vOffset);

            layout.setHorizontalAlignment(alignment);
            layout.moveAbsolute(std::trunc(annotation.position.x()) + hOffset + PixelOffset,
                                std::trunc(annotation.position.y()) + vOffset + PixelOffset);
            layout.render(annotation.labelText);
            layout.flushLine();
        }
    }
    flushMarkers(*m_markerBatch);
    layout.end();
}


void
Renderer::queueBackgroundAnnotations(FontStyle fs)
{
    if (backgroundAnnotations.empty())
        return;

    auto lastEnd = backgroundAnnotationBatches.empty()
        ? std::size_t(0)
        : backgroundAnnotationBatches.back().end;

    if (lastEnd == backgroundAnnotations.size())
        return;

    backgroundAnnotationBatches.emplace_back(fs, lastEnd, backgroundAnnotations.size());
}


// locations
std::span<const Renderer::Annotation>
Renderer::renderAnnotations(std::span<const Annotation> annotations,
                            float nearDist,
                            float farDist,
                            FontStyle fs)
{
    auto font = getFont(fs);
    if (font == nullptr && !m_annotationPass)
        return {};

    TextLayout layout{ screenDpi };
    layout.setFont(font);

    Matrix4f mv = Matrix4f::Identity();
    Matrices m = { &m_orthoProjMatrix, &mv };

    // Precompute values that will be used to generate the normalized device z value;
    // we're effectively just handling the projection instead of OpenGL. We use an orthographic
    // projection matrix in order to get the label text position exactly right but need to mimic
    // the depth coordinate generation of a projection.

    auto iter = annotations.begin();
    const bool reversed = device().reversedDepth();
    for (; iter != annotations.end() && iter->position.z() > nearDist; ++iter)
    {
        // Compute normalized device z
        // The annotation orthographic projection negates the translated Z.
        const float ndc_z = reversed
            ? -std::clamp(engine::detail::ReversedPerspective(nearDist, farDist).depth(iter->position.z()), 0.0f, 1.0f)
            : std::clamp(getProjectionMode()->getNormalizedDeviceZ(nearDist, farDist, iter->position.z()), -1.0f, 1.0f);

        if (iter->markerRep)
        {
            renderAnnotationMarker(*iter, layout, ndc_z, m);
        }

        if (font && !iter->labelText.empty())
        {
            flushMarkers(*m_markerBatch);
            TextLayout::HorizontalAlignment alignment = TextLayout::HorizontalAlignment::Left;
            float labelHOffset = 0.0f;
            float labelVOffset = 0.0f;

            getLabelAlignmentInfo(*iter, font.get(), alignment, labelHOffset, labelVOffset);

            layout.setHorizontalAlignment(alignment);
            renderAnnotationLabel(*iter, layout, labelHOffset, labelVOffset, ndc_z, m);
        }
    }

    flushMarkers(*m_markerBatch);
    return { iter, annotations.end() };
}


void Renderer::markersToAnnotations(const celestia::engine::MarkerList& markers,
                                    const Observer& observer,
                                    double jd)
{
    const UniversalCoord& cameraPosition = observer.getPosition();
    const Quaterniond& cameraOrientation = getCameraOrientation();
    Vector3d viewVector = cameraOrientation.conjugate() * -Vector3d::UnitZ();

    for (const auto& marker : markers)
    {
        Vector3d offset = marker.position(jd).offsetFromKm(cameraPosition);

        double distance = offset.norm();
        // Only render those markers that lie withing the field of view.
        if ((offset.dot(viewVector)) > cosViewConeAngle * distance)
        {
            float symbolSize = 0.0f;
            if (marker.sizing() == celestia::engine::MarkerSizing::DistanceBasedSize)
            {
                symbolSize = (float) (marker.representation().size() / distance) / pixelSize;
            }

            auto *a = &foregroundAnnotations;
            if (marker.occludable())
            {
                // If the marker is occludable, add it to the sorted annotation list if it's relatively
                // nearby, and to the background list if it's very distant.
                if (distance < astro::lightYearsToKilometers(1.0))
                {
                    // Modify the marker position so that it is always in front of the marked object.
                    double boundingRadius;
                    if (marker.object().body() != nullptr)
                        boundingRadius = marker.object().body()->getRestBoundingRadius();
                    else
                        boundingRadius = marker.object().radius();
                    offset *= (1.0 - boundingRadius * 1.01 / distance);

                    a = &depthSortedAnnotations;
                }
                else
                {
                    a = &backgroundAnnotations;
                }
            }

            addAnnotation(*a, &(marker.representation()), "",
                          marker.representation().color(),
                          offset.cast<float>(),
                          LabelHorizontalAlignment::Start, LabelVerticalAlignment::Top, symbolSize);
        }
    }
}


void Renderer::setStarStyle(StarStyle style)
{
    starStyle = style;
    markSettingsChanged();
}


StarStyle Renderer::getStarStyle() const
{
    return starStyle;
}


void Renderer::setStarPointRadius(float r)
{
    starPointRadius = std::clamp(r, 1.0f, 10.0f);
    markSettingsChanged();
}


float Renderer::getStarPointRadius() const
{
    return starPointRadius;
}


void Renderer::setStarOptimization(float opt)
{
    if (std::isnan(opt))
    {
        GetLogger()->warn("Ignoring NaN star optimization.\n");
        return;
    }

    starOptimization = opt <= 0.0f ? 0.0f : std::clamp(opt, 0.05f, 1.0f);
    markSettingsChanged();
}


float Renderer::getStarOptimization() const
{
    return starOptimization;
}


void Renderer::setStarMaxIrradiance(float v)
{
    if (v <= 0.0f)
        starMaxIrradiance = 0.0f;
    else
        starMaxIrradiance = std::clamp(v, 1.0f, 1.0e6f);
    markSettingsChanged();
}


float Renderer::getStarMaxIrradiance() const
{
    return starMaxIrradiance;
}


void Renderer::setStarDimClipFactor(float v)
{
    // 1 == no clip (gate ≈ the perceptual visibility floor), larger values
    // soft-clip a wider band of dim stars to reclaim per-frame cost.
    starDimClipFactor = std::clamp(v, 1.0f, 100.0f);
    markSettingsChanged();
}


float Renderer::getStarDimClipFactor() const
{
    return starDimClipFactor;
}


void Renderer::setStarExposure(float e)
{
    starExposure = std::clamp(e, 1.0e-3f, 1.0e6f);
    markSettingsChanged();
}


float Renderer::getStarExposure() const
{
    return starExposure;
}

void Renderer::setCameraExposure(float e)
{
    if (!std::isfinite(e) || e <= 0.0f)
    {
        GetLogger()->warn("Camera exposure must be finite and positive.\n");
        return;
    }
    cameraExposure = std::clamp(e, 1.0e-12f, 1.0e12f);
    markSettingsChanged();
}

float Renderer::getCameraExposure() const
{
    return cameraExposure;
}

void Renderer::setExposureMode(ExposureMode mode)
{
    if (mode == ExposureMode::Auto && m_lodSphere != nullptr && !device().colorBufferHalfFloat())
    {
        GetLogger()->warn("Auto exposure mode requires half-float color buffers.\n");
        return;
    }
    if (mode == ExposureMode::Auto && exposureMode != ExposureMode::Auto)
        autoCameraExposure = cameraExposure;
    exposureMode = mode;
    markSettingsChanged();
}

ExposureMode Renderer::getExposureMode() const
{
    return exposureMode;
}

void Renderer::setAutoCameraExposure(float e)
{
    if (!std::isfinite(e) || e <= 0.0f)
    {
        GetLogger()->warn("Auto camera exposure must be finite and positive.\n");
        return;
    }
    autoCameraExposure = std::clamp(e, 1.0e-12f, 1.0e12f);
}

void Renderer::setAutoExposureCompensation(float ev)
{
    if (!std::isfinite(ev))
    {
        GetLogger()->warn("Auto exposure compensation must be finite.\n");
        return;
    }
    autoExposureCompensation = std::clamp(ev, -6.0f, 6.0f);
    markSettingsChanged();
}

float Renderer::getAutoExposureCompensation() const
{
    return autoExposureCompensation;
}

void Renderer::setAutoExposureMeteringRate(int hz)
{
    autoExposureMeteringRate = std::clamp(hz, 1, 30);
    markSettingsChanged();
}

int Renderer::getAutoExposureMeteringRate() const
{
    return autoExposureMeteringRate;
}

void Renderer::preloadGalaxy(const Galaxy& galaxy, engine::ResourceSystem& system)
{
    m_galaxyRenderer->preload(galaxy, system);
}

void Renderer::setVolumetricGalaxies(bool enabled)
{
    auto flags = additionalRenderFlags;
    util::set_or_unset(flags, AdditionalRenderFlags::ShowVolumetricGalaxies, enabled);
    setAdditionalRenderFlags(flags);
}

float Renderer::getEffectiveCameraExposure() const
{
    if (exposureMode == ExposureMode::Auto)
        return autoCameraExposure;
    return exposureMode == ExposureMode::Manual ? cameraExposure : 1.0f;
}

float Renderer::getEffectiveStarExposure() const
{
    return exposureMode == ExposureMode::Legacy ? starExposure : getEffectiveCameraExposure();
}


void Renderer::setToneMappingExposure(float e)
{
    toneMappingExposure = std::clamp(e, 1.0e-3f, 1.0e6f);
    markSettingsChanged();
}


float Renderer::getToneMappingExposure() const
{
    return toneMappingExposure;
}


void Renderer::setToneMappingMode(ToneMappingMode mode)
{
    toneMappingMode = mode;
    markSettingsChanged();
}


ToneMappingMode Renderer::getToneMappingMode() const
{
    return toneMappingMode;
}


bool Renderer::supportsBloom() const
{
    return m_device ? device().colorBufferHalfFloat() : gpu::colorBufferHalfFloat();
}


void Renderer::setBloomStrength(float strength)
{
    if (!std::isfinite(strength))
    {
        GetLogger()->warn("Bloom strength must be finite.\n");
        return;
    }
    if (strength > 0.0f && !supportsBloom())
    {
        GetLogger()->warn("Bloom requires half-float color buffers.\n");
        return;
    }
    bloomStrength = std::clamp(strength, 0.0f, 1.0f);
    markSettingsChanged();
}


void Renderer::loadTextures(Body* body)
{
    const Surface& surface = body->getSurface();

    if (surface.baseTexture != util::TextureHandle::Invalid)
    {
        m_textureManager->find(body->getGeometry() == engine::GeometryHandle::Invalid
                                   ? surface.baseTexture : m_textureManager->meshHandle(surface.baseTexture));
    }
    if (util::is_set(surface.appearanceFlags, Surface::Flags::ApplyBumpMap) &&
        surface.bumpTexture != util::TextureHandle::Invalid)
    {
        m_textureManager->find(surface.bumpTexture);
    }
    if (util::is_set(surface.appearanceFlags, Surface::Flags::ApplyNightMap) &&
        util::is_set(renderFlags, RenderFlags::ShowNightMaps))
    {
        m_textureManager->find(surface.nightTexture);
    }
    if (surface.emissiveTexture != util::TextureHandle::Invalid &&
        !util::is_set(surface.appearanceFlags, Surface::Flags::Emissive) &&
        body->getGeometry() == engine::GeometryHandle::Invalid)
    {
        m_textureManager->find(surface.emissiveTexture);
    }
    if (util::is_set(surface.appearanceFlags, Surface::Flags::SeparateSpecularMap) &&
        surface.specularTexture != util::TextureHandle::Invalid)
    {
        m_textureManager->find(surface.specularTexture);
    }

    const BodyFeaturesManager* bodyFeaturesManager = GetBodyFeaturesManager();
    if (util::is_set(renderFlags, RenderFlags::ShowCloudMaps))
    {
        const Atmosphere* atmosphere = bodyFeaturesManager->getAtmosphere(body);
        if (atmosphere != nullptr)
        {
            if (atmosphere->cloudTexture != util::TextureHandle::Invalid)
                m_textureManager->find(atmosphere->cloudTexture);
            if (atmosphere->cloudNormalMap != util::TextureHandle::Invalid)
                m_textureManager->find(atmosphere->cloudNormalMap);
        }
    }

    if (auto rings = bodyFeaturesManager->getRings(body);
        rings != nullptr && rings->texture != util::TextureHandle::Invalid)
    {
        m_textureManager->find(rings->texture);
    }
}


void Renderer::invalidateOrbitCache()
{
    orbitCache.clear();
}


bool Renderer::settingsHaveChanged() const
{
    return settingsChanged;
}


void Renderer::markSettingsChanged()
{
    settingsChanged = true;
    notifyWatchers();
}


void Renderer::addWatcher(RendererWatcher* watcher)
{
    assert(watcher != nullptr);
    watchers.push_back(watcher);
}


void Renderer::removeWatcher(RendererWatcher* watcher)
{
    auto iter = find(watchers.begin(), watchers.end(), watcher);
    if (iter != watchers.end())
        watchers.erase(iter);
}


void Renderer::notifyWatchers() const
{
    for (const auto watcher : watchers)
    {
        watcher->notifyRenderSettingsChanged(this);
    }
}

void Renderer::updateBodyVisibilityMask()
{
    // Bodies with type `Invisible' (e.g. ReferencePoints) are not drawn,
    // but if their property `Visible' is set they have visible labels,
    // so we make `Body::Invisible' class visible.
    BodyClassification flags = BodyClassification::Invisible;

    if (util::is_set(renderFlags, RenderFlags::ShowPlanets))
        flags |= BodyClassification::Planet;
    if (util::is_set(renderFlags, RenderFlags::ShowDwarfPlanets))
        flags |= BodyClassification::DwarfPlanet;
    if (util::is_set(renderFlags, RenderFlags::ShowMoons))
        flags |= BodyClassification::Moon;
    if (util::is_set(renderFlags, RenderFlags::ShowMinorMoons))
        flags |= BodyClassification::MinorMoon;
    if (util::is_set(renderFlags, RenderFlags::ShowAsteroids))
        flags |= BodyClassification::Asteroid;
    if (util::is_set(renderFlags, RenderFlags::ShowComets))
        flags |= BodyClassification::Comet;
    if (util::is_set(renderFlags, RenderFlags::ShowSpacecrafts))
        flags |= BodyClassification::Spacecraft;

    bodyVisibilityMask = flags;
}

void Renderer::setSolarSystemMaxDistance(float t)
{
    SolarSystemMaxDistance = std::clamp(t, 1.0f, 10.0f);
}

void
Renderer::setAtmosphereSegmentCount(unsigned int count) noexcept
{
    atmosphereSegmentCount = std::clamp(count, 1u, 16u);
}

unsigned int
Renderer::getAtmosphereSegmentCount() const noexcept
{
    return atmosphereSegmentCount;
}

void
Renderer::setCloudSegmentCount(unsigned int count) noexcept
{
    cloudSegmentCount = std::clamp(count, 1u, 16u);
}

unsigned int
Renderer::getCloudSegmentCount() const noexcept
{
    return cloudSegmentCount;
}

float
Renderer::getAtmosphereExtinctionThreshold() const noexcept
{
    return atmosphereExtinctionThreshold;
}

float
Renderer::getAtmosphereShellHeight(float scaleHeight) const noexcept
{
    return scaleHeight * atmosphereExtinctionFactor;
}

float
Renderer::getAtmosphereShellHeight(const Atmosphere& atmosphere) const noexcept
{
    return getAtmosphereShellHeight(atmosphere.getMaxScaleHeight());
}

const gpu::DataTexture*
Renderer::setupScattering(ShaderProperties& props, const Atmosphere& atmosphere, float radius, bool terrainView)
{
    const gpu::DataTexture* texture = nullptr;
    if (atmosphere.multipleScattering)
    {
        // Registering an unused cache would change the upload rotation for other resources.
        if (!m_scatteringCache)
            m_scatteringCache = std::make_unique<engine::ScatteringCache>(*m_resourceSystem);
        auto result = m_scatteringCache->find(atmosphere, radius, getAtmosphereShellHeight(atmosphere));
        if (!result)
            return nullptr;
        texture = *result;
        if (!texture)
            props.texUsage |= TexUsage::ScatteringFallback;
        if (terrainView)
            props.texUsage |= TexUsage::TerrainScattering;
    }

    props.texUsage |= TexUsage::Scattering;
    // In a single-star system the second light is the brightest reflector.
    if (usesCalibratedPlanetshine() && props.nLights == 2)
        props.texUsage |= TexUsage::PlanetshineScattering;
    props.multipleScattering = texture != nullptr;
    props.dualScaleHeights = atmosphere.hasDistinctScaleHeights();
    return texture;
}

void Renderer::getViewport(int* x, int* y, int* w, int* h) const
{
    if (x != nullptr)
        *x = m_viewport[0];
    if (y != nullptr)
        *y = m_viewport[1];
    if (w != nullptr)
        *w = m_viewport[2];
    if (h != nullptr)
        *h = m_viewport[3];
}

void Renderer::getViewport(std::span<int, 4> viewport) const
{
    std::copy(std::begin(m_viewport), std::end(m_viewport), std::begin(viewport));
}

void Renderer::setViewport(int x, int y, int w, int h)
{
    m_viewport = {x, y, w, h};
    device().targets().setViewport(x, y, w, h);
}

void Renderer::setViewport(std::span<const int, 4> viewport)
{
    setViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
}

void Renderer::setScissor(int x, int y, int w, int h)
{
    m_pipelineState.setScissor(x, y, w, h);
}

void Renderer::removeScissor()
{
    m_pipelineState.removeScissor();
}

void Renderer::enableMSAA() noexcept
{
    m_pipelineState.setMultisample(true);
}
void Renderer::disableMSAA() noexcept
{
    m_pipelineState.setMultisample(false);
}

bool Renderer::isMSAAEnabled() const noexcept
{
    return m_pipelineState.multisample();
}

PixelFormat
Renderer::getPreferredCaptureFormat() const noexcept
{
    return device().requiresExplicitPasses() ? PixelFormat::RGBA : gpu::preferredCaptureFormat();
}

bool Renderer::captureFrame(int x, int y, int w, int h, PixelFormat format, std::byte* buffer) const
{
    if (device().requiresExplicitPasses())
        return m_captureTarget && format == PixelFormat::RGBA && device().readRGBA8(*m_captureTarget, x, y, w, h, buffer);
    return gpu::captureFrame(x, y, w, h, format, buffer, m_invertedReadback);
}

static void draw_rectangle_border(const Renderer &renderer,
                                  const celestia::Rect &rect,
                                  const Eigen::Matrix4f& p,
                                  const Eigen::Matrix4f& m)
{
    LineRenderer lr(renderer, rect.lw, LineRenderer::PrimType::LineLoop);
    lr.startUpdate();
    lr.addVertex(rect.x,          rect.y);
    lr.addVertex(rect.x + rect.w, rect.y);
    lr.addVertex(rect.x + rect.w, rect.y + rect.h);
    lr.addVertex(rect.x,          rect.y + rect.h);
    lr.render({&p, &m}, rect.colors[0], 4);
    lr.finish();
}

static void draw_rectangle_solid(const Renderer &renderer,
                                 const celestia::Rect &r,
                                 const Eigen::Matrix4f& p,
                                 const Eigen::Matrix4f& m,
                                 celestia::gpu::VertexObject &vo,
                                 const celestia::gpu::Buffer::SharedPtr &bo,
                                 bool &initialized)
{
    ShaderProperties shadprop;
    shadprop.lightModel = LightingModel::UnlitModel;
    if (r.hasColors)
        shadprop.texUsage |= TexUsage::VertexColors;
    if (r.tex != nullptr)
        shadprop.texUsage |= TexUsage::DiffuseTexture;

    auto *prog = renderer.getShaderManager().getShader(shadprop);
    if (prog == nullptr)
        return;

    struct RectVtx
    {
        float x, y, u, v; // NOSONAR
        uint8_t color[4]; // NOSONAR
    };

    std::array<RectVtx, 4> vertices = {
        RectVtx{ r.x,       r.y,       0.0f, 1.0f, {} },
        RectVtx{ r.x + r.w, r.y,       1.0f, 1.0f, {} },
        RectVtx{ r.x + r.w, r.y + r.h, 1.0f, 0.0f, {} },
        RectVtx{ r.x,       r.y + r.h, 0.0f, 0.0f, {} },
    };

    if (r.hasColors)
    {
        for (int i = 0; i < 4; i++)
            r.colors[i].get(vertices[i].color);
    }

    bo->setData(std::as_bytes(std::span{vertices}), gpu::Buffer::Usage::Stream);

    if (!initialized)
    {
        initialized = true;
        vo.setCount(4);
        vo.addVertexBuffer(
            bo,
            CelestiaGLProgram::VertexCoordAttributeIndex,
            2,
            gpu::VertexObject::DataType::Float,
            false,
            sizeof(RectVtx),
            offsetof(RectVtx, x));
        vo.addVertexBuffer(
            bo,
            CelestiaGLProgram::TextureCoord0AttributeIndex,
            2,
            gpu::VertexObject::DataType::Float,
            false,
            sizeof(RectVtx),
            offsetof(RectVtx, u));
        vo.addVertexBuffer(
            bo,
            CelestiaGLProgram::ColorAttributeIndex,
            4,
            gpu::VertexObject::DataType::UnsignedByte,
            true,
            sizeof(RectVtx),
            offsetof(RectVtx, color));
    }

    if (r.tex != nullptr)
        r.tex->bind();

    prog->use();
    prog->setMVPMatrices(p, m);

    gpu::ImmediatePass(renderer.device()).draw(vo);
}

void Renderer::drawRectangle(const celestia::Rect &r,
                             const Eigen::Matrix4f& p,
                             const Eigen::Matrix4f& m) const
{
    if (m_overlayRenderer)
    {
        const auto& sampler = dynamic_cast<ImageTexture*>(r.tex) ? m_anisotropicClampSampler : m_annotationText->sampler;
        m_overlayRenderer->draw(r, p, m, sampler.get());
    }
    else if (r.type == celestia::Rect::Type::BorderOnly)
    {
        draw_rectangle_border(*this, r, p, m);
    }
    else
    {
        draw_rectangle_solid(*this, r, p, m, *m_rectVO, m_rectBO, m_rectInitialized);
    }
}

void Renderer::setRenderRegion(int x, int y, int width, int height, bool withScissor)
{
    if (withScissor)
        setScissor(x, y, width, height);
    else
        removeScissor();

    setViewport(x, y, width, height);
    resize(width, height);
}

float Renderer::getAspectRatio() const
{
    return static_cast<float>(viewportWidth) / static_cast<float>(viewportHeight);
}

bool Renderer::getInfo(map<string, string>& info) const
{
    return gpu::getInfo(info);
}

FramebufferObject*
Renderer::getShadowFBO(int index) const
{
    return index == 0 ? m_shadowFBO.get() : nullptr;
}

void
Renderer::createShadowFBO()
{
    m_shadowFBO = device().createRenderTarget(m_shadowMapSize, m_shadowMapSize, FramebufferObject::Attachment::Depth);
    if (!m_shadowFBO || !m_shadowFBO->isValid())
    {
        GetLogger()->warn("Error creating shadow FBO.\n");
        m_shadowFBO = nullptr;
    }
}

void
Renderer::setShadowMapSize(unsigned size)
{
    size = std::min(size, static_cast<unsigned>(device().maxTextureSize()));
    if (size == m_shadowMapSize)
        return;
    m_shadowMapSize = size;
    m_meshShadows.clear();
    m_preparedMeshShadows = 0;
    if (m_meshResources)
        m_meshResources->shadowMaps.clear();
    m_terrainMeshShadows.reset();
    if (m_shadowMapSize == 0)
        m_shadowFBO = nullptr;
    else
        createShadowFBO();
}

float
Renderer::ellipsoidNearPlane(const RenderListEntry& ri, const Surface* terrain, const Atmosphere* atmosphere,
                             double now, float distance, float radius) const
{
    const float nearZ = distance - radius;
    const float target = radius * engine::TerrainNearFraction;
    if (nearZ >= target || (!terrain && ri.body->isSphere()))
        return nearZ;

    const Quaternionf orientation = ri.body->getGeometryOrientation() *
                                    ri.body->getEclipticToBodyFixed(now).cast<float>();
    const Vector3f& axes = ri.body->getSemiAxes();
    auto [gap, eyeRadius] = engine::terrainClearance(*m_textureManager, terrain, axes,
                                                     orientation * -ri.position, 2.0f * target);
    // Clouds and scattering share the body's depth partition. From inside,
    // allow for the chords of the tessellated shells.
    if (atmosphere && gap > 0.0f)
    {
        float bodyRadius = axes.maxCoeff();
        float pixWidth = bodyRadius / (std::max(target, distance - bodyRadius) * pixelSize);
        float inner = LODSphereMesh::innerRadius(pixWidth);
        auto limitToShell = [&](float height)
        {
            float outer = 1.0f + height / bodyRadius;
            float separation = std::max(eyeRadius - outer, outer * inner - eyeRadius);
            gap = std::min(gap, std::max(0.0f, separation) * axes.minCoeff());
        };
        if (util::is_set(renderFlags, RenderFlags::ShowCloudMaps) &&
            atmosphere->cloudTexture != util::TextureHandle::Invalid)
            limitToShell(atmosphere->cloudHeight);
        if (util::is_set(renderFlags, RenderFlags::ShowAtmospheres) && atmosphere->height > 0.0f)
        {
            if (atmosphere->mieScaleHeight > 0.0f)
                limitToShell(getAtmosphereShellHeight(*atmosphere));
            else
                // The legacy sky dome contracts toward the observer inside it.
                gap = std::min(gap, std::max(0.0f, distance - bodyRadius - atmosphere->height));
        }
    }
    // Keep half the clearance in reserve and meet the sphere bound continuously.
    return std::max(nearZ, std::min(gap * 0.5f, target));
}

void
Renderer::removeInvisibleItems(const math::InfiniteFrustum &frustum, double now)
{
    // Remove objects from the render list that lie completely outside the
    // view frustum.
    auto notCulled = renderList.begin();

    // Pull the near plane out if needed to keep the far/near ratio in range.
    auto clampNearForRatio = [](float &nearZ, float farZ)
    {
        if (farZ / nearZ > MaxFarNearRatio * 0.5f)
            nearZ = farZ / (MaxFarNearRatio * 0.5f);
    };

    const BodyFeaturesManager* bodyFeaturesManager = GetBodyFeaturesManager();
    for (auto &ri : renderList)
    {
        bool convex = true;
        float radius = 1.0f;
        float cullRadius = 1.0f;
        float cloudHeight = 0.0f;
        float ringOuterRadius = 0.0f;
        float ringInnerRadius = 0.0f;
        const Surface* terrain = nullptr;
        const Atmosphere* atmosphere = nullptr;

        switch (ri.renderableType)
        {
        case RenderListEntry::RenderableStar:
            radius = ri.star->getRadius();
            cullRadius = radius;
            break;

        case RenderListEntry::RenderableCometTail:
        case RenderListEntry::RenderableReferenceMark:
        case RenderListEntry::RenderableRingSystem:
        case RenderListEntry::RenderableRingSystemNear:
        case RenderListEntry::RenderableRingSystemFar:
        case RenderListEntry::RenderableModel:
            radius = ri.radius;
            cullRadius = radius;
            convex = false;
            break;

        case RenderListEntry::RenderableAtmosphere:
        {
            atmosphere = bodyFeaturesManager->getAtmosphere(ri.body);
            float shellHeight = atmosphere->mieScaleHeight > 0.0f
                ? getAtmosphereShellHeight(*atmosphere)
                : atmosphere->height;
            if (util::is_set(renderFlags, RenderFlags::ShowCloudMaps) &&
                atmosphere->cloudTexture != util::TextureHandle::Invalid)
                shellHeight = std::max(shellHeight, atmosphere->cloudHeight);
            // ri.radius may be the ring radius for transparent sorting only.
            radius = ri.body->getRadius() + shellHeight;
            cullRadius = radius;
            convex = false;
            break;
        }

        case RenderListEntry::RenderableBody:
            radius = std::max(ri.body->getRestBoundingRadius(), ri.radius);
            convex = ri.body->isEllipsoid();
            if (convex && util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrain))
                terrain = engine::terrainSurface(*ri.body, displayedSurface);
            if (terrain)
                radius += std::max(0.0f, terrain->heightMaxElevation);

            if (const RingSystem* rings = bodyFeaturesManager->getRings(ri.body);
                rings != nullptr && util::is_set(renderFlags, RenderFlags::ShowPlanetRings) &&
                ri.distance <= rings->innerRadius)
            {
                // Inside the rings: cull and far-clip to the ring extent, but
                // keep the near plane based on the planet so a nearby surface
                // isn't clipped.
                ringOuterRadius = rings->outerRadius;
                ringInnerRadius = rings->innerRadius;
            }

            cullRadius = radius;
            atmosphere = bodyFeaturesManager->getAtmosphere(ri.body);
            if (atmosphere != nullptr)
            {
                cloudHeight = max(atmosphere->cloudHeight,
                                  getAtmosphereShellHeight(*atmosphere));
                cullRadius += max(atmosphere->height, cloudHeight);
            }
            cullRadius = std::max(cullRadius, ringOuterRadius);
            break;

        default:
            break;
        }

        Vector3f center = getCameraOrientationf().toRotationMatrix() * ri.position;
        // Test the object's bounding sphere against the view frustum
        if (frustum.testSphere(center, cullRadius) != math::FrustumAspect::Outside)
        {
            if (ri.discSizeInPixels <= 1.0f)
            {
                // Sub-pixel objects are rendered as points in front of
                // the body. Set farZ = nearZ so depth partitioning assigns
                // them to the interval that contains the render position.
                ri.nearZ = center.z() + radius;
                ri.farZ  = ri.nearZ;
            }
            else
            {
                float d = center.norm();
                // An observer above an oblate planet can be inside its bounding
                // sphere. A near plane at the floor costs nearby meshes depth precision.
                float nearZ = convex && ri.renderableType == RenderListEntry::RenderableBody
                    ? ellipsoidNearPlane(ri, terrain, atmosphere, now, d, radius)
                    : d - radius;
                // Tighten loose catalog bounds along the view axis, not radially:
                // the sphere can straddle the eye plane even when its center is distant.
                if (ri.renderableType == RenderListEntry::RenderableBody && !convex &&
                    !atmosphere && ringOuterRadius == 0.0f)
                {
                    auto* geometry = m_geometryManager->find(ri.body->getGeometry());
                    if (geometry && geometry->hasStaticBoundingRadius())
                        nearZ = std::max(nearZ, -center.z() - bodyPoseRadius(*ri.body, *geometry, now));
                }
                float maxSpan = std::hypot(static_cast<float>(viewportWidth), static_cast<float>(viewportHeight));
                float nearZcoeff = std::cos(math::degToRad(fov / 2.0f)) * (static_cast<float>(viewportHeight) / maxSpan);
                nearZ = -nearZ * nearZcoeff;

                // Floor the near plane: tight 2-ULP for convex bodies, looser
                // radius/2000 for non-convex ones whose bounding sphere is
                // conservative and may approach the camera even when the
                // geometry doesn't.
                float bodyMinNearZ;
                if (convex)
                {
                    float ulp = std::nextafter(radius, radius * 2.0f) - radius;
                    bodyMinNearZ = std::max(MinNearPlaneDistance, ulp * 2.0f);
                }
                else
                {
                    // A distant pose in the clip should not push the near plane past this pose.
                    float nearRadius = radius;
                    if (ri.renderableType == RenderListEntry::RenderableBody)
                        nearRadius = ri.body->getRestBoundingRadius();
                    else if (ri.renderableType == RenderListEntry::RenderableModel)
                    {
                        if (auto* model = getDynamicModel(ri.modelId); model && model->playback)
                            nearRadius = std::min(radius, model->radius);
                    }
                    bodyMinNearZ = std::max(MinNearPlaneDistance, nearRadius / 2000.0f);
                }
                ri.nearZ = std::min(nearZ, -bodyMinNearZ);

                // Pull the near plane in to the nearest possible ring point so
                // rings near the inner edge aren't clipped.
                if (ringInnerRadius > 0.0f)
                {
                    float ringClearance = std::max(ringInnerRadius - d, MinNearPlaneDistance);
                    float ringNearZ = std::max(MinNearPlaneDistance, ringClearance * nearZcoeff);
                    ri.nearZ = std::max(ri.nearZ, -ringNearZ);
                }

                if (!convex)
                {
                    ri.farZ = center.z() - std::max(radius, ringOuterRadius);
                    clampNearForRatio(ri.nearZ, ri.farZ);
                }
                else
                {
                    // Account for ellipsoidal objects
                    float eradius = radius;
                    if (!terrain && ri.renderableType == RenderListEntry::RenderableBody)
                    {
                        float minSemiAxis = ri.body->getSemiAxes().minCoeff();
                        eradius *= minSemiAxis / radius;
                    }

                    // With an atmosphere, the shell wraps the camera and extends
                    // far past the planet horizon; use the back of the cloud-
                    // extended bounding sphere. Without one, the horizon tangent
                    // is tight and continuous in d.
                    if (terrain)
                    {
                        ri.farZ = center.z() - cullRadius;
                    }
                    else if (cloudHeight > 0.0f)
                    {
                        float cloudLayerRadius = eradius + cloudHeight;
                        ri.farZ = center.z() - cloudLayerRadius
                                             - std::sqrt(math::square(cloudLayerRadius)
                                             - math::square(eradius));
                    }
                    else
                    {
                        float horizon = d > eradius
                                          ? std::sqrt(math::square(d) - math::square(eradius)) * 1.1f
                                          : MinNearPlaneDistance;
                        ri.farZ = -horizon;
                    }

                    // Extend the far plane to the back of the rings.
                    if (ringOuterRadius > 0.0f)
                    {
                        ri.farZ = std::min(ri.farZ, center.z() - ringOuterRadius);
                        clampNearForRatio(ri.nearZ, ri.farZ);
                    }
                }
                // At or below the surface, the horizon can fall inside the
                // near-plane floor. Keep resolved geometry's interval ordered.
                if (ri.farZ >= ri.nearZ)
                    ri.farZ = ri.nearZ * 1.01f;
            }

            *notCulled = ri;
            notCulled++;
        }
    }

    renderList.resize(notCulled - renderList.begin());

    // The calls to buildRenderLists/renderStars filled renderList
    // with visible bodies.  Sort it front to back, then
    // render each entry in reverse order (TODO: convenient, but not
    // ideal for performance; should render opaque objects front to
    // back, then translucent objects back to front. However, the
    // amount of overdraw in Celestia is typically low.)
    std::sort(renderList.begin(), renderList.end(),
              [](const RenderListEntry& a, const RenderListEntry& b)
              {
                  // Operation is reversed because -z axis points into the screen
                  if (float ka = a.centerZ - a.radius, kb = b.centerZ - b.radius; ka != kb)
                      return ka > kb;
                  return a.renderOrder < b.renderOrder;
              });
}

bool
Renderer::selectionToAnnotation(const Selection &sel,
                                const Observer &observer,
                                const math::InfiniteFrustum &xfrustum,
                                double jd)
{
    Vector3d offset = sel.getPosition(jd).offsetFromKm(observer.getPosition());

    static celestia::engine::MarkerRepresentation cursorRep(celestia::engine::MarkerSymbol::Crosshair);
    if (xfrustum.testSphere(offset, sel.radius()) == math::FrustumAspect::Outside)
        return false;

    double distance = offset.norm();
    float symbolSize = (float)(sel.radius() / distance) / pixelSize;

    // Modify the marker position so that it is always in front of the marked object.
    double boundingRadius = sel.body() != nullptr ? sel.body()->getRestBoundingRadius() : sel.radius();
    offset *= (1.0 - boundingRadius * 1.01 / distance);

    // The selection cursor is only partially visible when the selected object is obscured. To implement
    // this behavior we'll draw two markers at the same position: one that's always visible, and another one
    // that's depth sorted. When the selection is occluded, only the foreground marker is visible. Otherwise,
    // both markers are drawn and cursor appears much brighter as a result.
    if (distance < astro::lightYearsToKilometers(1.0))
    {
        addSortedAnnotation(&cursorRep, "", colors.SelectionCursor,
                            offset.cast<float>(),
                            LabelHorizontalAlignment::Start, LabelVerticalAlignment::Top, symbolSize);
    }
    else
    {
        addBackgroundAnnotation(&cursorRep, "", colors.SelectionCursor,
                                offset.cast<float>(),
                                LabelHorizontalAlignment::Start, LabelVerticalAlignment::Top, symbolSize);
    }

    Color occludedCursorColor(colors.SelectionCursor.red(),
                              colors.SelectionCursor.green() + 0.3f,
                              colors.SelectionCursor.blue(),
                              0.4f);
    addForegroundAnnotation(&cursorRep, "", occludedCursorColor,
                            offset.cast<float>(),
                            LabelHorizontalAlignment::Start, LabelVerticalAlignment::Top, symbolSize);
    return true;
}

void
Renderer::adjustMagnitudeInsideAtmosphere(float &faintestMag,
                                          float &saturationMag,
                                          double now)
{
    const BodyFeaturesManager* bodyFeaturesManager = GetBodyFeaturesManager();
    for (const auto& ri : renderList)
    {
        if (ri.renderableType != RenderListEntry::RenderableBody)
            continue;

        // Compute the density of the atmosphere, and from that
        // the amount light scattering.  It's complicated by the
        // possibility that the planet is oblate and a simple distance
        // to sphere calculation will not suffice.
        const Atmosphere* atmosphere = bodyFeaturesManager->getAtmosphere(ri.body);
        if (atmosphere == nullptr || atmosphere->height <= 0.0f)
            continue;

        float radius = ri.body->getRadius();
        Vector3f semiAxes = ri.body->getSemiAxes() / radius;

        Vector3f recipSemiAxes = semiAxes.cwiseInverse();
        Vector3f eyeVec = ri.position / radius;

        // Compute the orientation of the planet before axial rotation
        Quaternionf q = ri.body->getEclipticToEquatorial(now).cast<float>();
        eyeVec = q * eyeVec;

        // ellipDist is not the true distance from the surface unless
        // the planet is spherical.  The quantity that we do compute
        // is the distance to the surface along a line from the eye
        // position to the center of the ellipsoid.
        float ellipDist = eyeVec.cwiseProduct(recipSemiAxes).norm() - 1.0f;
        if (ellipDist >= atmosphere->height / radius)
            continue;

        if (atmosphere->multipleScattering)
        {
            // Match the shell's normalized axes without requesting a second texture.
            const Vector3f axes = ri.body->getSemiAxes() * (1.0f / radius);
            const float shellRadius = (radius * axes).maxCoeff();
            if (!engine::ScatteringCache::validShell(shellRadius, getAtmosphereShellHeight(*atmosphere)))
                continue;
        }

        float density = std::min(1.0f, 1.0f - ellipDist / (atmosphere->height / radius));

        Vector3f sunDir = ri.sun.normalized();
        Vector3f normal = -ri.position.normalized();
        float illumination = std::clamp(sunDir.dot(normal) + 0.2f, 0.0f, 1.0f);

        float lightness = illumination * density;
        faintestMag = faintestMag - 15.0f * lightness;
        saturationMag = saturationMag - 15.0f * lightness;
    }
}

void
Renderer::buildNearSystemsLists(const Universe &universe,
                                const Observer &observer,
                                const math::InfiniteFrustum &xfrustum,
                                double now)
{
    UniversalCoord observerPos = observer.getPosition();
    Eigen::Quaterniond observerOrient = getCameraOrientation();

    universe.getNearStars(observerPos, SolarSystemMaxDistance, nearStars);

    collectTerrainParents = m_shadowFBO && showTerrainMesh() &&
        util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrain) &&
        util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrainShadows) &&
        std::ranges::any_of(dynamicModels, [](const auto& entry)
        {
            const auto& model = entry.second;
            return model.visible && model.geometry != engine::GeometryHandle::Invalid &&
                   model.geometry != engine::GeometryHandle::Empty;
        });

    // Set up direct light sources (i.e. just stars at the moment)
    // Skip if only star orbits to be shown
    if (util::is_set(renderFlags, RenderFlags::ShowSolarSystemObjects))
        setupLightSources(nearStars,
                          observerPos,
                          now,
                          lightSourceList,
                          tintSaturation,
                          &starColors);

    // Traverse the frame trees of each nearby solar system and
    // build the list of objects to be rendered.
    for (const auto sun : nearStars)
    {
        addStarOrbitToRenderList(*sun, observer, now);
        // Skip if only star orbits to be shown
        if (!util::is_set(renderFlags, RenderFlags::ShowSolarSystemObjects))
            continue;

        const SolarSystem* solarSystem = universe.getSolarSystem(sun);
        if (solarSystem == nullptr)
            continue;

        FrameTree* solarSysTree = solarSystem->getFrameTree();
        if (solarSysTree == nullptr)
            continue;

        solarSysTree->recomputeBoundingSphere(*m_geometryManager->geometryManager());
        solarSysTree->markUpdated();

        // Compute the position of the observer in astrocentric coordinates
        Vector3d astrocentricObserverPos = astrocentricPosition(observerPos, *sun, now);

        // Build render lists for bodies and orbits paths
        buildRenderLists(astrocentricObserverPos, xfrustum,
                         observerOrient.conjugate() * -Vector3d::UnitZ(),
                         Vector3d::Zero(), solarSysTree, observer, now);
        if (util::is_set(renderFlags, RenderFlags::ShowOrbits))
        {
            buildOrbitLists(astrocentricObserverPos, observerOrient,
                            xfrustum, solarSysTree, now);
        }
    }

    if (util::is_set(labelMode, RenderLabels::BodyLabelMask))
        buildLabelLists(xfrustum, now);
}

int
Renderer::buildDepthPartitions()
{
    std::optional<float> nearestAnnotationZ;
    for (const auto& orbit : orbitPathList)
    {
        float nearZ = min(-MinNearPlaneDistance, orbit.centerZ + orbit.radius);
        nearestAnnotationZ = max(nearestAnnotationZ.value_or(nearZ), nearZ);
    }
    if (!depthSortedAnnotations.empty())
    {
        // Keep markers off the near clip plane.
        float nearZ = -depthSortedAnnotations.back().position.z() * 0.999f;
        nearestAnnotationZ = max(nearestAnnotationZ.value_or(nearZ), nearZ);
    }

    std::optional<float> farthestOrbitZ;
    if (!orbitPathList.empty())
        farthestOrbitZ = orbitPathList.back().centerZ - orbitPathList.back().radius;

    engine::detail::buildDepthPartitions(
        renderList, nearestAnnotationZ, farthestOrbitZ, depthSortedEntries, depthPartitions);
    return static_cast<int>(depthPartitions.size());
}

void
Renderer::renderSolarSystemObjects(const Observer &observer,
                                   int nIntervals,
                                   double now)
{
    m_starPipelineOwner->depthTest = true;

    // Render everything that wasn't culled.
    const bool reversed = device().reversedDepth();
    auto intervalEntries = engine::detail::partitionRenderList(renderList, depthPartitions, depthPartitionEntries);
    std::vector<const RenderListEntry*> deferredMeshes;
    for (int interval = 0; interval < nIntervals; interval++)
    {
        currentIntervalIndex = interval;
        beginObjectAnnotations();

        const float nearPlaneDistance = -depthPartitions[interval].nearZ;
        const float farPlaneDistance = -depthPartitions[interval].farZ;

        const auto [minDepth, maxDepth] = engine::detail::partitionDepthRange(depthPartitions, interval, reversed);
        if (m_starPipelineOwner->pass)
            m_starPipelineOwner->pass->setDepthRange(minDepth, maxDepth);
        else
            device().targets().setDepthRange(minDepth, maxDepth);

        // Set up a perspective projection using the current interval's near and
        // far clip planes.
        Matrix4f proj;
        buildProjectionMatrix(proj, nearPlaneDistance, farPlaneDistance, observer.getZoom());
        Matrices m = { &proj, &m_modelMatrix };

        setCurrentProjectionMatrix(proj);

        // The depth sort is complete. Reuse its scratch space to retain marks in draw order.
        auto& deferredMarks = depthSortedEntries;
        deferredMarks.clear();
        auto renderOrDefer = [&](const RenderListEntry* entry)
        {
            if (exposureMode == ExposureMode::Auto && entry->renderableType == RenderListEntry::RenderableReferenceMark)
                deferredMarks.push_back(entry);
            else
                renderItem(*entry, observer, nearPlaneDistance, farPlaneDistance, m);
        };

        // Render just the opaque objects in the first pass
        for (const auto* entry : intervalEntries[interval])
        {
            // Treat objects that are smaller than one pixel as transparent and
            // render them in the second pass.
            if (!entry->isOpaque || entry->discSizeInPixels <= 1.0f)
                continue;
            // A survey can enclose its parent. Only the parent draw knows
            // whether below-datum terrain actually displaced the horizon.
            if (util::is_set(additionalRenderFlags, AdditionalRenderFlags::ShowTerrain) &&
                util::is_set(renderFlags, RenderFlags::ShowAtmospheres) &&
                deferForTerrain(*entry, observer))
            {
                deferredMeshes.push_back(entry);
                continue;
            }
            renderOrDefer(entry);
        }
        for (const auto* entry : deferredMeshes)
            renderOrDefer(entry);
        deferredMeshes.clear();

        // Render orbit paths
        if (!orbitPathList.empty())
        {
            math::Frustum intervalFrustum = projectionMode->getFrustum(nearPlaneDistance, farPlaneDistance, observer.getZoom());

            withCurrentPass(*this, m_starPipelineOwner->pass, [&](auto& pass)
            {
                curvePlotVertexBuffer->begin(pass, m_starPipelineOwner->pass ? interval : 0);
                for (const auto& orbit : orbitPathList)
                {
                    float nearZ = -orbit.centerZ - orbit.radius;
                    float farZ = -orbit.centerZ + orbit.radius;
                    if (nearZ < farPlaneDistance && farZ > nearPlaneDistance)
                    {
                        renderOrbit(orbit, now, getCameraOrientation(), intervalFrustum,
                                    nearPlaneDistance, farPlaneDistance);
                    }
                }
#ifdef STIPPLED_LINES
                if (!m_starPipelineOwner->pass)
                    gpu::setLineStipple(true);
#endif
                curvePlotVertexBuffer->flush(pass);
#ifdef STIPPLED_LINES
                if (!m_starPipelineOwner->pass)
                    gpu::setLineStipple(false);
#endif
            });
        }

        // Render transparent objects in their original back-to-front order.
        const auto& entries = intervalEntries[interval];
        for (std::size_t i = 0; i < entries.size(); ++i)
        {
            const auto* entry = entries[i];
            // Only split the ring when another draw separates its two halves.
            if (entry->renderableType == RenderListEntry::RenderableRingSystemFar &&
                i + 1 < entries.size())
            {
                const auto* next = entries[i + 1];
                if (next->renderableType == RenderListEntry::RenderableRingSystemNear && next->body == entry->body)
                {
                    renderRingSystem(*entry, observer, nearPlaneDistance, farPlaneDistance, m,
                                     celestia::render::RingRenderHalf::Both);
                    ++i;
                    continue;
                }
            }
            if (!entry->isOpaque || entry->discSizeInPixels <= 1.0f)
                renderOrDefer(entry);
        }

        // Drain points and glows added by
        // renderObjectAsPoint during renderItem above.  Uses the current
        // per-interval (km-scale) projection so Sol-at-1AU stays inside
        // the depth range.
        if (starStyle == StarStyle::PointSpreadFunction)
        {
            psfPointBuffer->finish();
            psfGlowBuffer->finish();
            m_psfGlowLargeRenderer->finish();
        }
        else
        {
            glareVertexBuffer->finish();
            pointStarVertexBuffer->finish();
            m_legacyLargeStarRenderer->finish();
            m_legacyLargeGlareRenderer->finish();
        }

        // Draw marks after scene light so their depth cannot hide it from the meter.
        // Keep the same draw order between measurements.
        if (!deferredMarks.empty())
        {
            const bool maskMeter = m_meteringScene || device().requiresExplicitPasses();
            if (maskMeter)
                device().targets().setMeterWrites(false);
            for (const auto* entry : deferredMarks)
                renderItem(*entry, observer, nearPlaneDistance, farPlaneDistance, m);
            if (maskMeter)
                device().targets().setMeterWrites(true);
        }

        endObjectAnnotations();
    }

    m_starPipelineOwner->depthTest = false;

    // reset the depth range
    if (m_starPipelineOwner->pass)
        m_starPipelineOwner->pass->setDepthRange(0.0f, 1.0f);
    else
        device().targets().setDepthRange(0.0f, 1.0f);
    setDefaultProjectionMatrix();
}

void
Renderer::setPipelineState(const Renderer::PipelineState &ps) noexcept
{
    m_pipelineState.apply(ps, transparentBackground);
}

void
Renderer::bindPipeline(const CelestiaGLProgram& program, const gpu::VertexObject& vertices,
                       const FramebufferObject& target, const PipelineState& state)
{
    program.bindPipeline(m_pipelineState, vertices, target, state, transparentBackground);
}

void Renderer::buildProjectionMatrix(Eigen::Matrix4f &mat, float nearZ, float farZ, float zoom) const
{
    mat = projectionMode->getProjectionMatrix(nearZ, farZ, zoom);
    if (device().reversedDepth() && farZ > nearZ)
    {
        const engine::detail::ReversedPerspective depth(nearZ, farZ);
        mat(2, 2) = depth.scale;
        mat(2, 3) = depth.offset;
    }
}

Renderer::DynamicModelId
Renderer::addDynamicModel(const DynamicModel& model)
{
    DynamicModelId id = nextDynamicModelId++;
    dynamicModels.emplace(id, model);
    return id;
}

bool
Renderer::removeDynamicModel(DynamicModelId id)
{
    return dynamicModels.erase(id) > 0;
}

void
Renderer::clearDynamicModels()
{
    dynamicModels.clear();
}

Renderer::DynamicModel*
Renderer::getDynamicModel(DynamicModelId id)
{
    auto it = dynamicModels.find(id);
    return it != dynamicModels.end() ? &it->second : nullptr;
}

const Renderer::DynamicModel*
Renderer::getDynamicModel(DynamicModelId id) const
{
    auto it = dynamicModels.find(id);
    return it != dynamicModels.end() ? &it->second : nullptr;
}

double
Renderer::DynamicModel::Playback::time(double seconds) const
{
    double elapsed = seconds - epoch;
    if (scheduled)
        elapsed = std::max(0.0, elapsed);
    double position = offset.value_or(rate < 0.0 ? duration.value_or(0.0) : 0.0);
    if (!paused)
        position += elapsed * rate;
    if (!duration)
        return position;
    if (!loop || *duration == 0.0 || !std::isfinite(position))
        return std::clamp(position, 0.0, *duration);
    if (position == *duration && (paused || elapsed == 0.0))
        return position;
    position = std::fmod(position, *duration);
    return position < 0.0 ? position + *duration : position;
}

bool
Renderer::DynamicModel::Playback::resolve(engine::GeometryManager& manager, engine::GeometryHandle handle)
{
    if (!duration)
    {
        if (const auto* geometry = manager.find(handle))
            setDuration(geometry->animationDuration());
        else if (!manager.isLoading(handle))
        {
            pending.clear();
            return false;
        }
    }
    return true;
}

void
Renderer::DynamicModel::Playback::setDuration(double length)
{
    duration = length;
    for (const auto& entry : pending)
        change(entry.control, entry.seconds, entry.value);
    pending.clear();
}

void
Renderer::DynamicModel::Playback::change(Control control, double seconds, double value)
{
    // Reverse starts and loop boundaries depend on the asynchronously decoded duration.
    if (!duration)
    {
        if (control == Control::Seek && !pending.empty() && pending.back().control == control)
            pending.pop_back();
        pending.push_back({ control, seconds, value });
        return;
    }
    if (control == Control::Seek)
    {
        scheduled = false;
        epoch = seconds;
        offset = loop && *duration > 0.0 && value > *duration ? std::fmod(value, *duration) : std::clamp(value, 0.0, *duration);
        return;
    }
    if ((control == Control::Pause && paused == (value != 0.0)) ||
        (control == Control::Loop && loop == (value != 0.0)) ||
        (control == Control::Rate && rate == value))
        return;
    if (!scheduled || seconds >= epoch)
    {
        offset = time(seconds);
        scheduled = false;
        epoch = seconds;
    }
    else if (control == Control::Pause)
        offset = time(seconds);
    switch (control)
    {
    case Control::Pause: paused = value != 0.0; break;
    case Control::Rate: rate = value; break;
    case Control::Loop: loop = value != 0.0; break;
    case Control::Seek: break;
    }
}

const Body*
Renderer::terrainParent(const Vector3d& position, float boundingRadius) const
{
    const Body* parent = nullptr;
    const double reach = engine::TerrainMeshShadows::MaxMeshDistance + boundingRadius;
    double closest = std::numeric_limits<double>::max();
    for (const auto& candidate : terrainParents)
    {
        const auto* surface = candidate.surface;
        const Vector3d offset = position - candidate.position;
        const double distance = offset.norm();
        if (distance == 0.0)
            continue;
        // Height maps displace radially from the oriented ellipsoid.
        const Vector3d local = candidate.rotation * offset;
        const auto axes = candidate.body->getSemiAxes().cast<double>();
        const Vector3d scaled = local.cwiseQuotient(axes);
        const double radius = scaled.norm();
        // Radial altitude can overestimate clearance on an oblate body.
        // Its tangent plane bounds the distance from outside the ellipsoid.
        const double clearance = radius > 1.0
            ? (radius - 1.0) * radius / scaled.cwiseQuotient(axes).norm() - std::max(0.0f, surface->heightMaxElevation)
            : (1.0 - radius) * axes.minCoeff() + std::min(0.0f, surface->heightMinElevation);
        if (clearance > reach)
            continue;
        const double altitude = distance - distance / radius;
        const double gap = std::max({0.0, altitude - surface->heightMaxElevation, surface->heightMinElevation - altitude});
        if (gap < closest)
        {
            closest = gap;
            parent = candidate.body;
        }
    }
    return parent;
}

void
Renderer::addDynamicModelsToRenderList(const Universe& universe,
                                       const Observer& observer,
                                       const math::InfiniteFrustum& frustum,
                                       double now)
{
    terrainModels.clear();
    if (dynamicModels.empty() || m_geometryManager == nullptr)
        return;

    UniversalCoord observerPos = observer.getPosition();
    Vector3f viewMatZ = getCameraOrientationf().toRotationMatrix().row(2);
    bool addedDynamicModel = false;
    for (auto& [id, model] : dynamicModels)
    {
        if (!model.visible ||
            model.geometry == engine::GeometryHandle::Invalid ||
            model.geometry == engine::GeometryHandle::Empty)
        {
            continue;
        }

        RenderGeometry* geometry = m_geometryManager->find(model.geometry);
        if (geometry == nullptr)
            continue;
        if (model.playback && !model.playback->duration)
            model.playback->setDuration(geometry->animationDuration());

        Vector3d posD = model.position.offsetFromKm(observerPos);
        double distance = posD.norm();
        if (!std::isfinite(distance))
            continue;

        float radius = std::max(model.radius, 1e-6f);
        double seconds = astro::daysToSecs(now - astro::J2000);
        const double meshTime = model.playback ? model.playback->time(seconds) : seconds;
        float boundingRadius = radius * std::max(geometry->poseRadius(meshTime), 1e-6f);
        if (!std::isfinite(boundingRadius))
            continue;
        float discSizeInPixels = distance > 0.0
            ? static_cast<float>(boundingRadius / (distance * pixelSize))
            : std::numeric_limits<float>::infinity();
        if (!terrainParents.empty() && distance <= engine::TerrainMeshShadows::MaxMeshDistance + boundingRadius)
        {
            const auto roles = geometry->shadowRoles(meshTime);
            // Snapshot the pose: another instance can sample the same geometry at a different time.
            const auto* box = geometry->shadowBounds(meshTime);
            Vector3d center = posD;
            float shadowRadius = boundingRadius;
            if (box)
            {
                center += model.orientation.conjugate() * (box->center().cast<double>() * radius);
                shadowRadius = 0.5f * box->diagonal().norm() * radius;
            }
            const bool inView = discSizeInPixels > 1.0f &&
                frustum.testSphere(center, static_cast<double>(shadowRadius)) != math::FrustumAspect::Outside;
            const bool receives = inView && roles.receives;
            if ((roles.casts || receives) && center.squaredNorm() <= math::square(engine::TerrainMeshShadows::MaxMeshDistance))
            {
                if (const Body* parent = terrainParent(center, shadowRadius))
                    terrainModels.push_back({ id, parent, box ? *box : Eigen::AlignedBox3f{}, shadowRadius,
                                              meshTime, roles.casts, receives, inView });
            }
        }
        if (discSizeInPixels <= 1.0f)
            continue;

        RenderListEntry rle;
        rle.renderableType = RenderListEntry::RenderableModel;
        rle.modelId = id;
        rle.position = posD.cast<float>();
        rle.distance = distance;
        rle.radius = boundingRadius;
        rle.centerZ = rle.position.dot(viewMatZ);
        if (!rle.position.allFinite() || !std::isfinite(rle.centerZ))
            continue;
        rle.discSizeInPixels = discSizeInPixels;
        rle.isOpaque = geometry->isOpaque();
        renderList.push_back(rle);
        addedDynamicModel = true;
    }

    std::ranges::sort(terrainModels, {}, &TerrainModel::id);
    if (addedDynamicModel && lightSourceList.empty() &&
        !util::is_set(renderFlags, RenderFlags::ShowSolarSystemObjects))
    {
        if (nearStars.empty())
            universe.getNearStars(observerPos, SolarSystemMaxDistance, nearStars);
        setupLightSources(nearStars,
                          observerPos,
                          now,
                          lightSourceList,
                          tintSaturation,
                          &starColors);
    }
}

void
Renderer::collectModelCasters(const Observer& observer)
{
    if (systemBodies.empty())
        return;
    const double now = observer.getTime();
    UniversalCoord observerPos = observer.getPosition();
    bool showEclipse = util::is_set(renderFlags, RenderFlags::ShowEclipseShadows);
    bool showAtmospheres = util::is_set(renderFlags, RenderFlags::ShowAtmospheres);
    const BodyFeaturesManager* bodyFeaturesManager = GetBodyFeaturesManager();

    auto collectCasters = [&](auto&& self, const Body* body, const Vector3d* position) -> void
    {
        if (isEclipseCaster(*body, *this))
        {
            const auto* atmosphere = showAtmospheres ? bodyFeaturesManager->getAtmosphere(body) : nullptr;
            const bool rings = showRingShadows(renderFlags) && bodyFeaturesManager->getRings(body);
            if (showEclipse || atmosphere || rings)
            {
                const Vector3d center = position ? *position : body->getPosition(now).offsetFromKm(observerPos);
                if (atmosphere)
                {
                    const auto extinction = atmosphere->modelExtinction();
                    if (extinction.hasValidScatteringParameters())
                    {
                        const float shell = getAtmosphereShellHeight(extinction);
                        const double outer = static_cast<double>(body->getRadius()) + shell;
                        double minimum = std::numeric_limits<double>::infinity();
                        for (const auto& sun : lightSourceList)
                            minimum = std::min(minimum, engine::minimumBeamDistance(center, outer, sun.position, sun.radius));
                        modelCasters.atmospheres.push_back({
                            modelCasters.bodies.size(), math::square(minimum),
                            { extinction, body->getRadius(), shell },
                            body->getGeometryOrientation().cast<double>() * body->getEclipticToBodyFixed(now),
                            body->getSemiAxes().cast<double>()
                        });
                    }
                }
                const double minor = body->getSemiAxes().minCoeff();
                const double stretch = minor > 0.0 ? body->getRadius() / minor : 1.0;
                const bool extended = rings || (atmosphere && atmosphere->refractivity > 0.0f);
                modelCasters.bodies.push_back({ { body, center }, stretch, extended });
            }
        }
        const auto* tree = body->getFrameTree();
        if (!tree || !util::is_set(tree->childClassMask(), bodyVisibilityMask |
                                   BodyClassification::Component | BodyClassification::SurfaceFeature))
            return;
        for (unsigned int i = 0, nPhases = tree->childCount(); i < nPhases; ++i)
        {
            const auto& phase = tree->getChild(i);
            if (phase->includes(now))
                self(self, phase->body(), nullptr);
        }
    };

    for (const auto& root : systemBodies)
        collectCasters(collectCasters, root.body, &root.position);
    systemBodies.clear();

    // Each level scans and partitions the casters. Count visible receivers
    // once, not their individual lights, point sprites or depth passes.
    if (showEclipse && modelCasters.bodies.size() >= CatalogCasters::IndexThreshold)
    {
        int remaining = 2 * std::bit_width(modelCasters.bodies.size());
        for (const auto& item : renderList)
        {
            if (item.renderableType == RenderListEntry::RenderableModel ||
                (item.renderableType == RenderListEntry::RenderableBody && !item.body->isEllipsoid()))
            {
                if (--remaining == 0)
                {
                    modelCasters.index();
                    break;
                }
            }
        }
    }
}

void
Renderer::CatalogCasters::AtmosphericCaster::attenuate(const Body& body, const Vector3d& relative,
                                                       float boundingRadius, bool showEclipse,
                                                       LightingState& lights) const
{
    // For extended receivers, approximate the fraction covered by a
    // scale height instead of dropping extinction at the size threshold.
    const float scale = std::max(medium.gasHeight, medium.mieHeight);
    const float weight = boundingRadius > scale ? scale / boundingRadius : 1.0f;
    const double outer2 = math::square(static_cast<double>(medium.radius) + medium.height);
    for (unsigned i = 0; i < lights.nLights; ++i)
    {
        auto& light = lights.lights[i];
        if (!light.castsShadows)
            continue;
        if (i == 0 && lights.atmosphereParent == &body &&
            GetBodyFeaturesManager()->getAtmosphere(&body)->multipleScattering)
            continue;
        if (relative.squaredNorm() >= outer2)
        {
            const double projection = -relative.dot(light.position);
            const double spread = relative.norm() * light.apparentSize;
            if (projection <= -spread * light.position.norm() || projection >= light.position.squaredNorm())
                continue;
            const double reach = medium.radius + medium.height + spread;
            if (relative.cross(light.position).squaredNorm() >= reach * reach * light.position.squaredNorm())
                continue;
        }
        // Until a finite-disk profile is published, the geometric eclipse
        // shader only accounts for the portion hidden by the solid body.
        if (showEclipse && lights.shadows[i])
        {
            const auto& shadows = *lights.shadows[i];
            const auto count = std::min<std::size_t>(shadows.size(), MaxShaderEclipseShadows);
            const auto end = shadows.begin() + count;
            const auto shadow = std::find_if(shadows.begin(), end, [&](const EclipseShadow& s)
                { return s.caster == &body; });
            if (shadow != end && shadow->profile)
                continue;
        }
        const Vector3d scaled = (rotation * relative).cwiseQuotient(axes);
        const Vector3d ray = (rotation * light.position).cwiseQuotient(axes);
        const double altitude = (scaled.norm() - 1.0) * medium.radius;
        const double mu = scaled.normalized().dot(ray.normalized());
        double angularRadius = light.apparentSize;
        if (!body.isSphere())
            angularRadius *= EclipseShadow::projectedAngularScale(axes, scaled, ray, light.apparentSize);
        auto transmission = engine::solarBeamTransmission(medium, altitude, mu, angularRadius, showEclipse);
        if ((transmission == 1.0f).all())
            continue;
        transmission += (1.0f - weight) * (1.0f - transmission);
        // Like eclipse visibility, transmission must not reorder shadow slots.
        if (i == 0 && lights.atmosphereParent == &body)
            lights.parentTransmission = transmission.matrix();
        else
            light.atmosphericTint.array() *= transmission;
    }
}

void
Renderer::applyModelLighting(const Vector3d& receiver, ModelRadii radii,
                             double now, LightingState& lights, ModelLighting mode)
{
    // Reserve the solid horizon before the limited external eclipse rows.
    if (const auto* parent = lights.atmosphereParent)
    {
        for (unsigned int i = 0; i < lights.nLights; ++i)
        {
            if (lights.lights[i].castsShadows)
                testEclipse(lights.atmosphereOffset, radii.body, radii.pose, *parent, Vector3d::Zero(), lights, i, now, mode);
        }
    }

    const bool showEclipse = util::is_set(renderFlags, RenderFlags::ShowEclipseShadows);
    if (mode != ModelLighting::TerrainMesh && (showEclipse || (mode == ModelLighting::Mesh && showRingShadows(renderFlags))))
        setupModelEclipses(receiver, radii.body, radii.shadow, lights, now, mode);

    const double distanceSquared = receiver.squaredNorm();
    for (const auto& atmosphere : modelCasters.atmospheres)
    {
        if (distanceSquared < atmosphere.minimumDistanceSquared)
            continue;
        const auto& caster = modelCasters.bodies[atmosphere.caster];
        if (mode == ModelLighting::TerrainMesh && caster.body != lights.atmosphereParent)
            continue;
        atmosphere.attenuate(*caster.body, receiver - caster.position, radii.pose,
                             showEclipse || caster.body == lights.atmosphereParent, lights);
    }
}

Vector3f
Renderer::catalogPointTint(const Body& body, const Vector3d& receiver, float poseRadius,
                           double now, const Surface& surface, ModelLighting mode)
{
    // Match the point photometry: sum reflected light in calibrated modes,
    // or use the brightest source in legacy mode.
    LightingState lights;
    lights.nLights = 1;
    LightingState::EclipseShadowVector shadows;
    lights.shadows[0] = &shadows;
    auto& light = lights.lights[0];
    light.castsShadows = true;
    Vector3f filtered = Vector3f::Zero();
    float total = 0.0f;
    for (const auto& source : lightSourceList)
    {
        light.position = source.position - receiver;
        light.apparentSize = static_cast<float>(source.radius / light.position.norm());
        light.atmosphericTint.setOnes();
        shadows.clear();
        applyModelLighting(receiver, { body.getRadius(), poseRadius, poseRadius }, now, lights, mode);
        // Sprites have no fragment eclipse shader. Sample the same shadow at the center.
        for (std::size_t i = 0; i < std::min<std::size_t>(shadows.size(), MaxShaderEclipseShadows); ++i)
        {
            const auto& shadow = shadows[i];
            const float offset = shadow.origin.norm();
            Vector3f visibility;
            if (shadow.profile)
                visibility = shadow.profile->sample(offset);
            else if (shadow.angularVisibility)
                visibility.setConstant(static_cast<float>(engine::SolarDiscAboveHorizon(
                    shadow.sourceRadius / shadow.sunAngularRadius,
                    static_cast<double>(shadow.casterRadius) + shadow.limbOffset,
                    shadow.casterRadius, shadow.sunAngularRadius)));
            else
                visibility.setConstant(static_cast<float>(engine::DiscVisibility(shadow.sourceRadius,
                                                                                shadow.casterRadius, offset)));
            light.atmosphericTint = light.atmosphericTint.cwiseProduct(visibility);
        }
        if (lightSourceList.size() == 1)
            return light.atmosphericTint;

        float reflected = body.getApparentIrradiance(source.luminosity, -light.position, receiver,
                                                      usesCalibratedLighting(), surface.lunarLambert);
        const Vector3f contribution = reflected * light.atmosphericTint;
        if (usesCalibratedLighting())
        {
            filtered += contribution;
            total += reflected;
        }
        else
        {
            if (contribution.maxCoeff() > filtered.maxCoeff())
                filtered = contribution;
            total = std::max(total, reflected);
        }
    }
    if (total <= 0.0f)
        return Vector3f::Ones();
    return filtered / total;
}

void
Renderer::renderDynamicModel(DynamicModelId id,
                             const Vector3f& pos,
                             double distance,
                             const Observer& observer,
                             float nearPlaneDistance,
                             float farPlaneDistance,
                             const Matrices& m)
{
    const DynamicModel* model = getDynamicModel(id);
    if (model == nullptr || !model->visible || m_geometryManager == nullptr ||
        model->geometry == engine::GeometryHandle::Invalid ||
        model->geometry == engine::GeometryHandle::Empty)
    {
        return;
    }

    RenderGeometry* geometry = m_geometryManager->find(model->geometry);
    if (geometry == nullptr)
        return;

    static Surface defaultSurface(Color::White);
    double now = observer.getTime();
    float radius = std::max(model->radius, 1e-6f);
    double seconds = astro::daysToSecs(now - astro::J2000);
    double meshTime = model->playback ? model->playback->time(seconds) : seconds;
    float boundingRadius = radius * std::max(geometry->poseRadius(meshTime), 1e-6f);
    float altitude = static_cast<float>(distance - boundingRadius);

    RenderProperties rp;
    rp.surface = &defaultSurface;
    rp.dynamicModelId = id;
    rp.atmosphere = nullptr;
    rp.rings = nullptr;
    rp.radius = radius;
    rp.geometry = model->geometry;
    rp.meshTime = meshTime;
    rp.semiAxes = Vector3f::Ones();
    rp.geometryScale = radius;
    rp.orientation = model->orientation.cast<float>();

    Vector3f scaleFactors = Vector3f::Constant(radius);
    bool clampEyeDistance = geometry->isNormalized() && !model->playback;
    const bool needCasters = needsModelCasters(renderFlags);
    const Vector3d posReceiver = needCasters ? model->position.offsetFromKm(observer.getPosition())
                                             : pos.cast<double>();

    LightingState lights;
    setupObjectLighting(lightSourceList,
                        secondaryIlluminators,
                        rp.orientation,
                        scaleFactors,
                        posReceiver,
                        clampEyeDistance,
                        pixelSize * static_cast<float>(screenDpi) / 96.0f,
                        usesCalibratedLighting(),
                        usesCalibratedPlanetshine(),
                        nullptr,
                        lights);
    assert(lights.nLights <= MaxLights);
    lights.ambientColor = ambientColor.toVector3();

    if (needCasters)
    {
        for (unsigned int li = 0; li < lights.nLights; li++)
        {
            eclipseShadows[li].clear();
            lights.shadows[li] = &eclipseShadows[li];
        }

        // For raw meshes the model radius is a scale multiplier, not a minimum physical size.
        float receiverRadius = model->playback ? std::min(radius, boundingRadius) : boundingRadius;
        collectModelCasters(observer);
        const auto* parent = modelAtmosphere(posReceiver, boundingRadius);
        if (parent && !lightSourceList.empty() && opaqueForScattering(geometry))
        {
            lights.atmosphereParent = parent;
            lights.atmosphereOffset = model->position.offsetFromKm(parent->getPosition(now));
        }
        applyModelLighting(posReceiver, { receiverRadius, boundingRadius, boundingRadius }, now, lights);
    }

    if (showRingShadows(renderFlags))
        setupRingShadows(lights, rp.orientation, max(nearPlaneDistance, altitude) * pixelSize);

    // Keep the existing meter samples behind an excluded model, even for blended meshes.
    const bool skipMeter = !model->exposureMetering &&
        (m_meteringScene || (device().requiresExplicitPasses() && exposureMode == ExposureMode::Auto));
    if (skipMeter)
        device().targets().setMeterWrites(false);

    renderObject(pos, distance, observer,
                 nearPlaneDistance, farPlaneDistance,
                 rp, lights, m);

    if (skipMeter)
        device().targets().setMeterWrites(true);
}
