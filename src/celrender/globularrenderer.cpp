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
#include <span>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <celastro/astro.h>
#include <celengine/globular.h>
#include <celengine/glsupport.h>
#include <celengine/render.h>
#include <celengine/shadermanager.h>
#include <celengine/texture.h>
#include <celimage/pixelformat.h>
#include <celmath/geomutil.h>
#include <celmath/randutils.h>
#include <celrender/gl/buffer.h>
#include <celrender/gl/vertexobject.h>
#include <celutil/color.h>

namespace gl = celestia::gl;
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
    mutable gl::VertexObject vo;
    mutable bool GLDataInitialized{ false };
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

void
colorTextureEval(float u, float /*v*/, std::byte *pixel)
{
    auto i = static_cast<int>((u * 0.5f + 0.5f) * 255.99f); // [-1, 1] -> [0, 255]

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
        Color::fromHSV(25.0f, 0.65f, 1.0f).get(std::span<std::byte, 4>{pixel, 4});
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

        Color::fromHSV(hue, sat, 0.85f).get(std::span<std::byte, 4>{pixel, 4});
    }
}

void
initGlobularData(gl::VertexObject &vo, std::span<const Blob> points)
{
    struct GlobularVtx
    {
        Eigen::Matrix<short, 3, 1> position;
        std::array<std::uint8_t, 3> texCoord; // reuse it for starSize, relStarDensity and colorIndex
    };

    std::vector<GlobularVtx> globularVtx;
    globularVtx.reserve(4 + points.size());

    // Reuse the buffer for a tidal. Tidal uses color index 0.
    globularVtx.push_back({{-32767, -32767, 0}, {  0,   0, 0}});
    globularVtx.push_back({{ 32767, -32767, 0}, {255,   0, 0}});
    globularVtx.push_back({{ 32767,  32767, 0}, {255, 255, 0}});
    globularVtx.push_back({{-32767,  32767, 0}, {  0, 255, 0}});

    // regarding used constants:
    // pow2 = 128;           // Associate "Red Giants" with the 128 biggest star-sprites
    // starSize = br * 0.5f; // Maximal size of star sprites -> "Red Giants"
    // br = 2 * brightness, where `brightness' is passed to Globular::render()

    float starSize = 0.5f;
    std::size_t pow2 = 128;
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
        vtx.position    = (b.position * 32767.99f).cast<short>();
        vtx.texCoord[0] = static_cast<std::uint8_t>(starSize * 255.99f);
        vtx.texCoord[1] = static_cast<std::uint8_t>(relStarDensity(b.radius_2d) * 255.99f);

        /* Colors of normal globular stars are given by color profile.
         * Associate orange "Red Giant" stars with the largest sprite
         * sizes (while pow2 = 128).
         */

        vtx.texCoord[2] = (pow2 < 256) ? 255 : b.colorIndex;

        globularVtx.push_back(vtx);
    }

    auto bo = gl::Buffer::create(gl::Buffer::TargetHint::Array, std::as_bytes(std::span{globularVtx}));
    vo = gl::VertexObject(gl::VertexObject::Primitive::Points);
    vo.addVertexBuffer(
        bo,
        CelestiaGLProgram::VertexCoordAttributeIndex,
        3,
        gl::VertexObject::DataType::Short,
        true,
        sizeof(GlobularVtx),
        offsetof(GlobularVtx, position));
    vo.addVertexBuffer(
        bo,
        CelestiaGLProgram::TextureCoord0AttributeIndex,
        3,
        gl::VertexObject::DataType::UnsignedByte,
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

    auto& rng = math::getRNG();
    rng.seed(1312);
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
    FormManager()
    {
        initializeForms();
    }

    const GlobularForm* getForm(int) const;
    Texture* getCenterTex(int);
    float getCenterTexMeanForForm(int form) const { return centerTexMean[form]; }
    Texture* getGlobularTex();
    float getGlobularTexMean() const { return globularTexMean; }
    Texture* getColorTex();

private:
    void initializeForms();

    std::array<GlobularForm, Globular::GlobularBuckets> globularForms;
    std::array<std::unique_ptr<Texture>, Globular::GlobularBuckets> centerTex;
    std::array<float, Globular::GlobularBuckets> centerTexMean{};
    std::unique_ptr<Texture> globularTex;
    float globularTexMean{ 0.1f };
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
        double sum = 0.0;
        for (int y = 0; y < cntrTexHeight; ++y)
        {
            for (int x = 0; x < cntrTexWidth; ++x)
            {
                std::byte px{};
                float u = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(cntrTexWidth) - 1.0f;
                float v = 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(cntrTexHeight) - 1.0f;
                centerCloudTexEval(u, v, &px);
                sum += static_cast<double>(std::to_integer<unsigned int>(px)) / 255.0;
            }
        }
        centerTexMean[form] = static_cast<float>(sum / (cntrTexWidth * cntrTexHeight));
        centerTex[form] = ImageTexture::createProcedural(cntrTexWidth, cntrTexHeight,
                                                         engine::PixelFormat::Luminance,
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
        double sum = 0.0;
        for (int y = 0; y < starTexHeight; ++y)
        {
            for (int x = 0; x < starTexWidth; ++x)
            {
                std::byte px{};
                float u = 2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(starTexWidth) - 1.0f;
                float v = 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(starTexHeight) - 1.0f;
                globularTextureEval(u, v, &px);
                sum += static_cast<double>(std::to_integer<unsigned int>(px)) / 255.0;
            }
        }
        globularTexMean = static_cast<float>(sum / (starTexWidth * starTexHeight));
        globularTex = ImageTexture::createProcedural(starTexWidth, starTexHeight,
                                                     engine::PixelFormat::Luminance,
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
        colorTex = ImageTexture::createProcedural(256, 1, engine::PixelFormat::sRGBA,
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

void
GlobularRenderer::update(const Eigen::Quaternionf &viewerOrientation, float pixelSize, float fov, float zoom)
{
    m_viewerOrientation = viewerOrientation;
    m_viewMat = viewerOrientation.conjugate().toRotationMatrix();
    m_pixelSize = pixelSize;
    m_fov = fov;
    m_zoom = zoom;
}

void
GlobularRenderer::add(const Globular *globular, const Eigen::Vector3f &offset, float brightness, float nearZ, float farZ)
{
    m_objects.emplace_back(offset, brightness, nearZ, farZ, globular);
}

void
GlobularRenderer::render()
{
    if (m_objects.empty())
        return;

    auto *tidalProg = m_renderer.getShaderManager().getShader(StaticShader::Tidal);
    auto *globProg  = m_renderer.getShaderManager().getShader(StaticShader::Globular);
    if (tidalProg == nullptr || globProg == nullptr)
        return;

    if (m_formManager == nullptr)
        m_formManager = std::make_unique<FormManager>();

    glActiveTexture(GL_TEXTURE0);
    m_formManager->getColorTex()->bind();

    Renderer::PipelineState ps;
    ps.blending = true;
    ps.blendFunc = { GL_SRC_ALPHA, static_cast<GLenum>(m_renderer.usesCalibratedLighting() ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA) };
    ps.smoothLines = true;
    m_renderer.setPipelineState(ps);

#ifndef GL_ES
    glEnable(GL_PROGRAM_POINT_SIZE);
#endif

    for (const auto &obj : m_objects)
        renderForm(tidalProg, globProg, obj);

    m_objects.clear();
#ifndef GL_ES
    glDisable(GL_PROGRAM_POINT_SIZE);
#endif
    glActiveTexture(GL_TEXTURE0);
}

void
GlobularRenderer::renderForm(CelestiaGLProgram *tidalProg, CelestiaGLProgram *globProg, const Object &obj) const
{
    const Globular *globular = obj.globular;

    const auto *form = m_formManager->getForm(globular->getFormId());
    if (form == nullptr)
        return;

    float radius = globular->getRadius();
    float distanceToDSO = std::max(0.0f, obj.offset.norm() - radius);
    float minimumFeatureSize = 0.5f * m_pixelSize * distanceToDSO;
    float diskSizeInPixels = radius / minimumFeatureSize;

    /*
     * Is the globular's apparent size big enough to
     * be noticeable on screen? If it's not, break right here to
     * avoid all the overhead of the matrix transformations and
     * GL state changes:
     */

    if (diskSizeInPixels < 1.0f)
        return;

    /*
     * When resolution (zoom) varies, the blended texture opacity is controlled by the
     * factor 'pixelWeight'. At low resolution, the latter starts at 1, but tends to 0,
     * if the resolution increases sufficiently (diskSizeInPixels >= P1 pixels)!
     * The smaller P2 (<1), the faster pixelWeight -> 0, for diskSizeInPixels >= P1.
     */

    float pixelWeight = 1.0f;
    if (diskSizeInPixels >= P1)
        pixelWeight = 1.0f / (P2 + (1.0f - P2) * diskSizeInPixels / P1);

    /* Use same 8 c-bins as in globularForms below!
     * center value of (ic+1)th c-bin
     */

    float cbin = Globular::MinC
           + (static_cast<float>(globular->getFormId()) + 0.5f) * Globular::BinWidth;

    RRatio = std::pow(10.0f, cbin);
    XI = 1.0f / std::sqrt(1.0f + RRatio * RRatio);

    float tidalSize = 2.0f * globular->getBoundingSphereRadius();

    /* Render central cloud sprite (centerTex). It fades away when
     * distance from center or resolution increases sufficiently.
     */

    gl::VertexObject &vo = form->vo;

    if (!form->GLDataInitialized)
    {
        initGlobularData(vo, form->gblobs);
        form->GLDataInitialized = true;
    }

    glActiveTexture(GL_TEXTURE1);
    m_formManager->getCenterTex(obj.globular->getFormId())->bind();
    glActiveTexture(GL_TEXTURE2);
    m_formManager->getGlobularTex()->bind();

    Eigen::Matrix4f mv = math::translate(m_renderer.getModelViewMatrix(), obj.offset);
    Eigen::Matrix4f pr;
    if (obj.nearZ != 0.0f && obj.farZ != 0.0f)
        m_renderer.buildProjectionMatrix(pr, obj.nearZ, obj.farZ, m_zoom);
    else
        pr = m_renderer.getProjectionMatrix();

    int w, h; // NOSONAR
    m_renderer.getViewport(nullptr, nullptr, &w, &h);
    float size = CalculateSpriteSize(w, h, pr, mv, m_viewMat, m_renderer.getProjectionMode().get());
    float pointScale = static_cast<float>(m_renderer.getScreenDpi()) / 96.0f;
    int starCount = CalculateSpriteCount(form, globular->getDetail(), obj.brightness, minimumFeatureSize);

    float coreRadianceScale = 1.0f;
    float starRadianceScale = 1.0f;
    if (m_renderer.usesCalibratedLighting() && globular->getAbsoluteMagnitude() < 90.0f)
    {
        float distLy = std::max(obj.offset.norm(), 1.0e-3f);
        float appMag = astro::absToAppMag(globular->getAbsoluteMagnitude(), distLy);
        float totalIrradiance = astro::magToIrradiance(appMag);
        float coreAlpha = std::min(1.0f, 2.0f * obj.brightness * pixelWeight);
        float tidalLogical = (2.0f * tidalSize / (distLy * m_pixelSize)) / pointScale;
        float coreArea = std::max(coreAlpha * m_formManager->getCenterTexMeanForForm(globular->getFormId())
                                  * tidalLogical * tidalLogical, 1.0e-12f);
        float coreShare = starCount > 0 ? pixelWeight : 1.0f;
        coreRadianceScale = (totalIrradiance * coreShare) / coreArea;

        if (starCount > 0)
        {
            float distMorph = std::min(distLy / 100.0f, 1.0f);
            float avgStarAlpha = std::min(1.0f, 2.0f * obj.brightness * std::max(0.15f, 1.0f - 0.5f * pixelWeight));
            double totalStarArea = 0.0;
            float spriteSize = 0.5f;
            int drawn = 0;
            int pow2 = 128;
            while (drawn < starCount)
            {
                int bucketEnd = drawn == 0 ? 128 : pow2;
                int count = std::min(bucketEnd - drawn, starCount - drawn);
                float logicalPx = std::max(2.0f * obj.brightness * spriteSize * size * distMorph, 1.0f / pointScale);
                totalStarArea += static_cast<double>(count) * logicalPx * logicalPx;
                drawn += count;
                if (drawn >= bucketEnd)
                {
                    pow2 <<= 1;
                    spriteSize *= kSpriteScaleFactor;
                }
            }
            float starArea = std::max(static_cast<float>(totalStarArea) * avgStarAlpha
                                      * m_formManager->getGlobularTexMean(), 1.0e-12f);
            starRadianceScale = (totalIrradiance * (1.0f - coreShare)) / starArea;
        }
    }

    tidalProg->use();
    tidalProg->setMVPMatrices(pr, mv);
    tidalProg->mat3Param("viewMat")        = m_viewMat;
    tidalProg->floatParam("brightness")    = obj.brightness;
    tidalProg->floatParam("pixelWeight")   = pixelWeight;
    tidalProg->floatParam("tidalSize")     = tidalSize;
    tidalProg->floatParam("radianceScale") = coreRadianceScale;
    tidalProg->samplerParam("colorTex")    = 0;
    tidalProg->samplerParam("tidalTex")    = 1;

    vo.draw(gl::VertexObject::Primitive::TriangleFan, 4);

    Eigen::Matrix3f mx = obj.globular->getOrientation().conjugate().toRotationMatrix() * Eigen::Scaling(tidalSize);

    globProg->use();
    globProg->setMVPMatrices(pr, mv);
    globProg->mat3Param("m")              = mx;
    globProg->vec3Param("offset")         = obj.offset;
    globProg->floatParam("brightness")    = obj.brightness;
    globProg->floatParam("pixelWeight")   = pixelWeight;
    globProg->floatParam("scale")         = size * pointScale;
    globProg->floatParam("radianceScale") = starRadianceScale;
    globProg->samplerParam("colorTex")    = 0;
    globProg->samplerParam("starTex")     = 2;

    vo.draw(gl::VertexObject::Primitive::Points, starCount, 4);
}

} // namespace celestia::render
