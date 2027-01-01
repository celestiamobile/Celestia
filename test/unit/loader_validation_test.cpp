// loader_validation_test.cpp
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <doctest.h>

#include <celengine/atmosphere.h>
#include <celengine/body.h>
#include <celengine/dsobrowser.h>
#include <celengine/dsodb.h>
#include <celengine/eclipse.h>
#include <celengine/galaxy.h>
#include <celengine/galaxyform.h>
#include <celengine/glsupport.h>
#include <celengine/location.h>
#include <celengine/render.h>
#include <celengine/resourcesystem.h>
#include <celengine/selection.h>
#include <celengine/simulation.h>
#include <celengine/starbrowser.h>
#include <celengine/stardb.h>
#include <celengine/surface.h>
#include <celengine/texmanager.h>
#include <celengine/terrain.h>
#include <celengine/terraintiles.h>
#include <celengine/surfaceregions.h>
#include <celengine/texture.h>
#include <celengine/texturetraits.h>
#include <celengine/universe.h>
#include <celengine/virtualtex.h>
#include <celimage/image.h>
#include <celimage/imageformats.h>
#include <celmath/frustum.h>
#include <celestia/celestiacore.h>
#include <celestia/celestiastate.h>
#include <celestia/configfile.h>
#include <celestia/progressnotifier.h>
#include <celestia/textinput.h>
#ifdef CELX
#include <celephem/scriptobject.h>
#endif
#include <celutil/associativearray.h>
#include <celutil/logger.h>

namespace
{

class TemporaryDirectory
{
public:
    TemporaryDirectory()
    {
        std::random_device random;
        const auto base = std::filesystem::temp_directory_path();
        for (int attempt = 0; attempt < 100; ++attempt)
        {
            path = base / ("celestia-loader-validation-" +
                           std::to_string(random()) + "-" +
                           std::to_string(random()));
            std::error_code ec;
            if (std::filesystem::create_directory(path, ec))
                return;
        }

        throw std::runtime_error("Failed to create temporary test directory");
    }

    ~TemporaryDirectory()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }

    std::filesystem::path getPath(std::string_view name) const
    {
        return path / name;
    }

private:
    std::filesystem::path path;
};

void
writeLE32(std::ostream& out, std::uint32_t value)
{
    std::array<char, 4> bytes{
        static_cast<char>(value),
        static_cast<char>(value >> 8),
        static_cast<char>(value >> 16),
        static_cast<char>(value >> 24),
    };
    out.write(bytes.data(), bytes.size());
}

void
writeDDS(const std::filesystem::path& path,
         std::uint32_t width,
         std::uint32_t height,
         std::uint32_t mipLevels,
         std::uint32_t fourCC,
         std::size_t payloadSize,
         celestia::engine::PixelFormat format = celestia::engine::PixelFormat::RGBA,
         std::uint32_t bgrPitch = 0)
{
    std::ofstream out(path, std::ios::binary);
    out.write("DDS ", 4);

    std::array<std::uint32_t, 31> header{};
    header[0] = 124;
    header[2] = height;
    header[3] = width;
    header[6] = mipLevels;
    header[18] = 32;
    header[20] = fourCC;
    if (fourCC == 0)
    {
        header[4] = width * 4;
        header[21] = 32;
        header[22] = 0x000000ff;
        header[23] = 0x0000ff00;
        header[24] = 0x00ff0000;
        header[25] = 0xff000000;
        if (format == celestia::engine::PixelFormat::BGRA || format == celestia::engine::PixelFormat::BGR)
            std::swap(header[22], header[24]);
        if (format == celestia::engine::PixelFormat::BGR)
        {
            header[1] = 0x8;
            header[4] = bgrPitch ? bgrPitch : (width * 3 + 3) & ~3u;
            header[21] = 24;
            header[25] = 0;
        }
    }
    for (std::uint32_t value : header)
        writeLE32(out, value);

    std::array<char, 32> payload{};
    REQUIRE(payloadSize <= payload.size());
    out.write(payload.data(), static_cast<std::streamsize>(payloadSize));
}

} // namespace

struct RendererDepthTest
{
    static float modelNear(Body& body, const Eigen::Vector3f& eye, float range)
    {
        using namespace celestia::engine;
        Renderer renderer;
        renderer.m_resourceSystem = std::make_shared<ResourceSystem>(1);
        renderer.m_textureManager = std::make_unique<TextureManager>(
            std::make_shared<TexturePaths>(), TextureResolution::medres, *renderer.m_resourceSystem);
        renderer.viewportWidth = 1920;
        renderer.viewportHeight = 1080;
        renderer.fov = 2.0f;
        renderer.pixelSize = 0.000032f;
        constexpr double now = 2451545.0;
        renderer.m_cameraOrientation = body.getEclipticToBodyFixed(now);
        const auto toWorld = renderer.m_cameraOrientation.conjugate().cast<float>();
        RenderListEntry planet{};
        planet.renderableType = RenderListEntry::RenderableBody;
        planet.body = &body;
        planet.position = toWorld * -eye;
        planet.centerZ = planet.position.z();
        planet.radius = body.getRadius();
        planet.discSizeInPixels = 10000.0f;
        RenderListEntry ship{};
        ship.renderableType = RenderListEntry::RenderableModel;
        ship.modelId = 1;
        ship.position = toWorld * Eigen::Vector3f(0, 0, -range);
        ship.centerZ = -range;
        ship.radius = 0.01f;
        ship.discSizeInPixels = 44.0f;
        renderer.renderList = {planet, ship};
        renderer.removeInvisibleItems(celestia::math::InfiniteFrustum(0.035f, 16.0f / 9.0f, 0.0001f), now);
        REQUIRE(renderer.renderList.size() == 2);
        renderer.buildDepthPartitions();
        for (const auto& interval : renderer.depthPartitions)
        {
            CHECK(interval.nearZ > interval.farZ);
            const auto [lo, hi] = detail::partitionDepthRange(renderer.depthPartitions, interval.index, true);
            CHECK(lo <= hi);
        }
        for (const auto& interval : renderer.depthPartitions)
            if (-interval.nearZ < range && -interval.farZ > range)
                return -interval.nearZ;
        return -1.0f;
    }
};

TEST_SUITE_BEGIN("Loader validation");

TEST_CASE("An oblate planet does not collapse the depth range of an approaching model")
{
    TemporaryDirectory directory;
    auto stars = directory.getPath("stars.stc");
    auto planets = directory.getPath("planets.ssc");
    auto config = directory.getPath("celestia.cfg");
    std::ofstream(stars) << R"(Star "Sol" { RA 0 Dec 0 Distance 1 SpectralType "G2V" AbsMag 4.83 })";
    std::ofstream(planets) << R"("Earth" "Sol" { SemiAxes [6378.1366 6378.1366 6356.7519]
        EllipticalOrbit { Period 1 SemiMajorAxis 1 } })";
    std::ofstream(config) << "Configuration { StarCatalogs [ \"" << stars.generic_string()
                          << "\" ] SolarSystemCatalogs [ \"" << planets.generic_string() << "\" ] }";
    // CelestiaCore destroys the shared logger, so restore it after core teardown.
    struct RestoreLogger
    {
        ~RestoreLogger() { celestia::util::CreateLogger(); }
    } restoreLogger;
    CelestiaCore core;
    REQUIRE(core.initSimulation(config));
    auto* earth = core.getSimulation()->findObjectFromPath("Sol/Earth").body();
    REQUIRE(earth != nullptr);
    const Eigen::Vector3f eye(-1981.6727f, 3849.4530f, 4677.7870f);
    REQUIRE(eye.norm() < earth->getRadius());
    const float distant = RendererDepthTest::modelNear(*earth, eye, 12.0f);
    CHECK(distant > 0.85f);
    CHECK(distant < 0.91f);
    const float close = RendererDepthTest::modelNear(*earth, eye, 0.075f);
    CHECK(close > 0.03f);
    CHECK(close < 0.065f);
    CHECK(RendererDepthTest::modelNear(*earth, {0, 0, earth->getRadius() + 100.0f}, 12.0f)
          == doctest::Approx(5.88f).epsilon(0.01));

    // At the surface the horizon can coincide with or fall inside the near-plane floor.
    const auto axes = earth->getSemiAxes();
    for (float radius : { 1.0f, 1737.0f })
    {
        earth->setSemiAxes(Eigen::Vector3f::Constant(radius));
        RendererDepthTest::modelNear(*earth, { 0, 0, radius - 0.001f }, 12.0f);
    }
    earth->setSemiAxes(axes);

    auto atmosphere = std::make_unique<Atmosphere>();
    atmosphere->height = 100.0f;
    GetBodyFeaturesManager()->setAtmosphere(earth, std::move(atmosphere));
    const float insideDome = RendererDepthTest::modelNear(*earth, eye, 12.0f);
    CHECK(insideDome > 0.0f);
    CHECK(insideDome < 0.002f);
    earth->setSemiAxes(Eigen::Vector3f::Constant(6378.0f));
    CHECK(RendererDepthTest::modelNear(*earth, {0, 0, 6379.0f}, 12.0f)
          == doctest::Approx(0.49f).epsilon(0.01));
}

TEST_CASE("Texture decode prepares upload pixels without changing material alpha")
{
    using namespace celestia::engine;
    namespace gl = celestia::gl;
    struct RestoreOptions
    {
        bool rgb = gl::expandRGB8ToRGBA8;
        bool luminance = gl::expandLuminanceToRGBA8;
        bool sr8 = gl::EXT_texture_sRGB_R8;
        int maxSize = gl::maxTextureSize;
        ~RestoreOptions()
        {
            gl::expandRGB8ToRGBA8 = rgb;
            gl::expandLuminanceToRGBA8 = luminance;
            gl::EXT_texture_sRGB_R8 = sr8;
            gl::maxTextureSize = maxSize;
        }
    } restore;
    gl::expandRGB8ToRGBA8 = true;
    gl::expandLuminanceToRGBA8 = false;

    SUBCASE("Raster decode handles padded RGB rows before upload")
    {
        TemporaryDirectory directory;
        TextureInfo info{};
        info.path = directory.getPath("color.png");
        info.flags = TextureFlags::LinearColorspace;
        Image source(PixelFormat::RGB, 3, 2);
        auto* row = source.getPixelRow(1);
        row[0] = std::byte{23};
        row[1] = std::byte{45};
        row[2] = std::byte{67};
        row[3] = std::byte{89};
        REQUIRE(source.save(info.path, ContentType::PNG));
        ResourceSystem cpuOnly(1);
        TextureTraits traits(nullptr, nullptr, TextureResolution::medres, &cpuOnly);
        auto decoded = traits.decode(info);
        REQUIRE(decoded);
        REQUIRE(decoded->image);
        REQUIRE(decoded->image->getFormat() == PixelFormat::RGBA);
        CHECK_FALSE(decoded->image->hasSourceAlpha());
        const auto* dst = decoded->image->getPixelRow(1);
        CHECK(std::equal(row, row + 3, dst));
        CHECK(dst[3] == std::byte{255});
        auto tile = source.expandedTileRGBA(1, 0, 2, 2);
        CHECK(std::equal(row + 3, row + 6, tile.getPixelRow(1)));
        CHECK(tile.getPixelRow(1)[3] == std::byte{255});
    }
    SUBCASE("Precomputed surface mipmaps keep their colorspace and small padded levels")
    {
        Image image(PixelFormat::sRGB, 4, 4, 3);
        image.getMipLevel(1)[8] = std::byte{71};
        image.getMipLevel(2)[2] = std::byte{93};
        gl::expandRGB8ToRGBA8 = false;
        PrepareTextureForUpload(image, Texture::DefaultMipMaps);
        CHECK(image.getFormat() == PixelFormat::sRGB);
        gl::expandRGB8ToRGBA8 = true;
        PrepareTextureForUpload(image, Texture::DefaultMipMaps);
        REQUIRE(image.getFormat() == PixelFormat::sRGBA);
        CHECK_FALSE(image.hasSourceAlpha());
        REQUIRE(image.getMipLevelCount() == 3);
        CHECK(image.getMipLevel(1)[8] == std::byte{71});
        CHECK(image.getMipLevel(2)[2] == std::byte{93});
        CHECK(image.getMipLevel(2)[3] == std::byte{255});
    }
    SUBCASE("Expansion skips mip levels that will not be uploaded")
    {
        Image incomplete(PixelFormat::RGB, 4, 4, 2);
        PrepareTextureForUpload(incomplete, Texture::DefaultMipMaps);
        CHECK(incomplete.getMipLevelCount() == 1);
        Image disabled(PixelFormat::RGB, 4, 4, 3);
        PrepareTextureForUpload(disabled, Texture::NoMipMaps);
        CHECK(disabled.getMipLevelCount() == 1);
        gl::maxTextureSize = 4;
        Image tiled(PixelFormat::RGB, 8, 4, 4);
        tiled.getPixelRow(3)[21] = std::byte{57};
        DecodedTexture decoded;
        decoded.prepare(tiled, Texture::DefaultMipMaps);
        REQUIRE(tiled.getFormat() == PixelFormat::RGBA);
        CHECK(tiled.getMipLevelCount() == 1);
        CHECK_FALSE(tiled.hasSourceAlpha());
        CHECK(tiled.getPixelRow(3)[28] == std::byte{57});
        REQUIRE(decoded.expansion);
        CHECK(decoded.expansion->bytes == 8 * 4 * 4);
    }
    SUBCASE("Tiled sources larger than the staging budget stay compact")
    {
        gl::maxTextureSize = 4096;
        gl::expandLuminanceToRGBA8 = true;
        Image tiled(PixelFormat::Luminance, 8192, 1025);
        DecodedTexture decoded;
        decoded.prepare(tiled, Texture::DefaultMipMaps);
        CHECK_FALSE(decoded.expansion);
        CHECK(tiled.getFormat() == PixelFormat::Luminance);
    }
    SUBCASE("Queued expansion releases its budget when a result is discarded")
    {
        Image small(PixelFormat::RGB, 4, 4);
        DecodedTexture other;
        {
            gl::expandLuminanceToRGBA8 = true;
            Image large(PixelFormat::Luminance, 4096, 2048);
            DecodedTexture pending;
            pending.prepare(large, Texture::NoMipMaps);
            REQUIRE(large.getFormat() == PixelFormat::RGBA);
            other.prepare(small, Texture::NoMipMaps);
            CHECK(small.getFormat() == PixelFormat::RGB);
        }
        other.prepare(small, Texture::NoMipMaps);
        CHECK(small.getFormat() == PixelFormat::RGBA);
    }
    SUBCASE("Height maps must fit before expansion")
    {
        celestia::util::CreateLogger();
        TemporaryDirectory directory;
        TextureInfo info{};
        info.path = directory.getPath("height.png");
        info.flags = TextureFlags::HeightMap;
        Image source(PixelFormat::RGB, 128, 64);
        REQUIRE(source.save(info.path, ContentType::PNG));
        TextureTraits traits(nullptr, nullptr, TextureResolution::medres);
        gl::expandLuminanceToRGBA8 = true;
        gl::maxTextureSize = 64;
        CHECK_FALSE(traits.decode(info));
        gl::maxTextureSize = 128;
        auto decoded = traits.decode(info);
        REQUIRE(decoded);
        REQUIRE(decoded->terrain);
        CHECK(decoded->terrain->image->getFormat() == PixelFormat::RGBA);
        CHECK(decoded->terrain->bounds.wideLevels.empty());
    }
    SUBCASE("Luminance alpha keeps the low height byte; RG8 does not expand")
    {
        Image image(PixelFormat::LumAlpha, 1, 1);
        image.getPixels()[0] = std::byte{12};
        image.getPixels()[1] = std::byte{34};
        PrepareTextureForUpload(image, Texture::NoMipMaps);
        CHECK(image.getFormat() == PixelFormat::LumAlpha);
        gl::expandLuminanceToRGBA8 = true;
        PrepareTextureForUpload(image, Texture::NoMipMaps);
        REQUIRE(image.getFormat() == PixelFormat::RGBA);
        CHECK(image.hasSourceAlpha());
        CHECK(image.getPixels()[2] == std::byte{12});
        CHECK(image.getPixels()[3] == std::byte{34});
        Image normal(PixelFormat::RG8, 4, 4);
        PrepareTextureForUpload(normal, Texture::DefaultMipMaps);
        CHECK(normal.getFormat() == PixelFormat::RG8);
        Image atlas(PixelFormat::R8, 3, 2);
        PrepareTextureForUpload(atlas, Texture::NoMipMaps);
        CHECK(atlas.getFormat() == PixelFormat::R8);
        CHECK(atlas.getComponents() == 1);
    }
    SUBCASE("Single-channel sRGB uses native red uploads when supported")
    {
        gl::EXT_texture_sRGB_R8 = true;
        Image image(PixelFormat::sLuminance, 4, 4);
        PrepareTextureForUpload(image, Texture::NoMipMaps);
        CHECK(image.getFormat() == PixelFormat::sLuminance);
        PrepareTextureForUpload(image, Texture::DefaultMipMaps);
        CHECK(image.getFormat() == (gl::IsEmbedded ? PixelFormat::sRGBA : PixelFormat::sLuminance));
        CHECK_FALSE(image.hasSourceAlpha());
    }
}

TEST_CASE("DDS loader rejects truncated pixel data")
{
    TemporaryDirectory directory;
    auto path = directory.getPath("truncated.dds");
    writeDDS(path, 1, 1, 1, 0, 3);
    std::unique_ptr<celestia::engine::Image> image(
        celestia::engine::LoadDDSImage(path));
    CHECK(image == nullptr);
}

TEST_CASE("DDS loader accepts complete pixel data")
{
    TemporaryDirectory directory;
    auto path = directory.getPath("complete.dds");
    writeDDS(path, 1, 1, 1, 0, 4);
    std::unique_ptr<celestia::engine::Image> image(
        celestia::engine::LoadDDSImage(path));
    REQUIRE(image != nullptr);
    CHECK(image->getWidth() == 1);
    CHECK(image->getHeight() == 1);
}

TEST_CASE("Image mip rows use their own padded width")
{
    using namespace celestia::engine;
    Image image(PixelFormat::BGR, 6, 8, 4);
    CHECK(image.getPixelRow(1, 2) - image.getMipLevel(1) == 24);
    CHECK(image.getPixelRow(2, 1) - image.getMipLevel(2) == 4);

    Image empty(PixelFormat::RGBA, 4, 4, 0);
    CHECK(empty.getPixelRow(0) == nullptr);
    CHECK(empty.getPixelRow(0, 0) == nullptr);
}

TEST_CASE("BGRA terrain and regional maps use logical channel order")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    const auto path = directory.getPath("channels.dds");
    writeDDS(path, 1, 1, 1, 0, 0, PixelFormat::BGRA);
    std::ofstream(path, std::ios::binary | std::ios::app).write("abcd", 4);
    auto height = loadHeightImage(path);
    REQUIRE(height != nullptr);
    CHECK(height->getPixels()[0] == std::byte{'c'});
    for (auto map : { RegionMap::Normal, RegionMap::Surface })
    {
        auto tile = SurfaceRegions::loadMaterial(path, map, 1);
        REQUIRE(tile != nullptr);
        CHECK(tile->getPixels()[0] == std::byte{'c'});
        CHECK(tile->getPixels()[1] == std::byte{'b'});
        if (map == RegionMap::Surface)
            CHECK(tile->getPixels()[2] == std::byte{'a'});
    }
}

TEST_CASE("Regional surface conversion preserves authored mip colors")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    const auto path = directory.getPath("mips.dds");
    for (auto format : { PixelFormat::BGRA, PixelFormat::BGR })
    {
        writeDDS(path, 2, 2, 2, 0, 16, format);
        std::ofstream(path, std::ios::binary | std::ios::app).write("abcd", 4);
        auto tile = SurfaceRegions::loadMaterial(path, RegionMap::Surface, 2);
        REQUIRE(tile != nullptr);
        CHECK(tile->getFormat() == PixelFormat::sRGB);
        REQUIRE(tile->getMipLevelCount() == 2);
        CHECK(tile->getMipLevel(1)[0] == std::byte{'c'});
        CHECK(tile->getMipLevel(1)[2] == std::byte{'a'});
    }

    writeDDS(path, 4, 4, 2, 0, 0, PixelFormat::BGRA);
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        std::array<char, 64> base{};
        out.write(base.data(), base.size());
        out.write("abcdabcdabcdabcd", 16);
    }
    auto tile = SurfaceRegions::loadMaterial(path, RegionMap::Surface, 4);
    REQUIRE(tile != nullptr);
    REQUIRE(tile->getMipLevelCount() == 3);
    CHECK(tile->getMipLevel(1)[0] == std::byte{'c'});
    CHECK(tile->getMipLevel(2)[0] == std::byte{'c'});
}

TEST_CASE("BGR height maps use the same red channel as RGB")
{
    using namespace celestia::engine;
    Image rgb(PixelFormat::RGB, 3, 2);
    for (auto format : { PixelFormat::BGR, PixelFormat::BGRA })
    {
        Image bgr(format, 3, 2);
        for (int y = 0; y < 2; ++y)
        {
            for (int x = 0; x < 3; ++x)
            {
                const auto height = static_cast<std::byte>(x * 50 + y * 100);
                rgb.getPixelRow(y)[x * 3] = height;
                bgr.getPixelRow(y)[x * bgr.getComponents() + 2] = height;
            }
        }
        for (bool wrap : { false, true })
        {
            auto expected = rgb.computeNormalMap(1.0f, wrap);
            auto actual = bgr.computeNormalMap(1.0f, wrap);
            CHECK(std::equal(expected->getPixels(), expected->getPixels() + expected->getSize(), actual->getPixels()));
        }
    }
}

TEST_CASE("Single-pixel BGR maps expand in RGB order and have a flat normal")
{
    using namespace celestia::engine;
    for (auto format : { PixelFormat::BGR, PixelFormat::BGRA })
    {
        Image image(format, 1, 1);
        const std::array pixel{ std::byte{10}, std::byte{20}, std::byte{30}, std::byte{40} };
        std::copy_n(pixel.begin(), image.getComponents(), image.getPixels());
        const auto expanded = image.expandedRGBA(1);
        CHECK(expanded.getPixels()[0] == pixel[2]);
        CHECK(expanded.getPixels()[1] == pixel[1]);
        CHECK(expanded.getPixels()[2] == pixel[0]);
        CHECK(expanded.getPixels()[3] == (format == PixelFormat::BGRA ? pixel[3] : std::byte{255}));
        auto normal = image.computeNormalMap(1.0f, false);
        REQUIRE(normal != nullptr);
        CHECK(normal->getPixels()[2] == std::byte{255});
    }
}

