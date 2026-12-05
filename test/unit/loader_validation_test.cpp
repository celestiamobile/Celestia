// loader_validation_test.cpp
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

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

#include <celengine/texmanager.h>
#include <celengine/texture.h>
#include <celengine/virtualtex.h>
#include <celengine/virtualtexturelayout.h>
#include <celengine/warpmesh.h>
#include <celimage/image.h>
#include <celimage/imageformats.h>
#include <celestia/celestiacore.h>
#include <celestia/configfile.h>
#include <celestia/progressnotifier.h>
#ifdef CELX
#include <celephem/scriptobject.h>
#endif
#include <celutil/logger.h>

TEST_CASE("Rectangular presentation warp meshes share valid triangles and inverse UV mapping")
{
    for (auto dimensions : { std::pair{ 3u, 2u }, std::pair{ 2u, 3u } })
    {
        auto [nx, ny] = dimensions;
        std::vector<WarpMesh::WarpVertex> vertices;
        for (unsigned int y = 0; y < ny; ++y)
            for (unsigned int x = 0; x < nx; ++x)
            {
                float u = static_cast<float>(x) / (nx - 1);
                float v = static_cast<float>(y) / (ny - 1);
                vertices.push_back({ 2 * u - 1, 2 * v - 1, u, v, 1 });
            }
        WarpMesh mesh(nx, ny, std::move(vertices));
        auto indices = mesh.indices();
        REQUIRE(indices.size() == (nx - 1) * (ny - 1) * 6);
        for (auto index : indices)
            REQUIRE(index < mesh.vertices().size());
        float u, v;
        REQUIRE(mesh.mapVertex(0.25f, -0.5f, u, v));
        CHECK(u == doctest::Approx(0.25f));
        CHECK(v == doctest::Approx(-0.5f));
        CHECK_FALSE(mesh.mapVertex(2, 0, u, v));
    }
}

TEST_CASE("Image mip rows use their own padded stride")
{
    using celestia::engine::Image;
    using celestia::engine::PixelFormat;
    for (auto format : { PixelFormat::RGB, PixelFormat::RGBA })
    {
        Image image(format, 11, 5, 3);
        auto* mip = image.getMipLevel(1);
        REQUIRE(mip != nullptr);
        auto* row = image.getPixelRow(1, 1);
        int stride = format == PixelFormat::RGB ? 16 : 20;
        CHECK(row == mip + stride);
        CHECK(row + stride == image.getMipLevel(2));
        CHECK(image.getPixelRow(1, 2) == nullptr);
        CHECK(image.getPixelRow(-1, 0) == nullptr);
        CHECK(image.getPixelRow(0, -1) == nullptr);
    }
}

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

TEST_CASE("Virtual texture descriptors share sparse hierarchy and ancestor coordinates")
{
    using celestia::engine::VirtualTextureDescriptor;
    using celestia::engine::VirtualTextureLayout;
    using celestia::engine::VirtualTileAddress;
    TemporaryDirectory directory;
    auto path = directory.getPath("surface.ctx");
    {
        std::ofstream out(path);
        out << "VirtualTexture { ImageDirectory \"tiles\" BaseSplit 1 TileSize 128 "
               "TileType \"png\" TilePrefix \"map_\" }";
    }
    std::string error;
    auto descriptor = VirtualTextureDescriptor::load(path, error);
    REQUIRE(descriptor.has_value());
    CHECK(error.empty());
    CHECK(descriptor->directory == directory.getPath("tiles"));
    std::filesystem::create_directories(descriptor->directory / "level0");
    std::filesystem::create_directories(descriptor->directory / "level2");
    for (const auto* name : { "map_1_0.png", "map_4_0.png", "other_0_0.png", "map_-1_0.png" })
        std::ofstream(descriptor->directory / "level0" / name).put('\0');
    std::ofstream(descriptor->directory / "level2/map_5_2.png").put('\0');
    VirtualTextureLayout layout;
    REQUIRE(layout.scan(*descriptor, error));
    CHECK(layout.levels() == 4);
    CHECK(layout.tiles().size() == 2);
    auto ancestor = layout.ancestor({ 3, 4, 3 });
    REQUIRE(ancestor.has_value());
    CHECK(*ancestor == VirtualTileAddress{ 1, 1, 0 });
    auto transform = ancestor->transformFrom({ 3, 4, 3 });
    CHECK(transform == std::array<float, 4>{ 0.25f, 0.25f, 0.0f, 0.75f });
    CHECK(layout.ancestor({ 3, 5, 2 }) == VirtualTileAddress{ 3, 5, 2 });
    CHECK_FALSE(layout.ancestor({ 3, 0, 0 }).has_value());
    CHECK_FALSE(layout.ancestor({ 31, 0, 0 }).has_value());

    for (const auto* fields : {
        "BaseSplit -1 TileSize 64", "BaseSplit 0.5 TileSize 64", "BaseSplit 18 TileSize 64",
        "BaseSplit 0 TileSize 63", "BaseSplit 0 TileSize 96", "BaseSplit 17 TileSize 8192",
    })
    {
        CAPTURE(fields);
        {
            std::ofstream out(path);
            out << "VirtualTexture { ImageDirectory \".\" " << fields << " }";
        }
        CHECK_FALSE(VirtualTextureDescriptor::load(path, error).has_value());
        CHECK_FALSE(error.empty());
    }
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

TEST_SUITE_END();
