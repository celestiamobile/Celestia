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
#include <celengine/eclipse.h>
#include <celengine/galaxy.h>
#include <celengine/selection.h>
#include <celengine/simulation.h>
#include <celengine/surface.h>
#include <celengine/texmanager.h>
#include <celengine/terrain.h>
#include <celengine/texture.h>
#include <celengine/virtualtex.h>
#include <celimage/image.h>
#include <celimage/imageformats.h>
#include <celmath/frustum.h>
#include <celestia/celestiacore.h>
#include <celestia/celestiastate.h>
#include <celestia/configfile.h>
#include <celestia/progressnotifier.h>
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
         std::size_t payloadSize)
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
    }
    for (std::uint32_t value : header)
        writeLE32(out, value);

    std::array<char, 32> payload{};
    REQUIRE(payloadSize <= payload.size());
    out.write(payload.data(), static_cast<std::streamsize>(payloadSize));
}

} // namespace

TEST_SUITE_BEGIN("Loader validation");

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

TEST_CASE("Virtual terrain requires complete base coverage and shares each pole")
{
    using namespace celestia::engine;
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
    apply(url + "&arf=5");
    CHECK(renderer->getAdditionalRenderFlags() == (AdditionalRenderFlags::ShowTerrain | AdditionalRenderFlags::ShowVolumetricGalaxies));
    for (auto flag : { AdditionalRenderFlags::ShowBodyPsf, AdditionalRenderFlags::ShowPlanetshineScattering })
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
    CHECK(renderer->getAdditionalRenderFlags() == AdditionalRenderFlags::ShowVolumetricGalaxies);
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