TEST_CASE("Fitting expanded mesh textures preserves material alpha")
{
    using namespace celestia::engine;
    for (int levels : { 1, 2 })
    {
        Image rgb(PixelFormat::RGB, 4, 4, levels);
        auto fitted = fitMeshTexture(std::make_unique<Image>(rgb.expandedRGBA(levels)), 2);
        REQUIRE(fitted != nullptr);
        CHECK_FALSE(fitted->hasSourceAlpha());
    }
}

TEST_CASE("BGR DDS decoding does not require native BGR uploads")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    auto path = directory.getPath("bgr.dds");
    int width = 6;
    bool padded = false;
    SUBCASE("Packed rows") { width = 6; }
    SUBCASE("DWORD-aligned rows") { padded = true; }
    SUBCASE("Aligned base with packed mip levels") { width = 4; }
    SUBCASE("Aligned base with padded mip levels")
    {
        width = 4;
        padded = true;
    }
    writeDDS(path, width, 3, 3, 0, 0, PixelFormat::BGR, 3 * width + (padded ? width % 4 : 0));
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        for (int pixels : { width, width, width, width / 2, 1 })
        {
            for (int x = 0; x < pixels; ++x)
                out.write("abc", 3);
            if (padded)
                out.write("\0\0\0", pixels % 4);
        }
    }
    auto image = LoadDDSImage(path);
    REQUIRE(image != nullptr);
    REQUIRE(image->getFormat() == PixelFormat::BGR);
    auto fitted = LoadDDSImage(path, { .maxTextureSize = 3, .oversize = DDSOversize::Resize, .mipmaps = false });
    REQUIRE(fitted != nullptr);
    CHECK(fitted->getWidth() == width / 2);
    CHECK(fitted->getMipLevelCount() == 1);
    CHECK(fitted->getPixels()[0] == std::byte{'a'});
    const auto expanded = image->expandedRGBA(3);
    for (int mip = 0; mip < 3; ++mip)
    {
        const auto* pixel = expanded.getMipLevel(mip) + expanded.getMipLevelSize(mip) - 4;
        CHECK(pixel[0] == std::byte{'c'});
        CHECK(pixel[1] == std::byte{'b'});
        CHECK(pixel[2] == std::byte{'a'});
        CHECK(pixel[3] == std::byte{255});
    }
}

TEST_CASE("Packed DDS galaxy templates read the logical red channel across padded rows")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    auto path = directory.getPath("galaxy.dds");
    writeDDS(path, 6, 3, 1, 0, 0, PixelFormat::BGR, 18);
    std::array<char, 54> pixels{};
    pixels[0] = 100;
    pixels.back() = 100;
    std::ofstream(path, std::ios::binary | std::ios::app).write(pixels.data(), pixels.size());
    GalacticFormManager forms;
    auto* form = forms.getForm(forms.getCustomForm(path));
    REQUIRE(form);
    REQUIRE(form->blobs.size() == 1);
    CHECK(form->blobs.front().position.x() > 0.4f);
    CHECK(form->blobs.front().position.z() < -0.3f);
}

TEST_CASE("Regional DDS normals use red and green from BGR data")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    auto path = directory.getPath("normal.dds");
    writeDDS(path, 1, 1, 1, 0, 0, PixelFormat::BGR, 3);
    std::ofstream(path, std::ios::binary | std::ios::app).write("abc", 3);
    auto normal = SurfaceRegions::loadMaterial(path, RegionMap::Normal, 1);
    REQUIRE(normal != nullptr);
    CHECK(normal->getPixels()[0] == std::byte{'c'});
    CHECK(normal->getPixels()[1] == std::byte{'b'});
}

TEST_CASE("DDS base-only loading skips uncompressed lower levels")
{
    TemporaryDirectory directory;
    auto path = directory.getPath("base.dds");
    writeDDS(path, 2, 2, 2, 0, 20);
    auto image = celestia::engine::LoadDDSImage(path, { .mipmaps = false });
    REQUIRE(image != nullptr);
    CHECK(image->getMipLevelCount() == 1);
    auto tiled = celestia::engine::LoadDDSImage(path, { .maxTextureSize = 1 });
    REQUIRE(tiled != nullptr);
    CHECK(tiled->getWidth() == 2);
    CHECK(tiled->getMipLevelCount() == 1);
}

TEST_CASE("Software DDS decoding makes progress while RGB expansion storage is occupied")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    TextureInfo info{};
    info.path = directory.getPath("staged.dds");
    writeDDS(info.path, 4, 4, 1, 0x35545844, 16);
    ResourceSystem system(1);
    TextureTraits traits(nullptr, nullptr, TextureResolution::medres, &system);
    {
        DecodedTexture pending;
        REQUIRE(pending.reserveExpansion(32 * 1024 * 1024));
        auto decoded = traits.decode(info);
        REQUIRE(decoded);
        CHECK(decoded->image);
    }
    auto decoded = traits.decode(info);
    REQUIRE(decoded);
    CHECK(decoded->image);
}

TEST_CASE("Block-aligned BC uploads retain native DDS levels without GL capabilities")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    const auto path = directory.getPath("native.dds");
    const DDSOptions options{ .blockAlignedBC = true, .maxTextureSize = 64 };

    writeDDS(path, 8, 4, 2, 0x31545844, 24);
    auto image = LoadDDSImage(path, options);
    REQUIRE(image);
    CHECK(image->getFormat() == PixelFormat::DXT1_sRGBA);
    CHECK(image->getMipLevelCount() == 1);

    writeDDS(path, 4, 4, 3, 0x31545844, 24);
    image = LoadDDSImage(path, options);
    REQUIRE(image);
    CHECK(image->getFormat() == PixelFormat::DXT1_sRGBA);
    REQUIRE(image->getMipLevelCount() == 3);
    CHECK(image->getMipLevelSize(2) == 8);

    writeDDS(path, 7, 4, 1, 0x31545844, 16);
    image = LoadDDSImage(path, options);
    REQUIRE(image);
    CHECK(image->getFormat() == PixelFormat::sRGBA);

    auto writeBC7 = [&](int width)
    {
        writeDDS(path, width, 4, 1, 0x30315844, 0);
        std::ofstream out(path, std::ios::binary | std::ios::app);
        writeLE32(out, 99); // DXGI_FORMAT_BC7_UNORM_SRGB
        for (auto value : { 3, 0, 1, 0, 0, 0, 0, 0 })
            writeLE32(out, value);
    };
    writeBC7(4);
    image = LoadDDSImage(path, options);
    REQUIRE(image);
    CHECK(image->getFormat() == PixelFormat::BC7_sRGBA);
    CHECK_FALSE(LoadDDSImage(path, { .requireUncompressed = true, .blockAlignedBC = true }));
    writeBC7(3);
    CHECK_FALSE(LoadDDSImage(path, options));
}

TEST_CASE("Software DXT1 distinguishes opaque black from the transparent selector")
{
    TemporaryDirectory directory;
    auto path = directory.getPath("black.dds");
    writeDDS(path, 4, 4, 1, 0x31545844, 0);
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        writeLE32(out, 0xffff0000u);
        writeLE32(out, 3u << 2);
    }
    auto image = celestia::engine::LoadDDSImage(path, { .requireUncompressed = true });
    REQUIRE(image != nullptr);
    CHECK_FALSE(image->hasSourceAlpha());
    REQUIRE(image->getComponents() == 4);
    CHECK(image->getPixels()[3] == std::byte{255});
    CHECK(image->getPixels()[7] == std::byte{0});
}

TEST_CASE("Software DXT1 decoding respects partial blocks and RGBA rows")
{
    TemporaryDirectory directory;
    auto path = directory.getPath("partial.dds");
    writeDDS(path, 6, 3, 1, 0x31545844, 0);
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        for (auto color : { 0xf800u, 0x07e0u })
        {
            writeLE32(out, color);
            writeLE32(out, 0);
        }
    }
    auto image = celestia::engine::LoadDDSImage(path, { .requireUncompressed = true });
    REQUIRE(image != nullptr);
    REQUIRE(image->getComponents() == 4);
    for (int y = 0; y < 3; ++y)
    {
        const auto* row = image->getPixelRow(y);
        CHECK(row[0] == std::byte{255});
        CHECK(row[4 * 3] == std::byte{255});
        CHECK(row[4 * 4 + 1] == std::byte{255});
        CHECK(row[4 * 5 + 1] == std::byte{255});
    }
}

TEST_CASE("DXT5 retains a complete base image when the final mip is missing")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    auto path = directory.getPath("incomplete.dxt5nm");
    for (bool software : { false, true })
    {
        CAPTURE(software);
        std::size_t reserved = 0;
        const DDSOptions options{
            .requireUncompressed = software,
            .blockAlignedBC = true,
            .reserve = [&](std::size_t bytes) { reserved = bytes; return true; },
        };
        writeDDS(path, 4, 4, 3, 0x35545844, 0);
        std::array<char, 32> blocks{ 96 }; // First DXT5 alpha endpoint; all selectors are zero.
        blocks[16] = 32;
        std::ofstream(path, std::ios::binary | std::ios::app).write(blocks.data(), blocks.size());
        auto image = LoadDDSImage(path, options);
        CHECK(image != nullptr);
        if (image)
        {
            CHECK(image->getMipLevelCount() == 1);
            CHECK(image->isCompressed() == !software);
            CHECK(image->getPixels()[software ? 3 : 0] == std::byte{96});
            CHECK(image->getMipLevel(1) == nullptr);
            CHECK(static_cast<std::size_t>(image->getSize()) == reserved);
            CHECK(image->getPixels()[image->getMipLevelSize(0)] == std::byte{});
        }

        writeDDS(path, 4, 4, 3, 0x35545844, 15);
        CHECK_FALSE(LoadDDSImage(path, options));
    }
}

TEST_CASE("Software DDS decoding skips oversized mip levels before decompression")
{
    using celestia::engine::DDSOversize;
    TemporaryDirectory directory;
    auto path = directory.getPath("mips.dds");
    writeDDS(path, 10, 3, 4, 0x31545844, 0);
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        for (auto color : { 0xf800u, 0xf800u, 0xf800u, 0x07e0u, 0x07e0u, 0x001fu, 0xf800u })
        {
            writeLE32(out, color);
            writeLE32(out, 0);
        }
    }
    auto pixels = celestia::engine::Image::loadPixels(path);
    REQUIRE(pixels);
    CHECK(pixels->getMipLevelCount() == 1);
    CHECK(pixels->getPixels()[0] == std::byte{255});
    auto image = celestia::engine::LoadDDSImage(path, { .requireUncompressed = true, .maxTextureSize = 8 });
    REQUIRE(image != nullptr);
    CHECK(image->getWidth() == 10);
    CHECK(image->getMipLevelCount() == 1);
    image = celestia::engine::LoadDDSImage(path, { .requireUncompressed = true, .mipmaps = false });
    REQUIRE(image != nullptr);
    CHECK(image->getMipLevelCount() == 1);
    image = celestia::engine::LoadDDSImage(path, { .requireUncompressed = true, .maxTextureSize = 8, .oversize = DDSOversize::Resize });
    REQUIRE(image != nullptr);
    CHECK(image->getWidth() == 5);
    CHECK(image->getHeight() == 1);
    CHECK(image->getPixels()[1] == std::byte{255});
    image = celestia::engine::LoadDDSImage(path, { .requireUncompressed = true, .maxTextureSize = 4, .oversize = DDSOversize::Reject });
    REQUIRE(image != nullptr);
    CHECK(image->getWidth() == 2);
    CHECK(image->getPixels()[2] == std::byte{255});
    REQUIRE(image->getMipLevelCount() == 2);
    CHECK(image->getMipLevel(1)[0] == std::byte{255});

    std::size_t requested = 0;
    auto denied = celestia::engine::LoadDDSImage(path, {
        .requireUncompressed = true, .maxTextureSize = 4, .oversize = DDSOversize::Reject,
        .reserve = [&](std::size_t bytes) { requested = bytes; return false; },
    });
    CHECK_FALSE(denied);
    CHECK(requested == static_cast<std::size_t>(image->getSize()));

    writeDDS(path, 8, 4, 1, 0x31545844, 16);
    CHECK_FALSE(celestia::engine::LoadDDSImage(path, { .maxTextureSize = 4, .oversize = DDSOversize::Reject }));
    image = celestia::engine::LoadDDSImage(path, { .maxTextureSize = 4, .oversize = DDSOversize::Resize });
    REQUIRE(image != nullptr);
    CHECK_FALSE(image->isCompressed());
}

TEST_CASE("DDS mip rows use their own padded width")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    const auto path = directory.getPath("rows.dds");
    writeDDS(path, 6, 8, 4, 0, 0, PixelFormat::BGR, 20);
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        std::array<char, 20 * 8 + 12 * 4 + 4 * 2 + 4> rows{};
        out.write(rows.data(), rows.size());
    }
    auto image = LoadDDSImage(path, { .requireUncompressed = true });
    REQUIRE(image != nullptr);
    REQUIRE(image->getMipLevelCount() == 4);
    CHECK(image->getPixelRow(1, 2) - image->getMipLevel(1) == 24);
    CHECK(image->getPixelRow(1, 3) - image->getMipLevel(1) == 36);
}

TEST_CASE("DXT5 normal map encoding survives software decompression")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    TextureTraits traits(nullptr, nullptr, TextureResolution::medres);
    TextureInfo info{};
    info.path = directory.getPath("normal.dxt5nm");
    writeDDS(info.path, 4, 4, 1, 0x35545844, 0);
    {
        std::ofstream out(info.path, std::ios::binary | std::ios::app);
        writeLE32(out, 160);
        writeLE32(out, 0);
        writeLE32(out, 0x0400);
        writeLE32(out, 0);
    }
    auto decoded = traits.decode(info);
    REQUIRE(decoded);
    REQUIRE(decoded->image);
    CHECK(decoded->dxt5NormalMap);
    REQUIRE(decoded->image->getFormat() == PixelFormat::RGBA);
    CHECK(decoded->image->getPixels()[3] == std::byte{160});
    CHECK(decoded->image->getPixels()[1] == std::byte{130});
    auto normal = SurfaceRegions::loadMaterial(info.path, RegionMap::Normal, 4);
    REQUIRE(normal);
    CHECK(normal->getPixels()[0] == std::byte{160});
    CHECK(normal->getPixels()[1] == std::byte{130});

    auto colorPath = directory.getPath("color.dds");
    std::filesystem::copy_file(info.path, colorPath);
    info.path = colorPath;
    auto color = traits.decode(info);
    REQUIRE(color);
    CHECK_FALSE(color->dxt5NormalMap);
}

TEST_CASE("Regional DXT5 validates the base before reserving and completing authored mips")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    auto path = directory.getPath("surface.dds");
    writeDDS(path, 4, 4, 2, 0x35545844, 0);
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        for (auto color : { 0x0400, 0x001f })
        {
            writeLE32(out, 160);
            writeLE32(out, 0);
            writeLE32(out, color);
            writeLE32(out, 0);
        }
    }
    auto decoded = LoadDDSImage(path, { .requireUncompressed = true });
    REQUIRE(decoded);
    CHECK(decoded->getMipLevelCount() == 2);
    if (decoded->getMipLevelCount() == 2)
        CHECK(decoded->getMipLevel(1)[2] == std::byte{255});
    std::size_t bytes = 0;
    auto reserve = [&](std::size_t size) { bytes = size; return true; };
    CHECK_FALSE(LoadDDSImage(path, { .requireUncompressed = true, .maxTextureSize = 2,
                                     .oversize = DDSOversize::ExactSquare, .reserve = reserve }));
    CHECK(bytes == 0);
    CHECK_FALSE(loadHeightImage(path, 2));
    CHECK_FALSE(loadHeightImage(path, 8));
    CHECK(loadHeightImage(path, 4));
    CHECK_FALSE(SurfaceRegions::loadMaterial(path, RegionMap::Surface, 2, reserve));
    CHECK(bytes == 0);
    auto tile = SurfaceRegions::loadMaterial(path, RegionMap::Surface, 4, reserve);
    REQUIRE(tile);
    CHECK(bytes >= 4 * (16 + 4 + 1));
    REQUIRE(tile->getMipLevelCount() == 3);
    CHECK(tile->getMipLevel(0)[2] == std::byte{0});
    CHECK(tile->getMipLevel(1)[2] == std::byte{255});
    CHECK(tile->getMipLevel(2)[2] == std::byte{255});
    for (auto map : { RegionMap::Normal, RegionMap::Albedo })
    {
        bytes = 0;
        auto linear = SurfaceRegions::loadMaterial(path, map, 4, reserve);
        REQUIRE(linear);
        CHECK(bytes >= 4 * (16 + 4 + 1));
        CHECK(linear->getMipLevelCount() == 3);
        if (linear->getMipLevelCount() == 3)
        {
            CHECK(linear->getMipLevel(0)[1] == std::byte{130});
            CHECK(linear->getMipLevel(1)[1] == std::byte{0});
            CHECK(linear->getMipLevel(2)[1] == std::byte{0});
        }
    }
}

TEST_CASE("DXT3 always uses four colors, even with ascending endpoints")
{
    TemporaryDirectory directory;
    auto path = directory.getPath("ascending.dds");
    writeDDS(path, 4, 4, 1, 0x33545844, 0);
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        writeLE32(out, 0x76543210);
        writeLE32(out, 0xfedcba98);
        writeLE32(out, 0xffff0000);
        writeLE32(out, 0xe4e4e4e4);
    }
    auto image = celestia::engine::LoadDDSImage(path, { .requireUncompressed = true });
    REQUIRE(image != nullptr);
    const auto* row = image->getPixelRow(0);
    CHECK(row[8] == std::byte{85});
    CHECK(row[12] == std::byte{170});
    CHECK(row[15] == std::byte{51});
}

TEST_CASE("DDS loader rejects excessive mip levels")
{
    TemporaryDirectory directory;
    auto path = directory.getPath("excessive-mips.dds");
    writeDDS(path, 1, 1, 32, 0, 4);
    std::unique_ptr<celestia::engine::Image> image(
        celestia::engine::LoadDDSImage(path));
    CHECK(image == nullptr);
}

TEST_CASE("Virtual texture loader rejects unsafe dimensions")
{
    TemporaryDirectory directory;
    auto path = directory.getPath("invalid.ctx");
    {
        std::ofstream out(path);
        out << "VirtualTexture { ImageDirectory \".\" BaseSplit 18 TileSize 64 }";
    }

    auto texture = LoadVirtualTexture(path, Texture::DefaultColorspace);
    CHECK(texture == nullptr);
}

TEST_CASE("Terrain updates preserve valid height and ground albedo settings")
{
    using namespace celestia;
    TemporaryDirectory directory;
    const auto root = directory.getPath("");
    const auto textures = root / "textures/medres";
    std::filesystem::create_directories(textures);
    std::ofstream(textures / "height.png");
    std::ofstream(textures / "ground.png");
    std::ofstream(textures / "other.png");
    engine::TexturePaths paths;
    Surface surface;
    util::AssociativeArray initial;
    initial.addValue("HeightMapMaxElevation", util::Value(2.0));
    engine::readTerrain(surface, initial, paths, root, "height.png");
    REQUIRE(surface.heightTexture != util::TextureHandle::Invalid);

    engine::readTerrain(surface, {}, paths, root, std::nullopt, "ground.png");
    const auto ground = surface.groundAlbedoTexture;
    engine::TextureInfo info;
    REQUIRE(paths.getInfo(ground, engine::TextureResolution::medres, info));
    CHECK(util::is_set(info.flags, engine::TextureFlags::LinearColorspace));
    CHECK_FALSE(util::is_set(info.flags, engine::TextureFlags::WrapTexture));

    engine::readTerrain(surface, {}, paths, root, std::nullopt, "missing.png");
    CHECK(surface.groundAlbedoTexture == ground);

    auto cleared = surface;
    engine::readTerrain(cleared, {}, paths, root, std::nullopt, "");
    CHECK(cleared.groundAlbedoTexture == util::TextureHandle::Invalid);
    CHECK(cleared.heightTexture == surface.heightTexture);

    auto replaced = surface;
    engine::readTerrain(replaced, {}, paths, root, "other.png", "missing.png");
    CHECK(replaced.heightTexture != surface.heightTexture);
    CHECK(replaced.groundAlbedoTexture == util::TextureHandle::Invalid);

    util::AssociativeArray invalid;
    invalid.addValue("HeightMapMinElevation", util::Value(3.0));
    engine::readTerrain(surface, invalid, paths, root, std::nullopt, "");
    CHECK(surface.heightMinElevation == 0.0f);
    CHECK(surface.groundAlbedoTexture == ground);

    engine::readTerrain(surface, {}, paths, {}, std::filesystem::path{});
    CHECK(surface.heightTexture == util::TextureHandle::Invalid);
    CHECK(surface.groundAlbedoTexture == util::TextureHandle::Invalid);
}

