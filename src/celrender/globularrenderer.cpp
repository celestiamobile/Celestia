// globularrenderer.cpp
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel, Fridger Schrempp, and Toti
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "globularrenderer.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cmath>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <type_traits>
#include <unordered_map>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <celengine/autoexposure.h>
#include <celengine/globular.h>
#include <celengine/radiometry.h>
#include <celengine/render.h>
#include <celengine/shadermanager.h>
#include <celengine/texture.h>
#include <celimage/pixelformat.h>
#include <celmath/geomutil.h>
#include <celmath/randutils.h>
#include <celrender/capabilities.h>
#include <celrender/buffer.h>
#include <celrender/pipeline.h>
#include <celrender/vertexobject.h>
#include <celutil/color.h>
#include <celutil/logger.h>

namespace util = celestia::util;

namespace celestia::render
{

namespace
{

constexpr int cntrTexWidth  = 512;
constexpr int cntrTexHeight = 512;
constexpr int starTexWidth  = 128;
constexpr int starTexHeight = 128;

constexpr unsigned int kGlobularPoints = 8192u;

constexpr float kLumiShape = 3.0f;

// P1 determines the zoom level, where individual cluster stars start to appear.
// The smaller P2 (< 1), the faster stars show up when resolution increases.
constexpr float P1 = 65.0f, P2 = 0.75f;

constexpr float kSpriteScaleFactor = 1.0f/1.25f;
constexpr float kMaxSpriteDiameter = 3.0f; // logical pixels

float RRatio, XI; // TODO: get rid of these global variables

/// Globular Form
struct Blob
{
    Eigen::Vector3f position;
    float           radius_2d;
    std::uint8_t    colorIndex;
};

struct GlobularForm
{
    std::vector<Blob> gblobs;
    mutable std::vector<Eigen::Vector3f> cumulativeLight;
    mutable std::optional<gpu::VertexObject> legacyVO;
    mutable std::unordered_map<float, gpu::VertexObject> calibratedVOs;
};

float
relStarDensity(float eta)
{
    constexpr float RRatio_min = 50.11872336272722f; // 10 ** 1.7

    /*! As alpha blending weight (relStarDensity) I take the theoretical
     *  number of globular stars in 2d projection at a distance
     *  rho = r / r_c = eta * r_t from the center (cf. King_1962's Eq.(18)),
     *  divided by the area = PI * rho * rho . This number density of stars
     *  I normalized to 1 at rho=0.

     *  The resulting blending weight increases strongly -> 1 if the
     *  2d number density of stars rises, i.e for rho -> 0.

     *  Since the central "cloud" is due to lack of visual resolution,
     *  rather than cluster morphology, we limit it's size by
     *  taking max(C_ref, CBin). Smaller c gives a shallower distribution!
     */

    float rRatio = std::max(RRatio_min, RRatio);
    float Xi = 1.0f / std::sqrt(1.0f + rRatio * rRatio);
    float XI2 = Xi * Xi;
    float rho2 = 1.0001f + eta * eta * rRatio * rRatio; //add 1e-4 as regulator near rho=0

    return ((std::log(rho2) + 4.0f * (1.0f - std::sqrt(rho2)) * Xi) / (rho2 - 1.0f) + XI2) / (1.0f - 2.0f * Xi + XI2);
}

void
centerCloudTexEval(float u, float v, std::byte *pixel)
{
    /*! For reasons of speed, calculate central "cloud" texture only for
     *  8 bins of King_1962 concentration, c = CBin, XI(CBin), RRatio(CBin).
     */

    // Skyplane projected King_1962 profile at center (rho = eta = 0):
    float c2d = 1.0f - XI;

    // eta^2 = u * u  + v * v = 1 is the biggest circle fitting into the quadratic
    // procedural texture. Hence clipping
    float eta = std::min(1.0f, std::hypot(u, v));  // u,v = (-1..1)

    // eta = 1 corresponds to tidalRadius:

    float rho   = eta  * RRatio;
    float rho2  = 1.0f + rho * rho;

    // Skyplane projected King_1962 profile (Eq.(14)), vanishes for eta = 1:
    // i.e. absolutely no globular stars for r > tidalRadius:

    float profile_2d = (1.0f / std::sqrt(rho2) - 1.0f)/c2d + 1.0f;
    profile_2d = profile_2d * profile_2d;

    *pixel = static_cast<std::byte>(relStarDensity(eta) * profile_2d * 255.99f);
}

Color
starColor(int i)
{
    // Build RGB color table, using hue, saturation, value as input.
    // Hue in degrees.

    // Location of hue transition and saturation peak in color index space:
    constexpr int i0 = 36;
    constexpr int i_satmax = 16;
    // Width of hue transition in color index space:
    constexpr float i_width = 3.0f;

    constexpr float sat_l = 0.08f;
    constexpr float sat_h = 0.1f;
    constexpr float hue_r = 27.0f;
    constexpr float hue_b = 220.0f;

    if (i == 255)
    {
        // Red Giant star color: i = 255:
        return Color::fromHSV(25.0f, 0.65f, 1.0f);
    }
    else
    {
        // normal stars: i < 255, generic color profile for now, improve later
        // simple qualitative saturation profile:
        // i_satmax is value of i where sat = sat_h + sat_l maximal

        float x = static_cast<float>(i) / static_cast<float>(i_satmax);
        float sat = sat_l + 2 * sat_h /(x + 1.0f / x);

        // Fast transition from hue_r to hue_b at i = i0 within a width
        // i_width in color index space:

        float hue = hue_r + 0.5f * (hue_b - hue_r) * (std::tanh(static_cast<float>(i - i0) / i_width) + 1.0f);

        // Prevent green stars
        if (hue > 60.0 && hue < 180.0)
            sat = 0.0f;

        return Color::fromHSV(hue, sat, 0.85f);
    }
}

void
colorTextureEval(float u, float /*v*/, std::byte *pixel)
{
    auto i = static_cast<int>((u * 0.5f + 0.5f) * 255.99f);
    starColor(i).get(std::span<std::byte, 4>{pixel, 4});
}

// Abel inversion of the projected King profile gives a radial density
// proportional to r^2 (acos(q) - q sqrt(1-q^2)) / (1+r^2)^(3/2),
// in core radii. Propose uniformly in log(1+r^2) and reject the excess.
float
sampleKingRadius(std::mt19937& rng, float ratio)
{
    // At small concentrations the acceptance weight shrinks as ratio^4.
    // Bound each factor separately so diffuse add-on clusters remain cheap.
    double limit = static_cast<double>(ratio) * ratio;
    double logLimit = std::log1p(limit);
    double bound = ratio / std::sqrt(1.0 + limit) * (std::atan(ratio) - ratio / (1.0 + limit));
    for (;;)
    {
        double r2 = std::expm1(math::RealDists<float>::Unit(rng) * logLimit);
        double t = std::sqrt(std::max(0.0, limit - r2) / (1.0 + r2));
        double weight = std::sqrt(r2 / (1.0 + r2)) * (std::atan(t) - t / (1.0 + t * t));
        if (math::RealDists<float>::Unit(rng) * bound < weight)
            return static_cast<float>(std::sqrt(r2 / limit));
    }
}

void
initGlobularData(gpu::Device& device, gpu::VertexObject& vo, const GlobularForm& form, float ratio,
                 const gpu::Buffer::SharedPtr& corners, bool calibrated)
{
    const auto& points = form.gblobs;
    Eigen::Vector3d light = Eigen::Vector3d::Zero();
    std::array<Eigen::Vector3d, 256> palette;
    const bool buildLight = calibrated && form.cumulativeLight.empty();
    if (buildLight)
    {
        form.cumulativeLight.reserve(points.size() + 1);
        form.cumulativeLight.push_back(Eigen::Vector3f::Zero());
        for (std::size_t i = 0; i < palette.size(); ++i)
        {
            Eigen::Vector3f tint = starColor(static_cast<int>(i)).toVector3();
            if (gpu::sRGBRendering())
                tint = tint.unaryExpr(&Color::linearizeScalar);
            palette[i] = (tint / tint.y()).cast<double>();
        }
    }
    struct GlobularVtx
    {
        Eigen::Matrix<short, 4, 1> position;
        std::array<std::uint8_t, 4> texCoord{}; // starSize, relStarDensity, colorIndex, padding
    };

    std::vector<GlobularVtx> globularVtx;
    globularVtx.reserve(points.size());

    // regarding used constants:
    // pow2 = 128;           // Associate "Red Giants" with the 128 biggest star-sprites
    // starSize = br * 0.5f; // Maximal size of star sprites -> "Red Giants"
    // br = 2 * brightness, where `brightness' is passed to Globular::render()

    float starSize = 0.5f;
    std::size_t pow2 = 128;
    std::mt19937 rng(1312);
    for (std::size_t i = 0; i < points.size(); ++i)
    {
        /*! Note that the [axis,angle] input in globulars.dsc transforms the
         *  2d projected star distance r_2d in the globular frame to refer to the
         *  skyplane frame for each globular! That's what I need here.
         *
         *  The [axis,angle] input will be needed anyway, when upgrading to
         *  account for  ellipticities, with corresponding  inclinations and
         *  position angles...
         */

        if ((i & pow2) != 0)
        {
            pow2    <<= 1;
            starSize *= kSpriteScaleFactor;
        }

        const auto &b = points[i];
        GlobularVtx vtx;
        vtx.position.w() = 0;
        vtx.texCoord[0] = static_cast<std::uint8_t>(starSize * 255.99f);

        /* Colors of normal globular stars are given by color profile.
         * Associate orange "Red Giant" stars with the largest sprite
         * sizes (while pow2 = 128).
         */

        vtx.texCoord[2] = (pow2 < 256) ? 255 : b.colorIndex;

        if (calibrated)
        {
            float radius = sampleKingRadius(rng, ratio);
            vtx.position.head<3>() = (math::randomOnSphere<float>(rng) * (16383.99f * radius)).cast<short>();
            vtx.texCoord[1] = 0;
            if (buildLight)
            {
                // Colors and weights are shared within a bin; only positions vary.
                double size = vtx.texCoord[0] / 255.0;
                light += palette[vtx.texCoord[2]] * (size * size);
                form.cumulativeLight.push_back(light.cast<float>());
            }
        }
        else
        {
            vtx.position.head<3>() = (b.position * 32767.99f).cast<short>();
            vtx.texCoord[1] = static_cast<std::uint8_t>(relStarDensity(b.radius_2d) * 255.99f);
        }
        globularVtx.push_back(vtx);
    }

    auto bo = device.createBuffer(gpu::Buffer::Type::Vertex, std::as_bytes(std::span{globularVtx}));
    using VO = gpu::VertexObject;
    const bool billboard = calibrated || device.requiresExplicitPasses();
    vo = device.createVertexObject(billboard ? VO::Primitive::TriangleStrip : VO::Primitive::Points);
    if (billboard)
    {
        vo.setCount(4);
        vo.addVertexBuffer(corners, CelestiaGLProgram::TextureCoord1AttributeIndex, 2, VO::DataType::Float);
    }
    auto add = billboard ? &VO::addInstanceBuffer : &VO::addVertexBuffer;
    (vo.*add)(
        bo,
        CelestiaGLProgram::VertexCoordAttributeIndex,
        4,
        gpu::VertexObject::DataType::Short,
        true,
        sizeof(GlobularVtx),
        offsetof(GlobularVtx, position));
    (vo.*add)(
        bo,
        CelestiaGLProgram::TextureCoord0AttributeIndex,
        4,
        gpu::VertexObject::DataType::UnsignedByte,
        true,
        sizeof(GlobularVtx),
        offsetof(GlobularVtx, texCoord));
}

void
buildGlobularForm(GlobularForm& globularForm, float c)
{
    std::vector<Blob> globularPoints;

    float rRatio = std::pow(10.0f, c); //  = r_t / r_c
    float cc = 1.0f + rRatio * rRatio;
    unsigned int i = 0;

    // Value of King_1962 luminosity profile at center:

    float prob0 = std::sqrt(cc) - 1.0f;

    /*! Generate the globular star distribution randomly, according
     *  to the  King_1962 surface density profile f(r), eq.(14).
     *
     *  rho = r / r_c = eta r_t / r_c, 0 <= eta <= 1,
     *  coreRadius r_c, tidalRadius r_t, King concentration c = log10(r_t/r_c).
     */

    std::mt19937 rng(1312);
    while (i < kGlobularPoints)
    {
        /*!
         *  Use a combination of the Inverse Transform method and
         *  Von Neumann's Acceptance-Rejection method for generating sprite stars
         *  with eta distributed according to the exact King luminosity profile.
         *
         * This algorithm leads to almost 100% efficiency for all values of
         * parameters and variables!
         */

        float uu = math::RealDists<float>::Unit(rng);

        /* First step: eta distributed as inverse power distribution (~1/Z^2)
         * that majorizes the exact King profile. Compute eta in terms of uniformly
         * distributed variable uu! Normalization to 1 for eta -> 0.
         */

        float eta = std::tan(uu * std::atan(rRatio)) / rRatio;

        float rho = eta * rRatio;
        float  cH = 1.0f/(1.0f + rho * rho);
        float   Z = std::sqrt((1.0f + rho * rho)/cc); // scaling variable

        // Express King_1962 profile in terms of the UNIVERSAL variable 0 < Z <= 1,

        float prob = (1.0f - 1.0f / Z) / prob0;
        prob = prob * prob;

        /* Second step: Use Acceptance-Rejection method (Von Neumann) for
         * correcting the power distribution of eta into the exact,
         * desired King form 'prob'!
         */

        if (math::RealDists<float>::Unit(rng) >= prob / cH)
            continue;

        /* Generate 3d points of globular cluster stars in polar coordinates:
            * Distribution in eta (<=> r) according to King's profile.
            * Uniform distribution on any spherical surface for given eta.
            * Note: u = cos(phi) must be used as a stochastic variable to get uniformity in angle!
            */
        float u = math::RealDists<float>::SignedUnit(rng);
        float theta = math::RealDists<float>::SignedFullAngle(rng);
        float sthetu2 = std::sin(theta) * std::sqrt(1.0f - u * u);

        // x,y,z points within -0.5..+0.5, as required for consistency:
        Blob& b = globularPoints.emplace_back();
        b.position = 0.5f * Eigen::Vector3f(eta * std::sqrt(1.0f - u * u) * std::cos(theta),
                                            eta * sthetu2,
                                            eta * u);

        /*
            * Note: 2d projection in x-z plane, according to Celestia's
            * conventions! Hence...
            */
        b.radius_2d = eta * std::sqrt(1.0f - sthetu2 * sthetu2);

        /* For now, implement only a generic spectrum for normal cluster
            * stars, modelled from Hubble photo of M80.
            * Blue Stragglers are qualitatively accounted for...
            * assume color index poportional to Z as function of which the King profile
            * becomes universal!
            */

        b.colorIndex = static_cast<std::uint8_t>(Z * 254);

        ++i;
    }

    globularForm.gblobs = std::move(globularPoints);
}

void
globularTextureEval(float u, float v, std::byte *pixel)
{
    // use an exponential luminosity shape for the individual stars
    // giving sort of a halo for the brighter (i.e.bigger) stars.

    static const float Lumi0 = std::exp(-kLumiShape);
    float lumi = std::max(0.0f, std::exp(-kLumiShape * std::hypot(u, v)) - Lumi0);

    *pixel = static_cast<std::byte>(lumi * 255.99f);
}

float
CalculateSpriteSize(int w, int h, const Eigen::Matrix4f &pr, const Eigen::Matrix4f &mv, const Eigen::Matrix3f &viewMat, const celestia::engine::ProjectionMode *projectionMode)
{
    /*
     * In the original code sprite was a quad with coordinates (v0, v1, v2, v3), where
     *   v2 = viewMat * vec3( 1, 1, 0),
     *   v3 = viewMat * vec3(-1, 1, 0).
     * So the width in world units is v2 - v3. The value remanes the same if we translate vertices by vec3(1, -1, 0).
     * Translated values are:
     *   v2 = viewMat * vec3(2, 0, 0)
     *   v3 = viewMat * vec3(0, 0, 0)
     * Taking into account multiplication rules v2 becomes just 2 * viewMat.col(0) and v3 is just vec3(0, 0, 0).
     */
    auto mvp = pr * mv;
    std::array<int, 4> viewport{ 0, 0, w, h };
    Eigen::Vector3f ndc2;
    projectionMode->project(2.0f * viewMat.col(0), mv, pr, mvp, viewport, ndc2);
    Eigen::Vector3f ndc3;
    projectionMode->project(Eigen::Vector3f::Zero(), mv, pr, mvp, viewport, ndc3);
    return (ndc2.head<2>() - ndc3.head<2>()).norm();
}

int
CalculateSpriteCount(const GlobularForm* form, float detail, float starSize, float minimumFeatureSize)
{
    auto nPoints = static_cast<int>(static_cast<float>(form->gblobs.size()) * std::clamp(detail, 0.0f, 1.0f));

    for (int i = 128; i < nPoints; i<<=1)
    {
        starSize *= kSpriteScaleFactor;

        if (starSize < minimumFeatureSize)
            return i;
    }

    return nPoints;
}

} // anonymous namespace

/// GlobularForm Manager
class GlobularRenderer::FormManager
{
public:
    explicit FormManager(gpu::Device& device) :
        tidalQuad(device.createVertexObject(gpu::VertexObject::Primitive::TriangleStrip)),
        m_device(device)
    {
        constexpr std::array<float, 8> quad{ 1, -1, 1, 1, -1, -1, -1, 1 };
        corners = device.createBuffer(gpu::Buffer::Type::Vertex, std::as_bytes(std::span{quad}));
        tidalQuad.addVertexBuffer(corners, CelestiaGLProgram::TextureCoord1AttributeIndex,
                                  2, gpu::VertexObject::DataType::Float);
        tidalQuad.setCount(4);
        gpu::Sampler sampler{ .wrapS = Texture::EdgeClamp, .wrapT = Texture::EdgeClamp,
                              .anisotropy = engine::GetTextureAnisotropy() };
        maskSampler = device.createSampler(sampler);
        sampler.mipFilter = gpu::Sampler::MipFilter::None;
        if (device.requiresExplicitPasses())
            sampler.anisotropy = 1;
        colorSampler = device.createSampler(sampler);
        initializeForms();
    }