TEST_CASE("SSC surface regions compose independent pyramids by geography, datum and load order")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    auto stars = directory.getPath("stars.stc");
    auto planets = directory.getPath("planets.ssc");
    auto config = directory.getPath("celestia.cfg");
    auto extras = directory.getPath("extras");
    std::ofstream(stars) << R"(Star "Sol" { RA 0 Dec 0 Distance 1 SpectralType "G2V" AbsMag 4.83 })";
    std::ofstream(planets) << R"("Earth" "Sol" { Radius 6378 EllipticalOrbit { Period 1 SemiMajorAxis 1 } })";
    std::ofstream(config) << "Configuration { StarCatalogs [ \"" << stars.generic_string()
                          << "\" ] SolarSystemCatalogs [ \"" << planets.generic_string()
                          << "\" ] ExtrasDirectories [ \"" << extras.generic_string() << "\" ] }";
    auto survey = [&](const char* folder, const char* name, int size, const char* properties)
    {
        auto root = extras / folder;
        auto textures = root / "textures/medres";
        std::filesystem::create_directories(textures / "tiles/level0");
        std::ofstream(textures / "dem.ctx") << "VirtualTexture { ImageDirectory \"tiles\" BaseSplit 0 TileSize "
                                           << size << " TileType \"png\" }";
        Image tile(PixelFormat::RGB, size, size);
        std::fill_n(tile.getPixels(), tile.getSize(), std::byte{255});
        if (std::string_view(name) != "A")
            REQUIRE(tile.save(textures / "tiles/level0/tx_0_0.png", ContentType::PNG));
        if (std::string_view(name) != "C")
            REQUIRE(tile.save(textures / "tiles/level0/tx_1_0.png", ContentType::PNG));
        std::ofstream(root / "region.ssc") << "SurfaceRegion \"" << name << "\" \"Sol/Earth\" { "
                                          << "HeightMap \"dem.ctx\" HeightMapMinElevation 0 " << properties << " }";
    };
    survey("00", "Empty", 128, "HeightMapMaxElevation 100");
    auto empty = extras / "00/textures/medres/tiles/level0";
    std::filesystem::rename(empty / "tx_0_0.png", empty / "tx_0_0.png.bak");
    std::filesystem::rename(empty / "tx_1_0.png", empty / "tx_1_0.jpg");
    survey("01", "B", 64, "HeightMapMaxElevation 10");
    survey("02", "A", 64, "HeightMapMaxElevation 0.04 ElevationOffset -0.015");
    survey("03", "C", 64, "HeightMapMaxElevation 2");
    survey("04", "Invalid", 64, "Bounds [ 0 0 90 45 ] HeightMapMaxElevation 100");
    survey("04a", "Feather", 64, "BlendWidth 1 HeightMapMaxElevation 100");
    survey("04b", "Mismatched", 128, "HeightMapMaxElevation 100");
    bool withMaterials = false;
    SUBCASE("Height maps alone") {}
    SUBCASE("Material-only layers inherit elevations and override matching tiles independently")
    {
        withMaterials = true;
        auto textures = extras / "05/textures/medres";
        std::filesystem::create_directories(textures / "color/level0");
        std::ofstream(textures / "material.ctx") << R"(VirtualTexture { ImageDirectory "color" BaseSplit 0 TileSize 64 TileType "png" })";
        Image color(PixelFormat::RGB, 64, 64);
        std::fill_n(color.getPixels(), color.getSize(), std::byte{128});
        REQUIRE(color.save(textures / "color/level0/tx_1_0.png", ContentType::PNG));
        std::filesystem::create_directories(textures / "inset/level1");
        std::ofstream(textures / "inset.ctx") << R"(VirtualTexture { ImageDirectory "inset" BaseSplit 0 TileSize 64 TileType "png" })";
        std::fill_n(color.getPixels(), color.getSize(), std::byte{71});
        REQUIRE(color.save(textures / "inset/level1/tx_2_0.png", ContentType::PNG));
        std::ofstream(extras / "01/region.ssc", std::ios::app)
            << R"( SurfaceRegion "Photo" "Sol/Earth" { Texture "dem.ctx" })";
        std::ofstream(extras / "05/region.ssc")
            << R"( SurfaceRegion "Detail" "Sol/Earth" { Texture "material.ctx" NormalMap "material.ctx" GroundAlbedoMap "material.ctx" })"
            << R"( SurfaceRegion "Inset" "Sol/Earth" { Texture "inset.ctx" })"
            << R"( SurfaceRegion "Bad" "Sol/Earth" { Texture "missing.ctx" })";
    }
    CelestiaCore core;
    REQUIRE(core.initSimulation(config));
    auto* earth = core.getSimulation()->findObjectFromPath("Sol/Earth").body();
    REQUIRE(earth);
    const auto& surface = earth->getSurface();
    CHECK(surface.heightMaxElevation == 10);
    CHECK(surface.heightMinElevation == doctest::Approx(-0.015));
    CHECK(earth->getCullingRadius() >= 6388);
    TextureInfo info;
    REQUIRE(core.getTexturePaths()->getInfo(surface.heightTexture, TextureResolution::medres, info));
    REQUIRE(info.regions);
    auto data = TerrainData::load(info.path, info.regions);
    REQUIRE(data);
    REQUIRE(surface.regionalMaterials == withMaterials);
    if (withMaterials)
    {
        REQUIRE(info.regions->name == "Inset");
        REQUIRE(data->materials[0]);
        REQUIRE(data->materials[1]);
        REQUIRE(data->materials[2]);
        const auto* photos = data->materials[0]->regions();
        REQUIRE(photos);
        CHECK(photos->selectMaterial(1, 2, 0, 1).meshLevel == 1);
        CHECK(photos->selectMaterial(1, 3, 0, 1).meshLevel == 0);
        CHECK(photos->selectMaterial(1, 2, 0, 0).meshLevel == 0);
        for (int channel : {1, 2})
        {
            const auto* other = data->materials[channel]->regions();
            REQUIRE(other);
            CHECK(other->selectMaterial(1, 2, 0, 1).meshLevel == 0);
            CHECK(other->selectMaterial(1, 0, 0, 1).meshLevel == -1);
        }
    }
    REQUIRE(data->image->getWidth() == 128);
    auto height = [&](int x)
    {
        float sample = packedHeight(data->image->getPixelRow(32) + 2 * x) / 65535.0f;
        return std::lerp(surface.heightMinElevation, surface.heightMaxElevation, sample);
    };
    CHECK(height(0) == doctest::Approx(2).epsilon(0.0001));
    CHECK(height(63) == doctest::Approx(2).epsilon(0.0001));
    CHECK(height(64) == doctest::Approx(0.025).epsilon(0.0001));
    CHECK(height(127) == doctest::Approx(0.025).epsilon(0.0001));

    // B supplies the only fine tile. A's later coarse tile cannot obscure it.
    auto detail = extras / "01/textures/medres/tiles/level1";
    std::filesystem::create_directory(detail);
    Image tile(PixelFormat::RGB, 64, 64);
    std::fill_n(tile.getPixels(), tile.getSize(), std::byte{51});
    REQUIRE(tile.save(detail / "tx_3_1.png", ContentType::PNG));
    SurfaceRegions regions(info.regions);
    auto index = regions.index();
    REQUIRE(index);
    REQUIRE(index->getLODCount() == 2);
    auto page = regions.compose(1, 3, 1);
    REQUIRE(page);
    auto sample = [&](int x)
    {
        auto value = packedHeight(page->getPixelRow(1) + 2 * x);
        return std::lerp(surface.heightMinElevation, surface.heightMaxElevation, value / 65535.0f);
    };
    CHECK(sample(32) == doctest::Approx(2).epsilon(0.0001));
    CHECK(sample(63) == doctest::Approx(2).epsilon(0.0001));
}

TEST_CASE("A lone regional map keeps the body smooth and leaves the other maps alone")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    auto textures = directory.getPath("textures/medres");
    std::filesystem::create_directories(textures / "level0");
    std::ofstream(textures / "map.ctx") << R"(VirtualTexture { ImageDirectory "." BaseSplit 0 TileSize 64 TileType "png" })";
    Image tile(PixelFormat::RGB, 64, 64);
    std::fill_n(tile.getPixels(), tile.getSize(), std::byte{128});
    REQUIRE(tile.save(textures / "level0/tx_0_0.png", ContentType::PNG));
    const char* key = nullptr;
    unsigned int channel = 0;
    SUBCASE("Surface") { key = "Texture"; }
    SUBCASE("Normal") { key = "NormalMap"; channel = 1; }
    celestia::util::AssociativeArray data;
    data.addValue(key, celestia::util::Value(std::string("map.ctx")));
    TexturePaths paths;
    Surface surface;
    REQUIRE(addSurfaceRegion(surface, "Patch", data, paths, directory.getPath("")));
    CHECK(surface.regionalMaterials);
    CHECK(surface.heightMinElevation == 0);
    CHECK(surface.heightMaxElevation == 0);
    TextureInfo info;
    REQUIRE(paths.getInfo(surface.heightTexture, TextureResolution::medres, info));
    auto terrain = TerrainData::load(info.path, info.regions);
    REQUIRE(terrain);
    for (unsigned int i = 0; i < terrain->materials.size(); ++i)
        CHECK(static_cast<bool>(terrain->materials[i]) == (i == channel));
    auto page = SurfaceRegions(info.regions, static_cast<RegionMap>(channel));
    REQUIRE(page.index());
    auto pixels = SurfaceRegions::loadMaterial(textures / "level0/tx_0_0.png", static_cast<RegionMap>(channel), 64);
    REQUIRE(pixels);
    REQUIRE(pixels->getComponents() == (channel == 0 ? 3 : 2));
    CHECK(pixels->getPixelRow(0)[0] == std::byte{128});
    CHECK(pixels->getPixelRow(63)[pixels->getComponents() * 63] == std::byte{128});
    CHECK(page.selectMaterial(0, 1, 0, 0).meshLevel == -1);
    CHECK(page.selectMaterial(0, 0, 0, 0).meshLevel == 0);
}

TEST_CASE("Regional heights track the winning source and share height steps across draws")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    auto region = std::make_shared<SurfaceRegion>();
    region->name = "Survey";
    region->path = directory.getPath("dem.ctx");
    region->high = 1;
    region->maximum = 4;
    std::ofstream(region->path) << R"(VirtualTexture { ImageDirectory "." BaseSplit 0 TileSize 256 TileType "png" })";
    std::filesystem::create_directory(directory.getPath("level0"));
    Image tile(PixelFormat::RGB, 256, 256);
    std::fill_n(tile.getPixels(), tile.getSize(), std::byte{128});
    REQUIRE(tile.save(directory.getPath("level0/tx_0_0.png"), ContentType::PNG));
    SUBCASE("Height only") {}
    SUBCASE("Authored normals need no mask")
    {
        Image rgba(PixelFormat::RGBA, 256, 256);
        std::fill_n(rgba.getPixels(), rgba.getSize(), std::byte{128});
        REQUIRE(rgba.save(directory.getPath("level0/tx_0_0.png"), ContentType::PNG));
        region->materials[0] = region->materials[1] = region->path;
        SurfaceRegions colors(region, RegionMap::Surface);
        REQUIRE(colors.index());
        auto color = SurfaceRegions::loadMaterial(directory.getPath("level0/tx_0_0.png"), RegionMap::Surface, 256);
        REQUIRE(color);
        CHECK(color->getFormat() == PixelFormat::sRGB);
        CHECK(color->getPixelRow(128)[3 * 128] == std::byte{128});
    }
    SurfaceRegions heights(region);
    REQUIRE(heights.index());
    CHECK(heights.levels() == doctest::Approx(4 * 255));
    SUBCASE("A distant fine survey does not lower the quantization step of the body")
    {
        auto body = std::make_shared<SurfaceRegion>(*region);
        body->name.clear();
        body->high = 4;
        region->previous = body;
        REQUIRE(tile.save(directory.getPath("level0/tx_1_0.png"), ContentType::PNG));
        SurfaceRegions composite(region);
        REQUIRE(composite.index());
        CHECK(composite.levels() == 255);
        region->high = 0.0001f;
        CHECK(composite.levels() == 255);
        return;
    }
    bool regional = false;
    REQUIRE(heights.compose(0, 0, 0, &regional));
    CHECK(regional);
    REQUIRE(heights.compose(0, 1, 0, &regional));
    CHECK_FALSE(regional);
}

TEST_CASE("Regional photos accept the widest base grid with small coarse tiles")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    auto region = std::make_shared<SurfaceRegion>();
    region->materials[0] = directory.getPath("rgb.ctx");
    std::ofstream(region->materials[0]) << R"(VirtualTexture { ImageDirectory "." BaseSplit 4 TileSize 2048 TileType "png" })";
    std::filesystem::create_directory(directory.getPath("level0"));
    Image tile(PixelFormat::RGB, 2, 2);
    std::fill_n(tile.getPixels(), tile.getSize(), std::byte{});
    std::fill_n(tile.getPixelRow(1) + 3, 3, std::byte{255});
    REQUIRE(tile.save(directory.getPath("level0/tx_3_5.png"), ContentType::PNG));
    SurfaceRegions photos(region, RegionMap::Surface);
    REQUIRE(photos.index());
    auto page = SurfaceRegions::loadMaterial(directory.getPath("level0/tx_3_5.png"), RegionMap::Surface, 2048);
    REQUIRE(page);
    REQUIRE(page->getFormat() == PixelFormat::sRGB);
    REQUIRE(page->getWidth() == 2);
    REQUIRE(page->getMipLevelCount() == 2);
    CHECK(std::to_integer<int>(page->getMipLevel(1)[0]) == doctest::Approx(137).epsilon(0.01));
}

TEST_CASE("Regional photos without coarse levels appear from the first page level")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    auto region = std::make_shared<SurfaceRegion>();
    region->materials[0] = directory.getPath("rgb.ctx");
    std::ofstream(region->materials[0]) << R"(VirtualTexture { ImageDirectory "." BaseSplit 2 TileSize 64 TileType "png" })";
    std::filesystem::create_directory(directory.getPath("level0"));
    Image tile(PixelFormat::RGB, 64, 64);
    REQUIRE(tile.save(directory.getPath("level0/tx_3_1.png"), ContentType::PNG));
    auto index = SurfaceRegions(region, RegionMap::Surface).index();
    REQUIRE(index);
    CHECK(index->getLODCount() == 1);
    CHECK(index->getUTileCount(0) == 8);

    // Reflectance is already linear, whatever color space the file claims.
    region->materials[2] = region->materials[0];
    SurfaceRegions ground(region, RegionMap::Albedo);
    REQUIRE(ground.index());
    auto file = directory.getPath("level0/tx_3_1.png");
    CHECK(SurfaceRegions::loadMaterial(file, RegionMap::Albedo, 64)->getMipLevelCount() == 1);
    SurfaceRegions photo(region, RegionMap::Surface);
    REQUIRE(photo.index());
    CHECK(photo.selectMaterial(2, 3, 1, 2).meshLevel == 2);
    CHECK(photo.selectMaterial(2, 4, 1, 2).meshLevel == -1);
    CHECK(SurfaceRegions::loadMaterial(file, RegionMap::Surface, 64)->getMipLevelCount() == 7);
    std::filesystem::create_directory(directory.getPath("level5"));
    REQUIRE(tile.save(directory.getPath("level5/tx_128_64.png"), ContentType::PNG));
    REQUIRE(photo.index());
    CHECK(photo.selectMaterial(2, 4, 2, 6).meshLevel == -1);
    CHECK(photo.selectMaterial(2, 4, 2, 7).meshLevel == 7);
    REQUIRE(ground.index());
    TerrainBounds bounds(Image(PixelFormat::Luminance, 64, 32));
    celestia::math::Frustum frustum(1.5f, 1.0f, 0.00001f, 10.0f);
    TerrainView view{bounds, frustum, Eigen::Vector3f::UnitX(), 0.001f, 0, 0.001f, 0};
    view.materials[2] = &ground;
    view.regionalLevels[2] = 7;
    CHECK(view.regionalLevel(2, 4, 2) == 7);
    std::filesystem::create_directory(directory.getPath("level15"));
    REQUIRE(tile.save(directory.getPath("level15/tx_131072_65536.png"), ContentType::PNG));
    REQUIRE(photo.index());
    CHECK(photo.selectMaterial(17, 131072, 65536, 17).meshLevel == 17);
    CHECK(photo.selectMaterial(17, 131072, 65536, 16).meshLevel == 7);
}

TEST_CASE("A mismatched regional photo is ignored without resizing earlier maps")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    std::shared_ptr<SurfaceRegion> region;
    for (int size : {2048, 64})
    {
        auto name = std::to_string(size);
        auto next = std::make_shared<SurfaceRegion>();
        next->materials[0] = directory.getPath(name + ".ctx");
        next->previous = region;
        region = next;
        std::ofstream(region->materials[0])
            << "VirtualTexture { ImageDirectory \"" << name << "\" BaseSplit 0 TileSize " << size << " TileType \"png\" }";
        std::filesystem::create_directories(directory.getPath(name + "/level0"));
        Image tile(PixelFormat::RGB, size, size);
        std::fill_n(tile.getPixels() + tile.getSize() / 2, tile.getSize() / 2, std::byte{255});
        REQUIRE(tile.save(directory.getPath(name + (size == 64 ? "/level0/tx_1_0.png" : "/level0/tx_0_0.png")), ContentType::PNG));
    }
    SurfaceRegions photos(region, RegionMap::Surface);
    auto index = photos.index();
    REQUIRE(index);
    CHECK(index->getWidth() == 4096);
    CHECK(photos.selectMaterial(0, 0, 0, 0).texture != nullptr);
    CHECK(photos.selectMaterial(0, 1, 0, 0).texture == nullptr);
}

TEST_CASE("Uncovered ground stays at elevation zero beside a survey that spans it")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    auto region = std::make_shared<SurfaceRegion>();
    region->name = "Survey";
    region->path = directory.getPath("dem.ctx");
    region->low = region->minimum = -1;
    region->high = region->maximum = 1;
    std::ofstream(region->path) << R"(VirtualTexture { ImageDirectory "." BaseSplit 0 TileSize 64 TileType "png" })";
    std::filesystem::create_directory(directory.getPath("level0"));
    Image tile(PixelFormat::RGB, 64, 64);
    REQUIRE(tile.save(directory.getPath("level0/tx_1_0.png"), ContentType::PNG));
    SurfaceRegions regions(region);
    REQUIRE(regions.index());
    auto page = regions.compose(0, 0, 0);
    REQUIRE(page->getFormat() == PixelFormat::LumAlpha);
    CHECK(std::abs(packedHeight(page->getPixelRow(32) + 64) / 65535.0f * 2 - 1) < 2.0e-5f);
}

TEST_CASE("Sparse terrain keeps a stationary parent under rolling detail")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    auto region = std::make_shared<SurfaceRegion>();
    region->path = directory.getPath("dem.ctx");
    region->high = region->maximum = 1;
    std::ofstream(region->path) << R"(VirtualTexture { ImageDirectory "." BaseSplit 0 TileSize 64 TileType "png" })";
    std::filesystem::create_directory(directory.getPath("level4"));
    Image tile(PixelFormat::RGB, 64, 64);
    std::fill_n(tile.getPixels(), tile.getSize(), std::byte{99});
    for (const char* name : {"level4/tx_17_1.png", "level4/tx_23_7.png"})
        REQUIRE(tile.save(directory.getPath(name), ContentType::PNG));
    SUBCASE("Detail does not create a missing parent")
    {
        SurfaceRegions sparse(region);
        REQUIRE(sparse.index());
        CHECK(sparse.fixedParent(TerrainWindow{4, 16, 0, 6}).level == 0);
        CHECK(sparse.compose(3, 8, 0)->getPixelRow(48)[48] == std::byte{0});
        return;
    }
    SUBCASE("Authored parent") {}
    SUBCASE("A much larger range needs two bytes per sample") { region->maximum = 4; }
    std::filesystem::create_directory(directory.getPath("level3"));
    std::fill_n(tile.getPixels(), tile.getSize(), std::byte{42});
    REQUIRE(tile.save(directory.getPath("level3/tx_8_0.png"), ContentType::PNG));
    SurfaceRegions regions(region);
    REQUIRE(regions.index());
    TerrainWindow fine{4, 16, 0, 6};
    auto parent = regions.fixedParent(fine);
    REQUIRE(parent.anchored);
    REQUIRE(parent.level == 3);
    auto page = regions.compose(parent.level, parent.x, parent.y);
    REQUIRE(regions.wide() == (region->maximum > 1));
    REQUIRE(page->getComponents() == (regions.wide() ? 2 : 1));
    auto height = [&](int x, int y)
    {
        return regions.wide() ? packedHeight(page->getPixelRow(y) + 2 * x) * region->maximum / 65535.0f
                              : std::to_integer<unsigned>(page->getPixelRow(y)[x]) / 255.0f;
    };
    CHECK(height(48, 48) == doctest::Approx(42 / 255.0f).epsilon(0.0001));
    CHECK(height(16, 16) == doctest::Approx(42 / 255.0f).epsilon(0.0001));
}

TEST_CASE("A sparse survey inherits missing tiles from a coarser whole-body map")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    auto map = [&](const char* name)
    {
        auto path = directory.getPath(std::string(name) + ".ctx");
        std::ofstream(path) << "VirtualTexture { ImageDirectory \"" << name << "\" BaseSplit 0 TileSize 64 TileType \"png\" }";
        return path;
    };
    auto save = [&](const char* level, const char* name, auto value)
    {
        std::filesystem::create_directories(directory.getPath(level));
        Image tile(PixelFormat::RGB, 64, 64);
        for (int i = 0; i < tile.getSize(); ++i)
            tile.getPixels()[i] = static_cast<std::byte>(value(i / 3 % 64));
        REQUIRE(tile.save(directory.getPath(std::string(level) + "/" + name), ContentType::PNG));
    };
    auto body = std::make_shared<SurfaceRegion>();
    body->path = map("body");
    body->high = body->maximum = 1;
    save("body/level3", "tx_8_0.png", [](int x) { return 2 * x; });
    save("body/level3", "tx_9_0.png", [](int x) { return 128 + x; });
    auto survey = std::make_shared<SurfaceRegion>();
    survey->name = "Survey";
    survey->path = map("survey");
    std::ofstream(survey->path) << R"(VirtualTexture { ImageDirectory "survey" BaseSplit 4 TileSize 64 TileType "png" })";
    survey->high = survey->maximum = 1;
    survey->previous = body;
    save("survey/level0", "tx_17_1.png", [](int) { return 200; });
    SurfaceRegions regions(survey);
    REQUIRE(regions.index());
    REQUIRE(regions.wide());
    auto height = [](Image& page, int x) { return packedHeight(page.getPixelRow(48) + 2 * x) / 257.0f; };

    // At the coarser level only the body has data.
    auto parent = regions.compose(3, 8, 0);
    CHECK(height(*parent, 48) == doctest::Approx(96).epsilon(0.001));
    CHECK(height(*parent, 16) == doctest::Approx(32).epsilon(0.01));

    SUBCASE("Inherited heights filter the winning neighbor in its own elevation range")
    {
        auto replacement = std::make_shared<SurfaceRegion>();
        replacement->name = "Border";
        replacement->previous = survey;
        replacement->path = directory.getPath("border.ctx");
        std::ofstream(replacement->path) << R"(VirtualTexture { ImageDirectory "border" BaseSplit 3 TileSize 64 TileType "png" })";
        replacement->high = 0.5f;
        replacement->maximum = 1;
        save("border/level0", "tx_9_0.png", [](int) { return 80; });
        SurfaceRegions border(replacement);
        REQUIRE(border.index());
        auto left = border.compose(4, 17, 0);
        auto right = border.compose(4, 18, 0);
        CHECK(height(*left, 63) == doctest::Approx(104.5).epsilon(0.0001));
        CHECK(height(*right, 0) == doctest::Approx(61.5).epsilon(0.0001));
    }
    SUBCASE("Deep inheritance still samples across the neighboring parent border")
    {
        auto left = regions.compose(11, 9 * 256, 0);
        auto right = regions.compose(11, 9 * 256 + 1, 0);
        REQUIRE(left);
        REQUIRE(right);
        CHECK(height(*right, 0) - height(*left, 63) == doctest::Approx(2.0 / 256).epsilon(0.005));
    }
    SUBCASE("Compact detail retains the broader map outside the fine page")
    {
        SurfaceRegions compact(survey);
        REQUIRE(compact.index());
        TerrainWindow fine{4, 17, 1, 6};
        fine.anchored = true;
        CHECK(compact.fixedParent(fine).address() == std::array{3, 8, 0});
    }
    SUBCASE("A fully replaced parent does not hide the far end of a compact map")
    {
        std::filesystem::remove(directory.getPath("body/level3/tx_9_0.png"));
        save("body/level3", "tx_11_0.png", [](int) { return 90; });
        SUBCASE("An inherited page fills the gap")
        {
            save("body/level2", "tx_4_0.png", [](int) { return 45; });
        }
        SUBCASE("A distant survey makes global coverage noncompact")
        {
            save("body/level3", "tx_0_0.png", [](int) { return 45; });
        }
        SUBCASE("Only the two authored pages are present") {}
        for (auto name : {"tx_16_0.png", "tx_17_0.png", "tx_16_1.png"})
            save("survey/level0", name, [](int) { return 200; });
        SurfaceRegions compact(survey);
        REQUIRE(compact.index());
        TerrainWindow fine{4, 16, 0, 6};
        fine.anchored = true;
        auto parentWindow = compact.fixedParent(fine);
        REQUIRE(parentWindow.level == 3);
        CHECK(parentWindow.pageIndex(3, 11, 0) >= 0);
    }
    SUBCASE("An adjacent coarse tile survives without a tile under the survey")
    {
        std::filesystem::remove(directory.getPath("body/level3/tx_8_0.png"));
        SurfaceRegions compact(survey);
        REQUIRE(compact.index());
        TerrainWindow fine{4, 17, 1, 6};
        fine.anchored = true;
        CHECK(compact.fixedParent(fine).address() == std::array{3, 9, 0});
    }
    SUBCASE("A sparse parent window covers inherited terrain next to a nested survey")
    {
        std::filesystem::remove(directory.getPath("body/level3/tx_8_0.png"));
        save("body/level2", "tx_4_0.png", [](int) { return 45; });
        SurfaceRegions nested(survey);
        REQUIRE(nested.index());
        TerrainWindow fine{4, 17, 1, 6};
        fine.anchored = true;
        auto fallback = nested.fixedParent(fine);
        REQUIRE(fallback.level == 3);
        CHECK(fallback.pageIndex(3, 8, 0) >= 0);
        CHECK(fallback.pageIndex(3, 9, 0) >= 0);
        bool regional = true;
        auto inherited = nested.compose(3, 8, 0, &regional);
        REQUIRE(inherited);
        CHECK_FALSE(regional);
        CHECK(height(*inherited, 32) == doctest::Approx(45));
    }
    SUBCASE("A planet-wide parent keeps a local window under the survey")
    {
        for (int x = 0; x < 16; ++x)
        {
            auto file = "tx_" + std::to_string(x) + "_0.png";
            save("body/level3", file.c_str(), [](int) { return 80; });
        }
        SurfaceRegions compact(survey);
        REQUIRE(compact.index());
        TerrainWindow fine{4, 17, 1, 6};
        fine.anchored = true;
        auto local = compact.fixedParent(fine);
        REQUIRE(local.level == 3);
        CHECK(local.pageIndex(3, 8, 0) >= 0);
        CHECK(local.pageIndex(3, 7, 0) >= 0);
        save("survey/level0", "tx_22_1.png", [](int) { return 200; });
        SurfaceRegions rolling(survey);
        REQUIRE(rolling.index());
        fine.anchored = false;
        auto fallback = rolling.fixedParent(fine);
        REQUIRE(fallback.level == 3);
        CHECK(fallback.pageIndex(3, 8, 0) >= 0);
    }
    SUBCASE("An invalid detail tile does not hide a readable ancestor")
    {
        std::ofstream(survey->path) << R"(VirtualTexture { ImageDirectory "survey" BaseSplit 3 TileSize 64 TileType "png" })";
        save("survey/level0", "tx_8_0.png", [](int) { return 99; });
        std::filesystem::create_directory(directory.getPath("survey/level1"));
        Image bad(PixelFormat::RGB, 32, 32);
        REQUIRE(bad.save(directory.getPath("survey/level1/tx_17_1.png"), ContentType::PNG));
        SurfaceRegions fallback(survey);
        REQUIRE(fallback.index());
        auto page = fallback.compose(4, 17, 1);
        CHECK(packedHeight(page->getPixelRow(32) + 64) == 99 * 257);
    }
    SUBCASE("An unreadable survey without a parent leaves the body's normals alone")
    {
        Image bad(PixelFormat::RGB, 32, 32);
        REQUIRE(bad.save(directory.getPath("survey/level0/tx_17_1.png"), ContentType::PNG));
        bool regional = true;
        REQUIRE(regions.compose(4, 17, 1, &regional));
        CHECK_FALSE(regional);
    }
    SUBCASE("Outside the survey the body keeps its gradient across tiles")
    {
        bool regional = false;
        REQUIRE(regions.compose(4, 17, 1, &regional));
        CHECK(regional);
        REQUIRE(regions.compose(5, 34, 2, &regional));
        CHECK(regional);
        auto page = regions.compose(5, 33, 1, &regional);
        REQUIRE(page);
        CHECK_FALSE(regional);
        for (int x = 0; x < 63; ++x)
            CHECK(height(*page, x + 1) - height(*page, x) == doctest::Approx(0.5).epsilon(0.02));
        auto left = regions.compose(5, 35, 1);
        auto right = regions.compose(5, 36, 1);
        CHECK(height(*left, 63) == doctest::Approx(126.75).epsilon(0.001));
        CHECK(height(*right, 0) == doctest::Approx(127.25).epsilon(0.001));
    }
}

TEST_CASE("A fine regional height root needs only its own unbroken parent chain")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    auto survey = std::make_shared<SurfaceRegion>();
    survey->name = "Local";
    survey->path = directory.getPath("local.ctx");
    survey->high = survey->maximum = 1;
    std::ofstream(survey->path) << R"(VirtualTexture { ImageDirectory "." BaseSplit 13 TileSize 64 TileType "png" })";
    Image tile(PixelFormat::RGB, 64, 64);
    for (int i : {0, 1, 2})
        std::filesystem::create_directory(directory.getPath("level" + std::to_string(i)));
    REQUIRE(tile.save(directory.getPath("level0/tx_10027_2326.png"), ContentType::PNG));
    REQUIRE(tile.save(directory.getPath("level2/tx_40108_9304.png"), ContentType::PNG));
    std::ofstream(directory.getPath("level1/tx_20054_4652.png.bak"));
    std::ofstream(directory.getPath("level1/tx_20054_4652.jpg"));
    SurfaceRegions heights(survey);
    auto index = heights.index();
    REQUIRE(index);
    CHECK(index->getWidth() == 128);
    CHECK(index->getLODCount() == 14);
    REQUIRE(tile.save(directory.getPath("level1/tx_20054_4652.png"), ContentType::PNG));
    index = heights.index();
    REQUIRE(index);
    CHECK(index->getLODCount() == 16);
    std::ofstream(survey->path) << R"(VirtualTexture { ImageDirectory "deep" BaseSplit 0 TileSize 64 TileType "png" })";
    for (int i = 0; i <= 17; ++i)
    {
        auto folder = directory.getPath("deep/level" + std::to_string(i));
        std::filesystem::create_directories(folder);
        REQUIRE(tile.save(folder / "tx_0_0.png", ContentType::PNG));
    }
    index = heights.index();
    REQUIRE(index);
    CHECK(index->getLODCount() == 18);
}

TEST_CASE("Regional photos with different base grids and depths share one page tree")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    std::shared_ptr<SurfaceRegion> region;
    auto add = [&](const char* name, int size, int split, int level, int x, int y)
    {
        auto next = std::make_shared<SurfaceRegion>();
        next->name = name;
        next->materials[0] = directory.getPath(std::string(name) + ".ctx");
        next->previous = region;
        region = next;
        std::ofstream(next->materials[0]) << "VirtualTexture { ImageDirectory \"" << name << "\" BaseSplit " << split
                                          << " TileSize " << size << " TileType \"png\" }";
        auto folder = directory.getPath(name) / ("level" + std::to_string(level));
        std::filesystem::create_directories(folder);
        Image tile(PixelFormat::RGB, size, size);
        std::fill_n(tile.getPixels(), tile.getSize(), std::byte{255});
        REQUIRE(tile.save(folder / ("tx_" + std::to_string(x) + "_" + std::to_string(y) + ".png"), ContentType::PNG));
    };
    SUBCASE("A fine base does not promote another map's unrequested detail")
    {
        add("fine", 64, 2, 0, 4, 1);
        add("coarse", 64, 0, 2, 4, 1);
        region->materials[2] = region->materials[0];
        auto earlier = std::make_shared<SurfaceRegion>(*region->previous);
        earlier->materials[2] = earlier->materials[0];
        region->previous = earlier;
        SurfaceRegions photos(region, RegionMap::Surface);
        REQUIRE(photos.index());
        auto base = photos.selectMaterial(2, 4, 1, 0);
        REQUIRE(base.texture);
        CHECK(base.texture->getUTileCount(0) == 8);
        CHECK(base.lod == 0);
        CHECK(photos.selectMaterial(2, 4, 1, 1).texture == base.texture);
        auto later = photos.selectMaterial(2, 4, 1, 2);
        REQUIRE(later.texture);
        CHECK(later.texture->getUTileCount(0) == 2);
        CHECK(later.lod == 2);
        SurfaceRegions albedo(region, RegionMap::Albedo);
        REQUIRE(albedo.index());
        REQUIRE(albedo.selectMaterial(2, 4, 1, 2).texture);
        CHECK(albedo.selectMaterial(2, 4, 1, 2).texture->getUTileCount(0) == 2);
        CHECK(albedo.selectMaterial(2, 5, 1, 2).texture == nullptr);
    }
    SUBCASE("A failed winner exposes an earlier tile and then a coarser region")
    {
        add("base", 64, 0, 0, 1, 0);
        add("first", 64, 2, 0, 4, 1);
        add("last", 64, 0, 2, 4, 1);
        std::ofstream(directory.getPath("last/level2/tx_4_1.png"));
        std::ofstream(directory.getPath("first/level0/tx_4_1.png"));
        ResourceSystem system(1);
        SurfaceRegions photos(region, RegionMap::Surface);
        REQUIRE(photos.index());
        photos.attach(system);
        auto first = photos.selectMaterial(2, 4, 1, 0);
        auto last = photos.selectMaterial(2, 4, 1, 2);
        REQUIRE(first.texture);
        REQUIRE(last.texture);
        last.texture->getTile(last.lod, 4, 1);
        first.texture->getTile(first.lod, 4, 1);
        system.shutdown();
        last.texture->drainReady(1);
        CHECK(photos.selectMaterial(2, 4, 1, 2).texture == first.texture);
        first.texture->drainReady(1);
        CHECK(photos.selectMaterial(2, 4, 1, 2).meshLevel == 0);
    }
    SUBCASE("A gap in the finer grid falls back to a page above it")
    {
        add("coarse", 64, 0, 0, 1, 0);
        add("fine", 64, 2, 0, 4, 1);
        SurfaceRegions photos(region, RegionMap::Surface);
        REQUIRE(photos.index());
        CHECK(photos.requiredSplits().required(1, 2, 0));
        CHECK_FALSE(photos.requiredSplits().required(1, 3, 0));
        CHECK(photos.selectMaterial(2, 4, 1, 0).meshLevel == 2);
        CHECK(photos.selectMaterial(2, 6, 1, 0).meshLevel == 0);
        CHECK_FALSE(photos.requiredSplits().required(1, 0, 0));
        auto parent = photos.selectMaterial(0, 1, 0, 2);
        REQUIRE(parent.texture);
        CHECK(parent.meshLevel == 2);
        CHECK(parent.lod == 0);
        CHECK(photos.selectMaterial(2, 6, 1, 0).texture == parent.texture);
    }
}

TEST_CASE("A regional photo leaves the body's own elevations alone")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    TexturePaths paths;
    std::filesystem::create_directories(directory.getPath("textures/medres"));
    for (const char* name : {"dem", "photo"})
        std::ofstream(directory.getPath("textures/medres") / (std::string(name) + ".ctx"))
            << "VirtualTexture { ImageDirectory \"" << name << "\" BaseSplit 0 TileSize 64 TileType \"png\" }";
    Surface surface;
    surface.heightTexture = paths.getHandle("dem.ctx", directory.getPath(""), TextureFlags::HeightMap);
    surface.heightMinElevation = 1;
    surface.heightMaxElevation = 2;
    celestia::util::AssociativeArray data;
    data.addValue("Texture", celestia::util::Value(std::string("photo.ctx")));
    SUBCASE("A missing local photo does not resolve to another texture tier")
    {
        std::filesystem::create_directories(directory.getPath("textures/hires"));
        std::filesystem::rename(directory.getPath("textures/medres/photo.ctx"), directory.getPath("textures/hires/photo.ctx"));
        CHECK_FALSE(addSurfaceRegion(surface, "Photo", data, paths, directory.getPath("")));
        return;
    }
    SUBCASE("A local photo preserves the elevation range")
    {
        REQUIRE(addSurfaceRegion(surface, "Photo", data, paths, directory.getPath("")));
        CHECK(surface.heightMinElevation == 1.0f);
        CHECK(surface.heightMaxElevation == 2.0f);
    }
}

TEST_CASE("A regional composite follows the texture resolution of the body's height map")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    for (auto [folder, size] : {std::pair{"medres", 64}, std::pair{"hires", 128}})
    {
        auto textures = directory.getPath("textures") / folder;
        std::filesystem::create_directories(textures);
        std::ofstream(textures / "map.ctx") << "VirtualTexture { ImageDirectory \".\" BaseSplit 0 TileSize " << size << " TileType \"png\" }";
    }
    TexturePaths paths;
    Surface surface;
    surface.heightTexture = paths.getHandle("map.ctx", directory.getPath(""), TextureFlags::HeightMap);
    surface.heightMaxElevation = 1;
    celestia::util::AssociativeArray data;
    data.addValue("Texture", celestia::util::Value(std::string("map.ctx")));
    for (const char* name : {"First", "Second"})
        REQUIRE(addSurfaceRegion(surface, name, data, paths, directory.getPath("")));
    CHECK_FALSE(paths.samePath(surface.heightTexture, TextureResolution::medres, TextureResolution::hires));
    for (auto [resolution, width] : {std::pair{TextureResolution::medres, 128}, std::pair{TextureResolution::hires, 256}})
    {
        TextureInfo info;
        REQUIRE(paths.getInfo(surface.heightTexture, resolution, info));
        REQUIRE(info.regions);
        auto index = SurfaceRegions(info.regions, RegionMap::Height, info.path).index();
        REQUIRE(index);
        CHECK(index->getWidth() == width);
    }
}

TEST_CASE("A lone survey keeps its own height bytes within a wider elevation range")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    auto region = std::make_shared<SurfaceRegion>();
    region->path = directory.getPath("dem.ctx");
    region->low = 2;
    region->high = region->maximum = 3;
    std::ofstream(region->path) << R"(VirtualTexture { ImageDirectory "." BaseSplit 0 TileSize 128 TileType "png" })";
    std::filesystem::create_directory(directory.getPath("level3"));
    Image tile(PixelFormat::RGB, 128, 128);
    for (int i = 0; i < tile.getSize(); ++i)
        tile.getPixels()[i] = static_cast<std::byte>(i / 3 % 128 + i / 384);
    for (const char* name : {"level3/tx_0_1.png", "level3/tx_15_1.png", "level3/tx_0_2.png", "level3/tx_15_2.png"})
        REQUIRE(tile.save(directory.getPath(name), ContentType::PNG));

    auto regions = std::make_shared<SurfaceRegions>(region);
    auto index = regions->index();
    REQUIRE(index);
    REQUIRE(regions->wide());
    auto pages = regions->separatePages();
    REQUIRE(pages);
    CHECK(pages->offset == doctest::Approx(2.0f / 3.0f));
    CHECK(pages->scale == doctest::Approx(1.0f / 3.0f));
    auto page = regions->separatePage(3, 0, 1);
    REQUIRE(page);
    CHECK(page->getFormat() == PixelFormat::Luminance);
    CHECK(page->getPixelRow(9)[40] == std::byte{49});
    CHECK(regions->separatePage(3, 1, 1) == nullptr);
    std::filesystem::create_directory(directory.getPath("level4"));
    Image invalid(PixelFormat::RGB, 32, 32);
    REQUIRE(invalid.save(directory.getPath("level4/tx_0_2.png"), ContentType::PNG));
    SurfaceRegions damaged(region);
    REQUIRE(damaged.index());
    REQUIRE(damaged.separatePages());
    auto recovered = damaged.separatePage(4, 0, 2);
    REQUIRE(recovered);
    CHECK(recovered->getPixelRow(64)[64] == std::byte{64});

    // Sea level is exact in one byte, so the empty base does not need two.
    TerrainTiles tiles(std::move(index), regions);
    auto base = tiles.loadBase();
    REQUIRE(base);
    CHECK(base->getFormat() == PixelFormat::Luminance);

    // Two overlapping surveys must share one encoding.
    auto second = std::make_shared<SurfaceRegion>(*region);
    second->previous = region;
    SurfaceRegions pair(second);
    REQUIRE(pair.index());
    CHECK_FALSE(pair.separatePages());
}

TEST_CASE("Virtual terrain requires complete base coverage and shares each pole")
{
    using namespace celestia::engine;
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    auto path = directory.getPath("height.ctx");
    std::ofstream(path) << "VirtualTexture { ImageDirectory \".\" BaseSplit 0 TileSize 64 TileType \"png\" }";
    std::filesystem::create_directory(directory.getPath("level0"));
    Image tile(PixelFormat::RGB, 64, 64);
    REQUIRE(tile.save(directory.getPath("level0/tx_0_0.png"), ContentType::PNG));
    CHECK(TerrainData::load(path) == nullptr);
    std::fill_n(tile.getPixels(), tile.getSize(), std::byte{200});
    REQUIRE(tile.save(directory.getPath("level0/tx_1_0.png"), ContentType::PNG));
    auto data = TerrainData::load(path);
    REQUIRE(data);
    REQUIRE(data->tiles);
    CHECK(data->image->getPixelRow(32)[63] == std::byte{0});
    CHECK(data->image->getPixelRow(32)[64] == std::byte{200});
    CHECK(data->image->getPixelRow(0)[0] == std::byte{100});
    CHECK(data->image->getPixelRow(63)[127] == std::byte{100});
}

TEST_CASE("Virtual terrain depth excludes distant peaks but respects a peak across the seam")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    auto path = directory.getPath("height.ctx");
    std::ofstream(path) << "VirtualTexture { ImageDirectory \".\" BaseSplit 0 TileSize 64 TileType \"png\" }";
    auto texture = LoadVirtualTexture(path, Texture::LinearColorspace);
    REQUIRE(texture);
    TerrainTiles tiles(std::move(texture));
    Image image(PixelFormat::Luminance, 256, 128);
    std::fill_n(image.getPixels(), image.getSize(), std::byte{128});
    image.getPixelRow(64)[255] = std::byte{255};
    TerrainBounds bounds(image);
    const Eigen::Vector3f axes(240, 233, 234);
    CHECK(tiles.clearance(bounds, {-1, 0, 0}, 1.01f, axes, -6, 6, 2) > 1.9f);
    CHECK(tiles.clearance(bounds, {1, 0, 0}, 1.01f, axes, -6, 6, 2) == 0.0f);
}

static celestia::math::Frustum surveyFrustum(float z, float x = 1.0f)
{
    celestia::math::Frustum frustum(1.5f, 1.0f, 0.00001f, 10.0f);
    Eigen::Matrix4f transform = Eigen::Matrix4f::Identity();
    transform(0, 3) = x;
    transform(2, 3) = z;
    frustum.transform(transform);
    return frustum;
}

TEST_CASE("Regional imagery stays selectable while the first height page loads")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    auto region = std::make_shared<SurfaceRegion>();
    region->materials[0] = directory.getPath("photo.ctx");
    std::ofstream(region->materials[0]) << R"(VirtualTexture { ImageDirectory "." BaseSplit 0 TileSize 128 TileType "jpg" })";
    bool sparse = false;
    SUBCASE("Overlapping global and regional tiles")
    {
        std::filesystem::create_directory(directory.getPath("level10"));
        std::ofstream(directory.getPath("level10/tx_1536_512.jpg"));
    }
    SUBCASE("The previous level only had global imagery") { sparse = true; }
    std::filesystem::create_directory(directory.getPath("level11"));
    std::ofstream(directory.getPath("level11/tx_3072_1024.jpg"));
    SurfaceRegions photo(region, RegionMap::Surface);
    REQUIRE(photo.index());
    TerrainBounds bounds(Image(PixelFormat::Luminance, 64, 32));
    auto frustum = surveyFrustum(1.003f, 0.0f);
    TerrainView view{bounds, frustum, {0, 0, 1.003f}, 0.001f, 0, 0, 0};
    view.materials[0] = &photo;
    view.materialLevel = 10;
    view.regionalLevels[0] = 10;
    TerrainLOD lod;
    int depth = 0;
    auto photoLevel = [&]
    {
        int level = -1;
        depth = 0;
        for (const auto& patch : lod.select(view))
        {
            depth = std::max(depth, patch.level);
            if (auto tile = photo.selectMaterial(patch.level, patch.x, patch.y, view.regionalLevels[0]); tile.texture)
                level = std::max(level, tile.lod);
        }
        return level;
    };
    const int previous = sparse ? -1 : 10;
    REQUIRE(photoLevel() == previous);
    REQUIRE(depth == 10);
    view.materialLevel = 11;
    view.regionalLevels[0] = 11;
    view.detail = {2, 4, 0, 8};
    view.detail.pending = true;
    CHECK(photoLevel() == previous);
    if (sparse)
        CHECK(depth < 10);
    CHECK(photoLevel() == previous);
    view.detail.pending = false;
    CHECK(photoLevel() == 11);
}