    const GlobularForm* getForm(int) const;
    Texture* getCenterTex(int);
    Texture* getGlobularTex();
    Texture* getColorTex();
    gpu::Buffer::SharedPtr corners;
    gpu::VertexObject tidalQuad;
    gpu::Buffer::SharedPtr uniform;
    std::size_t capacity{}, stride{}, offset{};
    std::unique_ptr<gpu::SamplerState> maskSampler, colorSampler;
    struct Pipelines
    {
        std::unique_ptr<gpu::RenderPipeline> stars, tidal;
        Mat3ShaderParameter transform;
        Vec3ShaderParameter offset, starLight;
        Vec2ShaderParameter starRadius;
        FloatShaderParameter samples, scale, starBrightness, starWeight;
        Vec4ShaderParameter screenAxes;
        Vec3ShaderParameter diffuseLight, kingProfile;
        FloatShaderParameter tidalBrightness, tidalWeight;
    };
    Pipelines legacy, calibrated;

private:
    void initializeForms();

    gpu::Device& m_device;
    std::array<GlobularForm, Globular::GlobularBuckets> globularForms;
    std::array<std::unique_ptr<Texture>, Globular::GlobularBuckets> centerTex;
    std::unique_ptr<Texture> globularTex;
    std::unique_ptr<Texture> colorTex;
};

const GlobularForm*
GlobularRenderer::FormManager::getForm(int form) const
{
    return form < static_cast<int>(globularForms.size())
        ? &globularForms[form]
        : nullptr;
}

Texture*
GlobularRenderer::FormManager::getCenterTex(int form)
{
    if (centerTex[form] == nullptr)
    {
        centerTex[form] = ImageTexture::createProcedural(m_device, cntrTexWidth, cntrTexHeight,
                                                         engine::PixelFormat::R8,
                                                         &centerCloudTexEval);
    }

    assert(centerTex[form] != nullptr);
    return centerTex[form].get();
}

Texture*
GlobularRenderer::FormManager::getGlobularTex()
{
    if (globularTex == nullptr)
    {
        globularTex = ImageTexture::createProcedural(m_device, starTexWidth, starTexHeight,
                                                     engine::PixelFormat::R8,
                                                     &globularTextureEval);
    }
    assert(globularTex != nullptr);
    return globularTex.get();
}

Texture*
GlobularRenderer::FormManager::getColorTex()
{
    if (colorTex == nullptr)
    {
        // Color values are authored in sRGB; mark the texture accordingly so
        // GL linearizes them when the shader samples the colour lookup table.
        colorTex = ImageTexture::createProcedural(m_device, 256, 1, engine::PixelFormat::sRGBA,
                                                  &colorTextureEval,
                                                  Texture::EdgeClamp,
                                                  Texture::NoMipMaps);
    }
    assert(colorTex != nullptr);
    return colorTex.get();
}

void
GlobularRenderer::FormManager::initializeForms()
{
    // Define globularForms corresponding to 8 different bins of King concentration c
    for (unsigned int ic  = 0; ic < Globular::GlobularBuckets; ++ic)
    {
        float cbin = Globular::MinC + (0.5f + static_cast<float>(ic)) * Globular::BinWidth;
        buildGlobularForm(globularForms[ic], cbin);
    }
}

struct GlobularRenderer::Object
{
    Object(const Eigen::Vector3f &offset, float brightness, float nearZ, float farZ, const Globular *globular) :
        offset(offset),
        brightness(brightness),
        nearZ(nearZ),
        farZ(farZ),
        globular(globular)
    {
    }