TEST_CASE("Sparse virtual heights remain selectable above the mesh sampling limit")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    auto path = directory.getPath("height.ctx");
    std::ofstream(path) << "VirtualTexture { ImageDirectory \".\" BaseSplit 0 TileSize 1024 TileType \"png\" }";
    std::filesystem::create_directory(directory.getPath("level12"));
    std::ofstream(directory.getPath("level12/tx_0_2048.png"));
    auto texture = LoadVirtualTexture(path, Texture::LinearColorspace);
    REQUIRE(texture);
    TerrainTiles tiles(std::move(texture));
    TerrainBounds bounds(Image(PixelFormat::Luminance, 64, 32));
    auto frustum = surveyFrustum(0);
    TerrainView view{bounds, frustum, Eigen::Vector3f::UnitX(), 0.001f, 0, 0, 0};
    auto window = tiles.window(4.0e6f, view, 4096);
    CHECK(window.level == 12);
    CHECK(window.handoffLevel() == 12);
    CHECK(window.maxLevel == 18); // Level 12 plus six subdivisions for 1024 samples on a 16-cell grid.
    CHECK(window.maxLevel > TerrainLOD::MaxLevel);
    window.total = {0, 255};
    CHECK(window.range(12, 0, 2048).valid());
    // Fly several tiles past the survey, looking back along -Z.
    view.eye.z() = 0.005f;
    frustum = surveyFrustum(view.eye.z());
    CHECK(tiles.window(4.0e6f, view, 4096).level == 12);
    view.eye = -Eigen::Vector3f::UnitX();
    CHECK(tiles.window(4.0e6f, view, 4096).level == 0);
    view.eye = {1, 0, -0.005f};
    frustum = surveyFrustum(view.eye.z());
    CHECK(tiles.window(4.0e6f, view, 4096).level == 0);

    std::filesystem::create_directory(directory.getPath("level11"));
    std::ofstream(directory.getPath("level11/tx_0_1024.png"));
    auto pyramid = LoadVirtualTexture(path, Texture::LinearColorspace);
    REQUIRE(pyramid);
    TerrainTiles complete(std::move(pyramid));
    view.eye = Eigen::Vector3f::UnitX();
    frustum = surveyFrustum(0);
    auto fine = complete.window(4.0e6f, view, 1920);
    CHECK(fine.level == 12);
    CHECK(fine.handoffLevel() == 11);
    CHECK(complete.window(4.0e6f, view, 4096).level == 11);
}

TEST_CASE("Visible height surveys do not displace unrelated nearby terrain")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    auto path = directory.getPath("height.ctx");
    std::ofstream(path) << "VirtualTexture { ImageDirectory \".\" BaseSplit 0 TileSize 64 TileType \"png\" }";
    std::filesystem::create_directory(directory.getPath("level8"));
    std::filesystem::create_directory(directory.getPath("level4"));
    TerrainBounds bounds(Image(PixelFormat::Luminance, 64, 32));
    auto frustum = surveyFrustum(0);
    TerrainView view{bounds, frustum, Eigen::Vector3f::UnitX(), 0.001f, 0, 0.001f, 0};
    auto selected = [&](float width)
    {
        auto texture = LoadVirtualTexture(path, Texture::LinearColorspace);
        REQUIRE(texture);
        return TerrainTiles(std::move(texture)).window(width, view, 1920).level;
    };

    SUBCASE("A distant preferred level cannot replace a finer local fallback")
    {
        std::ofstream(directory.getPath("level4/tx_1_8.png"));
        CHECK(selected(12000) == 4);
        std::ofstream(directory.getPath("level8/tx_0_128.png"));
        CHECK(selected(12000) == 8);
    }
    SUBCASE("An unrelated survey does not remove a visible compact window")
    {
        std::ofstream(directory.getPath("level8/tx_2_128.png"));
        SUBCASE("A local and a distant tile") { std::ofstream(directory.getPath("level8/tx_0_128.png")); }
        SUBCASE("Adjacent compact surveys outside the rolling window") {}
        std::filesystem::create_directories(directory.getPath("east/level8"));
        int farColumn = 100;
        SUBCASE("A third visible survey exceeds the atlas")
        {
            view.eye.z() = -0.025f;
            frustum = surveyFrustum(view.eye.z());
            farColumn = 7;
        }
        std::ofstream(directory.getPath("east/level8/tx_" + std::to_string(farColumn) + "_128.png"));
        auto west = std::make_shared<SurfaceRegion>();
        west->path = path;
        west->high = west->maximum = 1;
        auto east = std::make_shared<SurfaceRegion>(*west);
        east->path = directory.getPath("east.ctx");
        std::ofstream(east->path) << R"(VirtualTexture { ImageDirectory "east" BaseSplit 0 TileSize 64 TileType "png" })";
        auto middle = std::make_shared<SurfaceRegion>(*west);
        middle->path = directory.getPath("middle.ctx");
        std::ofstream(middle->path) << R"(VirtualTexture { ImageDirectory "middle" BaseSplit 0 TileSize 64 TileType "png" })";
        std::filesystem::create_directories(directory.getPath("middle/level8"));
        std::ofstream(directory.getPath("middle/level8/tx_1_128.png"));
        middle->previous = west;
        east->previous = middle;
        auto regions = std::make_shared<SurfaceRegions>(east);
        TerrainTiles tiles(regions->index(), regions);
        auto window = tiles.window(200000, view, 1920);
        CHECK(window.level == 8);
        CHECK(window.anchored);
        CHECK(window.pageIndex(8, 1, 128) >= 0);
        CHECK(window.pageIndex(8, 2, 128) >= 0);
    }
    auto withInset = [&](int x)
    {
        auto body = std::make_shared<SurfaceRegion>();
        body->path = path;
        auto inset = std::make_shared<SurfaceRegion>();
        inset->name = "Inset";
        inset->previous = body;
        inset->path = directory.getPath("inset.ctx");
        std::ofstream(inset->path) << R"(VirtualTexture { ImageDirectory "inset" BaseSplit 8 TileSize 64 TileType "png" })";
        std::filesystem::create_directories(directory.getPath("inset/level0"));
        std::ofstream(directory.getPath("inset/level0/tx_" + std::to_string(x) + "_128.png"));
        return std::make_shared<SurfaceRegions>(inset);
    };
    SUBCASE("A visible inset retains its local grandparent through the fallback")
    {
        auto inset = std::make_shared<SurfaceRegion>();
        inset->name = "Inset";
        inset->path = path;
        std::ofstream(path) << R"(VirtualTexture { ImageDirectory "." BaseSplit 6 TileSize 64 TileType "png" })";
        for (int i = 0; i < 3; ++i)
        {
            auto level = "level" + std::to_string(i);
            std::filesystem::create_directory(directory.getPath(level));
            std::ofstream(directory.getPath(level + "/tx_" + std::to_string(i) + "_" + std::to_string(32 << i) + ".png"));
        }
        auto regions = std::make_shared<SurfaceRegions>(inset);
        TerrainTiles tiles(regions->index(), regions);
        auto window = tiles.window(200000, view, 1920);
        REQUIRE(window.level == 8);
        CHECK(regions->fixedParent(window).level == 7);
    }
    SUBCASE("A visible inset can share its local parent before the eye enters it")
    {
        std::filesystem::create_directory(directory.getPath("level7"));
        std::ofstream(directory.getPath("level7/tx_0_64.png"));
        SUBCASE("A distant parent tile lies outside the local window")
        {
            std::ofstream(directory.getPath("level7/tx_100_64.png"));
        }
        SUBCASE("The parent is compact") {}
        auto regions = withInset(1);
        TerrainTiles tiles(regions->index(), regions);
        auto window = tiles.window(200000, view, 1920);
        REQUIRE(window.level == 8);
        CHECK(regions->fixedParent(window).level == 7);
    }
    SUBCASE("Separated visible surveys retain the closer compact window")
    {
        view.eye.x() = 1.02f;
        frustum = surveyFrustum(0, view.eye.x());
        std::ofstream(directory.getPath("level8/tx_2_128.png"));
        auto regions = withInset(7);
        TerrainTiles tiles(regions->index(), regions);
        auto window = tiles.window(200000, view, 1920);
        REQUIRE(window.level == 8);
        CHECK(window.pageIndex(8, 2, 128) >= 0);
    }
    SUBCASE("Sparse regional relief remains visible in the outer ring until it fades")
    {
        auto regions = withInset(1);
        std::ofstream(directory.getPath("inset/level0/tx_100_128.png"));
        TerrainTiles tiles(regions->index(), regions);
        CHECK(tiles.window(200000, view, 1920).level == 0);
        view.eye.z() = -0.005f;
        frustum = surveyFrustum(view.eye.z());
        auto window = tiles.window(200000, view, 1920);
        REQUIRE(window.level == 8);
        CHECK_FALSE(window.anchored);
        CHECK(window.pageIndex(8, 1, 128) >= 0);
    }
    SUBCASE("A rolling page outside the fade radius cannot hide a compact survey")
    {
        std::ofstream(directory.getPath("level8/tx_510_128.png"));
        std::ofstream(directory.getPath("level8/tx_100_128.png"));
        auto regions = withInset(2);
        TerrainTiles tiles(regions->index(), regions);
        auto window = tiles.window(200000, view, 1920);
        REQUIRE(window.level == 8);
        CHECK(window.anchored);
        CHECK(window.pageIndex(8, 2, 128) >= 0);
    }
    SUBCASE("A compact override does not anchor a rolling body map")
    {
        for (int x = -4; x <= 4; ++x)
            for (int y = 125; y <= 130; ++y)
                std::ofstream(directory.getPath("level8/tx_" + std::to_string((512 + x) % 512) + "_" + std::to_string(y) + ".png"));
        auto regions = withInset(0);
        TerrainTiles tiles(regions->index(), regions);
        for (float z : {0.0f, -0.012f})
        {
            view.eye.z() = z;
            frustum = surveyFrustum(z);
            auto window = tiles.window(200000, view, 1920);
            REQUIRE(window.level == 8);
            CHECK_FALSE(window.anchored);
            CHECK(window.offsetX > 0.0f);
            CHECK(window.pageIndex(8, 0, 128) >= 0);
        }
    }
    SUBCASE("An offscreen local survey cannot displace a visible distant one")
    {
        view.eye.x() = 1.03f;
        frustum = surveyFrustum(0, view.eye.x());
        std::ofstream(directory.getPath("level8/tx_511_128.png"));
        CHECK(selected(50000) == 0);
        std::ofstream(directory.getPath("level4/tx_1_8.png"));
        CHECK(selected(50000) == 4);
        // An unrelated tile forces a rolling window, but lies outside it.
        std::ofstream(directory.getPath("level8/tx_100_128.png"));
        CHECK(selected(50000) == 4);
        // The outer tile only contributes after crossing the fade boundary.
        std::ofstream(directory.getPath("level8/tx_1_128.png"));
        CHECK(selected(50000) == 4);
        view.eye.z() = -0.0001f;
        frustum = surveyFrustum(view.eye.z(), view.eye.x());
        CHECK(selected(50000) == 4);
        view.eye = {1.012f, 0, -0.005f};
        frustum = surveyFrustum(view.eye.z(), view.eye.x());
        CHECK(selected(50000) == 8);
    }
    SUBCASE("A fine survey cannot replace a local rolling window")
    {
        std::ofstream(directory.getPath("level8/tx_2_128.png"));
        CHECK(selected(200000) == 8);
        std::ofstream(directory.getPath("level4/tx_0_8.png"));
        std::ofstream(directory.getPath("level4/tx_4_8.png"));
        CHECK(selected(200000) == 4);
    }
    SUBCASE("Only complete child coverage can stand in for a local parent")
    {
        view.eye.z() = 0.0095f;
        frustum = surveyFrustum(view.eye.z());
        std::filesystem::create_directory(directory.getPath("level7"));
        std::ofstream(directory.getPath("level7/tx_0_64.png"));
        std::ofstream(directory.getPath("level8/tx_0_128.png"));
        std::ofstream(directory.getPath("level8/tx_1_128.png"));
        std::ofstream(directory.getPath("level8/tx_0_129.png"));
        CHECK(selected(200000) == 7);
        std::ofstream(directory.getPath("level8/tx_1_129.png"));
        CHECK(selected(200000) == 8);
    }
    SUBCASE("Offscreen shadow casters stay available within trace reach")
    {
        std::ofstream(directory.getPath("level8/tx_0_128.png"));
        view.eye.z() = -0.02f;
        frustum = surveyFrustum(view.eye.z());
        CHECK(selected(200000) == 0);
        view.shadows = true;
        CHECK(selected(200000) == 8);
        view.eye.z() = -0.1f;
        frustum = surveyFrustum(view.eye.z());
        CHECK(selected(200000) == 0);
    }
}

TEST_CASE("Compact virtual heights stay anchored across the longitude seam")
{
    using namespace celestia::engine;
    TemporaryDirectory directory;
    auto path = directory.getPath("height.ctx");
    std::ofstream(path) << "VirtualTexture { ImageDirectory \".\" BaseSplit 0 TileSize 64 TileType \"png\" }";
    std::filesystem::create_directory(directory.getPath("level4"));
    for (int x : {30, 31, 0, 1})
        std::ofstream(directory.getPath("level4/tx_" + std::to_string(x) + "_8.png"));

    auto texture = LoadVirtualTexture(path, Texture::LinearColorspace);
    REQUIRE(texture);
    TerrainTiles tiles(std::move(texture));
    TerrainBounds bounds(Image(PixelFormat::Luminance, 64, 32));
    auto frustum = surveyFrustum(0);
    TerrainView westView{bounds, frustum, {1, 0, 0.2f}, 0.001f, 0, 0, 0};
    TerrainView eastView{bounds, frustum, {1, 0, -0.2f}, 0.001f, 0, 0, 0};
    auto west = tiles.window(1.0e5f, westView, 1920);
    auto east = tiles.window(1.0e5f, eastView, 1920);
    REQUIRE(west.level == 4);
    REQUIRE(east.level == 4);
    CHECK(west.x == 30);
    CHECK(east.x == west.x);
    CHECK(east.y == west.y);
    CHECK(east.offsetX == west.offsetX);

    std::ofstream(directory.getPath("level4/tx_2_8.png"));
    auto wider = LoadVirtualTexture(path, Texture::LinearColorspace);
    REQUIRE(wider);
    TerrainTiles rolling(std::move(wider));
    CHECK(rolling.window(1.0e5f, westView, 1920).x != rolling.window(1.0e5f, eastView, 1920).x);
}

TEST_CASE("Simulation initialization can retry after a failed star catalog")
{
    TemporaryDirectory directory;
    const auto starPath = directory.getPath("stars.dat");
    const auto configPath = directory.getPath("invalid.cfg");
    const auto fallbackPath = directory.getPath("fallback.cfg");
    {
        std::ofstream out(configPath);
        out << "Configuration { ScriptSystemAccessPolicy \"allow\" StarDatabase \"" << starPath.generic_string() << "\" }";
        REQUIRE(out.good());
    }
    {
        std::ofstream out(fallbackPath);
        out << "Configuration {}";
        REQUIRE(out.good());
    }

    SUBCASE("Missing star catalog falls back successfully")
    {
        CelestiaCore core;
        REQUIRE_FALSE(core.initSimulation(configPath));
        CHECK(core.getScriptSystemAccessPolicy() == CelestiaCore::ScriptSystemAccessPolicy::Ask);
        REQUIRE(core.initSimulation(fallbackPath));
        CHECK(core.getScriptSystemAccessPolicy() == CelestiaCore::ScriptSystemAccessPolicy::Ask);
        CHECK(core.getSimulation() != nullptr);
    }
    SUBCASE("Truncated star catalog falls back successfully")
    {
        std::ofstream out(starPath, std::ios::binary);
        out << "CELSTARS";
        REQUIRE(out.good());
        out.close();

        CelestiaCore core;
        using Policy = CelestiaCore::ScriptSystemAccessPolicy;
        core.setScriptSystemAccessPolicy(Policy::Deny);
        struct CatalogProgress : ProgressNotifier
        {
            explicit CatalogProgress(CelestiaCore& core) : core(core) {}
            void update(const std::string&) override
            {
                called = true;
                CHECK(core.getScriptSystemAccessPolicy() == Policy::Allow);
            }
            CelestiaCore& core;
            bool called{ false };
        } progress(core);
        REQUIRE_FALSE(core.initSimulation(configPath, {}, {}, &progress));
        CHECK(progress.called);
        CHECK(core.getScriptSystemAccessPolicy() == Policy::Deny);
        REQUIRE(core.initSimulation(fallbackPath));
        CHECK(core.getScriptSystemAccessPolicy() == Policy::Deny);
        CHECK(core.getSimulation() != nullptr);
    }
    SUBCASE("Both initialization attempts fail")
    {
        CelestiaCore core;
        REQUIRE_FALSE(core.initSimulation(configPath));
        REQUIRE_FALSE(core.initSimulation(configPath));
        CHECK(core.getSimulation() == nullptr);
    }
    using Policy = CelestiaCore::ScriptSystemAccessPolicy;
    struct DenyAccess : ProgressNotifier
    {
        explicit DenyAccess(CelestiaCore& core) : core(core) {}
        void update(const std::string&) override { core.setScriptSystemAccessPolicy(Policy::Deny); }
        CelestiaCore& core;
    };
    SUBCASE("A frontend policy change survives catalog failure and retry")
    {
        CelestiaCore core;
        core.setScriptSystemAccessPolicy(Policy::Allow);
        DenyAccess progress(core);
        REQUIRE_FALSE(core.initSimulation(configPath, {}, {}, &progress));
        CHECK(core.getScriptSystemAccessPolicy() == Policy::Deny);
        REQUIRE(core.initSimulation(fallbackPath));
        CHECK(core.getScriptSystemAccessPolicy() == Policy::Deny);
    }
#ifdef CELX
    SUBCASE("A downgrade during a successful retry isolates subsequent catalog scripts")
    {
        CelestiaCore core;
        core.setScriptSystemAccessPolicy(Policy::Deny);
        REQUIRE_FALSE(core.initSimulation(configPath));
        {
            std::ofstream out(starPath, std::ios::binary);
            constexpr char emptyCatalog[] = "CELSTARS\x00\x01\x00\x00\x00\x00";
            out.write(emptyCatalog, sizeof(emptyCatalog) - 1);
            REQUIRE(out.good());
        }
        struct CatalogPolicyChanges : DenyAccess
        {
            using DenyAccess::DenyAccess;
            void update(const std::string& path) override
            {
                DenyAccess::update(path);
                auto* firstPrivate = celestia::ephem::GetScriptedObjectContext();
                REQUIRE(firstPrivate != nullptr);
                core.setScriptSystemAccessPolicy(Policy::Allow);
                REQUIRE(luaL_dostring(firstPrivate, "celestia:requestsystemaccess(); catalogMarker = 42") == 0);
                DenyAccess::update(path);
                REQUIRE(celestia::ephem::GetScriptedObjectContext() != firstPrivate);
                lua_getglobal(firstPrivate, "catalogMarker");
                CHECK(lua_tonumber(firstPrivate, -1) == 42);
                lua_pop(firstPrivate, 1);
            }
        } progress(core);
        REQUIRE(core.initSimulation(configPath, {}, {}, &progress));
        REQUIRE(core.getScriptSystemAccessPolicy() == Policy::Deny);
        auto* context = celestia::ephem::GetScriptedObjectContext();
        REQUIRE(context != nullptr);
        lua_getglobal(context, "io");
        CHECK(lua_isnil(context, -1));
        lua_pop(context, 1);
    }
#endif
}

TEST_CASE("Tone mapping configuration accepts new curves and preserves legacy modes")
{
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    const auto path = directory.getPath("tone-mapping.cfg");
    for (const auto& [name, expected] : std::array{
             std::pair{ "Off", ToneMappingMode::None },
             std::pair{ "Manual", ToneMappingMode::Manual },
             std::pair{ "Exponential", ToneMappingMode::Manual },
             std::pair{ "aces", ToneMappingMode::ACES },
             std::pair{ "rEiNhArD", ToneMappingMode::Reinhard },
             std::pair{ "Unknown", ToneMappingMode::ACES } })
    {
        CAPTURE(name);
        {
            std::ofstream out(path);
            out << "Configuration { ToneMappingMode \"" << name << "\" }";
            REQUIRE(out.good());
        }
        CelestiaConfig config;
        config.renderDetails.output.toneMapping = ToneMappingMode::ACES;
        celestia::engine::TexturePaths textures;
        REQUIRE(ReadCelestiaConfig(path, config, textures));
        CHECK(config.renderDetails.output.toneMapping == expected);
    }
}

TEST_CASE("ReverseZ is opt-in and respects layered configuration")
{
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    const auto path = directory.getPath("depth.cfg");
    CelestiaConfig config;
    celestia::engine::TexturePaths textures;
    CHECK_FALSE(config.renderDetails.output.reverseZ);
    for (const auto& [settings, expected] : std::array{
             std::pair{ "ReverseZ true", true },
             std::pair{ "AntialiasingSamples 4", true },
             std::pair{ "ReverseZ false", false },
         })
    {
        std::ofstream(path) << "Configuration { " << settings << " }";
        REQUIRE(ReadCelestiaConfig(path, config, textures));
        CHECK(config.renderDetails.output.reverseZ == expected);
    }
}

TEST_CASE("Simulation initialization can override ReverseZ in either direction")
{
    TemporaryDirectory directory;
    const auto path = directory.getPath("depth.cfg");
    for (bool configured : { false, true })
    {
        std::ofstream(path) << "Configuration { ReverseZ " << std::boolalpha << configured << " }";
        {
            CelestiaCore core;
            REQUIRE(core.initSimulation(path));
            CHECK(core.getConfig()->renderDetails.output.reverseZ == configured);
        }
        CelestiaCore core;
        REQUIRE(core.initSimulation(path, {}, {}, nullptr, false, {}, !configured));
        CHECK(core.getConfig()->renderDetails.output.reverseZ == !configured);
    }
}

TEST_CASE("MSAA configuration separates scene sampling from presentation")
{
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    const auto path = directory.getPath("msaa.cfg");
    for (const auto& [settings, expectedScene, expectedPresent] : std::array{
             std::tuple{ "AntialiasingSamples 4", 4u, 1u },
             std::tuple{ "AntialiasingSamples 4 SceneAntialiasingSamples 1", 1u, 1u },
             std::tuple{ "AntialiasingSamples 4 PresentAntialiasingSamples 2", 4u, 2u },
             std::tuple{ "AntialiasingSamples 4 SceneAntialiasingSamples 8 PresentAntialiasingSamples 2", 8u, 2u },
         })
    {
        CAPTURE(settings);
        {
            std::ofstream out(path);
            out << "Configuration { " << settings << " }";
            REQUIRE(out.good());
        }
        CelestiaConfig config;
        celestia::engine::TexturePaths textures;
        REQUIRE(ReadCelestiaConfig(path, config, textures));
        CHECK(config.renderDetails.getSceneAASamples() == expectedScene);
        CHECK(config.renderDetails.output.presentAaSamples == expectedPresent);
    }
}

TEST_CASE("Exposure configuration keeps legacy and manual controls independent")
{
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    const auto path = directory.getPath("exposure.cfg");
    for (const auto& [settings, mode, starExposure, cameraExposure] : std::array{
             std::tuple{ "", ExposureMode::Legacy, 20.0f, 1.0f },
             std::tuple{ "StarExposure 40 CameraExposure 8", ExposureMode::Legacy, 40.0f, 8.0f },
             std::tuple{ "ExposureMode \"mAnUaL\" StarExposure 40 CameraExposure 8",
                         ExposureMode::Manual, 40.0f, 8.0f },
             std::tuple{ "ExposureMode \"Legacy\" CameraExposure 0.25",
                         ExposureMode::Legacy, 20.0f, 0.25f },
             std::tuple{ "ExposureMode \"aUtO\" StarExposure 30",
                         ExposureMode::Auto, 30.0f, 1.0f },
             std::tuple{ "ExposureMode \"Invalid\" StarExposure 30",
                         ExposureMode::Legacy, 30.0f, 1.0f } })
    {
        CAPTURE(settings);
        {
            std::ofstream out(path);
            out << "Configuration { " << settings << " }";
            REQUIRE(out.good());
        }
        CelestiaConfig config;
        celestia::engine::TexturePaths textures;
        REQUIRE(ReadCelestiaConfig(path, config, textures));
        CHECK(config.renderDetails.output.exposureMode == mode);
        CHECK(config.renderDetails.stars.exposure == starExposure);
        CHECK(config.renderDetails.output.cameraExposure == cameraExposure);
    }

    CelestiaConfig config;
    celestia::engine::TexturePaths textures;
    for (auto settings : { "ExposureMode \"Manual\" CameraExposure 16 StarExposure 35",
                           "ExposureMode \"Legacy\"" })
    {
        {
            std::ofstream out(path);
            out << "Configuration { " << settings << " }";
            REQUIRE(out.good());
        }
        REQUIRE(ReadCelestiaConfig(path, config, textures));
    }
    CHECK(config.renderDetails.output.exposureMode == ExposureMode::Legacy);
    CHECK(config.renderDetails.output.cameraExposure == 16.0f);
    CHECK(config.renderDetails.stars.exposure == 35.0f);
    CHECK(config.renderDetails.output.autoExposureMeteringRate == 15);

    {
        std::ofstream out(path);
        out << "Configuration { ExposureMode \"Auto\" AutoExposureCompensation 1.5 AutoExposureMeteringRate 5 }";
        REQUIRE(out.good());
    }
    CelestiaConfig autoConfig;
    REQUIRE(ReadCelestiaConfig(path, autoConfig, textures));
    CHECK(autoConfig.renderDetails.output.exposureMode == ExposureMode::Auto);
    CHECK(autoConfig.renderDetails.output.autoExposureCompensation == doctest::Approx(1.5f));
    CHECK(autoConfig.renderDetails.output.autoExposureMeteringRate == 5);
}

TEST_CASE("Auto exposure metering rate stays within the supported range")
{
    TemporaryDirectory directory;
    const auto path = directory.getPath("metering.cfg");
    CelestiaCore core;
    auto* renderer = core.getRenderer();
    for (const auto& [rate, expected] : std::array{ std::pair{ 0, 1 }, std::pair{ 24, 24 }, std::pair{ 31, 30 } })
    {
        {
            std::ofstream out(path);
            out << "Configuration { AutoExposureMeteringRate " << rate << " }";
            REQUIRE(out.good());
        }
        CelestiaConfig config;
        celestia::engine::TexturePaths textures;
        REQUIRE(ReadCelestiaConfig(path, config, textures));
        CHECK(config.renderDetails.output.autoExposureMeteringRate == expected);
        renderer->setAutoExposureMeteringRate(rate);
        CHECK(renderer->getAutoExposureMeteringRate() == expected);
    }

    {
        std::ofstream out(path);
        out << "Configuration { AutoExposureMeteringRate 1e12 }";
        REQUIRE(out.good());
    }
    CelestiaConfig config;
    celestia::engine::TexturePaths textures;
    REQUIRE(ReadCelestiaConfig(path, config, textures));
    CHECK(config.renderDetails.output.autoExposureMeteringRate == 30);
}

TEST_CASE("Exposure shortcuts adjust the active mode without changing the other exposure")
{
    TemporaryDirectory directory;
    const auto path = directory.getPath("exposure-shortcuts.cfg");
    {
        std::ofstream out(path);
        out << "Configuration {}";
        REQUIRE(out.good());
    }
    CelestiaCore core;
    REQUIRE(core.initSimulation(path));
    auto* renderer = core.getRenderer();
    renderer->setStarExposure(20.0f);
    renderer->setCameraExposure(4.0f);
    renderer->setExposureMode(ExposureMode::Manual);
    CHECK(renderer->usesCalibratedLighting());
    CHECK(renderer->getEffectiveCameraExposure() == 4.0f);
    for (auto style : { StarStyle::PointStars, StarStyle::PointSpreadFunction })
    {
        renderer->setStarStyle(style);
        core.charEntered(']');
        CHECK(renderer->getCameraExposure() == doctest::Approx(4.4f));
        core.charEntered('[');
        CHECK(renderer->getCameraExposure() == doctest::Approx(4.0f));
        CHECK(renderer->getStarExposure() == 20.0f);
    }
    renderer->setExposureMode(ExposureMode::Auto);
    CHECK(renderer->usesCalibratedLighting());
    CHECK(renderer->getEffectiveCameraExposure() == doctest::Approx(4.0f));
    renderer->setAutoCameraExposure(2.0f);
    CHECK(renderer->getEffectiveCameraExposure() == 2.0f);
    renderer->setAutoExposureCompensation(0.0f);
    core.charEntered(']');
    CHECK(renderer->getAutoExposureCompensation() == doctest::Approx(0.25f));
    core.charEntered('[');
    CHECK(renderer->getAutoExposureCompensation() == doctest::Approx(0.0f));
    CHECK(renderer->getCameraExposure() == 4.0f);
    CHECK(renderer->getStarExposure() == 20.0f);

    renderer->setExposureMode(ExposureMode::Manual);
    CHECK(renderer->getEffectiveCameraExposure() == 4.0f);
    renderer->setExposureMode(ExposureMode::Legacy);
    CHECK_FALSE(renderer->usesCalibratedLighting());
    core.charEntered(']');
    CHECK(renderer->getStarExposure() == doctest::Approx(22.0f));
    core.charEntered('[');
    CHECK(renderer->getStarExposure() == doctest::Approx(20.0f));
    CHECK(renderer->getCameraExposure() == doctest::Approx(4.0f));
}

TEST_CASE("Cel URLs store additional render flags independently of upstream flags")
{
    TemporaryDirectory directory;
    const auto path = directory.getPath("url-flags.cfg");
    std::ofstream(path) << "Configuration {}";
    CelestiaCore core;
    REQUIRE(core.initSimulation(path));
    core.getSimulation()->setTime(2451545.0);
    auto* renderer = core.getRenderer();
    constexpr auto local = AdditionalRenderFlags::ShowTerrain | AdditionalRenderFlags::ShowTerrainShadows |
                           AdditionalRenderFlags::ShowVolumetricGalaxies;
    constexpr auto shared = RenderFlags::ShowGalaxies | RenderFlags::ShowPlanetRings;
    renderer->setRenderFlags(shared);
    const auto url = celestia::CelestiaState::capture(core).createURL();
    REQUIRE(url.find("arf=") == std::string::npos);
    renderer->setAdditionalRenderFlags(local);
    CHECK(celestia::CelestiaState::capture(core).createURL() == url + "&arf=7");

    auto apply = [&](const std::string& link)
    {
        auto state = celestia::CelestiaState::parseURL(core, link);
        REQUIRE(state.has_value());
        renderer->setRenderFlags(RenderFlags::ShowStars);
        state->apply();
        CHECK(renderer->getRenderFlags() == shared);
    };
    apply(url);
    CHECK(renderer->getAdditionalRenderFlags() == local);
    apply(url + "&arf=0");
    CHECK(renderer->getAdditionalRenderFlags() == AdditionalRenderFlags::ShowNothing);
    CHECK(celestia::CelestiaState::capture(core).createURL().ends_with("&arf=0"));
    apply(url + "&arf=5");
    CHECK(renderer->getAdditionalRenderFlags() == (AdditionalRenderFlags::ShowTerrain | AdditionalRenderFlags::ShowVolumetricGalaxies));
    for (auto flag : { AdditionalRenderFlags::ShowBodyPsf, AdditionalRenderFlags::ShowPlanetshineScattering,
                       AdditionalRenderFlags::ShowTerrainMesh })
    {
        renderer->setAdditionalRenderFlags(local | flag);
        const auto link = celestia::CelestiaState::capture(core).createURL();
        renderer->setAdditionalRenderFlags(AdditionalRenderFlags::ShowNothing);
        apply(link);
        CHECK(renderer->getAdditionalRenderFlags() == (local | flag));
    }
}

TEST_CASE("Galaxy light gain shortcuts only affect Legacy exposure")
{
    TemporaryDirectory directory;
    const auto path = directory.getPath("galaxy-gain.cfg");
    std::ofstream(path) << "Configuration {}";
    CelestiaCore core;
    REQUIRE(core.initSimulation(path));
    auto* renderer = core.getRenderer();
    const auto flags = renderer->getRenderFlags();
    CHECK_FALSE(renderer->usesVolumetricGalaxies());
    renderer->setVolumetricGalaxies(true);
    CHECK(renderer->getRenderFlags() == flags);
    CHECK(renderer->getAdditionalRenderFlags() == (AdditionalRenderFlags::Default | AdditionalRenderFlags::ShowVolumetricGalaxies));
    renderer->setAdditionalRenderFlags(AdditionalRenderFlags::ShowNothing);
    CHECK_FALSE(renderer->usesVolumetricGalaxies());
    renderer->setAdditionalRenderFlags(AdditionalRenderFlags::ShowVolumetricGalaxies);
    const float original = Galaxy::getLightGain();
    Galaxy::setLightGain(0.5f);
    for (auto mode : { ExposureMode::Manual, ExposureMode::Auto, ExposureMode::Legacy })
    {
        renderer->setExposureMode(mode);
        CHECK(renderer->usesVolumetricGalaxies());
        core.charEntered(')');
        CHECK(Galaxy::getLightGain() == doctest::Approx(mode == ExposureMode::Legacy ? 0.55f : 0.5f));
        core.charEntered('(');
        CHECK(Galaxy::getLightGain() == doctest::Approx(0.5f));
    }
    Galaxy::setLightGain(original);
}

TEST_CASE("Layered MSAA configuration preserves explicit per-target overrides")
{
    celestia::util::CreateLogger();
    TemporaryDirectory directory;
    const auto path = directory.getPath("msaa.cfg");
    CelestiaConfig config;
    celestia::engine::TexturePaths textures;
    {
        std::ofstream out(path);
        out << "Configuration { AntialiasingSamples 4 SceneAntialiasingSamples 2 }";
        REQUIRE(out.good());
    }
    REQUIRE(ReadCelestiaConfig(path, config, textures));
    {
        std::ofstream out(path);
        out << "Configuration { AntialiasingSamples 8 PresentAntialiasingSamples 1 }";
        REQUIRE(out.good());
    }
    REQUIRE(ReadCelestiaConfig(path, config, textures));
    CHECK(config.renderDetails.getSceneAASamples() == 2);
    CHECK(config.renderDetails.output.presentAaSamples == 1);
}

std::string
catalogPath(const std::filesystem::path& path)
{
    const auto utf8 = path.generic_u8string();
    return { utf8.begin(), utf8.end() };
}

TEST_CASE("Anonymous SSC bodies and locations are independent non-selectable additions")
{
    TemporaryDirectory directory;
    auto stars = directory.getPath("stars.stc");
    auto planets = directory.getPath("planets.ssc");
    auto config = directory.getPath("celestia.cfg");
    std::ofstream(stars) << R"(Star "Sol" { RA 0 Dec 0 Distance 1 SpectralType "G2V" AbsMag 4.83 })";
    std::ofstream(planets) << R"(
"World" "Sol" { Radius 100 FixedPosition [ 1 0 0 ] }
"" "Sol/World" { Selectable false Radius 1 FixedPosition [ 0 0 101 ] }
Add SurfaceObject "" "Sol/World" { Selectable false Radius 2 LongLat [ 0 0 0 ] }
Modify "" "Sol/World" { Selectable false Radius 3 FixedPosition [ 0 0 103 ] }
Replace "" "Sol/World" { Selectable false Radius 4 FixedPosition [ 0 0 104 ] }
"" "Sol/World" { Radius 5 FixedPosition [ 0 0 105 ] }
"" "Sol/World" { Selectable true Radius 6 FixedPosition [ 0 0 106 ] }
"Named:Alias" "Sol/World" { Radius 7 FixedPosition [ 0 0 107 ] }
Modify "Alias" "Sol/World" { Radius 8 }
Location "" "Sol/World" { Selectable false LongLat [ 0 0 0 ] }
Location "" "Sol/World" { Selectable false LongLat [ 1 0 0 ] }
Location "" "Sol/World" { LongLat [ 2 0 0 ] }
Modify Location "" "Sol/World" { Selectable false LongLat [ 3 0 0 ] }
Replace Location "" "Sol/World" { Selectable false LongLat [ 4 0 0 ] }
)";
    std::ofstream(config) << "Configuration { StarCatalogs [ \"" << catalogPath(stars)
                          << "\" ] SolarSystemCatalogs [ \"" << catalogPath(planets) << "\" ] }";
    CelestiaCore core;
    REQUIRE(core.initSimulation(config));
    auto& sim = *core.getSimulation();
    auto* world = sim.findObjectFromPath("Sol/World").body();
    REQUIRE(world != nullptr);
    const auto* children = world->getSatellites();
    REQUIRE(children != nullptr);
    REQUIRE(children->getSystemSize() == 3);
    for (int i = 0; i < 2; ++i)
    {
        const Body* body = children->getBody(i);
        CHECK(body->getName().empty());
        CHECK_FALSE(body->isSelectable());
        CHECK(body->getRadius() == i + 1);
    }
    CHECK(children->find("", true, true) == nullptr);
    auto locations = GetBodyFeaturesManager()->getLocations(world);
    REQUIRE(locations.has_value());
    REQUIRE(locations->size() == 2);
    for (const auto* location : *locations)
    {
        CHECK(location->getName(true).empty());
        CHECK_FALSE(location->isSelectable());
    }
    CHECK(sim.findObjectFromPath("Sol/World/").empty());
    CHECK(sim.findObjectFromPath("Sol/World/Named").radius() == 8);
}

TEST_CASE("Anonymous stars and DSOs require Selectable false but numbered stars can omit names")
{
    TemporaryDirectory directory;
    auto stars = directory.getPath("stars.stc");
    auto deepSky = directory.getPath("objects.dsc");
    auto config = directory.getPath("celestia.cfg");
    std::ofstream(stars) << R"(
Star "" { RA 0 Dec 0 Distance 1 SpectralType "G2V" AbsMag 4 Selectable false }
Star "" { RA 1 Dec 0 Distance 2 SpectralType "G2V" AbsMag 4 }
Modify Star "" { Selectable false }
Replace Star "" { RA 2 Dec 0 Distance 3 SpectralType "G2V" AbsMag 4 Selectable false }
Add Star "" { RA 4 Dec 0 Distance 5 SpectralType "G2V" AbsMag 4 Selectable false }
Star 123 { RA 3 Dec 0 Distance 4 SpectralType "G2V" AbsMag 4 Selectable false }
Modify Star 123 { Selectable true }
)";
    std::ofstream(deepSky) << R"(
Galaxy "" { Type "Sb" Position [ 0 0 1000 ] Radius 10 AbsMag -20 Selectable false }
Galaxy "" { Type "Sb" Position [ 0 0 2000 ] Radius 10 AbsMag -20 }
Modify Galaxy "" { Selectable true }
Galaxy "" { Type "Sb" Position [ 0 0 3000 ] Radius 10 AbsMag -20 Selectable false }
)";
    std::ofstream(config) << "Configuration { StarCatalogs [ \"" << catalogPath(stars)
                          << "\" ] DeepSkyCatalogs [ \"" << catalogPath(deepSky) << "\" ] }";
    CelestiaCore core;
    REQUIRE(core.initSimulation(config));
    const auto* universe = core.getSimulation()->getUniverse();
    const auto* catalog = universe->getStarCatalog();
    REQUIRE(catalog->size() == 3);
    const auto* numbered = catalog->find(123);
    REQUIRE(numbered != nullptr);
    for (unsigned int i = 0; i < catalog->size(); ++i)
    {
        auto* star = catalog->getStar(i);
        CHECK(Selection(star).isSelectable() == (star == numbered));
    }
    const auto* objects = universe->getDSOCatalog();
    REQUIRE(objects->size() == 2);
    CHECK_FALSE(objects->getDSO(0)->isSelectable());
    CHECK_FALSE(objects->getDSO(1)->isSelectable());
}

TEST_CASE("Selectable gates picking and selection without breaking catalog paths")
{
    TemporaryDirectory directory;
    auto stars = directory.getPath("stars.stc");
    auto planets = directory.getPath("planets.ssc");
    auto deepSky = directory.getPath("objects.dsc");
    auto config = directory.getPath("celestia.cfg");
    std::ofstream(stars) << R"(
Star "Sol" { RA 0 Dec 0 Distance 1 SpectralType "G2V" AbsMag 4.83 }
Star "BlockedStar" { RA 90 Dec 0 Distance 5 SpectralType "Q" AbsMag 4.83 Selectable false }
Modify Star "BlockedStar" { SpectralType "G2V" }
)";
    std::ofstream(planets) << R"(
"World" "Sol" { Class "planet" Radius 10 FixedPosition [ 1 0 0 ] }
Location "BlockedPort" "Sol/World" { LongLat [ 0 0 0 ] Selectable false }
Location "OpenPort" "Sol/World" { LongLat [ 5 5 0 ] }
"BlockedSite:BlockedAlias" "Sol/World" {
    Class "surfacefeature" Radius 1 FixedPosition [ 0 0 15 ] TerrainMesh true Selectable false
}
Modify "BlockedSite" "Sol/World" { Clickable true }
"Child" "Sol/World/BlockedSite" { Radius 0.1 FixedPosition [ 0 2 0 ] Clickable false }
ReferencePoint "Anchor" "Sol" { FixedPosition [ 3 0 0 ] Visible true Clickable true }
Modify ReferencePoint "Anchor" "Sol" { Selectable false }
"Cloud" "Sol" { Class "diffuse" Radius 1 FixedPosition [ 4 0 0 ] Clickable true Selectable false }
Modify "Cloud" "Sol" { Selectable true }
)";
    std::ofstream(deepSky) << R"(
Galaxy "BlockedGalaxy" { Type "Sb" Position [ 0 0 1000 ] Radius 10 AbsMag -20 Selectable false }
Galaxy "OtherGalaxy" { Type "Sb" Position [ 0 1000 0 ] Radius 10 AbsMag -20 Selectable false }
Modify Galaxy "OtherGalaxy" { Selectable true }
)";
    std::ofstream(config) << "Configuration { StarCatalogs [ \"" << stars.generic_string()
                          << "\" ] SolarSystemCatalogs [ \"" << planets.generic_string()
                          << "\" ] DeepSkyCatalogs [ \"" << deepSky.generic_string() << "\" ] }";
    CelestiaCore core;
    REQUIRE(core.initSimulation(config));
    auto& sim = *core.getSimulation();
    sim.setTime(2451545.0);
    sim.setObserverOrientation(Eigen::Quaternionf::Identity());
    const auto world = sim.findObjectFromPath("Sol/World");
    REQUIRE(world.body() != nullptr);
    const auto anchor = sim.findObjectFromPath("Sol/Anchor");
    REQUIRE(anchor.body() != nullptr);
    CHECK_FALSE(anchor.isSelectable());
    CHECK(anchor.isVisible());
    CHECK(anchor.body()->isClickable());
    const auto cloud = sim.findObjectFromPath("Sol/Cloud");
    REQUIRE(cloud.body() != nullptr);
    CHECK(cloud.isSelectable());
    CHECK(cloud.body()->isClickable());
    sim.setSelection(world);
    for (auto path : { "Sol/World/BlockedAlias", "BlockedStar", "BlockedGalaxy" })
    {
        const auto object = sim.findObjectFromPath(path);
        REQUIRE_FALSE(object.empty());
        CHECK(object.isVisible());
        CHECK_FALSE(object.isSelectable());
        sim.setSelection(object);
        CHECK(sim.getSelection() == world);
    }

    CHECK(sim.findObjectFromPath("BlockedStar").radius() == sim.findObjectFromPath("Sol").radius());
    celestia::TextInput input;
    const auto port = sim.findObjectFromPath("Sol/World/BlockedPort");
    REQUIRE(port.location() != nullptr);
    sim.setSelection(port);
    CHECK(sim.getSelection() == world);
    sim.setSelection(world);
    for (auto prefix : { "Blocked", "Sol/World/Blocked", "BlockedGalaxy/" })
    {
        input.reset();
        input.appendText(&sim, prefix, true);
        CHECK(input.getCompletion().empty());
        input.charEntered(&sim, "\t", true);
        CHECK_FALSE(input.getSelectedCompletion().has_value());
        input.charEntered(&sim, "\b", true);
        CHECK(input.getCompletion().empty());
    }
    input.reset();
    input.appendText(&sim, "OpenP", true);
    REQUIRE(input.getCompletion().size() == 1);
    const auto openPort = sim.findObjectFromPath("Sol/World/OpenPort");
    REQUIRE(openPort.location() != nullptr);
    CHECK(input.getCompletion().front().getSelection() == openPort);
    sim.setSelection(openPort);
    CHECK(sim.getSelection() == openPort);
    for (auto name : { "OtherGalaxy", "Sol" })
    {
        input.reset();
        input.appendText(&sim, name, true);
        REQUIRE(input.getCompletion().size() == 1);
        CHECK(input.getCompletion().front().getSelection() == sim.findObjectFromPath(name));
    }
    input.reset();
    input.appendText(&sim, "Sol/World/BlockedSite/Ch", true);
    REQUIRE(input.getCompletion().size() == 1);
    input.charEntered(&sim, "\t", true);
    const auto child = sim.findObjectFromPath("Sol/World/BlockedSite/Child");
    REQUIRE(child.body() != nullptr);
    CHECK(input.getSelectedCompletion() == child);
    std::vector<Body*> children;
    world.body()->getSatellites()->appendSelectableChildren(children);
    REQUIRE(children.size() == 1);
    CHECK(children.front() == child.body());
    sim.setSelection(child);
    CHECK(sim.getSelection() == child);
    sim.setSelection({});
    CHECK(sim.getSelection().empty());

    const auto center = world.getPosition(sim.getTime());
    const auto site = sim.findObjectFromPath("Sol/World/BlockedSite");
    const Eigen::Vector3d offset = site.getPosition(sim.getTime()).offsetFromKm(center);
    sim.setObserverPosition(center.offsetKm(2.0 * offset));
    CHECK(sim.pickObject(-offset.normalized().cast<float>(), RenderFlags::ShowPlanets) == world);

    sim.setObserverPosition(UniversalCoord::Zero());
    std::vector<celestia::engine::StarBrowserRecord> starRows;
    celestia::engine::StarBrowser starBrowser(sim.getUniverse());
    starBrowser.setPosition(UniversalCoord::Zero());
    starBrowser.populate(starRows);
    REQUIRE(starRows.size() == 1);
    CHECK(starRows.front().star == sim.findObjectFromPath("Sol").star());
    std::vector<celestia::engine::DSOBrowserRecord> galaxyRows;
    celestia::engine::DSOBrowser galaxyBrowser(sim.getUniverse());
    galaxyBrowser.position(UniversalCoord::Zero());
    galaxyBrowser.populate(galaxyRows);
    REQUIRE(galaxyRows.size() == 1);
    CHECK(galaxyRows.front().dso == sim.findObjectFromPath("OtherGalaxy").deepsky());

    auto pick = [&](const char* path, RenderFlags flags)
    {
        const auto pos = sim.findObjectFromPath(path).getPosition(sim.getTime());
        return sim.pickObject(pos.toLy().normalized().cast<float>(), flags, 0.001f);
    };
    CHECK(pick("Sol", RenderFlags::ShowStars) == sim.findObjectFromPath("Sol"));
    CHECK(pick("BlockedStar", RenderFlags::ShowStars).empty());
    CHECK(pick("OtherGalaxy", RenderFlags::ShowGalaxies) == sim.findObjectFromPath("OtherGalaxy"));
    CHECK(pick("BlockedGalaxy", RenderFlags::ShowGalaxies).empty());
}