    Eigen::Vector3f offset; // distance to the globular
    float           brightness;
    float           nearZ;  // if nearZ != & farZ != then use custom projection matrix
    float           farZ;
    const Globular *globular;
};

GlobularRenderer::GlobularRenderer(Renderer &renderer) :
    m_renderer(renderer)
{
    m_objects.reserve(1024);
}

GlobularRenderer::~GlobularRenderer() = default; // define here as Object is not defined in the header file

float
GlobularRenderer::spritePadding(float dpi)
{
    return std::max(3.f, 4.5f / dpi);
}

void
GlobularRenderer::update(const Eigen::Quaternionf &viewerOrientation, float pixelSize, float zoom)
{
    m_viewerOrientation = viewerOrientation;
    m_viewMat = viewerOrientation.conjugate().toRotationMatrix();
    m_pixelSize = pixelSize;
    m_zoom = zoom;
}

void
GlobularRenderer::add(const Globular *globular, const Eigen::Vector3f &offset, float brightness, float nearZ, float farZ)
{
    m_objects.emplace_back(offset, brightness, nearZ, farZ, globular);
}

void
GlobularRenderer::render(gpu::RenderPassEncoder& pass)
{
    if (m_objects.empty())
        return;

    if (m_formManager == nullptr)
        m_formManager = std::make_unique<FormManager>(m_renderer.device());

    auto& manager = *m_formManager;
    auto& device = m_renderer.device();
    if (device.requiresExplicitPasses())
    {
        // Each cluster can record one profile and one star draw before submission.
        const auto alignment = device.uniformBufferOffsetAlignment();
        manager.stride = (std::max(sizeof(GlobularParams), sizeof(TidalParams)) + alignment - 1) / alignment * alignment;
        manager.offset = 0;
        if (m_objects.size() > manager.capacity)
        {
            manager.capacity = std::max(2 * manager.capacity, m_objects.size());
            manager.uniform = device.createBuffer(gpu::Buffer::Type::Uniform, 2 * manager.stride * manager.capacity,
                                                  gpu::Buffer::Usage::Stream);
        }
    }

    for (const auto &obj : m_objects)
        renderForm(obj, pass);

    m_objects.clear();
}

void
GlobularRenderer::renderForm(const Object &obj, gpu::RenderPassEncoder& pass) const
{
    const Globular *globular = obj.globular;

    const auto *form = m_formManager->getForm(globular->getFormId());
    if (form == nullptr)
        return;

    const bool hasMagnitude = globular->getAbsoluteMagnitude() != DSO_DEFAULT_ABS_MAGNITUDE;
    const bool calibratedLighting = m_renderer.usesCalibratedLighting();
    const bool calibrated = calibratedLighting && hasMagnitude;
    float radius = globular->getBoundingSphereRadius();
    float distance = obj.offset.norm();
    float minimumFeatureSize = 0.f;
    float pixelWeight = 0.f;
    if (!calibrated)
    {
        float legacyRadius = globular->getRadius();
        minimumFeatureSize = 0.5f * m_pixelSize * std::max(0.f, distance - legacyRadius);
        if (legacyRadius < minimumFeatureSize)
            return;

        // Fade the legacy cloud as individual stars resolve. Inside the
        // cluster the cloud has zero weight.
        if (minimumFeatureSize > 0.f)
        {
            float diskSizeInPixels = legacyRadius / minimumFeatureSize;
            pixelWeight = diskSizeInPixels < P1 ? 1.f : 1.f / (P2 + (1.f - P2) * diskSizeInPixels / P1);
        }
    }

    auto options = calibrated ? StaticShaderOptions::CalibratedLighting : StaticShaderOptions::None;
    auto *tidalProg = m_renderer.getShaderManager().getShader(StaticShader::Tidal, options);
    auto *globProg  = m_renderer.getShaderManager().getShader(StaticShader::Globular, options);
    if (tidalProg == nullptr || globProg == nullptr)
        return;

    float tidalSize = 2.0f * radius;

    Eigen::Matrix4f mv = math::translate(m_renderer.getModelViewMatrix(), obj.offset);
    Eigen::Matrix4f pr;
    if (obj.nearZ != 0.0f && obj.farZ != 0.0f)
        m_renderer.buildProjectionMatrix(pr, obj.nearZ, obj.farZ, m_zoom);
    else
        pr = m_renderer.getProjectionMatrix();

    Renderer::PipelineState ps;
    if (calibrated)
        ps.blend = Renderer::Blend::Additive;
    else
        ps.blend = Renderer::Blend::Alpha;

    float exposure = m_renderer.getEffectiveCameraExposure();
    // Add-ons without AbsMag use legacy sprites authored for a dark sky.
    if (calibratedLighting && !hasMagnitude)
        exposure /= AutoExposure::MaximumExposure;

    auto& manager = *m_formManager;
    auto& pipelines = calibrated ? manager.calibrated : manager.legacy;
    auto draw = [&]<typename Params>(Params& params, gpu::VertexObject& vertices, int instances = 1)
    {
        constexpr bool stars = std::is_same_v<Params, GlobularParams>;
        auto* prog = stars ? globProg : tidalProg;
        auto& pipeline = stars ? pipelines.stars : pipelines.tidal;
        const bool transparent = m_renderer.getTransparentBackground();
        if (!pipeline || pipeline->target != pass.targetLayout() || pipeline->transparentBackground != transparent)
        {
            pipeline = m_renderer.device().createRenderPipeline({
                prog->shaderProgram(), vertices.layout(), pass.targetLayout(), ps, transparent });
            if (!manager.stride)
            {
                if constexpr (stars)
                {
                    pipelines.transform = prog->mat3Param("m");
                    pipelines.offset = prog->vec3Param("offset");
                    pipelines.starLight = prog->vec3Param("starLight");
                    pipelines.samples = prog->floatParam("samples");
                    pipelines.starRadius = prog->vec2Param("starRadius");
                    pipelines.scale = prog->floatParam("scale");
                    pipelines.starBrightness = prog->floatParam("brightness");
                    pipelines.starWeight = prog->floatParam("pixelWeight");
                }
                else
                {
                    pipelines.screenAxes = prog->vec4Param("screenAxes");
                    pipelines.diffuseLight = prog->vec3Param("diffuseLight");
                    pipelines.kingProfile = prog->vec3Param("kingProfile");
                    pipelines.tidalBrightness = prog->floatParam("brightness");
                    pipelines.tidalWeight = prog->floatParam("pixelWeight");
                }
            }
        }
        if (!manager.stride)
            prog->setCameraExposure(exposure);
        if (!pipeline || (manager.stride && !manager.uniform) || !prog->bindPipeline(pass, *pipeline))
            return;
        Texture* maskTexture = nullptr;
        if (!calibrated)
            maskTexture = stars ? manager.getGlobularTex() : manager.getCenterTex(globular->getFormId());
        if (stars || maskTexture)
        {
            const auto* colors = manager.getColorTex()->getTile(0, 0, 0).texture;
            if (!colors || !manager.colorSampler || !pass.setTexture(0, *colors, *manager.colorSampler))
                return;
        }
        if (maskTexture)
        {
            const auto* mask = maskTexture->getTile(0, 0, 0).texture;
            if (!mask || !manager.maskSampler || !pass.setTexture(1, *mask, *manager.maskSampler))
                return;
        }
        if (manager.stride)
        {
            params.modelView = mv;
            params.projection = pr;
            params.mvp = pr * mv;
            params.cameraExposure = exposure;
            manager.uniform->setSubData(manager.offset, std::as_bytes(std::span{ &params, 1 }));
            if (!pass.setUniformBuffer(Params::Slot, *manager.uniform, manager.offset))
                return;
            manager.offset += manager.stride;
        }
        else
        {
            prog->setMVPMatrices(pr, mv);
            if constexpr (stars)
            {
                pipelines.transform = params.transform.template topRows<3>();
                pipelines.offset = params.offset;
                pipelines.starLight = params.starLight;
                pipelines.samples = params.samples;
                pipelines.starRadius = params.starRadius;
                pipelines.scale = params.scale;
                pipelines.starBrightness = params.brightness;
                pipelines.starWeight = params.pixelWeight;
            }
            else
            {
                pipelines.screenAxes = params.screenAxes;
                pipelines.diffuseLight = params.diffuseLight;
                pipelines.kingProfile = params.kingProfile;
                pipelines.tidalBrightness = params.brightness;
                pipelines.tidalWeight = params.pixelWeight;
            }
        }
        static_cast<void>(pass.draw(vertices, instances));
    };

    GlobularParams stars;
    stars.transform.topRows<3>() = globular->getOrientation().conjugate().toRotationMatrix() * Eigen::Scaling(tidalSize);
    stars.transform.row(3).setZero();
    stars.offset = obj.offset;
    float dpi = m_renderer.getScaleFactor();
    float angularPixel = m_renderer.getLogicalPixelAngularWidth();
    Eigen::Vector3f eye = m_viewerOrientation * obj.offset;
    // Preserve projected area while accounting for the different radial and
    // tangential magnifications away from the optical axis.
    float axisRatio;
    const bool fisheye = std::abs(pr(3, 3)) > .5f;
    const bool visibleProfile = eye.z() < 0.f || (fisheye && eye.z() < distance && eye.z() < radius);
    if (fisheye)
    {
        float theta = std::atan2(eye.head<2>().norm(), std::max(-eye.z(), 0.f));
        axisRatio = theta > 0 ? std::sin(theta) / theta : 1.f;
        angularPixel *= std::numbers::pi_v<float> * .5f * std::sqrt(axisRatio);
    }
    else
    {
        Eigen::Vector2f slope = eye.head<2>() / std::max(-eye.z(), radius);
        axisRatio = std::sqrt(1.f + slope.squaredNorm());
        angularPixel /= axisRatio * std::sqrt(axisRatio);
    }

    auto screenAxes = [&](float size, float resolved)
    {
        Eigen::Vector2f radial = eye.head<2>();
        if (radial.squaredNorm() > 0.f)
            radial.normalize();
        else
            radial = Eigen::Vector2f::UnitX();
        float stretch = std::sqrt(std::lerp(1.f, axisRatio, resolved));
        float x = m_renderer.getPointWidth() * size;
        float y = m_renderer.getPointHeight() * size;
        return Eigen::Vector4f(radial.x() * x * stretch, radial.y() * y * stretch,
                               -radial.y() * x / stretch, radial.x() * y / stretch);
    };

    if (calibrated)
    {
        auto luminosity = engine::detail::globularLuminosity(globular->getLogReferenceIrradiance());
        float kingRatio = std::pow(10.f, globular->getKingConcentration());
        if (!luminosity || !std::isfinite(distance) || !std::isfinite(radius) || radius <= 0 ||
            !std::isfinite(kingRatio) || kingRatio < 1.e-3f)
        {
            util::GetLogger()->error("Invalid globular luminosity, distance, tidal radius or concentration\n");
            return;
        }

        // The core keeps growing on screen after crossing the tidal surface.
        float profileDistance = std::max(distance, std::min(radius, radius / kingRatio));
        float projectedRadius = radius / (profileDistance * angularPixel);
        // Grow the sample budget with projected area, starting at the legacy
        // resolution threshold. Omitted stars stay in the diffuse component.
        float population = static_cast<float>(form->gblobs.size());
        float limit = population * std::clamp(globular->getDetail(), 0.f, 1.f);
        float span = std::max(0.f, 2.f * projectedRadius - P1);
        float samples = std::min(limit, span * span / 256.f);
        // Relax the exterior detail limit on approach, but keep the density
        // limit while the unresolved profile is visible.
        float approach = std::clamp(2.f - distance / radius, 0.f, 1.f);
        approach = approach * approach * (3.f - 2.f * approach);
        samples = std::lerp(samples, population, approach);
        Eigen::Vector3f diffuseLight = *luminosity * Eigen::Vector3f(1.22f, 1.f, .76f);
        if (samples > 0.f)
        {
            // Relax crowding gradually as the core leaves the viewport. Its
            // center crossing the camera plane must not switch the star count.
            float outside = eye.z();
            if (!fisheye)
                outside += std::max(std::abs(eye.x() * pr(0, 0)), std::abs(eye.y() * pr(1, 1)));
            float fade = std::clamp(outside / profileDistance, 0.f, 1.f);
            float budget = engine::detail::globularResolutionBudget(projectedRadius, kingRatio);
            samples = std::lerp(std::min(samples, budget), samples, fade * fade * (3.f - 2.f * fade));
            int count = static_cast<int>(std::ceil(samples));

            // Unresolved clusters need no star buffer. Cache resolved positions
            // by the catalog ratio rather than the legacy concentration bin.
            auto [it, inserted] = form->calibratedVOs.try_emplace(kingRatio);
            if (inserted)
                initGlobularData(m_renderer.device(), it->second, *form, kingRatio, manager.corners, true);
            // Leave the omitted stars' RGB light in the diffuse profile.
            const auto& total = form->cumulativeLight.back();
            Eigen::Vector3f scale = diffuseLight.cwiseQuotient(total);
            int full = static_cast<int>(samples);
            Eigen::Vector3f remaining = total - form->cumulativeLight[count];
            remaining += (count - samples) * (form->cumulativeLight[count] - form->cumulativeLight[full]);
            diffuseLight = remaining.cwiseProduct(scale);
            constexpr float sigma = 0.75f;
            constexpr float normalization = 1.f / (2.f * std::numbers::pi_v<float> * sigma * sigma);
            stars.starRadius =
                Eigen::Vector2f(m_renderer.getPointWidth(), m_renderer.getPointHeight()) * (4.f * sigma);
            stars.starLight = scale * normalization;
            stars.samples = samples;
            draw(stars, it->second, count);
        }

        if (samples < population && visibleProfile)
        {
            // Broaden subpixel cores before normalization to avoid sampling spikes.
            float padding = spritePadding(dpi);
            float tidal = std::max(projectedRadius, padding);
            float core = std::max(padding / 3.f, projectedRadius / kingRatio);
            float ratio = tidal / core;
            double d = profileDistance;
            float amplitude = static_cast<float>(1.0 / (d * d * engine::detail::globularProfileArea(core, tidal)));
            TidalParams params;
            params.diffuseLight = diffuseLight;
            params.screenAxes = screenAxes(tidal, projectedRadius / tidal);
            params.kingProfile = Eigen::Vector3f(ratio, 1.f / std::sqrt(1.f + ratio * ratio), amplitude);
            draw(params, manager.tidalQuad);
        }
        return;
    }

    float cbin = Globular::MinC
           + (static_cast<float>(globular->getFormId()) + 0.5f) * Globular::BinWidth;
    RRatio = std::pow(10.0f, cbin);
    XI = 1.0f / std::sqrt(1.0f + RRatio * RRatio);
    if (!form->legacyVO)
        initGlobularData(m_renderer.device(), form->legacyVO.emplace(), *form, RRatio, manager.corners, false);
    auto& vo = *form->legacyVO;

    if (visibleProfile && pixelWeight > 0.f)
    {
        TidalParams params;
        params.screenAxes = screenAxes(tidalSize / (distance * angularPixel), 1.f);
        params.brightness = obj.brightness;
        params.pixelWeight = pixelWeight;
        draw(params, manager.tidalQuad);
    }

    /*! Next, render globular cluster via distinct "star" sprites (globularTex)
     * for sufficiently large resolution and distance from center of globular.
     *
     * This RGBA texture fades away when resolution decreases (e.g. via automag!),
     * or when distance from globular center decreases.
     */
    int w, h; // NOSONAR
    m_renderer.getViewport(nullptr, nullptr, &w, &h);
    float size = CalculateSpriteSize(w, h, pr, mv, m_viewMat, m_renderer.getProjectionMode().get());
    if (calibratedLighting && obj.brightness > 0.0f)
        size = std::min(size, kMaxSpriteDiameter / obj.brightness);

    stars.brightness = obj.brightness;
    stars.pixelWeight = pixelWeight;
    stars.scale = size * static_cast<float>(m_renderer.getScreenDpi()) / 96.0f;
    const int count = CalculateSpriteCount(form, globular->getDetail(), obj.brightness, minimumFeatureSize);
    if (m_renderer.device().requiresExplicitPasses())
    {
        stars.starRadius = Eigen::Vector2f(1.f / w, 1.f / h);
        draw(stars, vo, count);
    }
    else
    {
        vo.setCount(count);
        draw(stars, vo);
    }
}

} // namespace celestia::render