TEST_CASE("Terrain mesh visibility controls rendering and picking independently of terrain")
{
    TemporaryDirectory directory;
    auto stars = directory.getPath("stars.stc");
    auto planets = directory.getPath("planets.ssc");
    auto config = directory.getPath("celestia.cfg");
    std::ofstream(stars) << R"(Star "Sol" { RA 0 Dec 0 Distance 1 SpectralType "G2V" AbsMag 4.83 })";
    std::ofstream(planets) << R"(
"World" "Sol" { Class "planet" Radius 10 FixedPosition [ 1 0 0 ] }
"Site" "Sol/World" { Class "surfacefeature" Radius 1 FixedPosition [ 0 0 15 ] TerrainMesh true }
)";
    std::ofstream(config) << "Configuration { StarCatalogs [ \"" << stars.generic_string()
                          << "\" ] SolarSystemCatalogs [ \"" << planets.generic_string() << "\" ] }";
    CelestiaCore core;
    REQUIRE(core.initSimulation(config));
    auto& sim = *core.getSimulation();
    auto world = sim.findObjectFromPath("Sol/World");
    auto site = sim.findObjectFromPath("Sol/World/Site");
    REQUIRE(world.body() != nullptr);
    REQUIRE(site.body() != nullptr);
    sim.setTime(2451545.0);
    const auto center = world.getPosition(2451545.0);
    Eigen::Vector3d offset = site.getPosition(2451545.0).offsetFromKm(center);
    sim.setObserverPosition(center.offsetKm(2.0 * offset));
    sim.setObserverOrientation(Eigen::Quaternionf::Identity());
    auto* renderer = core.getRenderer();
    renderer->setRenderFlags(RenderFlags::ShowPlanets);
    auto pick = [&]()
    {
        return sim.pickObject(-offset.normalized().cast<float>(), renderer->getRenderFlags(), 0.0f,
                              renderer->usesVolumetricGalaxies(), renderer->showTerrainMesh());
    };
    CHECK(renderer->isVisibleBody(*site.body()));
    CHECK(pick() == site);
    renderer->setAdditionalRenderFlags(AdditionalRenderFlags::ShowTerrain | AdditionalRenderFlags::ShowTerrainShadows);
    CHECK_FALSE(renderer->isVisibleBody(*site.body()));
    CHECK(renderer->isVisibleBody(*world.body()));
    CHECK(pick() == world);
    renderer->setAdditionalRenderFlags(AdditionalRenderFlags::ShowTerrainMesh);
    CHECK(pick() == site);
}

TEST_CASE("SSC changes to the terrain datum require replacement LongLat coordinates")
{
    TemporaryDirectory directory;
    auto stars = directory.getPath("stars.stc");
    auto planets = directory.getPath("planets.ssc");
    auto config = directory.getPath("celestia.cfg");
    std::ofstream(stars) << R"(Star "Sol" { RA 0 Dec 0 Distance 1 SpectralType "G2V" AbsMag 4.83 })";
    std::ofstream(planets) << R"(
"World" "Sol" { Radius 10 Oblateness 0.2 FixedPosition [ 1 0 0 ] FixedRotation {} }
"Legacy" "Sol/World" { Radius 0.1 LongLat [ 0 90 1 ] }
"Site" "Sol/World" { Radius 0.1 LongLat [ 0 90 1 ] }
"Fixed" "Sol/World" { Radius 0.1 FixedPosition [ 0 0 9 ] }
Modify "Legacy" "Sol/World" { TerrainMesh true }
Modify "Site" "Sol/World" { TerrainMesh true LongLat [ 0 90 1 ] }
Modify "Site" "Sol/World" { TerrainMesh false }
Modify "Fixed" "Sol/World" { TerrainMesh true }
)";
    std::ofstream(config) << "Configuration { StarCatalogs [ \"" << stars.generic_string()
                          << "\" ] SolarSystemCatalogs [ \"" << planets.generic_string() << "\" ] }";
    CelestiaCore core;
    REQUIRE(core.initSimulation(config));
    auto& sim = *core.getSimulation();
    auto world = sim.findObjectFromPath("Sol/World");
    auto legacy = sim.findObjectFromPath("Sol/World/Legacy");
    auto site = sim.findObjectFromPath("Sol/World/Site");
    auto fixed = sim.findObjectFromPath("Sol/World/Fixed");
    REQUIRE(world.body() != nullptr);
    REQUIRE(legacy.body() != nullptr);
    REQUIRE(site.body() != nullptr);
    REQUIRE(fixed.body() != nullptr);
    CHECK_FALSE(legacy.body()->isTerrainMesh());
    CHECK(site.body()->isTerrainMesh());
    CHECK(fixed.body()->isTerrainMesh());
    const auto center = world.getPosition(2451545.0);
    CHECK(legacy.getPosition(2451545.0).offsetFromKm(center).norm() == doctest::Approx(11.0));
    CHECK(site.getPosition(2451545.0).offsetFromKm(center).norm() == doctest::Approx(9.0));
}

TEST_CASE("Ray dragging inside a galaxy uses its forward intersection")
{
    Galaxy galaxy;
    galaxy.setPosition(Eigen::Vector3d::Zero());
    galaxy.setRadius(50000.0f);
    Selection target(&galaxy);
    Observer eye(std::make_shared<celestia::engine::ObserverSettings>());
    eye.setPosition(UniversalCoord::Zero().offsetKm(Eigen::Vector3d::UnitZ() * (target.radius() * 0.5)));
    eye.setOrientation(Eigen::Quaterniond::Identity());
    REQUIRE(eye.orbit(target, Eigen::Vector3f(0, 0, -1), Eigen::Vector3f(0.05f, 0, -1).normalized()));
    CHECK(eye.getOrientation().y() < 0.0);
}

TEST_CASE("Surface navigation uses the parent datum below the equatorial radius")
{
    TemporaryDirectory directory;
    auto stars = directory.getPath("stars.stc");
    auto planets = directory.getPath("planets.ssc");
    auto config = directory.getPath("celestia.cfg");
    std::ofstream(stars) << R"(Star "Sol" { RA 0 Dec 0 Distance 1 SpectralType "G2V" AbsMag 4.83 })";
    std::ofstream(planets) << R"(
"World" "Sol" { Radius 10 Oblateness 0.2 FixedPosition [ 1 0 0 ] FixedRotation {} }
"Site" "Sol/World" { Radius 0.1 TerrainMesh true LongLat [ 0 90 0 ] }
"Spinner" "Sol" { Radius 10 FixedPosition [ 2 0 0 ] UniformRotation { Period 1 } }
"Port" "Sol/Spinner" { Radius 0.1 TerrainMesh true LongLat [ 0 0 0 ] }
"RemoteSite" "Sol" {
    Radius 0.1 TerrainMesh true LongLat [ 0 90 0 ]
    OrbitFrame { BodyFixed { Center "Sol/World" } }
}
)";
    std::ofstream(config) << "Configuration { StarCatalogs [ \"" << stars.generic_string()
                          << "\" ] SolarSystemCatalogs [ \"" << planets.generic_string() << "\" ] }";
    CelestiaCore core;
    REQUIRE(core.initSimulation(config));
    auto& sim = *core.getSimulation();
    sim.setTime(2451545.0);
    auto world = sim.findObjectFromPath("Sol/World");
    auto site = sim.findObjectFromPath("Sol/World/Site");
    REQUIRE(world.body() != nullptr);
    REQUIRE(site.body() != nullptr);
    Location city;
    city.setFeatureType(Location::City);
    city.setParentBody(world.body());
    city.setPosition(Eigen::Vector3f(0, 8, 0));
    city.setSize(0.02f);
    auto& eye = sim.getObserver();
    const auto center = world.getPosition(sim.getTime());
    const auto pole = site.getPosition(sim.getTime());
    const Eigen::Vector3d up = pole.offsetFromKm(center).normalized();
    const Eigen::Vector3f from(0, 0, -1);
    const Eigen::Vector3f to = Eigen::Vector3f(0.05f, 0, -1).normalized();
    auto remote = sim.findObjectFromPath("Sol/RemoteSite");
    REQUIRE(remote.body() != nullptr);
    sim.setTimeScale(0.0);
    REQUIRE(remote.nameParent() != world);
    for (Selection landmark : { site, remote, Selection(&city) })
    {
        sim.setSelection(landmark);
        sim.follow();
        eye.setPosition(pole.offsetKm(up * 3.0 + up.unitOrthogonal() * 0.2));
        eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
        for (int visit = 0; visit < 2; ++visit)
        {
            sim.gotoSelection(5.0, Eigen::Vector3f::UnitY(), ObserverFrame::CoordinateSystem::ObserverLocal);
            eye.update(5.0, 0.0);
            REQUIRE(sim.orbit(from, to));
            CHECK(sim.getSelection() == landmark);
            CHECK(sim.getFrame()->getRefObject() == landmark);
            CHECK(eye.getOrbitCenter({}) == world);
            CHECK(eye.getPosition().distanceFromKm(center) > 8.0);
        }
        const auto beforeCenter = eye.getPosition();
        sim.centerSelectionCO();
        core.setAltAzimuthMode(true);
        core.tick(0.5);
        core.setAltAzimuthMode(false);
        Eigen::Vector3d target = landmark.getPosition(sim.getTime()).offsetFromKm(eye.getPosition());
        CHECK((eye.getOrientation() * target.normalized() - from.cast<double>()).norm() < 1.0e-6);
        CHECK(eye.getPosition().distanceFromKm(beforeCenter) < 1.0e-8);
        CHECK(sim.getFrame()->getRefObject() == landmark);
        CHECK(sim.getSelection() == landmark);
    }

    sim.setFrame(ObserverFrame::CoordinateSystem::Ecliptical, world);
    eye.setPosition(pole.offsetKm(up));
    eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
    sim.setSelection(sim.findObjectFromPath("Sol"));
    sim.centerSelectionCO();
    eye.update(0.5, 0.0);
    Eigen::Vector3d worldRay = eye.getOrientation() * center.offsetFromKm(eye.getPosition()).normalized();
    CHECK((worldRay - from.cast<double>()).norm() < 1.0e-6);

    // A direct flight (including Ctrl+G) must not reuse Shift+C's circular path.
    eye.gotoLocation(UniversalCoord::Zero().offsetKm(up * 8.25), Eigen::Quaterniond::Identity(), 0.5);
    eye.update(0.5, 0.0);
    CHECK(eye.getPosition().distanceFromKm(pole.offsetKm(up * 0.25)) < 1.0e-6);

    sim.setFrame(ObserverFrame::CoordinateSystem::Ecliptical, site);
    sim.setSelection(site);
    eye.setPosition(pole.offsetKm(up));
    core.setAltAzimuthMode(true);
    for (double sign : { -1.0, 1.0 })
    {
        eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, sign * Eigen::Vector3d::UnitY()));
        sim.centerSelectionCO();
        core.tick(0.5);
        CHECK(eye.getOrientation().norm() == doctest::Approx(1.0));
        CHECK((eye.getOrientation() * up - Eigen::Vector3d::UnitZ()).norm() < 1.0e-6);
    }
    for (double sign : { -1.0, 1.0 })
    {
        eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, sign * Eigen::Vector3d::UnitZ()));
        const auto vertical = eye.getOrientation();
        for (int step = 0; step < 8; ++step)
        {
            eye.setAngularVelocity(sign * Eigen::Vector3d::UnitX());
            core.tick(0.01);
            CHECK(eye.getOrientation().angularDistance(vertical) < 1.0e-7);
        }
        for (int step = 0; step < 8; ++step)
        {
            const auto before = eye.getOrientation();
            eye.setAngularVelocity(-sign * Eigen::Vector3d::UnitX());
            core.tick(0.01);
            CHECK(eye.getOrientation().angularDistance(before) < 0.011);
            if (step == 0)
            {
                const auto leaving = eye.getOrientation();
                eye.setAngularVelocity(0.5 * sign * Eigen::Vector3d::UnitX());
                core.tick(0.01);
                CHECK(eye.getOrientation().angularDistance(leaving) < 1.0e-7);
            }
        }
        CHECK((eye.getOrientation() * up).y() > 0.07);

        const Eigen::Vector3d nearPole(0, std::sin(0.07), sign * std::cos(0.07));
        eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, nearPole));
        const auto beforeCrossing = eye.getOrientation();
        eye.setAngularVelocity(1.7 * sign * Eigen::Vector3d::UnitX());
        core.tick(0.1);
        CHECK(eye.getOrientation().angularDistance(beforeCrossing) < 1.0e-7);

        Eigen::Vector3d inverted(0, -0.04, sign * std::sqrt(1.0 - 0.04 * 0.04));
        eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, inverted));
        eye.setAngularVelocity(-sign * Eigen::Vector3d::UnitX());
        core.tick(0.01);
        CHECK((eye.getOrientation() * up).y() == doctest::Approx(-0.04));
        eye.setAngularVelocity(sign * Eigen::Vector3d::UnitX());
        core.tick(0.01);
        CHECK((eye.getOrientation() * up).y() < -0.049);
    }
    for (double side : { -1.0, 1.0 })
    {
        Eigen::Vector3d tilted(side * 0.0495, 0, std::sqrt(1.0 - 0.0495 * 0.0495));
        eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, tilted));
        const auto beforeRoll = eye.getOrientation();
        eye.setAngularVelocity(-side * Eigen::Vector3d::UnitY());
        core.tick(0.01);
        CHECK(eye.getOrientation().angularDistance(beforeRoll) < 1.0e-7);
        eye.setAngularVelocity(-side * Eigen::Vector3d::UnitZ());
        core.tick(0.01);
        CHECK(eye.getOrientation().angularDistance(beforeRoll) > 0.009);
        eye.setOrientation(beforeRoll);
        eye.setAngularVelocity(-side * tilted);
        core.tick(0.01);
        CHECK(eye.getOrientation().angularDistance(beforeRoll) > 0.009);
        eye.setOrientation(beforeRoll);
        for (int step = 0; step < 80; ++step)
        {
            const auto before = eye.getOrientation();
            eye.setAngularVelocity(Eigen::Vector3d(step == 0 ? -1.0 : 0.0, 0, 0));
            core.tick(0.01);
            CHECK(eye.getOrientation().angularDistance(before) < 0.031);
        }
        CHECK(std::abs((eye.getOrientation() * up).x()) < 1.0e-6);
    }

    auto spinner = sim.findObjectFromPath("Sol/Spinner");
    REQUIRE(spinner.body() != nullptr);
    Location rotatingCity;
    rotatingCity.setParentBody(spinner.body());
    rotatingCity.setFeatureType(Location::City);
    rotatingCity.setPosition(10.0f * Eigen::Vector3f(1, 1, 1).normalized());
    rotatingCity.setSize(0.02f);
    const auto spinCenter = spinner.getPosition(sim.getTime());
    Eigen::Vector3d radial = Selection(&rotatingCity).getPosition(sim.getTime()).offsetFromKm(spinCenter).normalized();
    auto port = sim.findObjectFromPath("Sol/Spinner/Port");
    REQUIRE(port.body() != nullptr);
    for (Selection landmark : { port, Selection(&rotatingCity) })
    {
        sim.setTime(2451545.0);
        sim.setSelection(landmark);
        sim.follow();
        eye.setPosition(spinCenter.offsetKm(radial * 100.0));
        for (int visit = 0; visit < 2; ++visit)
        {
            sim.gotoSelection(5.0, Eigen::Vector3f::UnitY(), ObserverFrame::CoordinateSystem::ObserverLocal);
            eye.update(2.5, 60.0);
            CHECK(eye.getPosition().distanceFromKm(spinCenter) < 101.0);
            CHECK(eye.getPosition().distanceFromKm(spinCenter) > 9.0);
            eye.update(2.5, 60.0);
        }
        sim.orbit(Eigen::Quaternionf(Eigen::AngleAxisf(0.5f, Eigen::Vector3f::UnitY())));
        CHECK(sim.getFrame()->getCoordinateSystem() == ObserverFrame::CoordinateSystem::Ecliptical);
        const auto direction = eye.getOrientation();
        eye.update(1.0, 60.0);
        CHECK(eye.getOrientation().angularDistance(direction) < 1.0e-6);
        CHECK(sim.getFrame()->getRefObject() == landmark);
        const auto before = eye.getPosition();
        sim.setSelection(world);
        sim.centerSelectionCO(0.5);
        eye.update(0.5, 0.0);
        CHECK(eye.getPosition().distanceFromKm(before) < 1.0e-8);
        Eigen::Vector3d target = world.getPosition(sim.getTime()).offsetFromKm(eye.getPosition()).normalized();
        CHECK((eye.getOrientation() * target - from.cast<double>()).norm() < 1.0e-6);

        // G looks north from overhead and stays upright as the landmark rotates.
        sim.setSelection(landmark);
        sim.follow();
        const auto start = landmark.getPosition(sim.getTime());
        const auto departure = start.offsetKm(start.offsetFromKm(spinCenter));
        eye.setPosition(departure);
        eye.setVelocity(Eigen::Vector3d(1000, 0, 0));
        core.charEntered('g');
        eye.update(0.016, 0.0);
        CHECK(eye.getPosition().distanceFromKm(departure) < 0.05);
        eye.update(2.483, 0.0);
        const auto midpoint = eye.getPosition();
        eye.update(0.002, 0.0);
        CHECK(eye.getPosition().distanceFromKm(midpoint) < 0.05);
        if (landmark.body())
        {
            const Eigen::Vector3d sight = start.offsetFromKm(eye.getPosition()).normalized();
            CHECK((eye.getOrientation() * sight).isApprox(-Eigen::Vector3d::UnitZ(), 1.0e-6));
        }
        Observer copy(eye);
        eye.update(2.5, 60.0);
        copy.update(2.5, 60.0);
        CHECK(copy.getPosition().distanceFromKm(eye.getPosition()) < 1.0e-6);
        const auto sitePosition = landmark.getPosition(sim.getTime());
        const Eigen::Vector3d normal = sitePosition.offsetFromKm(spinCenter).normalized();
        const Eigen::Vector3d offset = eye.getPosition().offsetFromKm(sitePosition).normalized();
        const Eigen::Vector3d north = spinner.body()->getOrientation(sim.getTime()).conjugate() * Eigen::Vector3d::UnitY();
        CHECK((eye.getOrientation() * offset).isApprox(Eigen::Vector3d::UnitZ(), 1.0e-6));
        CHECK((eye.getOrientation() * normal).isApprox(Eigen::Vector3d(0, 1, 1).normalized(), 1.0e-6));
        CHECK(offset.dot(north - normal * normal.dot(north)) < 0.0);
    }
    sim.setFrame(ObserverFrame::CoordinateSystem::BodyFixed, Selection(&rotatingCity));
    sim.setTimeScale(60.0);
    for (double roll : { -1.57, 1.57 })
    {
        sim.setTime(2451545.0);
        eye.setPosition(spinCenter.offsetKm(11.0 * radial));
        eye.setOrientation(Eigen::AngleAxisd(roll, Eigen::Vector3d::UnitZ()) *
                           Eigen::Quaterniond::FromTwoVectors(radial, Eigen::Vector3d::UnitZ()));
        for (int step = 0; step < 10; ++step)
        {
            core.tick(0.1);
            Eigen::Vector3d localUp = eye.getPosition().offsetFromKm(spinner.getPosition(sim.getTime())).normalized();
            CHECK((eye.getOrientation() * localUp - Eigen::Vector3d::UnitZ()).norm() < 1.0e-6);
        }
    }
    sim.setTimeScale(0.0);
    sim.setTime(2451545.0);
    core.setAltAzimuthMode(false);

    for (Selection reference : { world, site, Selection(&city) })
    {
        sim.setFrame(ObserverFrame::CoordinateSystem::Ecliptical, reference);
        eye.setPosition(pole.offsetKm(up * 0.01));
        eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
        REQUIRE(sim.orbit(from, to));
        Eigen::Vector3d ray = eye.getOrientation() * pole.offsetFromKm(eye.getPosition()).normalized();
        CHECK((ray - to.cast<double>()).norm() < 1.0e-5);
        CHECK(sim.getFrame()->getRefObject() == reference);
        const auto beforeTwist = eye.getPosition();
        for (bool useRay : { false, true })
        {
            sim.setFrame(ObserverFrame::CoordinateSystem::Universal, {});
            eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, from.cast<double>()));
            const Eigen::Quaterniond expected = Eigen::AngleAxisd(0.01, from.cast<double>()) * eye.getOrientation();
            REQUIRE(eye.orbitSurface(reference, from, 0.01f, useRay));
            CHECK(sim.getFrame()->getRefObject() == reference);
            CHECK(eye.getOrientation().angularDistance(expected) < 1.0e-7);
        }
        CHECK(eye.getPosition().distanceFromKm(beforeTwist) < 1.0e-8);
        eye.setPosition(pole.offsetKm(up * 0.01));
        eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
        sim.orbit(Eigen::Quaternionf(Eigen::AngleAxisf(0.2f, Eigen::Vector3f::UnitX())));
        Eigen::Vector3d local = world.body()->getOrientation(sim.getTime()) * eye.getPosition().offsetFromKm(center);
        double radius = local.norm() / local.cwiseQuotient(Eigen::Vector3d(10, 8, 10)).norm();
        CHECK(local.norm() - radius == doctest::Approx(0.01));
    }

    sim.setFrame(ObserverFrame::CoordinateSystem::Ecliptical, world);
    eye.setPosition(center.offsetKm(up * 40.0));
    eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
    REQUIRE(sim.orbit(from, to));
    Eigen::Vector3d globe = eye.getOrientation() * center.offsetFromKm(eye.getPosition());
    CHECK((globe - 40.0 * from.cast<double>()).norm() < 1.0e-6);
    Eigen::Vector3d midLatitude = (up + up.unitOrthogonal()).normalized();
    eye.setPosition(center.offsetKm(40.0 * midLatitude));
    eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(midLatitude, Eigen::Vector3d::UnitZ()));
    const auto beforeTwist = eye.getPosition();
    REQUIRE(eye.orbitSurface({}, from, 1.57f));
    CHECK(eye.getPosition().distanceFromKm(beforeTwist) < 1.0e-6);
    const Eigen::Vector3f across = Eigen::Vector3f(0.2f, 0, -1).normalized();
    eye.setPosition(center.offsetKm(up * 19.99));
    eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
    const auto transitionStart = eye.getPosition();
    REQUIRE(sim.orbit(from, across));
    REQUIRE(sim.orbit(across, from));
    CHECK(eye.getPosition().distanceFromKm(transitionStart) < 1.0e-6);
    eye.setPosition(center.offsetKm(up * 15.999));
    eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
    const auto beforeOrbit = eye.getPosition();
    REQUIRE(eye.orbitSurface({}, Eigen::Vector3f::UnitX(), 0.01f, false));
    CHECK(eye.getPosition().distanceFromKm(beforeOrbit) == doctest::Approx(0.16).epsilon(0.001));

    // A sky twist and its inverse must cancel throughout the altitude blend.
    for (bool tracked : { false, true })
    {
        if (tracked)
        {
            world.body()->setSemiAxes({ 10, 10, 10 });
            eye.setTrackedObject(world);
        }
        eye.setPosition(center.offsetKm(up * (tracked ? 15.05 : 12.0)));
        eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
        const auto twistPosition = eye.getPosition();
        const auto twistOrientation = eye.getOrientation();
        REQUIRE(eye.orbitSurface({}, Eigen::Vector3f::UnitX(), 1.57f));
        eye.update(0.01, 0.0);
        CHECK(eye.getPosition().distanceFromKm(twistPosition) > 1.0);
        REQUIRE(eye.orbitSurface({}, Eigen::Vector3f::UnitX(), -1.57f));
        eye.update(0.01, 0.0);
        CHECK(eye.getPosition().distanceFromKm(twistPosition) < 1.0e-5);
        CHECK(eye.getOrientation().angularDistance(twistOrientation) < 1.0e-6);
    }
    eye.setTrackedObject({});
    // A distant sphere's two computed hits can have slightly different radii.
    world.body()->setSemiAxes({ 1, 1, 1 });
    constexpr float farDistance = 4194304.0f;
    eye.setPosition(center.offsetKm(Eigen::Vector3d(0, 0, farDistance)));
    eye.setOrientation(Eigen::Quaterniond::Identity());
    REQUIRE(sim.orbit(from, Eigen::Vector3f(0.55f / farDistance, 0, -1).normalized()));
    CHECK(std::abs(eye.getPosition().distanceFromKm(center) - farDistance) < 1.0e-6);
    world.body()->setSemiAxes({ 10, 8, 10 });
    eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
    eye.setPosition(pole.offsetKm(-up * 0.01));
    CHECK_FALSE(sim.orbit(from, to));
    eye.setPosition(pole.offsetKm(up * 0.01));
    eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
    for (bool focused : { false, true })
    {
        auto focus = focused ? std::make_optional(from) : std::nullopt;
        eye.setPosition(pole);
        eye.scaleOrbitDistance({}, 2.0f, focus);
        CHECK(eye.getPosition().distanceFromKm(pole) < 1.0e-8);
        eye.scaleOrbitDistance({}, 0.5f, focus);
        CHECK(eye.getPosition().distanceFromKm(center) > 8.000001);
        eye.setPosition(pole.offsetKm(up * 0.01));
        eye.scaleOrbitDistance({}, 2.0f, focus);
        CHECK(eye.getPosition().distanceFromKm(center) == doctest::Approx(8.005));
        eye.scaleOrbitDistance({}, std::sqrt(0.5f), focus);
        eye.scaleOrbitDistance({}, std::sqrt(0.5f), focus);
        CHECK(eye.getPosition().distanceFromKm(center) == doctest::Approx(8.01));
    }

    // At mid-latitudes a radially horizontal ray can still hit the ellipsoid.
    const Eigen::Vector3d ground(6, 6.4, 0);
    const auto rotation = world.body()->getOrientation(sim.getTime());
    eye.setPosition(center.offsetKm(rotation.conjugate() * (ground + ground.normalized() * 0.01)));
    eye.setOrientation(rotation);
    const Eigen::Vector3f horizontal = Eigen::Vector3f(6.4f, -6, 0).normalized();
    const auto start = eye.getPosition();
    eye.scaleOrbitDistance({}, 4.0f, horizontal);
    Eigen::Vector3d local = rotation * eye.getPosition().offsetFromKm(center);
    CHECK(local.cwiseQuotient(Eigen::Vector3d(10, 8, 10)).norm() > 1.0);
    CHECK(local.x() > ground.x() + 0.02);
    const auto grabbed = start.offsetKm(eye.getPosition().offsetFromKm(start) / 0.75);
    eye.setPosition(start);
    const Eigen::Vector3f down = (horizontal - 0.05f * ground.normalized().cast<float>()).normalized();
    REQUIRE(sim.orbit(horizontal, down));
    Eigen::Vector3d ray = eye.getOrientation() * grabbed.offsetFromKm(eye.getPosition()).normalized();
    CHECK((ray - down.cast<double>()).norm() < 1.0e-5);
    REQUIRE(eye.orbitSurface({}, down, 1.57f));
    local = rotation * eye.getPosition().offsetFromKm(center);
    CHECK(local.cwiseQuotient(Eigen::Vector3d(10, 8, 10)).norm() > 1.0);

    const Eigen::Vector3d equator = rotation.conjugate() * Eigen::Vector3d::UnitX();
    eye.setPosition(center.offsetKm(equator * 20.0));
    eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(Eigen::Vector3d::UnitX(), Eigen::Vector3d::UnitZ()) * rotation);
    const auto initialPosition = eye.getPosition();
    const auto initialOrientation = eye.getOrientation();
    const Eigen::Vector3f outward = Eigen::Vector3f(0, 0.4f, -1).normalized();
    REQUIRE(sim.orbit(from, outward));
    REQUIRE(sim.orbit(outward, from));
    CHECK(eye.getPosition().distanceFromKm(initialPosition) < 1.0e-6);
    CHECK(eye.getOrientation().angularDistance(initialOrientation) < 1.0e-7);

    eye.setPosition(center.offsetKm(equator * 40.0));
    eye.setOrientation(initialOrientation);
    REQUIRE(sim.orbit(from, Eigen::Vector3f(0.25f, 0, -1).normalized()));
    CHECK(eye.getPosition().distanceFromKm(center) == doctest::Approx(40.0));
    CHECK((eye.getOrientation() * center.offsetFromKm(eye.getPosition()).normalized() - from.cast<double>()).norm() < 1.0e-7);

    eye.setTrackedObject(world);
    // A sky twist at the edge of the view must survive recentering by tracking.
    eye.setPosition(pole.offsetKm(up * 0.01));
    eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
    const auto beforeRimTwist = eye.getOrientation();
    REQUIRE(eye.orbitSurface({}, Eigen::Vector3f::UnitX(), 0.2f));
    eye.update(0.01, 0.0);
    CHECK(eye.getOrientation().angularDistance(beforeRimTwist) == doctest::Approx(0.2));
    CHECK(eye.getPosition().distanceFromKm(pole) == doctest::Approx(0.01));

    for (float slope : { 0.15f, 0.22f }) // Inside and beyond the original polar limb.
    {
        eye.setPosition(center.offsetKm(equator * 40.0));
        eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(Eigen::Vector3d::UnitX(), Eigen::Vector3d::UnitZ()) * rotation);
        const Eigen::Vector3f towardPole = Eigen::Vector3f(0, slope, -1).normalized();
        REQUIRE(sim.orbit(from, towardPole));
        eye.update(0.01, 0.0);
        const auto anchor = center.offsetKm(equator * 10.0);
        ray = eye.getOrientation() * anchor.offsetFromKm(eye.getPosition()).normalized();
        CHECK((ray - towardPole.cast<double>()).norm() < 1.0e-5);
    }

    auto pickRay = [&](const Eigen::Vector3d& point) -> Eigen::Vector3f
    {
        auto target = center.offsetKm(rotation.conjugate() * point);
        return (eye.getOrientation() * target.offsetFromKm(eye.getPosition())).normalized().cast<float>();
    };
    eye.setPosition(center.offsetKm(equator * 40.0));
    eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(Eigen::Vector3d::UnitX(), Eigen::Vector3d::UnitZ()) * rotation);
    auto focus = pickRay(ground);
    REQUIRE(eye.orbitSurface({}, focus, 1.57f));
    eye.update(0.01, 0.0);
    CHECK((pickRay(ground) - focus).norm() < 1.0e-5f);

    // The tracked solution must not put the anchor behind the horizon.
    eye.setPosition(center.offsetKm(up * 32.0));
    eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
    focus = pickRay({ 10.0 * std::sqrt(1.0 - 0.26 * 0.26), 2.08, 0 });
    REQUIRE(eye.orbitSurface({}, focus, 0.44f));
    const auto lastVisible = eye.getPosition();
    REQUIRE(eye.orbitSurface({}, focus, 0.08f));
    CHECK(eye.getPosition().distanceFromKm(lastVisible) < 1.0e-8);
    REQUIRE(eye.orbitSurface({}, focus, -0.08f));
    CHECK(eye.getPosition().distanceFromKm(lastVisible) > 0.1);

    eye.setPosition(center.offsetKm(equator * 20.0));
    const Eigen::Vector3d limb(5.2, 8.0 * std::sqrt(1.0 - 0.52 * 0.52), 0.0);
    const Eigen::Vector3d other(4.0, 0.0, std::sqrt(57.7344));
    CHECK_FALSE(sim.orbit(pickRay(limb), pickRay(other)));

    for (double delta : { -0.0001, 0.0, 0.0001 })
    {
        eye.setPosition(center.offsetKm(up * 16.0));
        eye.setOrientation(Eigen::Quaterniond::FromTwoVectors(up, Eigen::Vector3d::UnitZ()));
        auto before = eye.getOrientation();
        REQUIRE(sim.orbit(pickRay({ 8, 4.8, 0 }), pickRay({ 8 + delta, 4.8, 0 })));
        CHECK(eye.getOrientation().angularDistance(before) < 0.001);
    }

    // Keep a constrained pan anchored across an unreachable pointer position.
    const Eigen::Quaterniond polar =
        Eigen::Quaterniond::FromTwoVectors(Eigen::Vector3d::UnitY(), Eigen::Vector3d::UnitZ()) * rotation;
    eye.setPosition(center.offsetKm(up * 32.0));
    eye.setOrientation(polar);
    eye.setFOV(2.0f * std::atan(0.5f));
    core.setZoomFromFOV();
    core.setInteractionFlags(CelestiaCore::InteractionFlags::RayBasedDragging);
    auto dimensions = core.getWindowDimension();
    float w = static_cast<float>(std::get<0>(dimensions));
    float h = static_cast<float>(std::get<1>(dimensions));
    auto pan = [&](float startSlope, float endSlope, bool begin)
    {
        core.panUpdate(w * 0.5f + endSlope * h, h * 0.5f, (endSlope - startSlope) * h, 0.0f, true, begin);
    };
    const auto beforePan = eye.getPosition();
    eye.setTrackedObject({});
    pan(0.0f, 0.29f, true);
    CHECK(eye.getPosition().distanceFromKm(beforePan) < 1.0e-8);
    pan(0.29f, 0.0f, false);
    CHECK(eye.getPosition().distanceFromKm(beforePan) < 1.0e-6);
    eye.setTrackedObject(world);
    // A previous ground hit must not override a new sky start after zooming out.
    pan(0.0f, 0.01f, true);
    const auto movedOnGround = eye.getPosition();
    REQUIRE(movedOnGround.distanceFromKm(beforePan) > 0.01);
    pan(0.01f, 0.31f, false);
    CHECK(eye.getPosition().distanceFromKm(movedOnGround) < 1.0e-8);
    core.pinchUpdate(w * 0.5f, h * 0.5f, 0.5f, false);
    const auto skyPosition = eye.getPosition();
    const auto skyOrientation = eye.getOrientation();
    auto crossSky = [&](bool begin)
    {
        pan(0.31f, 0.0f, begin);
        pan(0.0f, 0.01f, false);
    };
    crossSky(false);
    const auto resumed = eye.getOrientation();
    eye.setPosition(skyPosition);
    eye.setOrientation(skyOrientation);
    crossSky(true);
    CHECK(eye.getOrientation().angularDistance(resumed) < 1.0e-7);

    eye.setPosition(beforePan);
    eye.setOrientation(polar);
    pan(8.0f / 27.2f, 0.31f, true);
    CHECK(eye.getPosition().distanceFromKm(beforePan) < 1.0e-8);
    pan(0.31f, 0.29f, false);
    eye.update(0.01, 0.0);
    CHECK((pickRay({ 8, 4.8, 0 }) - Eigen::Vector3f(0.29f, 0, -1).normalized()).norm() < 1.0e-5f);

    // A stale grab must neither move a stationary camera nor affect the next drag.
    auto checkRestart = [&](float x)
    {
        auto& camera = sim.getObserver();
        const auto position = camera.getPosition();
        const auto orientation = camera.getOrientation();
        core.panUpdate(x, h * 0.5f, 0, 0, true, false);
        CHECK(camera.getPosition().distanceFromKm(position) < 1.0e-8);
        CHECK(camera.getOrientation().angularDistance(orientation) < 1.0e-8);
        auto move = [&](bool begin)
        {
            core.panUpdate(x - 0.01f * h, h * 0.5f, -0.01f * h, 0, true, begin);
        };
        move(false);
        const auto moved = camera.getPosition();
        const auto turned = camera.getOrientation();
        camera.setPosition(position);
        camera.setOrientation(orientation);
        move(true);
        CHECK(camera.getPosition().distanceFromKm(position) > 1.0e-5);
        CHECK(camera.getPosition().distanceFromKm(moved) < 1.0e-6);
        CHECK(camera.getOrientation().angularDistance(turned) < 1.0e-7);
    };
    for (bool zoom : { false, true })
    {
        eye.setPosition(beforePan);
        eye.setOrientation(polar);
        pan(8.0f / 27.2f, 0.31f, true);
        if (zoom)
            core.pinchUpdate(w * 0.5f, h * 0.5f, 2.0f, false);
        else
            eye.setTrackedObject({});
        checkRestart(w * 0.5f + 0.31f * h);
        eye.setTrackedObject(world);
    }

    // A centered pinch changes distance without changing the pole or its normal.
    eye.setPosition(beforePan);
    eye.setOrientation(polar);
    pan(0.0f, 0.31f, true);
    CHECK(eye.getPosition().distanceFromKm(beforePan) < 1.0e-8);
    core.pinchUpdate(w * 0.5f, h * 0.5f, 2.0f, false);
    checkRestart(w * 0.5f + 0.31f * h);

    // A wider viewport can remap the same stationary pointer to a reachable ray.
    eye.setPosition(beforePan);
    eye.setOrientation(polar);
    auto* viewport = core.getViewByObserver(&eye);
    REQUIRE(viewport != nullptr);
    viewport->width = 1.0f - 0.04f * h / w;
    pan(8.0f / 27.2f - 0.02f, 0.29f, true);
    viewport->width = 1.0f;
    checkRestart(w * 0.5f + 0.29f * h);

    // Narrowing the view leaves the old grab blocked but allows a fresh drag.
    eye.setPosition(beforePan);
    eye.setOrientation(polar);
    pan(8.0f / 27.2f, 0.31f, true);
    viewport->width = 1.0f - 0.01f * h / w;
    checkRestart(w * 0.5f + 0.31f * h);
    viewport->width = 1.0f;

    // Roll moves the blocked polar drag onto the wider equator.
    eye.setPosition(center.offsetKm(equator * 40.0));
    const auto beforeRoll = eye.getPosition();
    eye.setOrientation(Eigen::AngleAxisd(1.57, Eigen::Vector3d::UnitZ()) * initialOrientation);
    pan(0.20f, 0.22f, true);
    CHECK(eye.getPosition().distanceFromKm(beforeRoll) < 1.0e-8);
    eye.setOrientation(initialOrientation);
    checkRestart(w * 0.5f + 0.22f * h);

    // A centered twist changes camera roll even with a circular silhouette.
    eye.setPosition(beforePan);
    eye.setOrientation(polar);
    pan(8.0f / 27.2f, 0.31f, true);
    core.rotateUpdate(w * 0.5f, h * 0.5f, 1.57f, true);
    REQUIRE(eye.getOrientation().angularDistance(polar) > 1.5);
    checkRestart(w * 0.5f + 0.31f * h);

    // The body can turn while the camera and pointer remain still.
    eye.setPosition(beforePan);
    eye.setOrientation(polar);
    world.body()->setSemiAxes({ 8, 10, 10 });
    pan(6.4f / 26.0f, 0.31f, true);
    CHECK(eye.getPosition().distanceFromKm(beforePan) < 1.0e-8);
    world.body()->setGeometryOrientation(Eigen::Quaternionf(Eigen::AngleAxisf(1.57f, Eigen::Vector3f::UnitY())));
    checkRestart(w * 0.5f + 0.31f * h);
    world.body()->setGeometryOrientation(Eigen::Quaternionf::Identity());

    // A polar roll changes the silhouette even when the grabbed normal is unchanged.
    world.body()->setSemiAxes({ 9, 8, 10 });
    eye.setPosition(beforePan);
    eye.setOrientation(polar);
    pan(0.0f, 0.31f, true);
    CHECK(eye.getPosition().distanceFromKm(beforePan) < 1.0e-8);
    eye.setOrientation(Eigen::AngleAxisd(1.57, Eigen::Vector3d::UnitZ()) * polar);
    checkRestart(w * 0.5f + 0.31f * h);
    world.body()->setSemiAxes({ 10, 8, 10 });

    // At high magnification a sub-microradian remapping spans many pixels.
    eye.setPosition(center.offsetKm(up * 1250000.0));
    eye.setOrientation(polar);
    const auto distant = eye.getPosition();
    eye.setFOV(2.0f * std::atan(0.00001f));
    core.setZoomFromFOV();
    viewport->width = 1.0f - 0.06f * h / w;
    pan(0.29f, 0.36f, true);
    CHECK(eye.getPosition().distanceFromKm(distant) < 1.0e-6);
    viewport->width = 1.0f;
    checkRestart(w * 0.5f + 0.36f * h);

    // Centered magnification and symmetric resizing leave the center ray unchanged.
    for (bool resize : { false, true })
    {
        eye.setPosition(center.offsetKm(up * 16.0));
        eye.setOrientation(polar);
        eye.setFOV(2.0f * std::atan(1.0f));
        core.setZoomFromFOV();
        const auto beforeChange = eye.getPosition();
        pan(4.0f / 11.2f, 0.0f, true);
        CHECK(eye.getPosition().distanceFromKm(beforeChange) < 1.0e-8);
        if (resize)
        {
            viewport->x = 0.125f;
            viewport->width = 0.75f;
        }
        else
        {
            core.pinchUpdate(w * 0.5f, h * 0.5f, 2.0f, true);
        }
        checkRestart(w * 0.5f);
        viewport->x = 0.0f;
        viewport->width = 1.0f;
    }

    // A second view must not inherit the blocked ray from the first.
    eye.setPosition(beforePan);
    eye.setOrientation(polar);
    eye.setFOV(2.0f * std::atan(1.0f));
    core.setZoomFromFOV();
    core.splitView(celestia::View::VerticalSplit);
    auto observers = core.getObservers();
    REQUIRE(observers.size() == 2);
    core.panUpdate(w * 0.25f + 0.155f * h, h * 0.5f, (0.31f - 8.0f / 27.2f) * h * 0.5f, 0.0f, true, true);
    CHECK(eye.getPosition().distanceFromKm(beforePan) < 1.0e-8);
    core.setActiveView(core.getViewByObserver(observers[1]));
    checkRestart(w * 0.75f + 0.155f * h);
    CHECK(sim.getActiveObserver() == observers[1]);
}

TEST_CASE("SSC atmosphere refraction overrides preserve existing atmosphere data")
{
    TemporaryDirectory directory;
    auto stars = directory.getPath("stars.stc");
    auto planets = directory.getPath("planets.ssc");
    auto config = directory.getPath("celestia.cfg");
    {
        std::ofstream out(stars);
        out << R"(Star "Sol" { RA 0 Dec 0 Distance 1 SpectralType "G2V" AbsMag 4.83 })";
        REQUIRE(out.good());
    }
    {
        std::ofstream out(planets);
        out << R"(
"Earth" "Sol" {
    Radius 6378.1366
    EllipticalOrbit { Period 1 SemiMajorAxis 1 }
    Atmosphere {
        Height 100
        Mie 0.0002
        MieScaleHeight 8.5
        Rayleigh [ 0.0054 0.0081 0.0167 ]
        Absorption [ 0.0027 0.0017 0.0002 ]
    }
}
Modify "Earth" "Sol" { Atmosphere { Refractivity 0.000277 RefractionScaleHeight 8 } }
Modify "Earth" "Sol" { Atmosphere { Refractivity 0.001 RefractionScaleHeight -1 } }
)";
        REQUIRE(out.good());
    }
    {
        std::ofstream out(config);
        out << "Configuration { StarCatalogs [ \"" << stars.generic_string()
            << "\" ] SolarSystemCatalogs [ \"" << planets.generic_string() << "\" ] }";
        REQUIRE(out.good());
    }
    CelestiaCore core;
    REQUIRE(core.initSimulation(config));
    auto selection = core.getSimulation()->findObjectFromPath("Sol/Earth");
    REQUIRE(selection.body() != nullptr);
    auto* atmosphere = GetBodyFeaturesManager()->getAtmosphere(selection.body());
    REQUIRE(atmosphere != nullptr);
    CHECK(atmosphere->refractivity == doctest::Approx(.000277).scale(0));
    CHECK(atmosphere->refractionScaleHeight == 8);
    CHECK(atmosphere->mieScaleHeight == 8.5f);
    CHECK(atmosphere->rayleighScaleHeight == 0);
    CHECK(atmosphere->height == 100);
    auto profile = celestia::engine::GetEclipseProfile(*atmosphere, selection.body()->getRadius(),
                                                        384400, .00465);
    REQUIRE(profile != nullptr);
    const auto& center = profile->pixels.front();
    CHECK(center.x() > center.y());
    CHECK(center.y() > center.z());
}

TEST_SUITE_END();
