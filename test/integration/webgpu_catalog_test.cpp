// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <limits>
#include <numbers>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <doctest.h>
#include <png.h>

#include <celastro/astro.h>
#include <celengine/meshmanager.h>
#include <celengine/atmosphere.h>
#include <celengine/asterism.h>
#include <celengine/boundaries.h>
#include <celengine/body.h>
#include <celengine/console.h>
#include <celengine/dsodbbuilder.h>
#include <celengine/dsodb.h>
#include <celengine/galaxy.h>
#include <celengine/globular.h>
#include <celengine/nebula.h>
#include <celengine/location.h>
#include <celengine/markergeometry.h>
#include <celengine/axisarrow.h>
#include <celengine/planetgrid.h>
#include <celengine/visibleregion.h>
#include <celengine/observer.h>
#include <celengine/rectangle.h>
#include <celengine/simulation.h>
#include <celengine/solarsys.h>
#include <celengine/stardbbuilder.h>
#include <celengine/starcolors.h>
#include <celengine/texmanager.h>
#include <celengine/universe.h>
#include <celengine/urlmanager.h>
#ifdef USE_FFMPEG
#include <celengine/videooverlay.h>
#include <celestia/ffmpegcapture.h>
#endif
#include <celephem/orbit.h>
#include <celephem/rotation.h>
#include <celimage/image.h>
#include <celimage/pixelformat.h>
#include <celmath/geomutil.h>
#include <celestia/hud.h>
#include <celestia/celestiacore.h>
#include <celestia/webgpu/renderer.h>
#include <celestia/timeinfo.h>
#include <celestia/viewmanager.h>
#include <celmodel/model.h>
#include <celrender/webgpu/blit.h>
#include <celrender/webgpu/bodyparameters.h>
#include <celrender/webgpu/atmosphere.h>
#include <celrender/webgpu/catalogstars.h>
#include <celrender/webgpu/context.h>
#include <celrender/webgpu/comet.h>
#include <celrender/webgpu/ellipsoid.h>
#include <celrender/webgpu/engineuploads.h>
#include <celrender/webgpu/model.h>
#include <celrender/webgpu/markers.h>
#include <celrender/webgpu/overlay.h>
#include <celrender/webgpu/rendertarget.h>
#include <celrender/webgpu/scene.h>
#include <celrender/webgpu/texturecache.h>
#include <celrender/webgpu/virtualtexture.h>
#include <celrender/webgpu/text.h>
#include <celrender/comettail.h>
#include <celutil/logger.h>

namespace gpu = celestia::render::webgpu;

namespace
{

struct PlanetFixture
{
    celestia::engine::GeometryPaths geometry;
    celestia::engine::TexturePaths textures;
    Universe universe{ {}, std::make_unique<celestia::engine::UrlManager>() };

    PlanetFixture()
    {
        celestia::util::CreateLogger(celestia::util::Level::Error);
        auto& urls = *universe.getUrlManager();
        StarDatabaseBuilder builder(geometry, textures, urls);
        builder.setNameDatabase(std::make_unique<StarNameDatabase>());
        std::istringstream input(R"stc(
            Star 1 "Fixture" { Position [0 0 0] SpectralType "G2V" AbsMag 6 }
        )stc");
        REQUIRE(builder.load(input, {}));
        universe.setStarCatalog(builder.finish());
        universe.setSolarSystemCatalog(std::make_unique<SolarSystemCatalog>());
        SolarSystemsBuilder planets(universe, geometry, textures, urls);
        std::istringstream ssc(R"ssc(
            "Planet" "Fixture" {
                Radius 1000
                Color [1 0 0]
                EllipticalOrbit { Period 1 SemiMajorAxis 1 }
            }
        )ssc");
        REQUIRE(planets.parseSsc(ssc, {}));
        planets.finish();
    }
};

struct TextureFixture
{
    std::filesystem::path directory = std::filesystem::temp_directory_path() /
        ("celestia-webgpu-textures-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    TextureFixture()
    {
        celestia::util::CreateLogger(celestia::util::Level::Error);
        std::filesystem::create_directories(directory / "textures/medres");
    }

    ~TextureFixture() { std::filesystem::remove_all(directory); }

    void tile(const std::filesystem::path& path, std::array<unsigned char, 4> color,
              unsigned int width = 64, unsigned int height = 64)
    {
        std::filesystem::create_directories(path.parent_path());
        std::vector<unsigned char> pixels(width * height * 4);
        for (std::size_t offset = 0; offset < pixels.size(); offset += 4)
            std::copy(color.begin(), color.end(), pixels.begin() + offset);
        png_image image{};
        image.version = PNG_IMAGE_VERSION;
        image.width = width;
        image.height = height;
        image.format = PNG_FORMAT_RGBA;
        REQUIRE(png_image_write_to_file(&image, path.string().c_str(), 0, pixels.data(), 0, nullptr));
    }

    celestia::util::TextureHandle create(celestia::engine::TexturePaths& paths,
                                        const std::array<std::byte, 4>& color,
                                        const std::filesystem::path& filename = "clouds.png")
    {
        png_image image{};
        image.version = PNG_IMAGE_VERSION;
        image.width = image.height = 1;
        image.format = PNG_FORMAT_RGBA;
        auto path = directory / "textures/medres" / filename;
        REQUIRE(png_image_write_to_file(&image, path.string().c_str(), 0, color.data(), 0, nullptr));
        auto handle = paths.getHandle(filename, directory);
        REQUIRE(handle != celestia::util::TextureHandle::Invalid);
        return handle;
    }
};

struct ModelResources
{
    std::shared_ptr<celestia::engine::GeometryPaths> geometryPaths =
        std::make_shared<celestia::engine::GeometryPaths>();
    std::shared_ptr<celestia::engine::TexturePaths> texturePaths =
        std::make_shared<celestia::engine::TexturePaths>();
    std::shared_ptr<celestia::engine::ResourceSystem> system =
        std::make_shared<celestia::engine::ResourceSystem>(1);
    std::shared_ptr<celestia::engine::GeometryManager> geometry =
        std::make_shared<celestia::engine::GeometryManager>(geometryPaths, texturePaths, *system);

    ~ModelResources() { system->shutdown(); }
};

struct GalaxyTemplates
{
    TextureFixture files;
    std::filesystem::path previous = std::filesystem::current_path();

    GalaxyTemplates()
    {
        std::filesystem::create_directories(files.directory / "models");
        std::array<unsigned char, 32 * 32> pixels{};
        for (unsigned int y = 0; y < 32; ++y)
        {
            for (unsigned int x = 0; x < 32; ++x)
            {
                float radius = std::hypot((x + 0.5f) / 32 - 0.5f, (y + 0.5f) / 32 - 0.5f);
                pixels[y * 32 + x] = radius < 0.4f ? 200 : 0;
            }
        }
        png_image image{};
        image.version = PNG_IMAGE_VERSION;
        image.width = image.height = 32;
        image.format = PNG_FORMAT_GRAY;
        for (const auto* name : { "S0", "Sa", "Sb", "Sc", "SBa", "SBb", "SBc", "E0" })
        {
            auto path = files.directory / "models" / (std::string(name) + ".png");
            REQUIRE(png_image_write_to_file(&image, path.string().c_str(), 0, pixels.data(), 0, nullptr));
        }
        std::filesystem::current_path(files.directory);
    }

    ~GalaxyTemplates() { std::filesystem::current_path(previous); }
};

} // namespace

TEST_CASE("WebGPU virtual textures stream sparse tiles with resident parent fallback and independent maps")
{
    TextureFixture files;
    auto directory = files.directory / "tiles";
    files.tile(directory / "level0/tx_0_0.png", { 255, 0, 0, 255 });
    files.tile(directory / "level0/tx_1_0.png", { 0, 0, 255, 255 });
    files.tile(directory / "level1/tx_0_0.png", { 0, 255, 0, 255 });
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    celestia::engine::ResourceSystem resources(1);
    resources.setUploadBudgetBytes(1);
    celestia::engine::VirtualTextureDescriptor descriptor;
    descriptor.directory = directory;
    descriptor.tileSize = 64;
    descriptor.type = "png";
    auto texture = gpu::VirtualTexture::create(*context, resources, descriptor, {}, error);
    REQUIRE(texture != nullptr);
    const std::array<gpu::MeshVertex, 4> vertices{
        gpu::MeshVertex{ { -1, 1, 0 }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { -1, -1, 0 }, { 0, 0, 1 }, { 0, 1 } },
        gpu::MeshVertex{ { 1, -1, 0 }, { 0, 0, 1 }, { 1, 1 } },
        gpu::MeshVertex{ { 1, 1, 0 }, { 0, 0, 1 }, { 1, 0 } },
    };
    const std::array<std::uint32_t, 6> indices{ 0, 1, 2, 0, 2, 3 };
    auto mesh = gpu::Mesh::create(*context, vertices, indices, error);
    REQUIRE(mesh != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(257, 129, 1, error));
    gpu::LitMeshPipeline pipeline(*context);
    REQUIRE(pipeline.initialize({}, error));
    gpu::LitMeshPipeline::Parameters parameters;
    parameters.ambientLight = 1;
    parameters.lightColor = { 0, 0, 0 };
    auto hiddenClip = parameters.clipFromModel;
    hiddenClip[12] = 10;
    REQUIRE(texture->prepare(hiddenClip, parameters.viewFromModel, parameters.uvTransform, 257, 129, error));
    CHECK_FALSE(texture->pending());
    REQUIRE(texture->prepare(parameters.clipFromModel, parameters.viewFromModel, parameters.uvTransform, 257, 129, error));
    CHECK(texture->pending());
    auto waitFor = [&](gpu::VirtualTexture& value, std::size_t count)
    {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (value.residentTiles() < count && value.error().empty() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            resources.beginFrame();
            resources.drainCaches();
        }
        INFO(value.error());
        REQUIRE(value.error().empty());
        REQUIRE(value.residentTiles() == count);
    };
    auto render = [&](const gpu::LitMeshPipeline::Maps* maps, const gpu::Texture2D* binding = nullptr)
    {
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        REQUIRE(pipeline.draw(pass, *mesh, binding == nullptr ? texture->texture() : *binding,
                              parameters, error, std::nullopt, maps));
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        return pixels;
    };
    auto pixel = [](const std::vector<std::byte>& pixels, unsigned int x, unsigned int y)
    {
        auto offset = (y * 257 + x) * 4;
        return std::array{ std::to_integer<int>(pixels[offset]), std::to_integer<int>(pixels[offset + 1]),
                           std::to_integer<int>(pixels[offset + 2]) };
    };
    waitFor(*texture, 1);
    auto fallback = render(nullptr);
    CHECK(pixel(fallback, 32, 16) == std::array{ 255, 0, 0 });
    CHECK(pixel(fallback, 192, 16) == std::array{ 0, 0, 0 });
    waitFor(*texture, 3);
    CHECK_FALSE(texture->pending());
    auto detailed = render(nullptr);
    CHECK(pixel(detailed, 32, 16) == std::array{ 0, 255, 0 });
    CHECK(pixel(detailed, 96, 16) == std::array{ 255, 0, 0 });
    CHECK(pixel(detailed, 192, 16) == std::array{ 0, 0, 255 });

    auto packed = std::move(texture);
    descriptor.directory = files.directory / "array";
    files.tile(descriptor.directory / "level0/tx_0_0.png", { 255, 0, 0, 255 }, 32, 64);
    files.tile(descriptor.directory / "level0/tx_1_0.png", { 0, 0, 255, 255 }, 128, 32);
    texture = gpu::VirtualTexture::create(*context, resources, descriptor, {}, error);
    REQUIRE(texture != nullptr);
    const auto& layeredBinding = texture->texture();
    REQUIRE(texture->texture().texture().GetDepthOrArrayLayers() == 2);
    REQUIRE(texture->prepareRegion({ 0, 0, 1, 1 }, 257, 129, error));
    waitFor(*texture, 2);
    CHECK(texture->texture().texture().GetWidth() == 128);
    for (auto samples : { 1u, 4u })
    {
        REQUIRE(target.resize(257, 129, samples, error));
        gpu::LitMeshPipeline::Options options;
        options.samples = samples;
        REQUIRE(pipeline.initialize(options, error));
        for (auto scale : { 1.0f, 64.0f })
        {
            parameters.uvTransform = { scale, scale, 0, 0 };
            auto layered = render(nullptr, &layeredBinding);
            CHECK(pixel(layered, 32, 16) == std::array{ 255, 0, 0 });
            CHECK(pixel(layered, 192, 16) == std::array{ 0, 0, 255 });
            if (scale == 1)
            {
                CHECK(pixel(layered, 127, 16) == std::array{ 255, 0, 0 });
                CHECK(pixel(layered, 129, 16) == std::array{ 0, 0, 255 });
            }
        }
    }
    parameters.uvTransform = { 1, 1, 0, 0 };
    texture = std::move(packed);
    REQUIRE(target.resize(257, 129, 1, error));
    REQUIRE(pipeline.initialize({}, error));

    descriptor.directory = files.directory / "overlay";
    descriptor.baseSplit = 1;
    files.tile(descriptor.directory / "level0/tx_0_0.png", { 255, 255, 255, 128 });
    auto overlay = gpu::VirtualTexture::create(*context, resources, descriptor, {}, error);
    REQUIRE(overlay != nullptr);
    REQUIRE(overlay->prepareRegion({ 0, 0, 1, 1 }, 1, 1, error));
    waitFor(*overlay, 1);
    gpu::LitMeshPipeline::Maps maps;
    maps.overlay = &overlay->texture();
    auto mixed = render(&maps);
    auto covered = pixel(mixed, 32, 16);
    CHECK(std::abs(covered[0] - 128) <= 1);
    CHECK(covered[1] == 255);
    CHECK(std::abs(covered[2] - 128) <= 1);
    CHECK(pixel(mixed, 96, 16) == pixel(detailed, 96, 16));
    CHECK(pixel(mixed, 192, 16) == pixel(detailed, 192, 16));

    maps = {};
    maps.ringShadow = &overlay->texture();
    parameters.ambientLight = 0;
    parameters.lightColor = { 1, 1, 1 };
    parameters.ringShadow.ringFromSpace[13] = -2;
    parameters.ringShadow.ringFromSpace[14] = 1;
    parameters.ringShadow.light = { 0, 1, 0, 0 };
    for (float outerRadius : { 8.0f, 2.0f })
    {
        CAPTURE(outerRadius);
        parameters.ringShadow.geometry = { 0.01f, outerRadius, 1, 0 };
        auto shadowed = render(&maps);
        auto green = pixel(shadowed, 32, 16)[1];
        CHECK(std::abs(green - (outerRadius == 8 ? 127 : 255)) <= 1);
    }

    descriptor.directory = files.directory / "filtered-rings";
    descriptor.baseSplit = 0;
    std::filesystem::create_directories(descriptor.directory / "level0");
    std::array<unsigned char, 64 * 4> stripes;
    stripes.fill(255);
    for (unsigned int x = 0; x < 64; x += 2)
        stripes[x * 4 + 3] = 0;
    png_image stripeImage{};
    stripeImage.version = PNG_IMAGE_VERSION;
    stripeImage.width = 64;
    stripeImage.height = 1;
    stripeImage.format = PNG_FORMAT_RGBA;
    REQUIRE(png_image_write_to_file(&stripeImage,
        (descriptor.directory / "level0/tx_0_0.png").string().c_str(), 0, stripes.data(), 0, nullptr));
    auto filteredRings = gpu::VirtualTexture::create(*context, resources, descriptor, {}, error);
    REQUIRE(filteredRings != nullptr);
    REQUIRE(filteredRings->prepareRegion({ 0, 0, 1, 0 }, 64, 1, error));
    waitFor(*filteredRings, 1);
    maps.ringShadow = &filteredRings->texture();
    parameters.ringShadow.ringFromSpace[0] = 0;
    parameters.ringShadow.ringFromSpace[14] = 1.015625f;
    for (auto samples : { 1u, 4u })
    {
        REQUIRE(target.resize(257, 129, samples, error));
        gpu::LitMeshPipeline::Options options;
        options.samples = samples;
        REQUIRE(pipeline.initialize(options, error));
        for (auto footprint : { 0.0f, 0.25f })
        {
            CAPTURE(footprint);
            parameters.ringShadow.geometry = { 0.5f, 4.5f, 1, footprint };
            auto filtered = render(&maps, &overlay->texture());
            CAPTURE(pixel(filtered, 32, 16)[0]);
            CHECK(std::abs(pixel(filtered, 32, 16)[0] - (footprint == 0 ? 255 : 127)) <= 1);
        }
    }

    gpu::AtmospherePipeline atmosphere(*context);
    gpu::ScatteringParameters scattering;
    scattering.atmosphereFromView[14] = 3;
    scattering.radiusScaleHeights = { 1.5f, 1, 10, 10 };
    scattering.mieRayleigh = { 2, 0, 0, 0 };
    scattering.lightColor = { 1, 0, 0, 0 };
    scattering.rings.ringFromSpace[13] = -1;
    scattering.rings.ringFromSpace[14] = 5;
    scattering.rings.light = { 0, 1, 0, 0 };
    const std::array<gpu::AtmospherePipeline::DepthInterval, 1> intervals{
        gpu::AtmospherePipeline::DepthInterval{ 1, 10, 0, 1 },
    };
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(9, 9, samples, error));
        int shadowed = 0;
        for (float outerRadius : { 40.0f, 10.0f })
        {
            scattering.rings.geometry = { 0.01f, outerRadius, 1, 0 };
            auto encoder = context->device().CreateCommandEncoder();
            auto clear = target.beginPass(encoder, { 0, 0, 0, 1 });
            clear.End();
            REQUIRE(atmosphere.encode(encoder, target, scattering, std::numbers::pi_v<float> / 4,
                                       intervals, error, &overlay->texture()));
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            int red = std::to_integer<int>(pixels[(4 * 9 + 4) * 4]);
            if (outerRadius == 40)
                shadowed = red;
            else
                CHECK(red > shadowed + 2);
        }
    }

    for (const auto* name : { "tx_1_0.png", "tx_0_1.png", "tx_1_1.png" })
        std::ofstream(directory / "level1" / name) << "unrequested finer detail";
    descriptor.directory = directory;
    descriptor.baseSplit = 0;
    auto limited = gpu::VirtualTexture::create(*context, resources, descriptor, {}, error, 90 * 1024);
    REQUIRE(limited != nullptr);
    REQUIRE(limited->prepare(parameters.clipFromModel, parameters.viewFromModel, parameters.uvTransform, 257, 129, error));
    waitFor(*limited, 2);
    CHECK_FALSE(limited->pending());
    CHECK(limited->error().empty());
    auto insufficient = gpu::VirtualTexture::create(*context, resources, descriptor, {}, error, 1);
    REQUIRE(insufficient != nullptr);
    CHECK_FALSE(insufficient->prepare(parameters.clipFromModel, parameters.viewFromModel, parameters.uvTransform, 257, 129, error));
    CHECK(error.find("residency budget") != std::string::npos);

    resources.beginFrame();
    texture->purgeStale(0);
    CHECK(texture->residentTiles() == 0);
    REQUIRE(texture->prepare(parameters.clipFromModel, parameters.viewFromModel, parameters.uvTransform, 257, 129, error));
    CHECK(texture->pending());
    texture.reset();
    resources.shutdown();
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU virtual texture visibility avoids hidden tiles and surfaces asynchronous decode errors")
{
    TextureFixture files;
    auto directory = files.directory / "tiles";
    files.tile(directory / "level0/tx_0_0.png", { 255, 0, 0, 255 });
    files.tile(directory / "level0/tx_1_0.png", { 0, 0, 255, 255 });
    std::filesystem::create_directories(directory / "level3");
    std::ofstream(directory / "level3/tx_4_3.png") << "invalid image on the hidden hemisphere";
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    celestia::engine::ResourceSystem resources(1);
    celestia::engine::VirtualTextureDescriptor descriptor;
    descriptor.directory = directory;
    descriptor.tileSize = 64;
    descriptor.type = "png";
    auto texture = gpu::VirtualTexture::create(*context, resources, descriptor, {}, error);
    REQUIRE(texture != nullptr);
    gpu::LitMeshPipeline::Parameters parameters;
    parameters.viewFromModel[14] = -3;
    Eigen::Matrix4f projection = Eigen::Matrix4f::Zero();
    projection(0, 0) = projection(1, 1) = 2.4f;
    projection(2, 2) = -1.02f;
    projection(2, 3) = -0.202f;
    projection(3, 2) = -1;
    Eigen::Map<Eigen::Matrix4f>(parameters.clipFromModel.data()) =
        projection * Eigen::Map<const Eigen::Matrix4f>(parameters.viewFromModel.data());
    REQUIRE(texture->prepare(parameters.clipFromModel, parameters.viewFromModel, parameters.uvTransform, 513, 513, error));
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (texture->pending() && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        resources.beginFrame();
        resources.drainCaches();
    }
    CHECK_FALSE(texture->pending());
    CHECK(texture->error().empty());
    CHECK(texture->residentTiles() == 2);
    parameters.uvTransform[2] = 0.5f;
    REQUIRE(texture->prepare(parameters.clipFromModel, parameters.viewFromModel, parameters.uvTransform, 513, 513, error));
    CHECK(texture->pending());
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (texture->pending() && texture->error().empty() && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        resources.beginFrame();
        resources.drainCaches();
    }
    CHECK_FALSE(texture->error().empty());
    CHECK_FALSE(texture->prepare(parameters.clipFromModel, parameters.viewFromModel, parameters.uvTransform, 513, 513, error));
    CHECK(error.find("tx_4_3.png") != std::string::npos);
    for (auto invalidDimensions : { false, true })
    {
        descriptor.directory = files.directory / (invalidDimensions ? "nonpot" : "oversized");
        files.tile(descriptor.directory / "level0/tx_0_0.png", { 255, 0, 0, 255 });
        files.tile(descriptor.directory / "level0/tx_1_0.png", { 0, 0, 255, 255 },
                   invalidDimensions ? 31 : 128, 64);
        auto invalid = gpu::VirtualTexture::create(*context, resources, descriptor, {}, error, 50 * 1024);
        REQUIRE(invalid != nullptr);
        REQUIRE(invalid->prepareRegion({ 0, 0, 1, 1 }, 257, 129, error));
        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (invalid->pending() && invalid->error().empty() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            resources.beginFrame();
            resources.drainCaches();
        }
        CHECK_FALSE(invalid->prepareRegion({ 0, 0, 1, 1 }, 257, 129, error));
        CHECK(error.find(invalidDimensions ? "power-of-two" : "residency budget") != std::string::npos);
    }
    CHECK(context->healthy());
    resources.shutdown();
}

TEST_CASE("WebGPU scene streams virtual and asynchronously decoded body surfaces")
{
    TextureFixture files;
    auto directory = files.directory / "textures/medres";
    files.tile(directory / "tiles/level0/tx_0_0.png", { 0, 255, 0, 255 });
    files.tile(directory / "tiles/level0/tx_1_0.png", { 0, 255, 0, 255 });
    {
        std::ofstream out(directory / "surface.ctx");
        out << "VirtualTexture { ImageDirectory \"tiles\" BaseSplit 0 TileSize 64 TileType \"png\" }";
    }
    PlanetFixture fixture;
    files.create(fixture.textures, { std::byte{ 0 }, std::byte{ 255 }, std::byte{ 0 }, std::byte{ 255 } },
                 "surface.png");
    fixture.universe.findPath("Fixture/Planet", {}).body()->setVisible(false);
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Virtual" "Fixture" {
            Radius 1000 Texture "surface.ctx" Emissive true FixedPosition [1 0 0]
        }
        "Raster" "Fixture" {
            Radius 1000 Texture "surface.png" Emissive true FixedPosition [1 0 0]
        }
    )ssc");
    REQUIRE(planets.parseSsc(input, files.directory));
    planets.finish();
    auto* body = fixture.universe.findPath("Fixture/Virtual", {}).body();
    auto* raster = fixture.universe.findPath("Fixture/Raster", {}).body();
    REQUIRE(body != nullptr);
    REQUIRE(raster != nullptr);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(0.5f);
    observer.setPosition(body->getPosition(observer.getTime()).offsetKm(Eigen::Vector3d(0, 0, 5000)));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    ModelResources resources;
    gpu::Scene scene(*context, resources.geometry, resources.system);
    gpu::RenderTarget target(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    options.showPlanetPoints = false;
    options.asynchronousTextures = true;
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        for (bool virtualSurface : { true, false })
        {
            CAPTURE(virtualSurface);
            body->setVisible(virtualSurface);
            raster->setVisible(!virtualSurface);
            bool loaded = false;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            do
            {
                REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
                std::vector<std::byte> pixels;
                REQUIRE(target.readPixels(pixels, error));
                auto center = (32 * 65 + 32) * 4;
                loaded = pixels[center] == std::byte{ 0 } && pixels[center + 2] == std::byte{ 0 } &&
                         std::to_integer<int>(pixels[center + 1]) > 200;
                if (!loaded)
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
            } while (!loaded && std::chrono::steady_clock::now() < deadline);
            CHECK(loaded);
            CHECK(scene.visibleBodyCount() == 1);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU asynchronous texture caches budget uploads preserve pending entries and retain failures")
{
    TextureFixture files;
    celestia::engine::TexturePaths paths;
    auto red = files.create(paths, { std::byte{ 255 }, std::byte{ 0 }, std::byte{ 0 }, std::byte{ 255 } }, "red.png");
    auto blue = files.create(paths, { std::byte{ 0 }, std::byte{ 0 }, std::byte{ 255 }, std::byte{ 255 } }, "blue.png");
    std::ofstream(files.directory / "textures/medres/bad.png") << "invalid PNG";
    auto bad = paths.getHandle("bad.png", files.directory);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::TextureCache cache(*context);
    cache.setAsynchronous(true);
    cache.setUploadBudgetBytes(1);
    for (auto handle : { red, blue })
    {
        auto* texture = cache.find(paths, handle, true, error);
        REQUIRE(texture != nullptr);
        CHECK(texture->pending());
        CHECK(error.empty());
    }
    unsigned int ready = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (ready < 2 && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        cache.beginFrame();
        unsigned int nextReady = 0;
        for (auto handle : { red, blue })
        {
            auto* texture = cache.find(paths, handle, true, error);
            REQUIRE(texture != nullptr);
            nextReady += !texture->pending();
        }
        CHECK(nextReady <= ready + 1);
        ready = nextReady;
        cache.purgeStale(0);
    }
    REQUIRE(ready == 2);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(1, 1, 1, error));
    gpu::TextureBlitter blitter(*context);
    REQUIRE(blitter.initialize(target.format(), error));
    for (auto handle : { red, blue })
    {
        auto* texture = cache.find(paths, handle, true, error);
        REQUIRE(texture != nullptr);
        auto encoder = context->device().CreateCommandEncoder();
        REQUIRE(blitter.encode(encoder, texture->view(), target.renderColorView(), error));
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        CHECK(pixels[0] == (handle == red ? std::byte{ 255 } : std::byte{ 0 }));
        CHECK(pixels[2] == (handle == blue ? std::byte{ 255 } : std::byte{ 0 }));
    }
    auto* loading = cache.find(paths, bad, true, error);
    REQUIRE(loading != nullptr);
    CHECK(loading->pending());
    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (error.empty() && std::chrono::steady_clock::now() < deadline)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        cache.beginFrame();
        loading = cache.find(paths, bad, true, error);
    }
    CHECK(loading == nullptr);
    CHECK(error.find("bad.png") != std::string::npos);
    auto failure = error;
    CHECK(cache.find(paths, bad, true, error) == nullptr);
    CHECK(error == failure);
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU shared texture eviction ages window frames rather than split views")
{
    TextureFixture files;
    celestia::engine::TexturePaths paths;
    auto handle = files.create(paths, { std::byte{ 255 }, std::byte{}, std::byte{}, std::byte{ 255 } });
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    auto resources = std::make_shared<celestia::engine::ResourceSystem>(1);
    resources->setPurgeIntervalFrames(1);
    resources->setGraceFrames(2);
    gpu::TextureCache cache(*context, resources);
    resources->beginFrame();
    for (int view = 0; view < 8; ++view)
        cache.beginFrame();
    REQUIRE(cache.find(paths, handle, true, error) != nullptr);
    files.create(paths, { std::byte{}, std::byte{}, std::byte{ 255 }, std::byte{ 255 } });

    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(1, 1, 1, error));
    gpu::TextureBlitter blitter(*context);
    REQUIRE(blitter.initialize(target.format(), error));
    auto readTexture = [&]()
    {
        const auto* texture = cache.find(paths, handle, true, error);
        REQUIRE(texture != nullptr);
        auto encoder = context->device().CreateCommandEncoder();
        REQUIRE(blitter.encode(encoder, texture->view(), target.colorView(), error));
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        return pixels;
    };
    resources->beginFrame();
    for (int view = 0; view < 8; ++view)
        cache.beginFrame();
    resources->purgeIfDue();
    auto retained = readTexture();
    CHECK(retained[0] == std::byte{ 255 });
    CHECK(retained[2] == std::byte{});
    for (int frame = 0; frame < 3; ++frame)
    {
        resources->beginFrame();
        resources->purgeIfDue();
    }
    auto reloaded = readTexture();
    CHECK(reloaded[0] == std::byte{});
    CHECK(reloaded[2] == std::byte{ 255 });
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU model materials request virtual tiles from their own UV bounds")
{
    TextureFixture files;
    auto directory = files.directory / "textures/medres";
    files.tile(directory / "tiles/level0/tx_2_1.png", { 0, 255, 255, 255 });
    {
        std::ofstream out(directory / "surface.ctx");
        out << "VirtualTexture { ImageDirectory \"tiles\" BaseSplit 1 TileSize 64 TileType \"png\" }";
    }
    celestia::engine::TexturePaths paths;
    auto handle = paths.getHandle("surface.ctx", files.directory);
    cmod::Mesh mesh;
    REQUIRE(mesh.setVertexDescription(cmod::VertexDescription({
        { cmod::VertexAttributeSemantic::Position, cmod::VertexAttributeFormat::Float3, 0 },
        { cmod::VertexAttributeSemantic::Texture0, cmod::VertexAttributeFormat::Float2, 3 },
    })));
    std::vector<cmod::VWord> words;
    for (auto position : { std::array<float, 3>{ -1, -1, 0 }, std::array<float, 3>{ 1, -1, 0 },
                           std::array<float, 3>{ 0, 1, 0 } })
    {
        for (auto value : position)
            words.push_back(std::bit_cast<cmod::VWord>(value));
        for (auto value : { 0.625f, 0.75f })
            words.push_back(std::bit_cast<cmod::VWord>(value));
    }
    mesh.setVertices(3, std::move(words));
    mesh.addGroup(cmod::PrimitiveGroupType::TriList, 0, { 0, 1, 2 });
    cmod::Material material;
    material.diffuse = cmod::Color(1, 1, 1);
    material.setMap(cmod::TextureSemantic::DiffuseMap, handle);
    cmod::Model source;
    source.addMaterial(material);
    source.addMesh(std::move(mesh));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    auto model = gpu::Model::create(*context, source, error);
    REQUIRE(model != nullptr);
    gpu::RenderTarget target(*context);
    gpu::LitMeshPipeline::Parameters parameters;
    parameters.ambientLight = 1;
    parameters.lightColor = { 0, 0, 0 };
    for (auto alpha : { 255u, 128u })
    {
        files.tile(directory / "tiles/level0/tx_2_1.png", { 0, 255, 255, static_cast<unsigned char>(alpha) });
        gpu::TextureCache cache(*context);
        for (auto samples : { 1u, 4u })
        {
            CAPTURE(alpha);
            CAPTURE(samples);
            REQUIRE(target.resize(17, 17, samples, error));
            bool loaded = false;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            do
            {
                cache.beginFrame();
                auto encoder = context->device().CreateCommandEncoder();
                auto pass = target.beginPass(encoder, { 0.25, 0, 0, 1 });
                REQUIRE(model->draw(pass, target, cache, paths, parameters, false, error));
                REQUIRE(model->draw(pass, target, cache, paths, parameters, true, error));
                pass.End();
                auto commands = encoder.Finish();
                context->queue().Submit(1, &commands);
                std::vector<std::byte> pixels;
                REQUIRE(target.readPixels(pixels, error));
                auto center = (8 * 17 + 8) * 4;
                loaded = std::to_integer<unsigned int>(pixels[center + 1]) == alpha &&
                         std::to_integer<unsigned int>(pixels[center + 2]) == alpha;
                if (loaded)
                    CHECK(std::abs(std::to_integer<int>(pixels[center]) - 64 * (255 - static_cast<int>(alpha)) / 255) <= 1);
                else
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
            } while (!loaded && std::chrono::steady_clock::now() < deadline);
            CHECK(loaded);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU glyph batches preserve alpha foreground depth and atlas growth with shaped Unicode")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    auto path = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
        "fonts/NotoSans-Regular.ttf,12";
    auto text = gpu::TextRenderer::create(*context, path, error);
    REQUIRE(text != nullptr);
    const std::array<unsigned char, 4> texel{ 255, 255, 255, 255 };
    auto white = gpu::Texture2D::create(*context, 1, 1, std::as_bytes(std::span(texel)), {}, error);
    REQUIRE(white != nullptr);
    const std::array<gpu::MeshVertex, 3> vertices{
        gpu::MeshVertex{ { -1, -1, -0.8f }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 3, -1, -0.8f }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { -1, 3, -0.8f }, { 0, 0, 1 }, { 0, 0 } },
    };
    const std::array<std::uint32_t, 3> indices{ 0, 1, 2 };
    auto mesh = gpu::Mesh::create(*context, vertices, indices, error);
    REQUIRE(mesh != nullptr);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(129, 65, samples, error));
        gpu::LitMeshPipeline background(*context);
        gpu::LitMeshPipeline::Options options;
        options.samples = samples;
        options.cullMode = wgpu::CullMode::None;
        REQUIRE(background.initialize(options, error));
        std::vector<std::byte> reference;
        for (auto scenario : { 0, 1, 2 })
        {
            CAPTURE(scenario);
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            gpu::LitMeshPipeline::Parameters parameters;
            parameters.diffuseColor = { 0, 0, 0.25f, 1 };
            parameters.lighting = gpu::LitMeshPipeline::Parameters::Lighting::Unlit;
            REQUIRE(background.draw(pass, *mesh, *white, parameters, error));
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            const std::array<gpu::TextRenderer::Run, 2> runs{
                gpu::TextRenderer::Run{ "A", { 8, 24 }, { 0.5f, 0, 0, 0.75f } },
                gpu::TextRenderer::Run{ "\xce\x94\xce\xa9\xd8\xb3\xd9\x84\xd8\xa7\xd9\x85", { 80, 24 }, { 0, 1, 0, 1 } },
            };
            REQUIRE(text->render(std::span(runs).first(scenario == 1 ? 2 : 1), target, error));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            unsigned int red = 0, green = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 4)
            {
                red += std::to_integer<int>(pixels[i]) > 50;
                green += pixels[i + 1] != std::byte{ 0 };
                CHECK(std::to_integer<int>(pixels[i]) <= 96);
            }
            CHECK(red > 4);
            CHECK((green > 0) == (scenario == 1));
            CHECK(std::to_integer<int>(pixels[2]) == 64);
            if (scenario == 0)
                reference = pixels;
            else
                for (unsigned int y = 0; y < 65; ++y)
                    for (unsigned int x = 0; x < (scenario == 1 ? 64u : 129u); ++x)
                        for (unsigned int channel = 0; channel < 4; ++channel)
                        {
                            auto offset = (y * 129 + x) * 4 + channel;
                            REQUIRE(std::abs(std::to_integer<int>(pixels[offset]) - std::to_integer<int>(reference[offset])) <= 1);
                        }
        }
        gpu::TextRenderer::Run invalid{ "\xff", { 0, 0 } };
        CHECK_FALSE(text->render(std::span(&invalid, 1), target, error));
        CHECK_FALSE(error.empty());
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU overlays preserve text rectangle ordering font state DPI and error reporting")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::OverlayRenderer overlay(*context);
    CHECK(overlay.getRenderer() == nullptr);
    auto path = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
        "fonts/NotoSans-Regular.ttf,12";
    auto font = overlay.loadFont(path, error);
    REQUIRE(font != nullptr);
    overlay.setFont(font);
    overlay.setWindowSize(257, 129);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(257, 129, samples, error));
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        overlay.begin();
        celestia::Rect background(0, 0, 100, 64);
        background.setColor(Color(1.0f, 0.0f, 0.0f));
        overlay.drawRectangle(background);
        overlay.setColor(Color::White);
        overlay.savePos();
        overlay.moveBy(8, 14);
        overlay.beginText();
        overlay.print("Earth");
        celestia::Rect cover(12, 16, 24, 20);
        cover.setColor(Color(0.0f, 1.0f, 0.0f));
        overlay.drawRectangle(cover);
        overlay.endText();
        overlay.restorePos();
        celestia::Rect border(128, 8, 90, 45);
        border.setColor(Color(0.0f, 0.0f, 1.0f));
        border.setType(celestia::Rect::Type::BorderOnly);
        border.setLineWidth(4);
        overlay.drawRectangle(border);
        overlay.setColor(Color(0.0f, 1.0f, 0.0f));
        overlay.savePos();
        overlay.moveBy(8, 90);
        overlay.beginText();
        overlay.print("\xce\x94\xce\xa9 \xd8\xa7\xd9\x84\xd9\x82\xd9\x85\xd8\xb1");
        overlay.endText();
        overlay.restorePos();
        Eigen::Matrix4f projection = celestia::math::Ortho2D(0.0f, 257.0f, 0.0f, 129.0f);
        Eigen::Matrix4f translated = Eigen::Matrix4f::Identity();
        translated(0, 3) = 72;
        overlay.setColor(Color(1.0f, 0.0f, 0.0f));
        font->setMVPMatrices(projection, Eigen::Matrix4f::Identity());
        font->render(u"Earth", 112, 90);
        overlay.setColor(Color(0.0f, 0.0f, 1.0f));
        font->setMVPMatrices(projection, translated);
        font->render(u"Earth", 112, 90);
        overlay.end();
        REQUIRE(overlay.render(target, error));
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        auto at = [&](unsigned int x, unsigned int y, unsigned int channel)
        {
            return std::to_integer<int>(pixels[((128 - y) * 257 + x) * 4 + channel]);
        };
        CHECK(at(2, 2, 0) == 255);
        CHECK(at(20, 20, 0) == 0);
        CHECK(at(20, 20, 1) == 255);
        CHECK(at(128, 25, 2) > 250);
        CHECK(at(170, 25, 2) == 0);
        std::size_t letters = 0;
        for (unsigned int y = 80; y < 120; ++y)
            for (unsigned int x = 0; x < 128; ++x)
                letters += at(x, y, 1) > 50;
        CHECK(letters > 30);
        std::size_t red = 0, blue = 0, misplaced = 0;
        for (unsigned int y = 80; y < 120; ++y)
            for (unsigned int x = 128; x < 250; ++x)
            {
                red += x < 172 && at(x, y, 0) > 50;
                blue += x >= 184 && at(x, y, 2) > 50;
                misplaced += x < 172 && at(x, y, 2) > 50;
            }
        CHECK(red > 20);
        CHECK(blue > 20);
        CHECK(misplaced == 0);
    }
    int height = font->getHeight();
    REQUIRE(overlay.setMetrics(192, 1, error));
    CHECK(font->update());
    CHECK(font->getHeight() > height);
    CHECK_FALSE(font->update());
    overlay.begin();
    celestia::Rect invalid(0, 0, 10, 10);
    invalid.setLineWidth(0);
    overlay.drawRectangle(invalid);
    overlay.end();
    CHECK_FALSE(overlay.render(target, error));
    CHECK_FALSE(error.empty());
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU console preserves scrolling wrapping Unicode and existing HUD commands")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    auto overlay = std::make_unique<gpu::OverlayRenderer>(*context);
    auto* renderer = overlay.get();
    auto path = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
        "fonts/NotoSans-Regular.ttf,9";
    auto font = overlay->loadFont(path, error);
    REQUIRE(font != nullptr);
    celestia::Hud hud(std::locale::classic());
    hud.font(font);
    hud.setOverlay(std::move(overlay));
    Console console(40, 8);
    console.setWindowHeight(Console::PageRows);
    std::vector<std::u16string> lines;
    for (int i = 0; i < 25; ++i)
    {
        auto text = "line " + std::to_string(i);
        console << text << '\n';
        lines.emplace_back(text.begin(), text.end());
    }
    console << "abcdefghij\n\xce\x94\xce\xa9\n";
    lines.insert(lines.end(), { u"abcdefgh", u"ij", u"\u0394\u03a9" });
    celestia::WindowMetrics metrics;
    metrics.width = 384;
    metrics.height = 256;
    metrics.screenDpi = 96;
    metrics.insetLeft = 12;
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(metrics.width, metrics.height, 4, error));
    std::size_t first = lines.size() - Console::PageRows;
    for (int scroll : { 0, -2, 2 })
    {
        console.scroll(scroll);
        first += scroll;
        auto draw = [&](bool reference)
        {
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            renderer->begin();
            celestia::Rect background(300, 8, 24, 24);
            background.setColor(Color(0.0f, 1.0f, 0.0f));
            renderer->drawRectangle(background);
            if (reference)
            {
                renderer->setColor(Color::White);
                font->setMVPMatrices(celestia::math::Ortho2D(0.0f, 384.0f, 0.0f, 256.0f));
                float y = static_cast<float>(metrics.screenDpi) / 25.4f * 53.0f + 0.125f;
                for (std::size_t i = first; i < first + Console::PageRows; ++i)
                {
                    font->render(lines[i], metrics.insetLeft + 0.125f, y);
                    y -= 1.0f + font->getHeight();
                }
            }
            else
                hud.renderConsole(metrics, console);
            renderer->end();
            REQUIRE(renderer->render(target, error));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            return pixels;
        };
        auto actual = draw(false);
        CHECK(actual == draw(true));
        CHECK(std::count_if(actual.begin(), actual.end(), [](std::byte value) { return value != std::byte{}; }) >
              metrics.width * metrics.height + 600);
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU post-map glyphs share scene MSAA depth without tone mapping UI colors")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    auto path = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
        "fonts/NotoSans-Regular.ttf,12";
    auto text = gpu::TextRenderer::create(*context, path, error);
    REQUIRE(text != nullptr);
    gpu::MarkerRenderer markers(*context);
    const std::array<std::byte, 4> texel{ std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 } };
    auto white = gpu::Texture2D::create(*context, 1, 1, texel, {}, error);
    REQUIRE(white != nullptr);
    const std::array<gpu::MeshVertex, 3> vertices{
        gpu::MeshVertex{ { -1, -1, -0.5f }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { 3, -1, -0.5f }, { 0, 0, 1 }, { 0, 0 } },
        gpu::MeshVertex{ { -1, 3, -0.5f }, { 0, 0, 1 }, { 0, 0 } },
    };
    constexpr std::array<std::uint32_t, 3> indices{ 0, 1, 2 };
    auto mesh = gpu::Mesh::create(*context, vertices, indices, error);
    REQUIRE(mesh != nullptr);
    gpu::RenderTarget scene(*context), display(*context), mismatched(*context);
    REQUIRE(mismatched.resize(8, 8, 1, error));
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(scene.resize(129, 65, samples, error, wgpu::TextureFormat::RGBA16Float));
        REQUIRE(display.resize(129, 65, samples, error));
        gpu::TextureBlitter blitter(*context);
        REQUIRE(blitter.initialize(display.format(), error, samples));
        gpu::LitMeshPipeline background(*context);
        gpu::LitMeshPipeline::Options options;
        options.samples = samples;
        options.colorFormat = scene.format();
        options.cullMode = wgpu::CullMode::None;
        REQUIRE(background.initialize(options, error));
        for (auto scenario : { 0, 1, 2, 3 })
        {
            CAPTURE(scenario);
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = scene.beginPass(encoder, { 0, 0, 0, 1 });
            gpu::LitMeshPipeline::Parameters parameters;
            parameters.diffuseColor = { 0, 0, 1, 1 };
            parameters.lighting = gpu::LitMeshPipeline::Parameters::Lighting::Unlit;
            REQUIRE(background.draw(pass, *mesh, *white, parameters, error));
            pass.End();
            gpu::DisplayMapping mapping{ gpu::DisplayMapping::Curve::ACES, 0.01f };
            REQUIRE(blitter.encode(encoder, scene.colorView(), display, mapping, error));
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            Eigen::Matrix4f projection = celestia::math::Ortho2D(0.0f, 129.0f, 0.0f, 65.0f);
            projection(2, 3) = scenario == 1 ? -0.8f : 0.5f;
            gpu::TextRenderer::Run run{ "Earth", { 8, 24 }, { 1, 0, 0, 1 },
                                       celestia::engine::LabelHorizontalAlignment::Start, projection };
            REQUIRE(text->render(std::span(&run, 1), display, error, scenario == 2 ? nullptr : &scene));
            gpu::ScreenMarker marker{
                scenario % 2 == 0 ? celestia::engine::MarkerSymbol::FilledSquare : celestia::engine::MarkerSymbol::Square,
                { 96, 32 }, 16, Color(0.0f, 1.0f, 0.0f), scenario == 1 ? 0.1f : 0.75f, scenario != 2,
            };
            REQUIRE(markers.render(std::span(&marker, 1), 96, 0, display, &scene, error));
            std::vector<std::byte> pixels;
            REQUIRE(display.readPixels(pixels, error));
            int maximum = 0, green = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 4)
            {
                maximum = std::max(maximum, std::to_integer<int>(pixels[i]));
                green = std::max(green, std::to_integer<int>(pixels[i + 1]));
            }
            if (scenario == 1 || scenario == 2)
            {
                CHECK(maximum > 240);
                CHECK(green > 50);
            }
            else
            {
                CHECK(maximum == 0);
                CHECK(green == 0);
            }
            CHECK_FALSE(text->render(std::span(&run, 1), display, error, &mismatched));
            CHECK_FALSE(error.empty());
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU canonical markers retain hollow filled arrow circle and pulsing cursor geometry")
{
    using Symbol = celestia::engine::MarkerSymbol;
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    gpu::MarkerRenderer markers(*context);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        REQUIRE(target.resize(129, 129, samples, error));
        for (auto dpi : { 96, 192 })
        {
            std::size_t smallPixels = 0;
            for (auto symbol : { Symbol::Diamond, Symbol::Triangle, Symbol::Square, Symbol::FilledSquare,
                                 Symbol::Plus, Symbol::X, Symbol::LeftArrow, Symbol::RightArrow,
                                 Symbol::UpArrow, Symbol::DownArrow, Symbol::Circle, Symbol::Disk,
                                 Symbol::Crosshair })
            {
                CAPTURE(samples);
                CAPTURE(dpi);
                CAPTURE(static_cast<int>(symbol));
                auto encoder = context->device().CreateCommandEncoder();
                auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
                pass.End();
                auto commands = encoder.Finish();
                context->queue().Submit(1, &commands);
                gpu::ScreenMarker marker{ symbol, { 64, 64 }, 16, Color(1.0f, 0.0f, 0.0f), 1, false };
                REQUIRE(markers.render(std::span(&marker, 1), dpi, 0, target, nullptr, error));
                std::vector<std::byte> pixels;
                REQUIRE(target.readPixels(pixels, error));
                std::size_t red = 0;
                int minX = 129, maxX = 0, minY = 129, maxY = 0;
                for (std::size_t i = 0; i < pixels.size(); i += 4)
                    if (std::to_integer<int>(pixels[i]) > 50)
                    {
                        ++red;
                        int x = (i / 4) % 129, y = 128 - (i / 4) / 129;
                        minX = std::min(minX, x);
                        maxX = std::max(maxX, x);
                        minY = std::min(minY, y);
                        maxY = std::max(maxY, y);
                    }
                CHECK(red > 10);
                auto center = std::to_integer<int>(pixels[(64 * 129 + 64) * 4]);
                if (symbol == Symbol::FilledSquare || symbol == Symbol::Disk)
                    CHECK(center > 250);
                else if (symbol == Symbol::Square || symbol == Symbol::Circle || symbol == Symbol::Crosshair)
                    CHECK(center == 0);
                if (symbol == Symbol::RightArrow)
                    CHECK(maxX < 64);
                else if (symbol == Symbol::LeftArrow)
                    CHECK(minX > 64);
                else if (symbol == Symbol::UpArrow)
                    CHECK(maxY < 64);
                else if (symbol == Symbol::DownArrow)
                    CHECK(minY > 64);
                if (symbol == Symbol::FilledSquare)
                {
                    if (dpi == 96)
                        smallPixels = red;
                    else
                        CHECK(red > 900);
                }
            }
            if (dpi == 96)
                CHECK(smallPixels > 200);
        }
    }
    std::vector<std::byte> cursorReference;
    for (auto time : { 0.0, 0.375 })
    {
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        gpu::ScreenMarker cursor{ Symbol::Crosshair, { 64, 64 }, 16, Color::White, 1, false };
        REQUIRE(markers.render(std::span(&cursor, 1), 96, time, target, nullptr, error));
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        if (time == 0)
            cursorReference = pixels;
        else
            CHECK(pixels != cursorReference);
    }
    gpu::ScreenMarker invalid{ Symbol::Circle, { 64, 64 }, 16, Color::White, 1, true };
    CHECK_FALSE(markers.render(std::span(&invalid, 1), 96, 0, target, nullptr, error));
    CHECK_FALSE(error.empty());
    invalid.occludable = false;
    invalid.symbol = static_cast<Symbol>(100);
    CHECK_FALSE(markers.render(std::span(&invalid, 1), 96, 0, target, nullptr, error));
    CHECK_FALSE(error.empty());
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU scene annotations retain masks foreground background marker sizing DPI and RTL")
{
    PlanetFixture fixture;
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Labeled" "Fixture" {
            Class "planet" Radius 1000 Color [0 0 1] Emissive true FixedPosition [0 -1 0]
        }
        "Occluder" "Fixture" {
            Class "asteroid" Radius 2000 Color [0 0 1] Emissive true FixedPosition [0 -1.00002 0]
        }
        "Remote" "Fixture" {
            Class "planet" Radius 1000 Color [0 0 1] Emissive true FixedPosition [0 1000000 0]
        }
    )ssc");
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto* body = fixture.universe.findPath("Fixture/Labeled", {}).body();
    auto* occluder = fixture.universe.findPath("Fixture/Occluder", {}).body();
    auto remote = fixture.universe.findPath("Fixture/Remote", {});
    REQUIRE(body != nullptr);
    REQUIRE(occluder != nullptr);
    REQUIRE_FALSE(remote.empty());
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setTime(2451545);
    observer.setFOV(std::numbers::pi_v<float> / 4);
    observer.setPosition(body->getPosition(observer.getTime()).offsetKm(Eigen::Vector3d(0, 0, 10000)));
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = options.showPlanetPoints = false;
    options.annotations.fonts.push_back(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
                                      "fonts/NotoSans-Regular.ttf,9");
    options.annotations.colors.PlanetLabel = Color(0.0f, 1.0f, 0.0f);
    gpu::RenderTarget target(*context), display(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(257, 129, samples, error, wgpu::TextureFormat::RGBA16Float));
        REQUIRE(display.resize(257, 129, samples, error));
        gpu::TextureBlitter blitter(*context);
        REQUIRE(blitter.initialize(display.format(), error, samples));
        std::size_t normalPixels = 0;
        std::uint64_t normalGreen = 0;
        for (auto scenario : { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17 })
        {
            CAPTURE(scenario);
            options.annotations.mode = scenario == 0 || scenario >= 9 ? RenderLabels::NoLabels :
                scenario == 3 ? RenderLabels::MoonLabels : RenderLabels::PlanetLabels;
            options.showBodies = scenario != 16;
            options.annotations.showMarkers = scenario >= 10 && scenario != 14;
            fixture.universe.unmarkAll();
            if (scenario >= 9)
                fixture.universe.markObject(scenario >= 16 ? remote : Selection(body),
                    celestia::engine::MarkerRepresentation(celestia::engine::MarkerSymbol::Diamond,
                        scenario == 13 ? 1000 : 24, Color(1.0f, 0.0f, 0.0f),
                        scenario == 13 || scenario >= 16 ? "" : "Target"), 0, scenario != 12,
                    scenario == 13 ? celestia::engine::MarkerSizing::DistanceBasedSize :
                                     celestia::engine::MarkerSizing::ConstantSize);
            if (scenario == 10)
            {
                const auto& markers = fixture.universe.getMarkers();
                auto annotations = celestia::engine::buildMarkerAnnotations(markers, observer.getPosition(),
                    observer.getOrientation(), observer.getTime(), 1, 0);
                REQUIRE(annotations.size() == 1);
                CHECK(annotations.front().source == &markers.front().representation());
            }
            options.annotations.screenDpi = scenario == 4 ? 192 : 96;
            options.annotations.rightToLeft = scenario == 5;
            options.annotations.minimumOrbitSize = scenario == 6 ? 1e9f : 20;
            if (scenario == 8)
            {
                float pixelSize = 2 * std::tan(observer.getFOV() * 0.5f) / target.height();
                options.annotations.minimumOrbitSize = static_cast<float>(
                    body->getOrbit(observer.getTime())->getBoundingRadius() / 10000.0) / pixelSize / 1.5f;
            }
            observer.setOrientation(scenario == 7 || scenario == 15
                ? Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi, Eigen::Vector3d::UnitY()))
                : Eigen::Quaterniond::Identity());
            occluder->setVisible(scenario == 2 || scenario == 11 || scenario == 12);
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            CHECK(scene.visibleBodyLabelCount() ==
                  (scenario == 1 || scenario == 2 || scenario == 4 || scenario == 5 || scenario == 8 ? 1 : 0));
            CHECK(scene.visibleMarkerCount() ==
                  (scenario >= 10 && scenario != 14 && scenario != 15 ? 1 : 0));
            auto encoder = context->device().CreateCommandEncoder();
            REQUIRE(blitter.encode(encoder, target.colorView(), display,
                                    { gpu::DisplayMapping::Curve::ACES, 0.01f }, error));
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            REQUIRE(scene.renderAnnotations(observer, target, display, error));
            std::vector<std::byte> pixels;
            REQUIRE(display.readPixels(pixels, error));
            std::size_t green = 0;
            std::size_t red = 0;
            std::uint64_t totalGreen = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 4)
            {
                green += std::to_integer<int>(pixels[i + 1]) > 50;
                totalGreen += std::to_integer<int>(pixels[i + 1]);
                red += std::to_integer<int>(pixels[i]) > 50;
            }
            if (scenario == 1)
            {
                CHECK(green > 30);
                normalPixels = green;
                normalGreen = totalGreen;
            }
            else if (scenario == 4)
                CHECK(green > normalPixels * 2);
            else if (scenario == 5)
                CHECK(green > 30);
            else if (scenario == 8)
            {
                CHECK(totalGreen > normalGreen * 0.4);
                CHECK(totalGreen < normalGreen * 0.6);
            }
            else
                CHECK(green == 0);
            if (scenario == 10 || scenario == 12 || scenario == 13 || scenario == 16)
                CHECK(red > 20);
            else
                CHECK(red == 0);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU reference marks render canonical arrows axes grids and visibility outlines")
{
    PlanetFixture fixture;
    auto* body = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    auto* sun = fixture.universe.getStarCatalog()->find(1);
    REQUIRE(sun != nullptr);
    body->getSurface().color = Color(0.0f, 0.0f, 1.0f);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setTime(2451545);
    observer.setFOV(std::numbers::pi_v<float> / 4);
    Eigen::Vector3d offset(3500, 3500, 3500);
    observer.setPosition(body->getPosition(observer.getTime()).offsetKm(offset));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(-offset.normalized(), -Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = options.showPlanetPoints = false;
    options.annotations.fonts.push_back(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
                                       "fonts/NotoSans-Regular.ttf,9");
    gpu::RenderTarget target(*context), display(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(257, 257, samples, error));
        REQUIRE(display.resize(257, 257, samples, error));
        gpu::TextureBlitter blitter(*context);
        REQUIRE(blitter.initialize(display.format(), error, samples));
        std::vector<std::byte> baseline;
        std::string tag;
        for (auto scenario : { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 })
        {
            CAPTURE(scenario);
            if (!tag.empty())
                REQUIRE(GetBodyFeaturesManager()->removeReferenceMark(body, tag));
            std::unique_ptr<ReferenceMark> mark;
            switch (scenario)
            {
            case 1: mark = std::make_unique<SunDirectionArrow>(*body); break;
            case 2: mark = std::make_unique<BodyAxisArrows>(*body); break;
            case 3: mark = std::make_unique<FrameAxisArrows>(*body); break;
            case 4: mark = std::make_unique<SpinVectorArrow>(*body); break;
            case 5: mark = std::make_unique<VelocityVectorArrow>(*body); break;
            case 6: mark = std::make_unique<BodyToBodyDirectionArrow>(*body, Selection(sun)); break;
            case 7: mark = std::make_unique<PlanetographicGrid>(*body); break;
            case 8: mark = std::make_unique<VisibleRegion>(*body, Selection(sun)); break;
            case 9:
            case 10: mark = std::make_unique<BodyAxisArrows>(*body); break;
            default: break;
            }
            tag = mark == nullptr ? "" : std::string(mark->getTag());
            if (mark != nullptr)
                GetBodyFeaturesManager()->addReferenceMark(body, std::move(mark));
            options.showReferenceMarks = scenario != 9;
            body->setVisible(scenario != 10);
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            CHECK(scene.visibleReferenceMarkCount() == (scenario == 0 || scenario == 9 ? 0 : 1));
            CHECK(scene.visibleBodyCount() == (scenario == 10 ? 0 : 1));
            auto encoder = context->device().CreateCommandEncoder();
            REQUIRE(blitter.encode(encoder, target.colorView(), display,
                { gpu::DisplayMapping::Curve::None, 1.0f }, error));
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> withoutLabels;
            if (scenario == 7)
                REQUIRE(display.readPixels(withoutLabels, error));
            REQUIRE(scene.renderAnnotations(observer, target, display, error));
            std::vector<std::byte> pixels;
            REQUIRE(display.readPixels(pixels, error));
            if (scenario == 0)
                baseline = pixels;
            else
            {
                std::uint64_t difference = 0;
                for (std::size_t i = 0; i < pixels.size(); ++i)
                    difference += std::abs(std::to_integer<int>(pixels[i]) - std::to_integer<int>(baseline[i]));
                if (scenario == 9)
                {
                    // Changing culling bounds can round a few MSAA edge values differently.
                    CHECK(difference < 64);
                }
                else
                    CHECK(difference > 1000);
                if (scenario == 7)
                    CHECK_FALSE(std::equal(pixels.begin(), pixels.end(), withoutLabels.begin()));
            }
        }
        REQUIRE(GetBodyFeaturesManager()->removeReferenceMark(body, tag));
        body->setVisible(true);
    }
    class FixtureArrow final : public ArrowReferenceMark
    {
    public:
        FixtureArrow(const Body& body, Eigen::Vector3d direction) : ArrowReferenceMark(body), value(direction) {}
        Eigen::Vector3d getDirection(double) const override { return value; }
    protected:
        std::string_view defaultTag() const override { return "fixture arrow"; }
    private:
        Eigen::Vector3d value;
    };
    for (bool invalid : { false, true })
    {
        CAPTURE(invalid);
        Eigen::Vector3d direction = Eigen::Vector3d::Zero();
        if (invalid)
            direction.x() = std::numeric_limits<double>::quiet_NaN();
        auto arrow = std::make_unique<FixtureArrow>(*body, direction);
        arrow->setSize(body->getRadius() * 2);
        GetBodyFeaturesManager()->addReferenceMark(body, std::move(arrow));
        CHECK(scene.render(observer, fixture.universe, fixture.textures, options, target, error) == !invalid);
        if (invalid)
            CHECK_FALSE(error.empty());
        else
            CHECK(scene.visibleReferenceMarkCount() == 0);
        REQUIRE(GetBodyFeaturesManager()->removeReferenceMark(body, "fixture arrow"));
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU location annotations retain feature filters horizon importance colors and depth")
{
    PlanetFixture fixture;
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Surface" "Fixture" {
            Class "planet" Radius 1000 Color [0 0 1] Emissive true FixedPosition [0 -1 0]
        }
        "Occluder" "Fixture" {
            Class "asteroid" Radius 2000 Color [0 0 1] Emissive true FixedPosition [0 -1.00002 0]
        }
    )ssc");
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto* body = fixture.universe.findPath("Fixture/Surface", {}).body();
    auto* occluder = fixture.universe.findPath("Fixture/Occluder", {}).body();
    REQUIRE(body != nullptr);
    REQUIRE(occluder != nullptr);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setTime(2451545);
    observer.setFOV(std::numbers::pi_v<float> / 4);
    observer.setPosition(body->getPosition(observer.getTime()).offsetKm(Eigen::Vector3d(0, 0, 10000)));
    Eigen::Quaterniond orientation = body->getRotationModel(observer.getTime())->spin(observer.getTime()) *
                                     body->getEclipticToEquatorial(observer.getTime());
    auto addLocation = [&](const char* name, Location::FeatureType type, Eigen::Vector3d position,
                           float size, float importance, bool overrideColor)
    {
        auto location = std::make_unique<Location>();
        location->setName(name);
        location->setFeatureType(type);
        location->setPosition((orientation * position).cast<float>());
        location->setSize(size);
        location->setImportance(importance);
        location->setLabelColorOverridden(overrideColor);
        location->setLabelColor(Color(0.0f, 1.0f, 0.0f));
        GetBodyFeaturesManager()->addLocation(body, std::move(location));
    };
    addLocation("City", Location::City, { -200, 0, std::sqrt(960000.0) }, 5000, -1, true);
    addLocation("Hill", Location::Mons, { 0, 200, std::sqrt(960000.0) }, 5000, -1, false);
    addLocation("Sea", Location::Mare, { 200, 0, std::sqrt(960000.0) }, 5000, -1, false);
    addLocation("Back", Location::City, { 0, 0, -1000 }, 5000, -1, false);
    addLocation("Tiny", Location::Other, { 0, 0, 1000 }, 1, -1, false);
    addLocation("Unimportant", Location::Other, { 0, 0, 1000 }, 5000, 1, false);
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = options.showPlanetPoints = false;
    options.annotations.fonts.push_back(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
                                       "fonts/NotoSans-Regular.ttf,9");
    options.annotations.colors.LocationLabel = Color(1.0f, 0.0f, 0.0f);
    gpu::RenderTarget target(*context), display(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(257, 129, samples, error));
        REQUIRE(display.resize(257, 129, samples, error));
        gpu::TextureBlitter blitter(*context);
        REQUIRE(blitter.initialize(display.format(), error, samples));
        for (auto scenario : { 0, 1, 2, 3, 4, 5, 6, 7, 8 })
        {
            CAPTURE(scenario);
            options.annotations.mode = scenario == 1 ? RenderLabels::NoLabels : RenderLabels::LocationLabels;
            options.annotations.minimumFeatureSize = scenario == 4 ? 1e6f : 20;
            options.annotations.screenDpi = scenario == 5 ? 192 : 96;
            options.annotations.rightToLeft = scenario == 6;
            observer.setLocationFilter(scenario == 2 ? Location::City : scenario == 3 ? Location::Mons : ~UINT64_C(0));
            observer.setOrientation(scenario == 8
                ? Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi, Eigen::Vector3d::UnitY()))
                : Eigen::Quaterniond::Identity());
            occluder->setVisible(scenario == 7);
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            CHECK(scene.visibleLocationLabelCount() == (scenario == 1 || scenario == 4 || scenario == 8 ? 0 :
                                                       scenario == 2 || scenario == 3 ? 1 : 3));
            CHECK(scene.visibleBodyLabelCount() == 0);
            auto encoder = context->device().CreateCommandEncoder();
            REQUIRE(blitter.encode(encoder, target.colorView(), display,
                { gpu::DisplayMapping::Curve::ACES, 0.01f }, error));
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            REQUIRE(scene.renderAnnotations(observer, target, display, error));
            std::vector<std::byte> pixels;
            REQUIRE(display.readPixels(pixels, error));
            std::size_t green = 0, red = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 4)
            {
                green += std::to_integer<unsigned int>(pixels[i + 1]) > 50;
                red += std::to_integer<unsigned int>(pixels[i]) > 50;
            }
            if (scenario == 0 || scenario == 2 || scenario == 5 || scenario == 6)
                CHECK(green > 10);
            else
                CHECK(green == 0);
            if (scenario == 0 || scenario == 2 || scenario == 3 || scenario == 5 || scenario == 6)
                CHECK(red > 1);
            else
                CHECK(red == 0);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU selection indicators preserve partial occlusion and offscreen arrows")
{
    PlanetFixture fixture;
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Selected" "Fixture" {
            Class "planet" Radius 1000 Color [0 0 1] Emissive true FixedPosition [0 -1 0]
        }
        "Occluder" "Fixture" {
            Class "asteroid" Radius 2000 Color [0 0 1] Emissive true FixedPosition [0 -1.00002 0]
        }
    )ssc");
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto selection = fixture.universe.findPath("Fixture/Selected", {});
    auto* occluder = fixture.universe.findPath("Fixture/Occluder", {}).body();
    REQUIRE_FALSE(selection.empty());
    REQUIRE(occluder != nullptr);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setTime(2451545);
    observer.setFOV(std::numbers::pi_v<float> / 4);
    observer.setPosition(selection.getPosition(observer.getTime()).offsetKm(Eigen::Vector3d(0, 0, 10000)));
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = options.showPlanetPoints = false;
    options.annotations.selection = selection;
    options.annotations.colors.SelectionCursor = Color(1.0f, 0.0f, 0.0f);
    gpu::RenderTarget target(*context), display(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(257, 129, samples, error));
        REQUIRE(display.resize(257, 129, samples, error));
        gpu::TextureBlitter blitter(*context);
        REQUIRE(blitter.initialize(display.format(), error, samples));
        std::uint64_t unobscured = 0;
        for (auto scenario : { 0, 1, 2, 3, 4, 5, 6, 7 })
        {
            CAPTURE(scenario);
            options.annotations.showSelection = scenario != 2;
            options.annotations.showSelectionPointer = scenario != 5;
            options.annotations.screenDpi = scenario == 7 ? 192 : 96;
            options.annotations.selection = scenario == 6 ? Selection{} : selection;
            occluder->setVisible(scenario == 1);
            observer.setOrientation(scenario >= 3 && scenario <= 5
                ? Eigen::Quaterniond(Eigen::AngleAxisd(scenario == 4 ? std::numbers::pi :
                    std::numbers::pi / 2, Eigen::Vector3d::UnitY()))
                : Eigen::Quaterniond::Identity());
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            bool visible = scenario != 2 && scenario != 5 && scenario != 6;
            CHECK(scene.visibleSelectionCount() == (visible ? 1 : 0));
            CHECK(scene.visibleMarkerCount() == 0);
            auto encoder = context->device().CreateCommandEncoder();
            REQUIRE(blitter.encode(encoder, target.colorView(), display,
                { gpu::DisplayMapping::Curve::ACES, 0.01f }, error));
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            REQUIRE(scene.renderAnnotations(observer, target, display, error));
            std::vector<std::byte> pixels;
            REQUIRE(display.readPixels(pixels, error));
            std::uint64_t red = 0;
            std::size_t edge = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 4)
            {
                red += std::to_integer<unsigned int>(pixels[i]);
                auto x = (i / 4) % display.width();
                if (x < 22 || x > display.width() - 23)
                    edge += std::to_integer<unsigned int>(pixels[i]) > 50;
            }
            if (visible)
                CHECK(red > 1000);
            else
                CHECK(red == 0);
            if (scenario == 0)
                unobscured = red;
            if (scenario == 1)
            {
                CHECK(red > unobscured * 0.2);
                CHECK(red < unobscured * 0.8);
            }
            if (scenario == 3 || scenario == 4)
                CHECK(edge > 10);
            if (scenario == 7)
                CHECK(red > unobscured * 2);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU sky labels retain catalog masks photometry and hidden deep-sky geometry")
{
    GalaxyTemplates templates;
    celestia::engine::GeometryPaths geometry;
    celestia::engine::TexturePaths textures;
    Universe universe({}, std::make_unique<celestia::engine::UrlManager>());
    DSODatabaseBuilder builder(geometry, *universe.getUrlManager());
    std::istringstream input(R"dsc(
        Galaxy "GalaxyLabel" { Position [-12 0 -100] Radius 1 AbsMag -15 Type "Irr" }
        Globular "GlobularLabel" { Position [-4 0 -100] Radius 1 AbsMag -15 CoreRadius 2 KingConcentration 1.7 }
        Nebula "NebulaLabel" { Position [4 0 -100] Radius 1 AbsMag -15 }
        OpenCluster "OpenLabel" { Position [12 0 -100] Radius 1 AbsMag -15 }
    )dsc");
    REQUIRE(builder.load(input, {}));
    universe.setDSOCatalog(builder.finish());
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setPosition(UniversalCoord::Zero());
    observer.setFOV(std::numbers::pi_v<float> / 4);
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = options.showBodies = false;
    options.deepSky.showGalaxies = options.deepSky.showGlobulars = options.deepSky.showNebulae = false;
    options.annotations.fonts.push_back(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
                                       "fonts/NotoSans-Regular.ttf,9");
    auto mask = RenderLabels::GalaxyLabels | RenderLabels::GlobularLabels |
                RenderLabels::NebulaLabels | RenderLabels::OpenClusterLabels;
    gpu::RenderTarget target(*context), display(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(257, 129, samples, error));
        REQUIRE(display.resize(257, 129, samples, error));
        for (auto mode : { RenderLabels::NoLabels, RenderLabels::GalaxyLabels, RenderLabels::GlobularLabels,
                          RenderLabels::NebulaLabels, RenderLabels::OpenClusterLabels, mask })
        {
            CAPTURE(mode);
            options.annotations.mode = mode;
            REQUIRE(scene.render(observer, universe, textures, options, target, error));
            CHECK(scene.visibleSkyLabelCount() == (mode == mask ? 4 : mode == RenderLabels::NoLabels ? 0 : 1));
            CHECK(scene.visibleGalaxyCount() == 0);
            CHECK(scene.visibleGlobularCount() == 0);
            CHECK(scene.visibleNebulaCount() == 0);
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = display.beginPass(encoder, { 0, 0, 0, 1 });
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            REQUIRE(scene.renderAnnotations(observer, target, display, error));
            std::vector<std::byte> pixels;
            REQUIRE(display.readPixels(pixels, error));
            std::size_t lit = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 4)
                lit += pixels[i] != std::byte{ 0 } || pixels[i + 1] != std::byte{ 0 } || pixels[i + 2] != std::byte{ 0 };
            if (mode == RenderLabels::NoLabels)
                CHECK(lit == 0);
            else
                CHECK(lit > 20);
        }
        for (auto scenario : { 0, 1, 2 })
        {
            CAPTURE(scenario);
            options.deepSky.distanceLimit = scenario == 0 ? 10 : 1e11f;
            universe.getDSOCatalog()->find("GalaxyLabel", false)->setVisible(scenario != 2);
            observer.setOrientation(scenario == 1
                ? Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi, Eigen::Vector3d::UnitY()))
                : Eigen::Quaterniond::Identity());
            REQUIRE(scene.render(observer, universe, textures, options, target, error));
            CHECK(scene.visibleSkyLabelCount() == (scenario == 2 ? 3 : 0));
        }
        observer.setOrientation(Eigen::Quaterniond::Identity());
        universe.getDSOCatalog()->find("GalaxyLabel", false)->setVisible(true);
    }
    float pixelSize = 2 * std::tan(observer.getFOV() * 0.5f) / target.height();
    auto response = celestia::engine::skyLabelResponse(8, pixelSize, 96, true);
    CHECK(celestia::engine::starLabelOpacity(response.thresholdIrradiance, response) == 0);
    CHECK(celestia::engine::starLabelOpacity(
        response.thresholdIrradiance * std::exp(0.5f / response.responseScale), response) == doctest::Approx(0.5));
    CHECK(celestia::engine::starLabelOpacity(
        response.thresholdIrradiance * std::exp(2.0f / response.responseScale), response) == 1);
    auto dsoResponse = celestia::engine::skyLabelResponse(8, pixelSize, 96, false);
    const auto* galaxy = universe.getDSOCatalog()->find("GalaxyLabel", false);
    auto style = celestia::engine::deepSkyLabelStyle(*galaxy, 100,
        dsoResponse.thresholdIrradiance * std::exp(0.5f / (6 * dsoResponse.responseScale)),
        pixelSize, dsoResponse, options.annotations.colors);
    REQUIRE(style.has_value());
    CHECK(style->color.alpha() ==
          doctest::Approx(options.annotations.colors.GalaxyLabel.alpha() * 0.5f).epsilon(0.01));
    CHECK_FALSE(celestia::engine::deepSkyLabelStyle(*galaxy, 100,
        dsoResponse.thresholdIrradiance * 0.5f, pixelSize, dsoResponse, options.annotations.colors).has_value());
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU star labels include nearby sorted stars and reject faint distant stars")
{
    celestia::engine::GeometryPaths geometry;
    celestia::engine::TexturePaths textures;
    Universe universe({}, std::make_unique<celestia::engine::UrlManager>());
    StarDatabaseBuilder builder(geometry, textures, *universe.getUrlManager());
    builder.setNameDatabase(std::make_unique<StarNameDatabase>());
    std::istringstream input(R"stc(
        Star 1 "NearLabel" { Position [-0.05 0 -0.5] SpectralType "G2V" AbsMag 6 }
        Star 2 "BrightLabel" { Position [100 0 -1000] SpectralType "G2V" AbsMag -8 }
        Star 3 "DimLabel" { Position [200 0 -1000] SpectralType "G2V" AbsMag -2 }
    )stc");
    REQUIRE(builder.load(input, {}));
    universe.setStarCatalog(builder.finish());
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setPosition(UniversalCoord::Zero());
    observer.setFOV(std::numbers::pi_v<float> / 4);
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showBodies = false;
    options.annotations.fonts.push_back(std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
                                       "fonts/NotoSans-Regular.ttf,9");
    options.annotations.colors.StarLabel = Color(0.0f, 1.0f, 0.0f);
    gpu::RenderTarget target(*context), display(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(257, 129, samples, error));
        REQUIRE(display.resize(257, 129, samples, error));
        for (auto scenario : { 0, 1, 2, 3 })
        {
            CAPTURE(scenario);
            options.annotations.mode = scenario == 1 ? RenderLabels::NoLabels : RenderLabels::StarLabels;
            options.showStars = scenario != 2;
            observer.setOrientation(scenario == 3
                ? Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi, Eigen::Vector3d::UnitY()))
                : Eigen::Quaterniond::Identity());
            REQUIRE(scene.render(observer, universe, textures, options, target, error));
            CHECK(scene.visibleSkyLabelCount() == (scenario == 0 ? 2 : 0));
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = display.beginPass(encoder, { 0, 0, 0, 1 });
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            REQUIRE(scene.renderAnnotations(observer, target, display, error));
            std::vector<std::byte> pixels;
            REQUIRE(display.readPixels(pixels, error));
            std::size_t green = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 4)
                green += std::to_integer<int>(pixels[i + 1]) > 50;
            if (scenario == 0)
                CHECK(green > 30);
            else
                CHECK(green == 0);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("Production HUD renders through WebGPU fonts and overlay without a GL context")
{
    celestia::engine::GeometryPaths geometry;
    celestia::engine::TexturePaths textures;
    auto universe = std::make_unique<Universe>(nullptr, std::make_unique<celestia::engine::UrlManager>());
    StarDatabaseBuilder builder(geometry, textures, *universe->getUrlManager());
    builder.setNameDatabase(std::make_unique<StarNameDatabase>());
    std::istringstream input(R"stc(Star 1 "Fixture" { Position [0 0 0] SpectralType "G2V" AbsMag 6 })stc");
    REQUIRE(builder.load(input, {}));
    universe->setStarCatalog(builder.finish());
    universe->setSolarSystemCatalog(std::make_unique<SolarSystemCatalog>());
    Simulation simulation(std::move(universe), std::make_shared<celestia::engine::ObserverSettings>());
    simulation.setTime(2451545);
    simulation.setSelection(simulation.getUniverse()->findPath("Fixture", {}));
    simulation.getActiveObserver()->setPosition(UniversalCoord::Zero().offsetKm(Eigen::Vector3d(0, 0, 1e8)));
    simulation.update(0);
    auto view = std::make_unique<celestia::View>(celestia::View::ViewWindow, simulation.getActiveObserver(), 0, 0, 1, 1);
    celestia::ViewManager views(view.get());
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    auto overlay = std::make_unique<gpu::OverlayRenderer>(*context);
    auto* renderer = overlay.get();
    auto path = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
        "fonts/NotoSans-Regular.ttf,9";
    auto font = overlay->loadFont(path, error);
    REQUIRE(font != nullptr);
    celestia::Hud hud(std::locale::classic());
    hud.font(font);
    hud.titleFont(font);
    hud.setOverlay(std::move(overlay));
    celestia::WindowMetrics metrics;
    metrics.width = 641;
    metrics.height = 481;
    celestia::TimeInfo time;
    time.currentTime = 1;
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(metrics.width, metrics.height, 1, error));
    for (auto scenario : { 0, 1, 2, 3 })
    {
        CAPTURE(scenario);
        metrics.screenDpi = scenario == 2 ? 192 : 96;
        metrics.layoutDirection = scenario == 3 ? celestia::LayoutDirection::RightToLeft : celestia::LayoutDirection::LeftToRight;
        REQUIRE(renderer->setMetrics(metrics.screenDpi, 1, error));
        hud.updateFonts();
        hud.detail(scenario == 0 ? 0 : 2);
        hud.setWindowSize(metrics.width, metrics.height);
        hud.setTextAlignment(metrics.layoutDirection);
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        hud.renderOverlay(metrics, &simulation, views, nullptr, time, false, false);
        REQUIRE(renderer->render(target, error));
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        std::size_t lit = 0, topLeft = 0, topRight = 0, bottom = 0;
        for (std::size_t i = 0; i < pixels.size(); i += 4)
        {
            if (pixels[i] == std::byte{ 0 } && pixels[i + 1] == std::byte{ 0 } && pixels[i + 2] == std::byte{ 0 })
                continue;
            ++lit;
            auto x = (i / 4) % metrics.width;
            auto y = (i / 4) / metrics.width;
            topLeft += x < 320 && y < 240;
            topRight += x >= 320 && y < 240;
            bottom += y >= 240;
        }
        if (scenario == 0)
            CHECK(lit == 0);
        else
        {
            CHECK(lit > 500);
            CHECK(topLeft > 50);
            CHECK(topRight > 50);
            CHECK(bottom > 50);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("Core renderer initialization selects WebGPU fonts and settings without a GL context")
{
    TextureFixture fixture;
    auto fontPath = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
        "fonts/NotoSans-Regular.ttf,9";
    auto configPath = fixture.directory / "core.cfg";
    {
        std::ofstream config(configPath);
        config << "Configuration { Font \"" << fontPath.string() << "\" TitleFont \""
               << fontPath.string() << "\" SRGBRendering true PresentAntialiasingSamples 4 }";
        REQUIRE(config.good());
    }
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    CelestiaCore core;
    REQUIRE(core.initSimulation(configPath));
    gpu::CoreRenderer renderer(*context, core);
    REQUIRE(renderer.initialize(celestia::engine::TextureResolution::hires, error));
    REQUIRE(core.getHud().font() != nullptr);
    CHECK(core.getRenderer()->getTextureManager() == nullptr);
    CHECK(core.getRenderer()->getResolution() == celestia::engine::TextureResolution::hires);
    core.getRenderer()->setResolution(celestia::engine::TextureResolution::lores);
    CHECK(core.getRenderer()->getResolution() == celestia::engine::TextureResolution::lores);
    core.setSceneMSAASamples(4);
    CHECK(core.getSceneMSAASamples() == 4);
    core.setSceneMSAASamples(2);
    CHECK(core.getSceneMSAASamples() == 1);
    core.setSceneMSAASamples(8);
    CHECK(core.getSceneMSAASamples() == 4);
    core.resize(384, 256);
    core.getHud().detail(0);
    core.charEntered('~');
    celestia::WindowMetrics metrics;
    metrics.width = 384;
    metrics.height = 256;
    metrics.screenDpi = 96;
    REQUIRE(renderer.render(metrics, error));
    CHECK(renderer.output().width() == 384);
    core.charEntered('~');
    core.getRenderer()->setRenderFlags(RenderFlags::ShowStars);
    auto* simulation = core.getSimulation();
    auto* universe = simulation->getUniverse();
    celestia::engine::GeometryPaths geometry;
    StarDatabaseBuilder builder(geometry, *core.getTexturePaths(), *universe->getUrlManager());
    builder.setNameDatabase(std::make_unique<StarNameDatabase>());
    std::istringstream stars(R"stc(
        Star 1 "Core fixture" { Position [0 0 -10] SpectralType "G2V" AbsMag 6 }
    )stc");
    REQUIRE(builder.load(stars, {}));
    universe->setStarCatalog(builder.finish());
    simulation->getActiveObserver()->setPosition(UniversalCoord::Zero());
    simulation->getActiveObserver()->setOrientation(Eigen::Quaternionf::Identity());
    core.splitView(celestia::View::VerticalSplit);
    REQUIRE(core.getViewManager().views().size() == 3);
    for (const auto* view : core.getViewManager().views())
        if (view->type == celestia::View::ViewWindow)
            view->getObserver()->setOrientation(view->x == 0 ? Eigen::Quaternionf::Identity() :
                Eigen::Quaternionf(Eigen::AngleAxisf(std::numbers::pi_v<float>, Eigen::Vector3f::UnitY())));
    auto frame = core.getResourceSystem()->currentFrame();
    REQUIRE(renderer.render(metrics, error));
    CHECK(core.getResourceSystem()->currentFrame() == frame + 1);
    CHECK(renderer.statistics().stars == 2);
    gpu::RenderTarget readback(*context);
    REQUIRE(readback.resize(384, 256, 1, error));
    gpu::TextureBlitter blitter(*context);
    REQUIRE(blitter.initialize(readback.format(), error));
    auto encoder = context->device().CreateCommandEncoder();
    REQUIRE(blitter.encode(encoder, renderer.output().colorView(), readback.colorView(), error));
    auto commands = encoder.Finish();
    context->queue().Submit(1, &commands);
    std::vector<std::byte> pixels;
    REQUIRE(readback.readPixels(pixels, error));
    CHECK(std::to_integer<int>(pixels[(128 * 384 + 96) * 4]) > 0);
    CHECK(pixels[(128 * 384 + 288) * 4] == std::byte{ 0 });
    for (auto style : { StarStyle::PointStars, StarStyle::FuzzyPointStars })
    {
        core.getRenderer()->setStarStyle(style);
        REQUIRE(renderer.render(metrics, error));
        std::vector<std::byte> captured(384 * 256 * 4);
        REQUIRE(core.captureImage(captured.data(), std::array<int, 4>{ 0, 0, 384, 256 },
                                  celestia::engine::PixelFormat::RGBA));
        CHECK((captured[(128 * 384 + 95) * 4] == std::byte{}) == (style == StarStyle::PointStars));
    }
    simulation->setSelection(universe->findPath("Core fixture", {}));
    REQUIRE(renderer.render(metrics, error));
    std::vector<std::byte> selectedPixels(384 * 256 * 4);
    REQUIRE(core.captureImage(selectedPixels.data(), std::array<int, 4>{ 0, 0, 384, 256 },
                              celestia::engine::PixelFormat::RGBA));
    renderer.setSelectionAnnotationsEnabled(false);
    REQUIRE(renderer.render(metrics, error));
    std::vector<std::byte> unselectedPixels(selectedPixels.size());
    REQUIRE(core.captureImage(unselectedPixels.data(), std::array<int, 4>{ 0, 0, 384, 256 },
                              celestia::engine::PixelFormat::RGBA));
    CHECK(selectedPixels != unselectedPixels);
    renderer.setSelectionAnnotationsEnabled(true);
    core.getRenderer()->setStarStyle(StarStyle::PointSpreadFunction);
    core.singleView();
    metrics.width = 256;
    metrics.screenDpi = 144;
    metrics.textScaleFactor = 1.5f;
    core.setSceneMSAASamples(1);
    REQUIRE(renderer.render(metrics, error));
    CHECK(renderer.output().width() == 256);
    CHECK(core.getViewManager().views().size() == 1);
    CHECK(core.getHud().font()->getHeight() > 15);
    auto captureEncoder = context->device().CreateCommandEncoder();
    auto capturePass = renderer.output().beginPass(captureEncoder, { 0.25, 0.5, 0.75, 1 });
    capturePass.End();
    auto captureCommands = captureEncoder.Finish();
    context->queue().Submit(1, &captureCommands);
    gpu::OverlayRenderer pattern(*context);
    pattern.setWindowSize(256, 256);
    pattern.begin();
    celestia::Rect rectangle(0, 0, 128, 128);
    rectangle.setColor(Color(1.0f, 0.0f, 0.0f));
    pattern.drawRectangle(rectangle);
    pattern.end();
    REQUIRE(pattern.render(renderer.output(), error));
    std::array<int, 4> viewport;
    celestia::engine::PixelFormat format;
    core.getCaptureInfo(viewport, format);
    CHECK(viewport == std::array<int, 4>{ 0, 0, 256, 256 });
    CHECK(format == celestia::engine::PixelFormat::RGBA);
    std::vector<std::byte> captured(256 * 256 * 4);
    REQUIRE(core.captureImage(captured.data(), viewport, format));
    CHECK(std::to_integer<int>(captured[0]) == doctest::Approx(137).epsilon(0.01));
    CHECK(std::to_integer<int>(captured[1]) == doctest::Approx(188).epsilon(0.01));
    CHECK(std::to_integer<int>(captured[2]) == doctest::Approx(225).epsilon(0.01));
    CHECK(std::to_integer<int>(captured[255 * 256 * 4]) == 255);
    CHECK(std::to_integer<int>(captured[255 * 256 * 4 + 1]) == 0);
    std::array<int, 4> crop{ 3, 5, 7, 9 };
    for (auto cropFormat : { celestia::engine::PixelFormat::RGB, celestia::engine::PixelFormat::BGRA })
    {
        std::size_t channels = cropFormat == celestia::engine::PixelFormat::RGB ? 3 : 4;
        std::vector<std::byte> cropped(crop[2] * crop[3] * channels);
        REQUIRE(core.captureImage(cropped.data(), crop, cropFormat));
        CHECK(std::to_integer<int>(cropped[0]) == (channels == 3 ? 255 : 0));
        CHECK(std::to_integer<int>(cropped[1]) == 0);
        CHECK(std::to_integer<int>(cropped[2]) == (channels == 3 ? 0 : 255));
        CHECK(std::equal(cropped.begin(), cropped.begin() + crop[2] * channels,
                         cropped.end() - crop[2] * channels));
    }
    crop[0] = 255;
    CHECK_FALSE(core.captureImage(captured.data(), crop, format));
    crop[0] = -1;
    CHECK_FALSE(core.captureImage(captured.data(), crop, format));
    crop[0] = 0;
    CHECK_FALSE(core.captureImage(captured.data(), crop, celestia::engine::PixelFormat::DXT1));
#ifdef USE_FFMPEG
    auto moviePath = fixture.directory / "capture.mkv";
    {
        FFMPEGCapture movie(core);
        movie.setVideoCodec(AV_CODEC_ID_FFV1);
        REQUIRE(movie.start(moviePath, 63, 31, 24));
        REQUIRE(movie.captureFrame());
        CHECK(movie.getFrameCount() == 1);
        REQUIRE(movie.end());
    }
    gpu::OverlayRenderer playback(*context);
    auto video = playback.createVideoOverlay(moviePath);
    REQUIRE(video != nullptr);
    REQUIRE(video->isValid());
    CHECK(video->width() == 63);
    CHECK(video->height() == 31);
    video->setSize(126, 62);
    video->pause(0);
    gpu::RenderTarget decoded(*context);
    REQUIRE(decoded.resize(128, 64, 1, error));
    std::vector<std::byte> decodedPixels;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do
    {
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = decoded.beginPass(encoder, { 0, 0, 0, 1 });
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        playback.begin();
        video->render(0, 128, 64);
        playback.end();
        REQUIRE(playback.render(decoded, error));
        REQUIRE(decoded.readPixels(decodedPixels, error));
        if (std::to_integer<int>(decodedPixels[(12 * 128 + 100) * 4 + 2]) > 160)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    while (std::chrono::steady_clock::now() < deadline);
    CHECK(std::to_integer<int>(decodedPixels[(12 * 128 + 100) * 4]) == doctest::Approx(64).epsilon(0.08));
    CHECK(std::to_integer<int>(decodedPixels[(12 * 128 + 100) * 4 + 1]) == doctest::Approx(128).epsilon(0.08));
    CHECK(std::to_integer<int>(decodedPixels[(12 * 128 + 100) * 4 + 2]) == doctest::Approx(191).epsilon(0.08));
    CHECK(std::to_integer<int>(decodedPixels[(52 * 128 + 20) * 4]) > 240);
    CHECK(std::to_integer<int>(decodedPixels[(52 * 128 + 20) * 4 + 1]) < 5);
    CHECK(std::to_integer<int>(decodedPixels[(52 * 128 + 20) * 4 + 2]) < 5);
#endif
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("Lua graphics use WebGPU with isolated VM state ordered HUD commands and error-safe clipping")
{
    TextureFixture fixture;
    auto font = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
        "fonts/NotoSans-Regular.ttf,12";
    auto texture = fixture.directory / "script.png";
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = image.height = 2;
    image.format = PNG_FORMAT_RGBA;
    const std::array<unsigned char, 16> texels{
        255, 0, 0, 255, 0, 255, 0, 255,
        0, 0, 255, 255, 255, 255, 255, 255,
    };
    REQUIRE(png_image_write_to_file(&image, texture.string().c_str(), 0, texels.data(), 0, nullptr));
    auto first = fixture.directory / "first.lua";
    auto second = fixture.directory / "second.lua";
    auto config = fixture.directory / "scripts.cfg";
    {
        std::ofstream out(first);
        out << "fontPath=[[" << font.string() << "]]\ntexturePath=[[" << texture.string() << "]]\n" << R"lua(
            gl.MatrixMode(gl.PROJECTION)
            gl.LoadIdentity()
            glu.Ortho2D(0,128,0,96)
            gl.MatrixMode(gl.MODELVIEW)
            gl.LoadIdentity()
            gl.Color(1,0,0,0.5)
            function quad(x,y,w,h,textured)
                gl.Begin(gl.QUADS)
                if textured then gl.TexCoord(0,1) end
                gl.Vertex(x,y)
                if textured then gl.TexCoord(1,1) end
                gl.Vertex(x+w,y)
                if textured then gl.TexCoord(1,0) end
                gl.Vertex(x+w,y+h)
                if textured then gl.TexCoord(0,0) end
                gl.Vertex(x,y+h)
                gl.End()
            end
            local frames=0
            celestia:setluahook({renderoverlay=function()
                frames=frames+1
                if frames>1 then return end
                gl.Enable(gl.BLEND)
                gl.BlendFunc(gl.SRC_ALPHA,gl.ONE_MINUS_SRC_ALPHA)
                gl.PushClip(0,0,48,32)
                gl.PushClip(16,8,48,24)
                quad(0,0,60,40)
                gl.PopClip()
                gl.PopClip()
                gl.PushClip(-200,-200,10,10)
                quad(0,0,128,96)
                gl.PopClip()
                gl.Disable(gl.BLEND)
                gl.Color(1,1,1,1)
                gl.PointSize(10)
                gl.Begin(gl.POINTS)
                gl.Vertex(88,16)
                gl.End()
                gl.Color(0,0,1,1)
                gl.LineWidth(6)
                gl.Begin(gl.LINES)
                gl.Vertex(72,40)
                gl.Vertex(112,40)
                gl.End()
                gl.Color(0,1,0,1)
                gl.LineWidth(2)
                gl.Begin(gl.LINE_LOOP)
                gl.Vertex(4,36)
                gl.Vertex(60,36)
                gl.Vertex(60,44)
                gl.Vertex(4,44)
                gl.End()
                gl.Begin(4)
                gl.Color(1,0,0,1)
                gl.Vertex(4,76)
                gl.Color(0,1,0,1)
                gl.Vertex(24,76)
                gl.Color(0,0,1,1)
                gl.Vertex(4,94)
                gl.End()
                gl.Begin(5)
                gl.Color(1,0,0,1)
                gl.Vertex(32,76)
                gl.Color(1,0,0,1)
                gl.Vertex(64,76)
                gl.Color(0,1,0,1)
                gl.Vertex(32,94)
                gl.Color(0,1,0,1)
                gl.Vertex(64,94)
                gl.End()
                local font=assert(celestia:loadfont(fontPath))
                assert(font:getheight()>8 and font:getwidth("WMWMWM")>12)
                gl.Color(1,1,1,1)
                gl.PushClip(8,50,12,22)
                gl.PushMatrix()
                gl.Translate(8,54)
                font:bind()
                assert(font:render("WMWMWM")>12)
                font:unbind()
                gl.PopMatrix()
                gl.PopClip()
                local texture=assert(celestia:loadtexture(texturePath,"edgeclamp","none"))
                assert(texture:getwidth()==2 and texture:getheight()==2)
                texture:bind()
                gl.TexParameter(gl.TEXTURE_2D,gl.TEXTURE_MAG_FILTER,gl.NEAREST)
                gl.TexParameter(gl.TEXTURE_2D,gl.TEXTURE_MIN_FILTER,gl.NEAREST)
                quad(80,64,32,24,true)
                font=nil
                texture=nil
                collectgarbage("collect")
                gl.PushClip(0,0,1,1)
                error("intentional clip cleanup regression")
            end})
        )lua";
        REQUIRE(out.good());
        std::ofstream next(second);
        next << R"lua(
            gl.MatrixMode(gl.PROJECTION)
            gl.LoadIdentity()
            glu.Ortho2D(0,256,0,192)
            gl.MatrixMode(gl.MODELVIEW)
            gl.LoadIdentity()
            local frames=0
            celestia:setluahook({renderoverlay=function()
                frames=frames+1
                if frames>1 then return end
                gl.Begin(gl.QUADS)
                gl.Vertex(132,8)
                gl.Vertex(156,8)
                gl.Vertex(156,32)
                gl.Vertex(132,32)
                gl.End()
            end})
        )lua";
        REQUIRE(next.good());
    }
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    for (bool linearRendering : { true, false })
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        CAPTURE(linearRendering);
        {
            std::ofstream settings(config);
            settings << "Configuration { Font \"" << font.string() << "\" TitleFont \"" << font.string()
                     << "\" LuaHook [ \"" << first.string() << "\" \"" << second.string()
                     << "\" ] SRGBRendering false PresentAntialiasingSamples " << samples << " }";
            REQUIRE(settings.good());
        }
        CelestiaCore core;
        REQUIRE(core.initSimulation(config));
        gpu::CoreRenderer renderer(*context, core);
        REQUIRE(renderer.initialize(celestia::engine::TextureResolution::lores, error,
                                    linearRendering ? std::optional<bool>(true) : std::nullopt));
        CHECK(context->linearRendering() == linearRendering);
        core.getHud().detail(0);
        core.getRenderer()->setRenderFlags(RenderFlags{});
        core.setSceneMSAASamples(samples);
        celestia::WindowMetrics metrics;
        metrics.width = 128;
        metrics.height = 96;
        metrics.screenDpi = 96;
        for (auto frame : { 0, 1 })
        {
            REQUIRE(renderer.render(metrics, error));
            CHECK(renderer.output().samples() == samples);
            std::vector<std::byte> pixels(128 * 96 * 4);
            REQUIRE(core.captureImage(pixels.data(), std::array<int, 4>{ 0, 0, 128, 96 },
                                      celestia::engine::PixelFormat::RGBA));
            gpu::RenderTarget presented(*context);
            gpu::TextureBlitter presentation(*context);
            REQUIRE(presented.resize(128, 96, 1, error, wgpu::TextureFormat::RGBA8UnormSrgb));
            REQUIRE(presentation.initialize(presented.format(), error));
            auto encoder = context->device().CreateCommandEncoder();
            REQUIRE(presentation.encode(encoder, renderer.output().colorView(), presented,
                                         renderer.outputMapping(), error));
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> presentationPixels;
            REQUIRE(presented.readPixels(presentationPixels, error));
            CHECK(presentationPixels == pixels);
            auto at = [&](int x, int y, int channel)
            {
                return std::to_integer<int>(pixels[((95 - y) * 128 + x) * 4 + channel]);
            };
            if (frame == 1)
            {
                bool empty = true;
                for (std::size_t i = 0; i < pixels.size(); i += 4)
                    empty = empty && pixels[i] == std::byte{} && pixels[i + 1] == std::byte{} && pixels[i + 2] == std::byte{};
                CHECK(empty);
                continue;
            }
            CHECK(at(24,16,0) == doctest::Approx(linearRendering ? 188 : 128).epsilon(0.02));
            CHECK(at(24,16,1) == 0);
            CHECK(at(24,16,3) == 255);
            CHECK(at(8,16,0) == 0);
            CHECK(at(56,16,0) == 0);
            CHECK(at(70,8,0) == 255);
            CHECK(at(70,8,1) == 255);
            CHECK(at(70,8,2) == 255);
            CHECK(at(88,16,0) == 255);
            CHECK(at(94,16,0) == 0);
            CHECK(at(90,40,2) == 255);
            CHECK(at(90,44,2) == 0);
            CHECK(at(4,40,1) == 255);
            CHECK(at(32,36,1) == 255);
            CHECK(at(32,40,1) == 0);
            for (int channel = 0; channel < 3; ++channel)
                CHECK(at(8,80,channel) > (linearRendering ? 60 : 50));
            CHECK(at(24,92,0) == 0);
            CHECK(at(48,85,0) > 100);
            CHECK(at(48,85,1) > 100);
            CHECK(at(48,85,2) == 0);
            CHECK(at(84,84,0) == 255);
            CHECK(at(84,84,1) == 0);
            CHECK(at(108,84,1) == 255);
            CHECK(at(84,68,2) == 255);
            CHECK(at(108,68,0) == 255);
            CHECK(at(108,68,1) == 255);
            CHECK(at(108,68,2) == 255);
            int ink = 0;
            for (int y = 50; y < 72; ++y)
                for (int x = 0; x < 60; ++x)
                {
                    if (x >= 8 && x < 20)
                        ink += at(x,y,0);
                    else
                        CHECK(at(x,y,0) == 0);
                }
            CHECK(ink > 0);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU script samplers preserve transparent borders filtering and queued parameter snapshots")
{
    TextureFixture fixture;
    auto path = fixture.directory / "white.png";
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = image.height = 1;
    image.format = PNG_FORMAT_RGBA;
    const std::array<unsigned char, 4> texel{ 255, 255, 255, 255 };
    REQUIRE(png_image_write_to_file(&image, path.string().c_str(), 0, texel.data(), 0, nullptr));
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    gpu::OverlayRenderer overlay(*context);
    auto texture = overlay.loadTexture(path, Texture::BorderClamp, Texture::NoMipMaps, error);
    REQUIRE(texture != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(64, 48, 1, error));
    auto encoder = context->device().CreateCommandEncoder();
    auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
    pass.End();
    auto commands = encoder.Finish();
    context->queue().Submit(1, &commands);
    overlay.begin();
    texture->bind();
    using Graphics = celestia::engine::ScriptGraphics;
    Graphics::Parameters parameters{
        celestia::math::Ortho2D(0.0f, 64.0f, 0.0f, 48.0f), { 1, 1, 1, 1 }, 1, 1,
        true, false, false, Graphics::Blend::One, Graphics::Blend::Zero,
    };
    for (int strip = 2; strip >= 0; --strip)
    {
        REQUIRE(overlay.textureParameter(0x2800, strip == 1 ? 0x2601 : 0x2600));
        if (strip == 0)
            REQUIRE(overlay.textureParameter(0x2802, 0x2901));
        const auto y = static_cast<float>(strip * 16);
        const std::array<Graphics::Vertex, 4> quad{{
            { 0, y, -0.5f, 0.5f, 1, 1, 1, 1 }, { 64, y, 1.5f, 0.5f, 1, 1, 1, 1 },
            { 64, y+16, 1.5f, 0.5f, 1, 1, 1, 1 }, { 0, y+16, -0.5f, 0.5f, 1, 1, 1, 1 },
        }};
        overlay.draw(Graphics::Primitive::TriangleFan, quad, parameters);
    }
    CHECK_FALSE(overlay.textureParameter(0x2800, 123));
    CHECK_FALSE(overlay.textureParameter(123, 0x2600));
    texture.reset();
    overlay.end();
    REQUIRE(overlay.render(target, error));
    std::vector<std::byte> pixels;
    REQUIRE(target.readPixels(pixels, error));
    auto at = [&](int x, int y, int channel)
    {
        return std::to_integer<int>(pixels[((47-y)*64+x)*4+channel]);
    };
    for (int channel = 0; channel < 4; ++channel)
    {
        CHECK(at(0,40,channel) == 0);
        CHECK(at(16,40,channel) == 255);
        CHECK(at(47,40,channel) == 255);
        CHECK(at(63,40,channel) == 0);
        CHECK(at(0,24,channel) == doctest::Approx(4).epsilon(0.05));
        CHECK(at(16,24,channel) == doctest::Approx(131).epsilon(0.01));
        CHECK(at(31,24,channel) == doctest::Approx(251).epsilon(0.01));
        CHECK(at(63,24,channel) == doctest::Approx(4).epsilon(0.05));
        CHECK(at(0,8,channel) == 255);
        CHECK(at(63,8,channel) == 255);
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU script images preserve orientation fade placement fit and queued texture lifetime")
{
    TextureFixture fixture;
    auto filename = fixture.directory / "overlay.png";
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = image.height = 4;
    image.format = PNG_FORMAT_RGBA;
    std::array<unsigned char, 64> texels{};
    for (unsigned int y = 0; y < 4; ++y)
        for (unsigned int x = 0; x < 4; ++x)
        {
            std::array<unsigned char, 4> color = y < 2
                ? (x < 2 ? std::array<unsigned char, 4>{ 255, 0, 0, 255 } :
                           std::array<unsigned char, 4>{ 0, 255, 0, 255 })
                : (x < 2 ? std::array<unsigned char, 4>{ 0, 0, 255, 255 } :
                           std::array<unsigned char, 4>{ 255, 255, 255, 255 });
            std::copy(color.begin(), color.end(), texels.begin() + (y * 4 + x) * 4);
        }
    REQUIRE(png_image_write_to_file(&image, filename.string().c_str(), 0, texels.data(), 0, nullptr));
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    auto overlay = std::make_unique<gpu::OverlayRenderer>(*context);
    auto* renderer = overlay.get();
    celestia::Hud hud(std::locale::classic());
    hud.setOverlay(std::move(overlay));
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        REQUIRE(target.resize(128, 64, samples, error));
        for (auto scenario : { 0, 1, 2, 3, 4, 5 })
        {
            CAPTURE(samples);
            CAPTURE(scenario);
            auto scriptImage = hud.createImageOverlay(filename);
            REQUIRE(scriptImage != nullptr);
            scriptImage->setDuration(3);
            scriptImage->setFadeAfter(2);
            scriptImage->setColor(scenario == 5 ? Color(0.5f, 0.5f, 0.5f) : Color::White);
            scriptImage->setSize(scenario == 3 ? 16 : 32, scenario == 3 ? 8 : 32);
            scriptImage->setOffset(scenario == 3 ? 0.5f : 0, scenario == 3 ? -0.5f : 0);
            scriptImage->fitScreen(scenario == 2);
            celestia::OverlayManager manager;
            REQUIRE(manager.addImage(std::move(scriptImage), 0) != 0);
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            renderer->begin();
            manager.render(128, 64, scenario == 1 ? 2.5 : scenario == 4 ? 3 : 0, true);
            manager.clearImages(); // Queued commands must retain their texture.
            renderer->end();
            REQUIRE(renderer->render(target, error));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto at = [&](unsigned int x, unsigned int y, unsigned int channel)
            {
                return std::to_integer<int>(pixels[((63 - y) * 128 + x) * 4 + channel]);
            };
            if (scenario == 4)
            {
                CHECK(at(52, 44, 0) == 0);
                CHECK(at(52, 20, 2) == 0);
                continue;
            }
            auto left = scenario == 2 ? 8u : scenario == 3 ? 89u : 52u;
            auto right = scenario == 2 ? 120u : scenario == 3 ? 102u : 76u;
            auto bottom = scenario == 2 ? 4u : scenario == 3 ? 12u : 20u;
            auto top = scenario == 2 ? 60u : scenario == 3 ? 19u : 44u;
            int expected = scenario == 1 ? 128 : scenario == 5 ? 55 : 255;
            CHECK(at(left, top, 0) == doctest::Approx(expected).epsilon(0.025).scale(0));
            CHECK(at(right, top, 1) == doctest::Approx(expected).epsilon(0.025).scale(0));
            CHECK(at(left, bottom, 2) == doctest::Approx(expected).epsilon(0.025).scale(0));
            CHECK(at(left, top, 2) == 0);
            CHECK(at(left, bottom, 0) == 0);
            if (scenario != 2)
            {
                CHECK(at(1, 1, 0) == 0);
                CHECK(at(1, 1, 1) == 0);
                CHECK(at(1, 1, 2) == 0);
            }
        }
    }
    CHECK(hud.createImageOverlay(fixture.directory / "missing.png") == nullptr);
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

#ifdef USE_FFMPEG
TEST_CASE("WebGPU video overlays decode seek pause and retain queued frames without a GL context")
{
    TextureFixture fixture;
    auto filename = fixture.directory / "overlay.y4m";
    {
        std::ofstream video(filename, std::ios::binary);
        video << "YUV4MPEG2 W16 H16 F2:1 Ip A1:1 C444\n";
        for (int frame = 0; frame < 4; ++frame)
        {
            video << "FRAME\n";
            for (int plane = 0; plane < 3; ++plane)
                for (int y = 0; y < 16; ++y)
                    for (int x = 0; x < 16; ++x)
                    {
                        constexpr std::array<unsigned char, 3> red{ 81, 90, 240 };
                        constexpr std::array<unsigned char, 3> green{ 145, 54, 34 };
                        constexpr std::array<unsigned char, 3> blue{ 41, 240, 110 };
                        const auto& color = frame < 2 ? (y < 8 ? red : blue) : green;
                        video.put(static_cast<char>(color[plane]));
                    }
        }
        REQUIRE(video.good());
    }
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    auto overlay = std::make_unique<gpu::OverlayRenderer>(*context);
    auto* renderer = overlay.get();
    celestia::Hud hud(std::locale::classic());
    hud.setOverlay(std::move(overlay));
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(128, 64, 4, error));
    auto video = hud.createVideoOverlay(filename);
    REQUIRE(video != nullptr);
    REQUIRE(video->isValid());
    CHECK(video->supportsTextureBinding());
    CHECK(video->width() == 16);
    CHECK(video->height() == 16);
    video->setSize(32, 32);
    video->pause(0);
    auto clear = [&]
    {
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
    };
    auto read = [&]
    {
        renderer->end();
        REQUIRE(renderer->render(target, error));
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        return pixels;
    };
    auto at = [](const std::vector<std::byte>& pixels, int x, int y, int channel)
    {
        return std::to_integer<int>(pixels[((63 - y) * 128 + x) * 4 + channel]);
    };
    auto awaitColor = [&](double time, int channel)
    {
        std::vector<std::byte> pixels;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do
        {
            clear();
            renderer->begin();
            video->render(time, 128, 64);
            pixels = read();
            if (at(pixels, 56, 44, channel) > 240)
                return pixels;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        while (std::chrono::steady_clock::now() < deadline);
        FAIL("Timed out waiting for a decoded video frame");
        return pixels;
    };
    auto first = awaitColor(0, 0);
    CHECK(at(first, 56, 20, 2) > 240);
    CHECK(at(first, 56, 20, 0) < 5);
    CHECK(at(first, 1, 1, 0) == 0);
    clear();
    renderer->begin();
    video->render(50, 128, 64);
    auto paused = read();
    CHECK(paused == first);

    // Keep an old draw queued while a paused seek uploads a different frame.
    clear();
    renderer->begin();
    video->render(50, 128, 64);
    auto* boundFrame = video->updateFrame(50);
    REQUIRE(boundFrame != nullptr);
    boundFrame->bind();
    using Graphics = celestia::engine::ScriptGraphics;
    const std::array<Graphics::Vertex, 4> quad{{
        { 8, 16, 0, 1, 1, 1, 1, 1 }, { 40, 16, 1, 1, 1, 1, 1, 1 },
        { 40, 48, 1, 0, 1, 1, 1, 1 }, { 8, 48, 0, 0, 1, 1, 1, 1 },
    }};
    Graphics::Parameters parameters{
        celestia::math::Ortho2D(0.0f, 128.0f, 0.0f, 64.0f), { 1, 1, 1, 1 }, 1, 1,
        true, false, false, Graphics::Blend::One, Graphics::Blend::Zero,
    };
    renderer->draw(Graphics::Primitive::TriangleFan, quad, parameters);
    REQUIRE(video->seek(1.0));
    video->setOffset(0.5f, 0);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::vector<std::byte> queued;
    do
    {
        clear();
        video->render(50, 128, 64);
        queued = read();
        if (at(queued, 96, 44, 1) > 240)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    while (std::chrono::steady_clock::now() < deadline);
    REQUIRE(at(queued, 96, 44, 1) > 240);
    CHECK(at(queued, 56, 44, 0) > 240);
    CHECK(at(queued, 56, 20, 2) > 240);
    CHECK(at(queued, 24, 44, 0) > 240);
    CHECK(at(queued, 24, 20, 2) > 240);
    video->setOffset(0, 0);
    auto sought = awaitColor(50, 1);
    CHECK(at(sought, 56, 20, 1) > 240);
    CHECK(at(sought, 56, 44, 0) < 5);
    CHECK(video->isPaused());
    CHECK_FALSE(video->isFinished());
    video->resume(50);
    CHECK_FALSE(video->isPaused());
    awaitColor(51, 1);
    video->render(52, 128, 64);
    CHECK(video->isFinished());
    video->setLoop(true);
    CHECK_FALSE(video->isFinished());
    awaitColor(52, 0);

    clear();
    renderer->begin();
    video->render(52, 128, 64);
    video.reset();
    auto removed = read();
    CHECK(removed == first);
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}
#endif

TEST_CASE("WebGPU observer-anchored ecliptic and adaptive grids retain colors rotation and label geometry")
{
    Universe universe({}, std::make_unique<celestia::engine::UrlManager>());
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::SkyLines lines(*context);
    gpu::SkyLines::Options options;
    options.width = 3;
    options.gridColors.Ecliptic = Color(0.5f, 0.0f, 0.0f);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        std::vector<std::byte> reference;
        for (auto scenario : { 0, 1, 2, 3, 4, 5, 6 })
        {
            CAPTURE(scenario);
            options.gridFlags = scenario < 3 ? RenderFlags::ShowEcliptic :
                scenario == 3 ? RenderFlags::ShowNothing :
                scenario == 4 ? RenderFlags::ShowCelestialSphere :
                scenario == 5 ? RenderFlags::ShowGalacticGrid : RenderFlags::ShowEclipticGrid;
            observer.setPosition(UniversalCoord::CreateLy(Eigen::Vector3d(scenario == 1 ? 1e9 : 0, 0, 0)));
            observer.setOrientation(scenario == 2
                ? Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi / 2, Eigen::Vector3d::UnitZ()))
                : Eigen::Quaterniond::Identity());
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            REQUIRE(lines.render(observer, universe, options, target, error));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            if (scenario < 3)
            {
                auto on = (scenario == 2 ? 10 * 65 + 32 : 32 * 65 + 10) * 4;
                auto off = (scenario == 2 ? 32 * 65 + 10 : 10 * 65 + 32) * 4;
                CHECK(std::abs(std::to_integer<int>(pixels[on]) - 55) <= 1);
                CHECK(pixels[on + 1] == std::byte{ 0 });
                CHECK(pixels[off] == std::byte{ 0 });
                CHECK(lines.gridLabels().empty());
            }
            if (scenario == 0)
                reference = pixels;
            else if (scenario == 1)
                CHECK(pixels == reference);
            else if (scenario == 3)
            {
                for (std::size_t i = 0; i < pixels.size(); i += 4)
                    REQUIRE((pixels[i] == std::byte{ 0 } && pixels[i + 1] == std::byte{ 0 } && pixels[i + 2] == std::byte{ 0 }));
                CHECK(lines.gridLabels().empty());
            }
            else if (scenario >= 4)
            {
                CHECK_FALSE(lines.gridLabels().empty());
                unsigned int lit = 0;
                for (std::size_t i = 0; i < pixels.size(); i += 4)
                    lit += pixels[i] != std::byte{ 0 } || pixels[i + 1] != std::byte{ 0 } || pixels[i + 2] != std::byte{ 0 };
                CHECK(lit > 65);
            }
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU grid labels project at viewport edges and survive DPI RTL and observer translation")
{
    Universe universe({}, std::make_unique<celestia::engine::UrlManager>());
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::SkyLines lines(*context);
    gpu::SkyLines::Options options;
    options.gridFlags = RenderFlags::ShowCelestialSphere;
    options.gridColors.EquatorialGrid = Color::Black;
    options.gridColors.EquatorialGridLabel = Color(0.0f, 0.5f, 0.0f);
    auto font = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() /
        "fonts/NotoSans-Regular.ttf,9";
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(321, 241, samples, error));
        std::vector<std::byte> reference;
        std::size_t normalPixels = 0;
        for (auto scenario : { 0, 1, 2, 3, 4 })
        {
            CAPTURE(scenario);
            options.labelFonts = scenario == 0 ? std::vector<std::filesystem::path>{} :
                std::vector<std::filesystem::path>{ font };
            options.screenDpi = scenario == 4 ? 192 : 96;
            options.rightToLeft = scenario == 3;
            observer.setPosition(UniversalCoord::CreateLy(Eigen::Vector3d(scenario == 2 ? 1e9 : 0, 0, 0)));
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            REQUIRE(lines.render(observer, universe, options, target, error));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            std::size_t lit = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 4)
            {
                REQUIRE(pixels[i] == std::byte{ 0 });
                REQUIRE(pixels[i + 2] == std::byte{ 0 });
                if (pixels[i + 1] == std::byte{ 0 })
                    continue;
                ++lit;
                auto x = (i / 4) % 321;
                auto y = (i / 4) / 321;
                CHECK((x < 100 || x > 221 || y < 50 || y > 191));
            }
            if (scenario == 0)
                CHECK(lit == 0);
            else
                CHECK(lit > 50);
            if (scenario == 1)
            {
                normalPixels = lit;
                reference = pixels;
            }
            else if (scenario == 2)
                CHECK(pixels == reference);
            else if (scenario == 4)
                CHECK(lit > normalPixels);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU nebulae reuse unlit models and composite overlapping catalog geometry back to front")
{
    TextureFixture assets;
    std::filesystem::create_directories(assets.directory / "models");
    for (bool front : { false, true })
    {
        std::ofstream model(assets.directory / "models" / (front ? "front.cmod" : "back.cmod"));
        model << "#celmodel__ascii\nmaterial\ndiffuse "
              << (front ? "0.5 0 0" : "0 0 0.5") << R"cmod(
emissive 0 1 0
opacity 0.5
emissivemap "unused-emission.png"
end_material
mesh
vertexdesc
position f3
normal f3
end_vertexdesc
vertices 4
-1 -1 0 0 0 -1
1 -1 0 0 0 -1
1 1 0 0 0 -1
-1 1 0 0 0 -1
trilist 0 6
0 1 2 0 2 3
end_mesh
)cmod";
        REQUIRE(model.good());
    }
    ModelResources resources;
    Universe universe({}, std::make_unique<celestia::engine::UrlManager>());
    DSODatabaseBuilder builder(*resources.geometryPaths, *universe.getUrlManager());
    std::istringstream input(R"dsc(
        Nebula "Front" { Position [0 0 -1000] Radius 100 AbsMag -7 Mesh "front.cmod" }
        Nebula "Back" { Position [0 0 -1500] Radius 100 AbsMag -7 Mesh "back.cmod" }
    )dsc");
    REQUIRE(builder.load(input, assets.directory));
    auto catalog = builder.finish();
    auto* front = static_cast<Nebula*>(catalog->find("Front", false));
    auto* back = static_cast<Nebula*>(catalog->find("Back", false));
    REQUIRE(front != nullptr);
    REQUIRE(back != nullptr);
    auto handle = front->getGeometry();
    resources.geometry->find(handle);
    resources.geometry->find(back->getGeometry());
    resources.system->shutdown();
    universe.setDSOCatalog(std::move(catalog));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setPosition(UniversalCoord::Zero());
    observer.setFOV(std::numbers::pi_v<float> / 4);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context, resources.geometry, resources.system);
    gpu::Scene::Options options;
    options.showStars = options.showBodies = false;
    options.deepSky.showGalaxies = options.deepSky.showGlobulars = false;
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        for (auto scenario : { 0, 1, 2, 3, 4, 5 })
        {
            CAPTURE(scenario);
            options.deepSky.showNebulae = scenario != 1;
            options.deepSky.distanceLimit = scenario == 3 ? 1100 : 1.0e11f;
            front->setVisible(scenario != 2);
            front->setGeometry(scenario == 5 ? celestia::engine::GeometryHandle::Empty : handle);
            observer.setOrientation(scenario == 4
                ? Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi, Eigen::Vector3d::UnitY()))
                : Eigen::Quaterniond::Identity());
            REQUIRE(scene.render(observer, universe, *resources.texturePaths, options, target, error));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto center = (32 * 65 + 32) * 4;
            int red = scenario == 0 || scenario == 3 ? 27 : 0;
            int blue = scenario == 0 ? 14 : scenario == 2 || scenario == 5 ? 27 : 0;
            CHECK(std::abs(std::to_integer<int>(pixels[center]) - red) <= 1);
            CHECK(pixels[center + 1] == std::byte{ 0 });
            CHECK(std::abs(std::to_integer<int>(pixels[center + 2]) - blue) <= 1);
            CHECK(scene.visibleNebulaCount() == (scenario == 1 || scenario == 4 ? 0 :
                                                 scenario == 2 || scenario == 3 ? 1 : 2));
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU globular catalog preserves central clouds resolved stars and visibility")
{
    celestia::engine::GeometryPaths geometry;
    celestia::engine::TexturePaths textures;
    Universe universe({}, std::make_unique<celestia::engine::UrlManager>());
    DSODatabaseBuilder builder(geometry, *universe.getUrlManager());
    std::istringstream input(R"dsc(
        Globular "FixtureCluster" {
            Position [0 0 -3000] Radius 100 AbsMag -6.86
            CoreRadius 2 KingConcentration 1.7
        }
    )dsc");
    REQUIRE(builder.load(input, {}));
    auto catalog = builder.finish();
    auto* cluster = static_cast<Globular*>(catalog->find("FixtureCluster", false));
    REQUIRE(cluster != nullptr);
    universe.setDSOCatalog(std::move(catalog));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = options.showBodies = options.deepSky.showGalaxies = false;
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(129, 129, samples, error, wgpu::TextureFormat::RGBA16Float));
        std::vector<std::byte> reference;
        for (auto scenario : { 0, 1, 2, 3, 4, 5, 6 })
        {
            CAPTURE(scenario);
            options.deepSky.showGlobulars = scenario != 1;
            options.deepSky.distanceLimit = scenario == 3 ? 100 : 1.0e11f;
            cluster->setVisible(scenario != 2);
            cluster->setDetail(scenario == 5 ? 0 : 1);
            observer.setOrientation(scenario == 4
                ? Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi, Eigen::Vector3d::UnitY()))
                : Eigen::Quaterniond::Identity());
            observer.setPosition(UniversalCoord::CreateLy(Eigen::Vector3d(0, 0, scenario == 6 ? -2950 : 0)));
            REQUIRE(scene.render(observer, universe, textures, options, target, error));
            bool visible = scenario == 0 || scenario >= 5;
            CHECK(scene.visibleGlobularCount() == (visible ? 1 : 0));
            CHECK(scene.visibleGalaxyCount() == 0);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            unsigned int lit = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 8)
                lit += pixels[i] != std::byte{ 0 } || pixels[i + 1] != std::byte{ 0 };
            if (visible)
                CHECK(lit > 4);
            else
                CHECK(lit == 0);
            if (scenario == 0)
                reference = pixels;
            if (scenario >= 5)
                CHECK(pixels != reference);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU galaxy catalog preserves detail visibility and sky across the star pass")
{
    GalaxyTemplates templates;
    celestia::engine::GeometryPaths geometry;
    celestia::engine::TexturePaths textures;
    Universe universe({}, std::make_unique<celestia::engine::UrlManager>());
    auto& urls = *universe.getUrlManager();
    StarDatabaseBuilder stars(geometry, textures, urls);
    stars.setNameDatabase(std::make_unique<StarNameDatabase>());
    std::istringstream stc(R"stc(Star 1 "Offscreen" { Position [1000 0 0] SpectralType "G2V" AbsMag 6 })stc");
    REQUIRE(stars.load(stc, {}));
    universe.setStarCatalog(stars.finish());
    DSODatabaseBuilder builder(geometry, urls);
    std::istringstream input(R"dsc(
        Galaxy "FixtureGalaxy" {
            Position [0 0 -30000] Radius 1000 AbsMag -19.04 Type "Irr"
        }
    )dsc");
    REQUIRE(builder.load(input, {}));
    auto catalog = builder.finish();
    auto* galaxy = static_cast<Galaxy*>(catalog->find("FixtureGalaxy", false));
    REQUIRE(galaxy != nullptr);
    universe.setDSOCatalog(std::move(catalog));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setPosition(UniversalCoord::Zero());
    observer.setOrientation(Eigen::Quaterniond::Identity());
    observer.setFOV(std::numbers::pi_v<float> / 4);
    std::string error;
    std::array<double, 2> energy{};
    for (bool linearRendering : { true, false })
    {
        CAPTURE(linearRendering);
        auto context = gpu::Context::create({}, error);
        INFO(error);
        REQUIRE(context != nullptr);
        context->setLinearRendering(linearRendering);
        gpu::Scene scene(*context);
        gpu::Scene::Options options;
        options.showStars = options.showBodies = false;
        gpu::RenderTarget target(*context);
        for (auto samples : { 1u, 4u })
        {
            CAPTURE(samples);
            REQUIRE(target.resize(65, 65, samples, error, wgpu::TextureFormat::RGBA16Float));
            std::vector<std::byte> reference;
            for (auto scenario : { 0, 1, 2, 3, 4, 5 })
            {
                CAPTURE(scenario);
                options.deepSky.showGalaxies = scenario != 1;
                options.deepSky.distanceLimit = scenario == 3 ? 10000 : 1.0e11f;
                galaxy->setDetail(scenario == 2 ? 0.0f : 1.0f);
                galaxy->setVisible(scenario != 4);
                observer.setOrientation(scenario == 5
                    ? Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi, Eigen::Vector3d::UnitY()))
                    : Eigen::Quaterniond::Identity());
                REQUIRE(scene.render(observer, universe, textures, options, target, error));
                CHECK(scene.visibleGalaxyCount() == (scenario == 0 ? 1 : 0));
                std::vector<std::byte> pixels;
                REQUIRE(target.readPixels(pixels, error));
                auto litPixels = [&]
                {
                    unsigned int count = 0;
                    for (std::size_t i = 0; i < pixels.size(); i += 8)
                        count += pixels[i] != std::byte{ 0 } || pixels[i + 1] != std::byte{ 0 };
                    return count;
                }();
                if (scenario == 0)
                {
                    CHECK(litPixels > 4);
                    reference = pixels;
                    if (samples == 1)
                        for (std::size_t i = 0; i < pixels.size(); i += 8)
                            energy[linearRendering ? 0 : 1] += static_cast<float>(
                                std::bit_cast<Eigen::half>(std::array{ pixels[i], pixels[i + 1] }));
                }
                else
                    CHECK(litPixels == 0);
            }
            observer.setOrientation(Eigen::Quaterniond::Identity());
            options.showStars = true;
            REQUIRE(scene.render(observer, universe, textures, options, target, error));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            CHECK(pixels == reference);
            options.showStars = false;
        }
        CHECK(context->healthy());
        CHECK(context->takeErrors().empty());
    }
    CHECK(energy[1] > energy[0] * 3);
}

TEST_CASE("WebGPU constellation lines retain visibility colors observer transforms and fading")
{
    PlanetFixture fixture;
    auto asterisms = std::make_unique<AsterismList>();
    asterisms->emplace_back("Fixture", std::vector<Asterism::Chain>{
        { Eigen::Vector3f(-0.25f, 0.2f, -1), Eigen::Vector3f(0.25f, 0.2f, -1) },
    });
    auto* asterism = &asterisms->front();
    fixture.universe.setAsterisms(std::move(asterisms));
    fixture.universe.setBoundaries(std::make_unique<ConstellationBoundaries>(
        std::vector<ConstellationBoundaries::Chain>{
            { Eigen::Vector3f(-0.25f, -0.2f, -1), Eigen::Vector3f(0.25f, -0.2f, -1) },
        }));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setPosition(UniversalCoord::Zero());
    observer.setOrientation(Eigen::Quaterniond::Identity());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = options.showBodies = false;
    options.skyLines.showAsterisms = options.skyLines.showBoundaries = true;
    options.skyLines.asterismColor = Color(1.0f, 0.0f, 0.0f);
    options.skyLines.boundaryColor = Color(0.0f, 0.0f, 1.0f);
    options.skyLines.width = 3;
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        observer.setPosition(UniversalCoord::Zero());
        observer.setOrientation(Eigen::Quaterniond::Identity());
        asterism->setActive(true);
        asterism->unsetOverrideColor();
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        auto upper = (17 * 65 + 32) * 4;
        auto lower = (47 * 65 + 32) * 4;
        CHECK(std::to_integer<int>(pixels[upper]) > 200);
        CHECK(pixels[upper + 2] == std::byte{ 0 });
        CHECK(std::to_integer<int>(pixels[lower + 2]) > 200);
        asterism->setOverrideColor(Color(0.0f, 0.5f, 0.0f));
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(pixels[upper] == std::byte{ 0 });
        CHECK(std::abs(std::to_integer<int>(pixels[upper + 1]) -
                       255 * Color::linearizeScalar(0.5f)) <= 2);
        asterism->setActive(false);
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(pixels[upper + 1] == std::byte{ 0 });
        CHECK(std::to_integer<int>(pixels[lower + 2]) > 200);
        asterism->setActive(true);
        observer.setPosition(UniversalCoord::CreateLy(Eigen::Vector3d(0, 0.2, 0)));
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::to_integer<int>(pixels[(32 * 65 + 32) * 4 + 1]) > 50);
        CHECK(pixels[upper + 1] == std::byte{ 0 });
        observer.setOrientation(Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi, Eigen::Vector3d::UnitY())));
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        for (std::size_t pixel = 0; pixel < pixels.size(); pixel += 4)
            REQUIRE((pixels[pixel] == std::byte{ 0 } && pixels[pixel + 1] == std::byte{ 0 } &&
                     pixels[pixel + 2] == std::byte{ 0 }));
        observer.setOrientation(Eigen::Quaterniond::Identity());
        observer.setPosition(UniversalCoord::CreateLy(Eigen::Vector3d(0, 0, 70000)));
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(pixels[(32 * 65 + 32) * 4 + 1] == std::byte{ 0 });
        CHECK(pixels[(32 * 65 + 32) * 4 + 2] == std::byte{ 0 });
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU scene models honor unlit stars and observer surface overrides")
{
    TextureFixture assets;
    std::filesystem::create_directories(assets.directory / "models");
    {
        std::ofstream model(assets.directory / "models/quad.cmod");
        REQUIRE(model.good());
        model << R"cmod(#celmodel__ascii
material
diffuse 0 0 1
end_material
mesh
vertexdesc
position f3
normal f3
end_vertexdesc
vertices 4
-1 -1 0 0 0 -1
1 -1 0 0 0 -1
1 1 0 0 0 -1
-1 1 0 0 0 -1
trilist 0 6
0 1 2 0 2 3
end_mesh
)cmod";
        REQUIRE(model.good());
    }
    ModelResources resources;
    Universe universe({}, std::make_unique<celestia::engine::UrlManager>());
    StarDatabaseBuilder builder(*resources.geometryPaths, *resources.texturePaths, *universe.getUrlManager());
    builder.setNameDatabase(std::make_unique<StarNameDatabase>());
    std::istringstream stc(R"stc(
        Star 1 "Model" { Position [0 0 0] SpectralType "G2V" AbsMag 6 Radius 1000 Mesh "quad.cmod" }
    )stc");
    REQUIRE(builder.load(stc, assets.directory));
    universe.setStarCatalog(builder.finish());
    universe.setSolarSystemCatalog(std::make_unique<SolarSystemCatalog>());
    SolarSystemsBuilder planets(universe, *resources.geometryPaths, *resources.texturePaths, *universe.getUrlManager());
    std::istringstream ssc(R"ssc(
        "Body" "Model" { Radius 1000 Mesh "quad.cmod" FixedPosition [1 0 0] }
    )ssc");
    REQUIRE(planets.parseSsc(ssc, assets.directory));
    planets.finish();
    auto* star = universe.findPath("Model", {}).star();
    auto* body = universe.findPath("Model/Body", {}).body();
    REQUIRE(star != nullptr);
    REQUIRE(body != nullptr);
    auto& surface = body->getSurface();
    surface.color = Color(0.5f, 0.5f, 0.5f);
    surface.baseTexture = assets.create(*resources.texturePaths,
        { std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 } }, "white.png");
    surface.appearanceFlags = ::Surface::Flags::ApplyBaseTexture | ::Surface::Flags::BlendTexture |
                              ::Surface::Flags::Emissive;
    auto alternate = std::make_unique<::Surface>(surface);
    alternate->color = Color(0.0f, 0.5f, 0.0f);
    GetBodyFeaturesManager()->addAlternateSurface(body, "Green", std::move(alternate));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    Eigen::Vector3d starDirection = star->getRotationModel()->orientationAtTime(observer.getTime())
        .conjugate() * Eigen::Vector3d::UnitZ();
    auto faceStar = [&]
    {
        observer.setPosition(star->getPosition(observer.getTime()).offsetKm(starDirection * 4000));
        observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(starDirection, Eigen::Vector3d::UnitZ()));
        observer.setDisplayedSurface("");
    };
    faceStar();
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context, resources.geometry, resources.system);
    gpu::Scene::Options options;
    options.showBodies = false;
    options.showPlanetPoints = false;
    options.stars.optimization = 0;
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(65, 65, 1, error));
    resources.geometry->find(body->getGeometry());
    REQUIRE(scene.render(observer, universe, *resources.texturePaths, options, target, error));
    resources.system->shutdown();
    auto center = (32 * 65 + 32) * 4;
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        faceStar();
        options.showStars = true;
        options.showBodies = false;
        REQUIRE(scene.render(observer, universe, *resources.texturePaths, options, target, error));
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        CHECK(pixels[center] == std::byte{ 0 });
        CHECK(pixels[center + 1] == std::byte{ 0 });
        CHECK(pixels[center + 2] == std::byte{ 255 });
        Eigen::Vector3d direction = (body->getGeometryOrientation().cast<double>() *
            body->getOrientation(observer.getTime())).conjugate() * Eigen::Vector3d::UnitZ();
        observer.setPosition(body->getPosition(observer.getTime()).offsetKm(direction * 4000));
        observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(direction, Eigen::Vector3d::UnitZ()));
        options.showStars = false;
        options.showBodies = true;
        for (const std::string name : { "", "Green", "Missing" })
        {
            CAPTURE(name);
            observer.setDisplayedSurface(name);
            REQUIRE(scene.render(observer, universe, *resources.texturePaths, options, target, error));
            REQUIRE(target.readPixels(pixels, error));
            CHECK(scene.visibleBodyCount() == 1);
            int redBlue = observer.getDisplayedSurface() == "Green" ? 0 : 55;
            CHECK(std::abs(std::to_integer<int>(pixels[center]) - redBlue) <= 2);
            CHECK(std::abs(std::to_integer<int>(pixels[center + 1]) - 55) <= 2);
            CHECK(std::abs(std::to_integer<int>(pixels[center + 2]) - redBlue) <= 2);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU comet tails remain visible with an offscreen nucleus")
{
    PlanetFixture fixture;
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Comet" "Fixture" {
            Class "comet"
            Radius 5
            FixedPosition [0 1 0]
            TailColor [0.2 0.5 1]
        }
    )ssc");
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto* body = fixture.universe.findPath("Fixture/Comet", {}).body();
    auto* planet = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    REQUIRE(planet != nullptr);
    planet->setVisible(false);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(0.15f);
    auto position = body->getPosition(observer.getTime());
    Eigen::Vector3d antiSolar = position.offsetFromKm(UniversalCoord::Zero()).normalized();
    Eigen::Vector3d side = antiSolar.unitOrthogonal();
    double length = celestia::render::cometDustTailLength(
        static_cast<float>(position.offsetFromKm(UniversalCoord::Zero()).norm()), body->getRadius());
    observer.setPosition(position.offsetKm(antiSolar * (length * 0.5) + side * (length * 2)));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(side, Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::CometRenderer comets(*context);
    gpu::LitMeshPipeline foreground(*context);
    gpu::TextureCache textures(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        options.showCometTails = true;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        CHECK(scene.visibleBodyCount() == 0);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        auto center = (32 * 65 + 32) * 4;
        CHECK(std::to_integer<int>(pixels[center + 2]) > 15);
        CHECK(std::to_integer<int>(pixels[center + 2]) > std::to_integer<int>(pixels[center]));
        options.showCometTails = false;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(pixels[center + 2] == std::byte{ 0 });

        gpu::LitMeshPipeline::Options foregroundOptions;
        foregroundOptions.samples = samples;
        REQUIRE(foreground.initialize(foregroundOptions, error));
        const std::array<gpu::MeshVertex, 4> corners{
            gpu::MeshVertex{ { -1, -1, -0.9f }, { 0, 0, 1 }, { 0, 0 } },
            gpu::MeshVertex{ { 1, -1, -0.9f }, { 0, 0, 1 }, { 0, 0 } },
            gpu::MeshVertex{ { -1, 1, -0.9f }, { 0, 0, 1 }, { 0, 0 } },
            gpu::MeshVertex{ { 1, 1, -0.9f }, { 0, 0, 1 }, { 0, 0 } },
        };
        const std::array<std::uint32_t, 6> indices{ 0, 1, 2, 2, 1, 3 };
        auto mesh = gpu::Mesh::create(*context, corners, indices, error);
        REQUIRE(mesh != nullptr);
        auto* white = textures.find(fixture.textures, celestia::util::TextureHandle::Invalid, false, error);
        REQUIRE(white != nullptr);
        gpu::LitMeshPipeline::Parameters parameters;
        parameters.diffuseColor = { 1, 0, 0, 1 };
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        REQUIRE(foreground.draw(pass, *mesh, *white, parameters, error));
        const std::array<const Star*, 1> stars{ body->getSystem()->getStar() };
        REQUIRE(comets.draw(observer, *body, stars, static_cast<float>(length), 100,
                             target, { length, length * 4 }, pass, error));
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::to_integer<int>(pixels[center]) > 200);
        CHECK(pixels[center + 2] == std::byte{ 0 });
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU eclipses retain offscreen shadow casters")
{
    PlanetFixture fixture;
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Receiver" "Fixture" {
            Radius 1000 Color [1 0 0] FixedPosition [0 1 0]
        }
        "Caster" "Fixture" {
            Radius 900 Color [0 1 0] FixedPosition [0 0.9999832885322 0]
        }
    )ssc");
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto* receiver = fixture.universe.findPath("Fixture/Receiver", {}).body();
    auto* caster = fixture.universe.findPath("Fixture/Caster", {}).body();
    REQUIRE(receiver != nullptr);
    REQUIRE(caster != nullptr);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(0.35f);
    auto position = receiver->getPosition(observer.getTime());
    Eigen::Vector3d direction = Eigen::Vector3d(1, 0, 1).normalized();
    observer.setPosition(position.offsetKm(direction * std::sqrt(2.0) * 4000));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(direction, Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    gpu::RenderTarget target(*context);
    auto center = (32 * 65 + 32) * 4;
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        options.showEclipseShadows = false;
        caster->setVisible(true);
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        CHECK(scene.visibleBodyCount() == 1);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        int unshadowed = std::to_integer<int>(pixels[center]);
        CHECK(unshadowed > 150);
        options.showEclipseShadows = true;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::to_integer<int>(pixels[center]) < 5);
        caster->setVisible(false);
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::abs(std::to_integer<int>(pixels[center]) - unshadowed) <= 1);
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU scene lighting retains a colored companion star when stars are hidden")
{
    celestia::engine::GeometryPaths geometry;
    celestia::engine::TexturePaths textures;
    Universe universe({}, std::make_unique<celestia::engine::UrlManager>());
    auto& urls = *universe.getUrlManager();
    StarDatabaseBuilder builder(geometry, textures, urls);
    builder.setNameDatabase(std::make_unique<StarNameDatabase>());
    std::istringstream stars(R"stc(
        Star 1 "Primary" { Position [0 0 0] SpectralType "G2V" AbsMag 6 }
        Star 2 "Companion" { Position [0.0000474375 0 0] SpectralType "M0V" AbsMag 6 }
    )stc");
    REQUIRE(builder.load(stars, {}));
    universe.setStarCatalog(builder.finish());
    universe.setSolarSystemCatalog(std::make_unique<SolarSystemCatalog>());
    SolarSystemsBuilder planets(universe, geometry, textures, urls);
    std::istringstream bodies(R"ssc(
        "Receiver" "Primary" { Radius 1000 Color [1 1 1] FixedPosition [1 0 0] }
    )ssc");
    REQUIRE(planets.parseSsc(bodies, {}));
    planets.finish();
    auto* body = universe.findPath("Primary/Receiver", {}).body();
    REQUIRE(body != nullptr);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(0.35f);
    Eigen::Vector3d outward = Eigen::Vector3d::UnitX();
    observer.setPosition(body->getPosition(observer.getTime()).offsetKm(outward * 5000));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(outward, Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::RenderTarget target(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    options.showPlanetPoints = false;
    options.showPlanetshine = false;
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        std::array<int, 3> tinted{};
        for (auto scenario : { 0, 1, 2 })
        {
            CAPTURE(scenario);
            options.solarSystemDistance = scenario == 2 ? 0.00002f : 1.0f;
            options.tintSaturation = scenario == 1 ? 0.0f : 1.0f;
            REQUIRE(scene.render(observer, universe, textures, options, target, error));
            CHECK(scene.visibleBodyCount() == 1);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto center = (32 * 65 + 32) * 4;
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                int value = std::to_integer<int>(pixels[center + channel]);
                if (scenario == 0)
                    tinted[channel] = value;
                else if (scenario == 1)
                    CHECK(std::abs(value - std::to_integer<int>(pixels[center])) <= 1);
                else
                    CHECK(value == 0);
            }
        }
        CHECK(tinted[0] > 20);
        CHECK(tinted[0] > tinted[2] * 2);
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU legacy lighting preserves authored surface and texture values")
{
    PlanetFixture fixture;
    TextureFixture assets;
    auto* body = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    auto& surface = body->getSurface();
    surface.color = Color(0.5f, 0.5f, 0.5f);
    surface.baseTexture = assets.create(fixture.textures,
        { std::byte{ 128 }, std::byte{ 128 }, std::byte{ 128 }, std::byte{ 255 } });
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setPosition(body->getPosition(observer.getTime()).offsetKm(Eigen::Vector3d(0, 0, 4000)));
    observer.setOrientation(Eigen::Quaterniond::Identity());
    observer.setFOV(std::numbers::pi_v<float> / 4);
    std::string error;
    for (bool linearRendering : { true, false })
    {
        CAPTURE(linearRendering);
        auto context = gpu::Context::create({}, error);
        REQUIRE(context != nullptr);
        context->setLinearRendering(linearRendering);
        gpu::Scene scene(*context);
        gpu::Scene::Options options;
        options.showStars = false;
        options.showPlanetPoints = false;
        gpu::RenderTarget target(*context);
        for (auto samples : { 1u, 4u })
        for (bool textured : { false, true })
        {
            CAPTURE(samples);
            CAPTURE(textured);
            surface.appearanceFlags = Surface::Flags::Emissive;
            if (textured)
                surface.appearanceFlags |= Surface::Flags::ApplyBaseTexture;
            REQUIRE(target.resize(65, 65, samples, error, wgpu::TextureFormat::RGBA8Unorm));
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            for (int channel = 0; channel < 3; ++channel)
                CHECK(std::to_integer<int>(pixels[(32 * 65 + 32) * 4 + channel]) ==
                      doctest::Approx(linearRendering ? 55 : 128).epsilon(0.03));
        }
        CHECK(context->healthy());
        CHECK(context->takeErrors().empty());
    }
}

TEST_CASE("WebGPU planetshine lights the night side from an offscreen reflector")
{
    PlanetFixture fixture;
    fixture.universe.findPath("Fixture/Planet", {}).body()->setVisible(false);
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Receiver" "Fixture" { Radius 1000 Color [1 1 1] FixedPosition [1 0 0] }
        "Reflector" "Fixture" {
            Radius 2000 Color [1 0 0] GeomAlbedo 0.9
            FixedPosition [1.00002005376 0 0.00002005376]
        }
    )ssc");
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto* body = fixture.universe.findPath("Fixture/Receiver", {}).body();
    REQUIRE(body != nullptr);
    auto* reflector = fixture.universe.findPath("Fixture/Reflector", {}).body();
    REQUIRE(reflector != nullptr);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(0.2f);
    Eigen::Vector3d outward = Eigen::Vector3d::UnitX();
    observer.setPosition(body->getPosition(observer.getTime()).offsetKm(outward * 5000));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(outward, Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    options.showPlanetPoints = false;
    std::array<const Star*, 1> stars{ fixture.universe.findPath("Fixture", {}).star() };
    REQUIRE(stars[0] != nullptr);
    std::array<gpu::BodyPosition, 1> reflectors{
        gpu::BodyPosition{ reflector, reflector->getPosition(observer.getTime()) }
    };
    ColorTemperatureTable colors(ColorTableType::Enhanced);
    auto linear = gpu::bodyLighting(observer, *body, stars, reflectors, colors, 1, true, true, true);
    auto legacy = gpu::bodyLighting(observer, *body, stars, reflectors, colors, 1, true, true, false);
    REQUIRE(linear.count == 2);
    REQUIRE(legacy.count == 2);
    CHECK(legacy.lights[1].color[0] > linear.lights[1].color[0]);
    for (bool eligible : { true, false, true })
    {
        reflectors[0].illuminatesView = eligible;
        auto lighting = gpu::bodyLighting(observer, *body, stars, reflectors, colors, 1, true, true);
        CHECK(lighting.count == (eligible ? 2 : 1));
    }
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        for (auto planetshine : { false, true })
        {
            CAPTURE(planetshine);
            options.showPlanetshine = planetshine;
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            CHECK(scene.visibleBodyCount() == 1);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto center = (32 * 65 + 32) * 4;
            if (planetshine)
                CHECK(std::to_integer<int>(pixels[center]) > 4);
            else
                CHECK(pixels[center] == std::byte{ 0 });
            CHECK(pixels[center + 1] == std::byte{ 0 });
            CHECK(pixels[center + 2] == std::byte{ 0 });
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU physical atmospheres shade the surface and sky without GL state")
{
    PlanetFixture fixture;
    auto* body = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    auto atmosphere = std::make_unique<Atmosphere>();
    atmosphere->mieScaleHeight = 100;
    atmosphere->mieCoeff = 0.0001f;
    atmosphere->rayleighScaleHeight = 200;
    atmosphere->rayleighCoeff = Eigen::Vector3f(0.0001f, 0.0003f, 0.001f);
    GetBodyFeaturesManager()->setAtmosphere(body, std::move(atmosphere));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    auto position = body->getPosition(observer.getTime());
    Eigen::Vector3d light = (-position.offsetFromKm(UniversalCoord::Zero())).normalized();
    observer.setPosition(position.offsetKm(light * 6000));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(light, Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        for (auto separate : { false, true })
        {
            CAPTURE(separate);
            options.scattering.separateScaleHeights = separate;
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto center = (32 * 65 + 32) * 4;
            CHECK(std::to_integer<int>(pixels[center + 2]) > 5);
            auto sky = (32 * 65 + 49) * 4;
            CHECK(std::to_integer<int>(pixels[sky + 2]) > 5);
            CHECK(std::to_integer<int>(pixels[sky + 2]) > std::to_integer<int>(pixels[sky]));
            options.showAtmospheres = false;
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            REQUIRE(target.readPixels(pixels, error));
            CHECK(pixels[center + 2] == std::byte{ 0 });
            CHECK(pixels[sky + 2] == std::byte{ 0 });
            options.showAtmospheres = true;
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU background opaque geometry preserves analytic atmospheric clipping")
{
    PlanetFixture fixture;
    fixture.universe.findPath("Fixture/Planet", {}).body()->setVisible(false);
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Air" "Fixture" { Radius 1000 Color [0 0 0] FixedPosition [1 0 0] }
        "Background" "Fixture" { Radius 500 FixedPosition [1.0001 0 0] }
    )ssc");
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto* body = fixture.universe.findPath("Fixture/Air", {}).body();
    auto* background = fixture.universe.findPath("Fixture/Background", {}).body();
    REQUIRE(body != nullptr);
    REQUIRE(background != nullptr);
    auto atmosphere = std::make_unique<Atmosphere>();
    atmosphere->mieScaleHeight = 100;
    atmosphere->mieCoeff = 0.0001f;
    atmosphere->rayleighCoeff = Eigen::Vector3f(0.0001f, 0.0003f, 0.001f);
    GetBodyFeaturesManager()->setAtmosphere(body, std::move(atmosphere));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    observer.setPosition(body->getPosition(observer.getTime()).offsetKm(Eigen::Vector3d(-6000, 0, 0)));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(-Eigen::Vector3d::UnitX(),
                                                              Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    options.showPlanetshine = false;
    options.showPlanetPoints = false;
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        std::vector<std::byte> reference;
        for (bool visible : { false, true, false })
        {
            CAPTURE(visible);
            background->setVisible(visible);
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            CHECK(scene.visibleBodyCount() == (visible ? 2 : 1));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            if (reference.empty())
                reference = pixels;
            else
                CHECK(std::ranges::equal(pixels, reference));
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU thin atmospheres reconstruct sample rays without MSAA darkening")
{
    PlanetFixture fixture;
    auto* body = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    body->getSurface().color = Color::Black;
    auto atmosphere = std::make_unique<Atmosphere>();
    atmosphere->mieScaleHeight = 0.2f;
    atmosphere->mieCoeff = 0.001f;
    atmosphere->rayleighScaleHeight = 1.25f;
    atmosphere->rayleighCoeff = Eigen::Vector3f(0.02f, 0.04f, 0.08f);
    GetBodyFeaturesManager()->setAtmosphere(body, std::move(atmosphere));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    auto position = body->getPosition(observer.getTime());
    Eigen::Vector3d light = (-position.offsetFromKm(UniversalCoord::Zero())).normalized();
    observer.setPosition(position.offsetKm(light * 4000));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(light, Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    gpu::RenderTarget target(*context);
    std::uint64_t referenceBlue = 0;
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(129, 129, samples, error));
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        std::uint64_t blue = 0;
        for (int y = -35; y <= 35; ++y)
            for (int x = -35; x <= 35; ++x)
                if (int radiusSquared = x * x + y * y; radiusSquared >= 400 && radiusSquared <= 1225)
                    blue += std::to_integer<unsigned int>(pixels[((y + 64) * 129 + x + 64) * 4 + 2]);
        if (samples == 1)
        {
            REQUIRE(blue > 10000);
            referenceBlue = blue;
        }
        else
        {
            CHECK(blue > referenceBlue * 0.97);
            CHECK(blue < referenceBlue * 1.03);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU atmospheric magnitude adaptation preserves night and exterior star brightness")
{
    TextureFixture assets;
    celestia::engine::GeometryPaths geometry;
    celestia::engine::TexturePaths textures;
    Universe universe{ {}, std::make_unique<celestia::engine::UrlManager>() };
    auto& urls = *universe.getUrlManager();
    StarDatabaseBuilder stars(geometry, textures, urls);
    stars.setNameDatabase(std::make_unique<StarNameDatabase>());
    std::istringstream catalog(R"stc(
        Star 1 "Fixture" { Position [0 0 0] SpectralType "G2V" AbsMag 60 }
        Star 2 "DaySky" { Position [0 0 10] SpectralType "G2V" AbsMag 6 }
        Star 3 "NightSky" { Position [0 0 -10] SpectralType "G2V" AbsMag 6 }
    )stc");
    REQUIRE(stars.load(catalog, {}));
    universe.setStarCatalog(stars.finish());
    universe.setSolarSystemCatalog(std::make_unique<SolarSystemCatalog>());
    SolarSystemsBuilder planets(universe, geometry, textures, urls);
    std::istringstream ssc(R"ssc(
        "Air" "Fixture" { Radius 1000 Color [0 0 0] FixedPosition [0 1 0] }
    )ssc");
    REQUIRE(planets.parseSsc(ssc, {}));
    planets.finish();
    auto* body = universe.findPath("Fixture/Air", {}).body();
    REQUIRE(body != nullptr);
    auto atmosphere = std::make_unique<Atmosphere>();
    atmosphere->height = 200;
    atmosphere->mieScaleHeight = 50;
    GetBodyFeaturesManager()->setAtmosphere(body, std::move(atmosphere));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.stars.optimization = 0;
    gpu::RenderTarget target(*context);
    auto center = (32 * 65 + 32) * 4;
    for (auto samples : { 1u, 4u })
    {
        REQUIRE(target.resize(65, 65, samples, error));
        for (auto style : { StarStyle::PointStars, StarStyle::FuzzyPointStars,
                            StarStyle::ScaledDiscStars, StarStyle::PointSpreadFunction })
        {
            options.stars.style = style;
            for (auto height : { 100.0, 300.0, -100.0 })
            {
                CAPTURE(samples);
                CAPTURE(static_cast<int>(style));
                CAPTURE(height);
                observer.setPosition(body->getPosition(observer.getTime())
                    .offsetKm(Eigen::Vector3d(0, 0, std::copysign(1000 + std::abs(height), height))));
                observer.setOrientation(height > 0
                    ? Eigen::Quaterniond(Eigen::AngleAxisd(std::numbers::pi, Eigen::Vector3d::UnitY()))
                    : Eigen::Quaterniond::Identity());
                options.showAtmospheres = false;
                REQUIRE(scene.render(observer, universe, textures, options, target, error));
                std::vector<std::byte> pixels;
                REQUIRE(target.readPixels(pixels, error));
                int clear = std::to_integer<int>(pixels[center]);
                REQUIRE(clear > 0);
                options.showAtmospheres = true;
                REQUIRE(scene.render(observer, universe, textures, options, target, error));
                REQUIRE(target.readPixels(pixels, error));
                if (height == 100)
                    CHECK(pixels[center] == std::byte{});
                else
                    CHECK(std::abs(std::to_integer<int>(pixels[center]) - clear) <= 1);
            }
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU atmosphere ordering attenuates background clouds but not foreground PSF points")
{
    PlanetFixture fixture;
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Air" "Fixture" { Radius 1000 Color [0 0 0] FixedPosition [0.000008 0.00004 0] }
        "Clouds" "Fixture" { Radius 50 Color [0 0 0] Emissive true FixedPosition [0 0.00008 0] }
        "Point" "Fixture" { Radius 0.01 Color [1 1 1] FixedPosition [0 0.00001 0] }
    )ssc");
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto* air = fixture.universe.findPath("Fixture/Air", {}).body();
    auto* clouds = fixture.universe.findPath("Fixture/Clouds", {}).body();
    auto* point = fixture.universe.findPath("Fixture/Point", {}).body();
    REQUIRE(air != nullptr);
    REQUIRE(clouds != nullptr);
    REQUIRE(point != nullptr);
    auto* original = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(original != nullptr);
    original->setVisible(false);
    auto atmosphere = std::make_unique<Atmosphere>();
    atmosphere->mieScaleHeight = 100;
    atmosphere->absorptionCoeff = Eigen::Vector3f::Constant(0.02f);
    GetBodyFeaturesManager()->setAtmosphere(air, std::move(atmosphere));
    TextureFixture assets;
    auto cloudLayer = std::make_unique<Atmosphere>();
    cloudLayer->cloudHeight = 1000;
    cloudLayer->cloudTexture = assets.create(fixture.textures,
        { std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 }, std::byte{ 128 } });
    GetBodyFeaturesManager()->setAtmosphere(clouds, std::move(cloudLayer));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setPosition(UniversalCoord::Zero());
    observer.setOrientation(Eigen::Quaterniond::Identity());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    options.stars.optimization = 0;
    Eigen::Vector3d relative = point->getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
    Eigen::Vector3d sunRelative = point->getPosition(observer.getTime())
        .offsetFromKm(point->getSystem()->getStar()->getPosition(observer.getTime()));
    options.stars.exposure = 0.5f / point->getApparentIrradiance(
        point->getSystem()->getStar()->getLuminosity(), sunRelative, relative);
    gpu::RenderTarget target(*context);
    auto center = (32 * 65 + 32) * 4;
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        clouds->setVisible(true);
        point->setVisible(false);
        options.showPlanetPoints = false;
        options.showAtmospheres = false;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        int unobscuredCloud = std::to_integer<int>(pixels[center]);
        REQUIRE(unobscuredCloud > 100);
        options.showAtmospheres = true;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::to_integer<int>(pixels[center]) < unobscuredCloud / 2);
        clouds->setVisible(false);
        point->setVisible(true);
        options.showPlanetPoints = true;
        options.showAtmospheres = false;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        int foregroundPoint = std::to_integer<int>(pixels[center]);
        REQUIRE(foregroundPoint > 20);
        options.showAtmospheres = true;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::abs(std::to_integer<int>(pixels[center]) - foregroundPoint) <= 1);
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU shares legacy atmosphere horizon and interior sky geometry")
{
    PlanetFixture fixture;
    auto* body = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    auto atmosphere = std::make_unique<Atmosphere>();
    atmosphere->height = 200;
    atmosphere->lowerColor = atmosphere->upperColor = atmosphere->skyColor = Color(0.0f, 0.0f, 1.0f);
    GetBodyFeaturesManager()->setAtmosphere(body, std::move(atmosphere));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    auto position = body->getPosition(observer.getTime());
    Eigen::Vector3d light = (-position.offsetFromKm(UniversalCoord::Zero())).normalized();
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(129, 129, samples, error));
        observer.setPosition(position.offsetKm(light * 4000));
        observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(light, Eigen::Vector3d::UnitZ()));
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        std::size_t skyPixels = 0;
        for (std::size_t i = 0; i < pixels.size(); i += 4)
            skyPixels += std::to_integer<int>(pixels[i + 2]) > 5;
        CHECK(skyPixels > 100);
        options.showAtmospheres = false;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        std::size_t disabledSkyPixels = 0;
        for (std::size_t i = 0; i < pixels.size(); i += 4)
            disabledSkyPixels += pixels[i + 2] != std::byte{ 0 };
        CHECK(disabledSkyPixels == 0);
        options.showAtmospheres = true;
        observer.setPosition(position.offsetKm(light * 1100));
        observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(-light, Eigen::Vector3d::UnitZ()));
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::to_integer<int>(pixels[(64 * 129 + 64) * 4 + 2]) > 5);
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU cloud shells composite once and respect foreground depth")
{
    PlanetFixture fixture;
    TextureFixture images;
    auto* body = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    auto atmosphere = std::make_unique<Atmosphere>();
    atmosphere->cloudHeight = 100;
    atmosphere->cloudTexture = images.create(fixture.textures,
        { std::byte{ 0 }, std::byte{ 255 }, std::byte{ 0 }, std::byte{ 128 } });
    GetBodyFeaturesManager()->setAtmosphere(body, std::move(atmosphere));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    auto position = body->getPosition(observer.getTime());
    Eigen::Vector3d light = (-position.offsetFromKm(UniversalCoord::Zero())).normalized();
    observer.setPosition(position.offsetKm(light * 4000));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(light, Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    gpu::RenderTarget target(*context);
    auto center = (32 * 65 + 32) * 4;
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        options.showClouds = false;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::to_integer<int>(pixels[center]) > 250);
        CHECK(pixels[center + 1] == std::byte{ 0 });
        options.showClouds = true;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::abs(std::to_integer<int>(pixels[center]) - 127) <= 2);
        CHECK(std::abs(std::to_integer<int>(pixels[center + 1]) - 128) <= 2);
        CHECK(pixels[center + 2] == std::byte{ 0 });

        observer.setPosition(position.offsetKm(light * 1050));
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::to_integer<int>(pixels[center]) > 250);
        CHECK(pixels[center + 1] == std::byte{ 0 });
        observer.setPosition(position.offsetKm(light * 4000));
        auto* clouds = GetBodyFeaturesManager()->getAtmosphere(body);
        clouds->cloudShadowDepth = 1;
        options.showClouds = false;
        options.showCloudShadows = true;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::abs(std::to_integer<int>(pixels[center]) - 159) <= 2);
        options.showCloudShadows = false;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::to_integer<int>(pixels[center]) > 250);
        clouds->cloudShadowDepth = 0;
        options.showCloudShadows = true;
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU rings retain their aperture and split without a filtering seam")
{
    PlanetFixture fixture;
    TextureFixture images;
    auto* body = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    auto rings = std::make_unique<RingSystem>(1300, 2200);
    auto* ringSystem = rings.get();
    rings->color = Color(0.0f, 1.0f, 0.0f);
    rings->texture = images.create(fixture.textures,
        { std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 }, std::byte{ 128 } }, "rings.png");
    auto ordinaryTexture = rings->texture;
    auto virtualDirectory = images.directory / "textures/medres";
    images.tile(virtualDirectory / "tiles/level0/tx_0_0.png", { 255, 255, 255, 128 });
    images.tile(virtualDirectory / "tiles/level0/tx_1_0.png", { 255, 255, 255, 128 });
    {
        std::ofstream out(virtualDirectory / "rings.ctx");
        out << "VirtualTexture { ImageDirectory \"tiles\" BaseSplit 0 TileSize 64 TileType \"png\" }";
    }
    auto virtualTexture = fixture.textures.getHandle("rings.ctx", images.directory);
    GetBodyFeaturesManager()->setRings(body, std::move(rings));
    auto atmosphere = std::make_unique<Atmosphere>();
    atmosphere->cloudHeight = 100;
    atmosphere->cloudTexture = images.create(fixture.textures,
        { std::byte{ 0 }, std::byte{ 0 }, std::byte{ 0 }, std::byte{ 0 } });
    GetBodyFeaturesManager()->setAtmosphere(body, std::move(atmosphere));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 3.0f);
    auto position = body->getPosition(observer.getTime());
    Eigen::Vector3d direction = body->getOrientation(observer.getTime()).conjugate() *
        Eigen::Vector3d(0, 1, 1).normalized();
    observer.setPosition(position.offsetKm(direction * 5000));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(direction, Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(129, 129, samples, error));
        options.showClouds = false;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        std::vector<std::byte> original;
        REQUIRE(target.readPixels(original, error));
        std::size_t greenPixels = 0;
        for (std::size_t i = 0; i < original.size(); i += 4)
            greenPixels += std::to_integer<int>(original[i + 1]) > 20;
        CHECK(greenPixels > 500);
        CHECK(original[(64 * 129 + 64) * 4 + 1] == std::byte{ 0 });
        options.showClouds = true;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        std::vector<std::byte> split;
        REQUIRE(target.readPixels(split, error));
        REQUIRE(split.size() == original.size());
        int maxDifference = 0;
        for (std::size_t i = 0; i < split.size(); ++i)
            maxDifference = std::max(maxDifference,
                std::abs(std::to_integer<int>(split[i]) - std::to_integer<int>(original[i])));
        CHECK(maxDifference <= 1);
        options.showRings = false;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(split, error));
        for (std::size_t i = 1; i < split.size(); i += 4)
            CHECK(split[i] == std::byte{ 0 });
        options.showRings = true;
        ringSystem->texture = virtualTexture;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do
        {
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            REQUIRE(target.readPixels(split, error));
            maxDifference = 0;
            for (std::size_t i = 0; i < split.size(); ++i)
                maxDifference = std::max(maxDifference,
                    std::abs(std::to_integer<int>(split[i]) - std::to_integer<int>(original[i])));
            if (maxDifference > 1)
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } while (maxDifference > 1 && std::chrono::steady_clock::now() < deadline);
        CHECK(maxDifference <= 1);
        ringSystem->texture = ordinaryTexture;
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU model material groups share geometry and preserve alpha compositing")
{
    cmod::Mesh mesh;
    REQUIRE(mesh.setVertexDescription(cmod::VertexDescription({
        { cmod::VertexAttributeSemantic::Position, cmod::VertexAttributeFormat::Float3, 0 },
    })));
    const std::array<float, 36> positions{
        -1, -1, 0.5f, 1, -1, 0.5f, 1, 1, 0.5f, -1, 1, 0.5f,
        -1, -1, -0.5f, 0, -1, -0.5f, -1, 1, -0.5f, 0, 1, -0.5f,
        0, -1, 0, 1, -1, 0, 1, 1, 0, 0, 1, 0,
    };
    std::vector<cmod::VWord> words;
    for (auto value : positions)
        words.push_back(std::bit_cast<cmod::VWord>(value));
    mesh.setVertices(12, std::move(words));
    mesh.addGroup(cmod::PrimitiveGroupType::TriStrip, 0, { 4, 5, 6, 7 });
    mesh.addGroup(cmod::PrimitiveGroupType::TriList, 2, { 0, 1, 2, 0, 2, 3 });
    mesh.addGroup(cmod::PrimitiveGroupType::TriFan, 1, { 8, 9, 10, 11 });
    cmod::Model source;
    cmod::Material material;
    material.diffuse = cmod::Color(1, 0, 0);
    material.opacity = 0.5f;
    source.addMaterial(material);
    material.diffuse = cmod::Color(0, 1, 0);
    material.opacity = 1.0f;
    source.addMaterial(material);
    material.diffuse = cmod::Color(0, 0, 1);
    source.addMaterial(material);
    source.addMesh(std::move(mesh));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    auto model = gpu::Model::create(*context, source, error);
    REQUIRE(model != nullptr);
    celestia::engine::TexturePaths paths;
    gpu::TextureCache cache(*context);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        gpu::LitMeshPipeline::Parameters parameters;
        REQUIRE(model->draw(pass, target, cache, paths, parameters, false, error));
        REQUIRE(model->draw(pass, target, cache, paths, parameters, true, error));
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        auto left = (32 * 65 + 16) * 4;
        auto right = (32 * 65 + 48) * 4;
        CHECK(std::abs(std::to_integer<int>(pixels[left]) - 128) <= 1);
        CHECK(pixels[left + 1] == std::byte{ 0 });
        CHECK(std::abs(std::to_integer<int>(pixels[left + 2]) - 128) <= 1);
        CHECK(pixels[right] == std::byte{ 0 });
        CHECK(pixels[right + 1] == std::byte{ 255 });
        CHECK(pixels[right + 2] == std::byte{ 0 });
        cmod::Material overrideMaterial;
        overrideMaterial.diffuse = cmod::Color(0.5f, 0.25f, 0.125f);
        encoder = context->device().CreateCommandEncoder();
        pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        REQUIRE(model->draw(pass, target, cache, paths, parameters, false, error, nullptr, &overrideMaterial));
        REQUIRE(model->draw(pass, target, cache, paths, parameters, true, error, nullptr, &overrideMaterial));
        pass.End();
        commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        REQUIRE(target.readPixels(pixels, error));
        for (auto pixel : { left, right })
        {
            CHECK(std::abs(std::to_integer<int>(pixels[pixel]) - 128) <= 1);
            CHECK(std::abs(std::to_integer<int>(pixels[pixel + 1]) - 64) <= 1);
            CHECK(std::abs(std::to_integer<int>(pixels[pixel + 2]) - 32) <= 1);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU model diffuse alpha masks specular reflection rather than opacity")
{
    TextureFixture assets;
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = image.height = 1;
    image.format = PNG_FORMAT_RGBA;
    const std::array<unsigned char, 4> texel{ 0, 0, 0, 64 };
    auto path = assets.directory / "textures/medres/specular.png";
    REQUIRE(png_image_write_to_file(&image, path.string().c_str(), 0, texel.data(), 0, nullptr));
    celestia::engine::TexturePaths paths;
    auto handle = paths.getHandle("specular.png", assets.directory);
    cmod::Mesh mesh;
    REQUIRE(mesh.setVertexDescription(cmod::VertexDescription({
        { cmod::VertexAttributeSemantic::Position, cmod::VertexAttributeFormat::Float3, 0 },
        { cmod::VertexAttributeSemantic::Normal, cmod::VertexAttributeFormat::Float3, 3 },
        { cmod::VertexAttributeSemantic::Texture0, cmod::VertexAttributeFormat::Float2, 6 },
    })));
    std::vector<cmod::VWord> words;
    for (auto position : { std::array<float, 3>{ -1, -1, 0 }, std::array<float, 3>{ 1, -1, 0 },
                           std::array<float, 3>{ 1, 1, 0 }, std::array<float, 3>{ -1, 1, 0 } })
    {
        for (auto value : position)
            words.push_back(std::bit_cast<cmod::VWord>(value));
        for (float value : { 0, 0, 1, 0, 0 })
            words.push_back(std::bit_cast<cmod::VWord>(value));
    }
    mesh.setVertices(4, std::move(words));
    mesh.addGroup(cmod::PrimitiveGroupType::TriList, 0, { 0, 1, 2, 0, 2, 3 });
    cmod::Model source;
    cmod::Material material;
    material.diffuse = cmod::Color(0, 0, 0);
    material.specular = cmod::Color(1, 1, 1);
    material.specularPower = 0;
    material.setMap(cmod::TextureSemantic::DiffuseMap, handle);
    source.addMaterial(material);
    source.addMesh(std::move(mesh));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    auto model = gpu::Model::create(*context, source, error);
    REQUIRE(model != nullptr);
    gpu::TextureCache cache(*context);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(33, 33, samples, error));
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 1, 0, 1 });
        REQUIRE(model->draw(pass, target, cache, paths, {}, true, error));
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        for (unsigned int channel = 0; channel < 3; ++channel)
            CHECK(std::abs(std::to_integer<int>(pixels[(16 * 33 + 16) * 4 + channel]) - 64) <= 1);
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU models cull back faces and accept authored zero normals")
{
    cmod::Model source;
    for (unsigned int i = 0; i < 3; ++i)
    {
        cmod::Material material;
        material.diffuse = i == 0 ? cmod::Color(0, 1, 0) :
                           i == 1 ? cmod::Color(1, 0, 0) : cmod::Color(1, 1, 0);
        source.addMaterial(material);
        cmod::Mesh mesh;
        REQUIRE(mesh.setVertexDescription(cmod::VertexDescription({
            { cmod::VertexAttributeSemantic::Position, cmod::VertexAttributeFormat::Float3, 0 },
            { cmod::VertexAttributeSemantic::Normal, cmod::VertexAttributeFormat::Float3, 3 },
        })));
        float left = i == 2 ? 0 : -1;
        float right = i == 2 ? 1 : 0;
        std::vector<cmod::VWord> words;
        for (auto position : { std::array<float, 3>{ left, -1, 0 }, std::array<float, 3>{ right, -1, 0 },
                               std::array<float, 3>{ right, 1, 0 }, std::array<float, 3>{ left, 1, 0 } })
        {
            for (float value : position)
                words.push_back(std::bit_cast<cmod::VWord>(value));
            for (float value : { 0.0f, 0.0f, i == 2 ? 0.0f : i == 1 ? -1.0f : 1.0f })
                words.push_back(std::bit_cast<cmod::VWord>(value));
        }
        mesh.setVertices(4, std::move(words));
        mesh.addGroup(cmod::PrimitiveGroupType::TriList, i,
                      i == 1 ? std::vector<cmod::Index32>{ 0, 2, 1, 0, 3, 2 } :
                               std::vector<cmod::Index32>{ 0, 1, 2, 0, 2, 3 });
        source.addMesh(std::move(mesh));
    }
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    auto model = gpu::Model::create(*context, source, error);
    REQUIRE(model != nullptr);
    celestia::engine::TexturePaths paths;
    gpu::TextureCache cache(*context);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(33, 33, samples, error));
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        gpu::LitMeshPipeline::Parameters parameters;
        parameters.ambientLight = 0.25f;
        parameters.lightColor = { 0.5f, 0.5f, 0.5f };
        REQUIRE(model->draw(pass, target, cache, paths, parameters, false, error));
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        auto left = (16 * 33 + 8) * 4;
        auto right = (16 * 33 + 24) * 4;
        CHECK(pixels[left] == std::byte{ 0 });
        CHECK(std::abs(std::to_integer<int>(pixels[left + 1]) - 191) <= 1);
        CHECK(std::abs(std::to_integer<int>(pixels[right]) - 64) <= 1);
        CHECK(std::abs(std::to_integer<int>(pixels[right + 1]) - 64) <= 1);
        CHECK(pixels[right + 2] == std::byte{ 0 });
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU mixed model primitives retain line topology and point sizing")
{
    cmod::Model source;
    for (auto color : { cmod::Color(1, 0, 0), cmod::Color(0, 1, 0), cmod::Color(0, 0, 1) })
    {
        cmod::Material material;
        material.diffuse = color;
        source.addMaterial(material);
    }
    cmod::Mesh mesh;
    REQUIRE(mesh.setVertexDescription(cmod::VertexDescription({
        { cmod::VertexAttributeSemantic::Position, cmod::VertexAttributeFormat::Float3, 0 },
    })));
    const std::array<float, 18> positions{
        -0.9f, 0.5f, 0, -0.1f, 0.5f, 0,
        -0.9f, -0.7f, 0, -0.5f, -0.3f, 0, -0.1f, -0.7f, 0,
        0.5f, 0.5f, 0,
    };
    std::vector<cmod::VWord> words;
    for (float value : positions)
        words.push_back(std::bit_cast<cmod::VWord>(value));
    mesh.setVertices(6, std::move(words));
    mesh.addGroup(cmod::PrimitiveGroupType::LineList, 0, { 0, 1 });
    mesh.addGroup(cmod::PrimitiveGroupType::LineStrip, 0, { 2, 3, 4 });
    mesh.addGroup(cmod::PrimitiveGroupType::PointList, 1, { 5 });
    source.addMesh(std::move(mesh));
    cmod::Mesh sprites;
    REQUIRE(sprites.setVertexDescription(cmod::VertexDescription({
        { cmod::VertexAttributeSemantic::Position, cmod::VertexAttributeFormat::Float3, 0 },
        { cmod::VertexAttributeSemantic::PointSize, cmod::VertexAttributeFormat::Float1, 3 },
    })));
    sprites.setVertices(1, {
        std::bit_cast<cmod::VWord>(0.5f), std::bit_cast<cmod::VWord>(-0.5f),
        std::bit_cast<cmod::VWord>(0.0f), std::bit_cast<cmod::VWord>(0.5f),
    });
    sprites.addGroup(cmod::PrimitiveGroupType::SpriteList, 2, { 0 });
    source.addMesh(std::move(sprites));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    auto model = gpu::Model::create(*context, source, error);
    REQUIRE(model != nullptr);
    celestia::engine::TexturePaths paths;
    gpu::TextureCache cache(*context);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        for (float dpiScale : { 2.0f, 4.0f })
        {
            CAPTURE(dpiScale);
            gpu::LitMeshPipeline::Parameters parameters;
            parameters.viewFromModel[14] = -2;
            parameters.raster[2] = dpiScale;
            parameters.raster[3] = 64;
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            REQUIRE(model->draw(pass, target, cache, paths, parameters, false, error));
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            std::array<unsigned int, 3> counts{};
            for (std::size_t pixel = 0; pixel < pixels.size(); pixel += 4)
                for (std::size_t channel = 0; channel < counts.size(); ++channel)
                    counts[channel] += std::to_integer<int>(pixels[pixel + channel]) > (channel == 0 ? 50 : 200);
            CHECK(counts[0] > 35);
            CHECK(counts[1] >= (dpiScale == 2 ? 1u : 9u));
            CHECK(counts[1] <= (dpiScale == 2 ? 4u : 16u));
            CHECK(counts[2] >= 190);
            CHECK(counts[2] <= 240);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU normal-free model lighting distinguishes diffuse particles and vertex colors")
{
    cmod::Model source;
    cmod::Material material;
    material.diffuse = cmod::Color(0.5f, 0, 0);
    source.addMaterial(material);
    for (bool colored : { false, true })
    {
        cmod::Mesh mesh;
        auto description = colored ? cmod::VertexDescription({
            { cmod::VertexAttributeSemantic::Position, cmod::VertexAttributeFormat::Float3, 0 },
            { cmod::VertexAttributeSemantic::Color0, cmod::VertexAttributeFormat::Float4, 3 },
        }) : cmod::VertexDescription({
            { cmod::VertexAttributeSemantic::Position, cmod::VertexAttributeFormat::Float3, 0 },
        });
        REQUIRE(mesh.setVertexDescription(std::move(description)));
        float left = colored ? 0 : -1;
        float right = colored ? 1 : 0;
        std::vector<cmod::VWord> words;
        for (auto position : { std::array<float, 3>{ left, -1, 0 }, std::array<float, 3>{ right, -1, 0 },
                               std::array<float, 3>{ right, 1, 0 }, std::array<float, 3>{ left, 1, 0 } })
        {
            for (float value : position)
                words.push_back(std::bit_cast<cmod::VWord>(value));
            if (colored)
                for (float value : { 0.25f, 0.5f, 0.75f, 1.0f })
                    words.push_back(std::bit_cast<cmod::VWord>(value));
        }
        mesh.setVertices(4, std::move(words));
        mesh.addGroup(cmod::PrimitiveGroupType::TriList, 0, { 0, 1, 2, 0, 2, 3 });
        source.addMesh(std::move(mesh));
    }
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    auto model = gpu::Model::create(*context, source, error);
    REQUIRE(model != nullptr);
    celestia::engine::TexturePaths paths;
    gpu::TextureCache cache(*context);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(33, 33, samples, error));
        for (float intensity : { 0.0f, 0.5f })
        {
            CAPTURE(intensity);
            gpu::LitMeshPipeline::Parameters parameters;
            parameters.lightDirection = { 0, 0, -1 };
            parameters.lightColor = { intensity, intensity, intensity };
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
            REQUIRE(model->draw(pass, target, cache, paths, parameters, false, error));
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto left = (16 * 33 + 8) * 4;
            auto right = (16 * 33 + 24) * 4;
            CHECK(std::abs(std::to_integer<int>(pixels[left]) -
                           255 * Color::linearizeScalar(0.5f) * intensity) < 1);
            CHECK(pixels[left + 1] == std::byte{ 0 });
            CHECK(std::abs(std::to_integer<int>(pixels[right]) - 64) <= 1);
            CHECK(std::abs(std::to_integer<int>(pixels[right + 1]) - 128) <= 1);
            CHECK(std::abs(std::to_integer<int>(pixels[right + 2]) - 191) <= 1);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU model UV variants select texture coordinates without extra components")
{
    TextureFixture assets;
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = image.height = 2;
    image.format = PNG_FORMAT_RGBA;
    const std::array<unsigned char, 16> texels{
        0, 255, 0, 255, 255, 0, 0, 255,
        255, 255, 0, 255, 0, 0, 255, 255,
    };
    auto path = assets.directory / "textures/medres/uv.png";
    REQUIRE(png_image_write_to_file(&image, path.string().c_str(), 0, texels.data(), 0, nullptr));
    celestia::engine::TexturePaths paths;
    auto handle = paths.getHandle("uv.png", assets.directory);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::TextureCache cache(*context);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(17, 17, 1, error));
    for (auto format : { cmod::VertexAttributeFormat::Float1, cmod::VertexAttributeFormat::Float2,
                         cmod::VertexAttributeFormat::Float3, cmod::VertexAttributeFormat::Float4 })
    {
        CAPTURE(format);
        cmod::Mesh mesh;
        REQUIRE(mesh.setVertexDescription(cmod::VertexDescription({
            { cmod::VertexAttributeSemantic::Position, cmod::VertexAttributeFormat::Float3, 0 },
            { cmod::VertexAttributeSemantic::Texture0, format, 3 },
        })));
        std::vector<cmod::VWord> words;
        for (auto position : { std::array<float, 3>{ -1, -1, 0 }, std::array<float, 3>{ 1, -1, 0 },
                               std::array<float, 3>{ 0, 1, 0 } })
        {
            for (auto value : position)
                words.push_back(std::bit_cast<cmod::VWord>(value));
            for (unsigned int component = 0; component < cmod::VertexAttribute::getFormatSizeWords(format); ++component)
                words.push_back(std::bit_cast<cmod::VWord>(component < 2 ? 0.75f : 100.0f));
        }
        mesh.setVertices(3, std::move(words));
        mesh.addGroup(cmod::PrimitiveGroupType::TriList, 0, { 0, 1, 2 });
        cmod::Model source;
        cmod::Material material;
        material.diffuse = cmod::Color(1, 1, 1);
        material.setMap(cmod::TextureSemantic::DiffuseMap, handle);
        source.addMaterial(material);
        source.addMesh(std::move(mesh));
        auto model = gpu::Model::create(*context, source, error);
        REQUIRE(model != nullptr);
        auto encoder = context->device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, { 0, 0, 0, 1 });
        REQUIRE(model->draw(pass, target, cache, paths, {}, false, error));
        pass.End();
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        auto center = (8 * 17 + 8) * 4;
        bool oneComponent = format == cmod::VertexAttributeFormat::Float1;
        CHECK(std::abs(std::to_integer<int>(pixels[center]) - (oneComponent ? 128 : 0)) <= 1);
        CHECK(std::abs(std::to_integer<int>(pixels[center + 2]) - (oneComponent ? 128 : 255)) <= 1);
        CHECK(std::to_integer<int>(pixels[center + 1]) < 3);
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU orbit scenes preserve visibility selection time fading and foreground depth partitions")
{
    PlanetFixture fixture;
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Occluder" "Fixture" {
            Radius 15000000 Color [0 0 1] Emissive true FixedPosition [0.25 0 2]
        }
    )ssc");
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto* body = fixture.universe.findPath("Fixture/Planet", {}).body();
    auto* occluder = fixture.universe.findPath("Fixture/Occluder", {}).body();
    REQUIRE(body != nullptr);
    REQUIRE(occluder != nullptr);
    occluder->setOrbitVisibility(Body::NeverVisible);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setTime(2451545.0);
    observer.setPosition(UniversalCoord::Zero().offsetKm(Eigen::Vector3d(0, 4e8, 0)));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(Eigen::Vector3d::UnitY(), Eigen::Vector3d::UnitZ()));
    observer.setFOV(std::numbers::pi_v<float> / 2);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = options.showBodies = options.showPlanetPoints = false;
    options.orbits.colors.PlanetOrbit = Color(1.0f, 0.0f, 0.0f);
    options.orbits.colors.SelectionOrbit = Color(0.0f, 1.0f, 0.0f);
    options.orbits.width = 3;
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(321, 321, samples, error));
        std::vector<std::byte> reference;
        std::uint64_t normalRed = 0;
        for (auto scenario : { 0, 1, 2, 3, 4, 5, 6 })
        {
            CAPTURE(scenario);
            options.orbits.enabled = scenario != 0;
            options.orbits.mask = scenario == 2 || scenario == 3 ? BodyClassification::EmptyMask : BodyClassification::Planet;
            options.orbits.selection = scenario == 3 ? Selection(body) : Selection{};
            options.orbits.plot.fading = scenario == 4;
            options.orbits.plot.linearFadeFraction = 1;
            options.showBodies = scenario == 5;
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            CAPTURE(scene.visibleOrbitCount());
            CHECK(scene.visibleOrbitCount() == (scenario == 0 || scenario == 2 ? 0 : 1));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            std::size_t redPixels = 0, greenPixels = 0;
            std::uint64_t red = 0;
            for (std::size_t i = 0; i < pixels.size(); i += 4)
            {
                redPixels += std::to_integer<int>(pixels[i]) > 50;
                greenPixels += std::to_integer<int>(pixels[i + 1]) > 50;
                red += std::to_integer<int>(pixels[i]);
            }
            if (scenario == 0 || scenario == 2)
                CHECK(redPixels + greenPixels == 0);
            else if (scenario == 3)
            {
                CHECK(greenPixels > 200);
                CHECK(redPixels == 0);
            }
            else
                CHECK(redPixels > 200);
            if (scenario == 1)
            {
                reference = pixels;
                normalRed = red;
            }
            else if (scenario == 4)
                CHECK(red < normalRed * 0.8);
            else if (scenario == 5)
            {
                std::size_t occluded = 0;
                for (std::size_t i = 0; i < pixels.size(); i += 4)
                    occluded += std::to_integer<int>(reference[i]) > 150 && pixels[i] == std::byte{ 0 } &&
                                std::to_integer<int>(pixels[i + 2]) > 150;
                CHECK(occluded > 10);
            }
            else if (scenario == 6)
                CHECK(pixels == reference);
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU scene partitions preserve occlusion across planetary distance scales")
{
    PlanetFixture fixture;
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Near" "Fixture" {
            Radius 1000 Color [1 0 0] FixedPosition [0 0.0001 0]
        }
        "Far" "Fixture" {
            Radius 20000000 Color [0 1 0] FixedPosition [0 1 0]
        }
    )ssc");
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto* near = fixture.universe.findPath("Fixture/Near", {}).body();
    REQUIRE(near != nullptr);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setPosition(UniversalCoord::Zero());
    observer.setOrientation(Eigen::Quaterniond::Identity());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    options.showPlanetPoints = false;
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        near->setVisible(true);
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        CHECK(scene.visibleBodyCount() == 2);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        auto center = (32 * 65 + 32) * 4;
        CHECK(std::to_integer<int>(pixels[center]) > 250);
        CHECK(pixels[center + 1] == std::byte{ 0 });
        auto outer = (32 * 65 + 40) * 4;
        CHECK(pixels[outer] == std::byte{ 0 });
        CHECK(std::to_integer<int>(pixels[outer + 1]) > 100);
        near->setVisible(false);
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        CHECK(scene.visibleBodyCount() == 1);
        REQUIRE(target.readPixels(pixels, error));
        CHECK(pixels[center] == std::byte{ 0 });
        CHECK(std::to_integer<int>(pixels[center + 1]) > 250);
    }
    observer.setOrientation(Eigen::Quaterniond(
        Eigen::AngleAxisd(std::numbers::pi, Eigen::Vector3d::UnitY())));
    REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
    CHECK(scene.visibleBodyCount() == 0);
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU unresolved planetary PSF points retain color and partitioned occlusion")
{
    PlanetFixture fixture;
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::istringstream input(R"ssc(
        "Point" "Fixture" {
            Radius 100000 Color [1 0 0] FixedPosition [0 1 0]
        }
        "Foreground" "Fixture" {
            Radius 3000 Color [0 1 0] FixedPosition [0 0.0001 0]
        }
    )ssc");
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto* body = fixture.universe.findPath("Fixture/Point", {}).body();
    auto* foreground = fixture.universe.findPath("Fixture/Foreground", {}).body();
    auto* planet = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    REQUIRE(foreground != nullptr);
    REQUIRE(planet != nullptr);
    planet->setVisible(false);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setPosition(UniversalCoord::Zero());
    observer.setOrientation(Eigen::Quaterniond::Identity());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showStars = false;
    options.stars.optimization = 0;
    Eigen::Vector3d relative = body->getPosition(observer.getTime()).offsetFromKm(observer.getPosition());
    Eigen::Vector3d sunRelative = body->getPosition(observer.getTime())
        .offsetFromKm(body->getSystem()->getStar()->getPosition(observer.getTime()));
    options.stars.exposure = 0.5f / body->getApparentIrradiance(
        body->getSystem()->getStar()->getLuminosity(), sunRelative, relative);
    gpu::RenderTarget target(*context);
    auto center = (32 * 65 + 32) * 4;
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error));
        foreground->setVisible(false);
        options.showPlanetPoints = true;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        CHECK(scene.visibleBodyCount() == 1);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        CHECK(std::to_integer<int>(pixels[center]) > 20);
        CHECK(std::to_integer<int>(pixels[center]) > 2 * std::to_integer<int>(pixels[center + 1]));
        CHECK(std::to_integer<int>(pixels[center + 1]) > 0);
        CHECK(pixels[center + 2] == pixels[center + 1]);
        CHECK(pixels[center + 8] == std::byte{ 0 });
        options.showPlanetPoints = false;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(pixels[center] == std::byte{ 0 });
        CHECK(scene.visibleBodyCount() == 0);
        options.showPlanetPoints = true;
        foreground->setVisible(true);
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(scene.visibleBodyCount() == 2);
        CHECK(pixels[center] == std::byte{ 0 });
        CHECK(std::to_integer<int>(pixels[center + 1]) > 200);
        foreground->setVisible(false);
        body->getSurface().color = Color(0.0f, 0.0f, 0.0f);
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        REQUIRE(target.readPixels(pixels, error));
        CHECK(pixels[center] == std::byte{ 0 });
        body->getSurface().color = Color(1.0f, 0.0f, 0.0f);
    }
    float reflected = body->getApparentIrradiance(
        body->getSystem()->getStar()->getLuminosity(), sunRelative, relative);
    options.stars.faintestMagnitude = celestia::astro::irradianceToMag(reflected) + 6;
    options.stars.saturationMagnitude = options.stars.faintestMagnitude - 10;
    for (auto style : { StarStyle::PointStars, StarStyle::FuzzyPointStars, StarStyle::ScaledDiscStars })
    {
        CAPTURE(static_cast<int>(style));
        options.stars.style = style;
        for (auto samples : { 1u, 4u })
        {
            REQUIRE(target.resize(65, 65, samples, error));
            foreground->setVisible(false);
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            CHECK(std::to_integer<int>(pixels[center]) > 2);
            CHECK(pixels[center + 1] == std::byte{});
            foreground->setVisible(true);
            REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
            REQUIRE(target.readPixels(pixels, error));
            CHECK(pixels[center] == std::byte{});
            CHECK(std::to_integer<int>(pixels[center + 1]) > 200);
        }
    }
    foreground->setVisible(false);
    options.showPlanetPoints = false;
    body->getSurface().appearanceFlags |= Surface::Flags::Emissive;
    float pixelSize = 2 * std::tan(observer.getFOV() * 0.5f) / 65;
    for (auto samples : { 1u, 4u })
    {
        REQUIRE(target.resize(65, 65, samples, error));
        for (auto discSize : { 4.0f, 12.0f })
        {
            double distance = body->getRadius() * (1 + 1 / (discSize * pixelSize));
            observer.setPosition(body->getPosition(observer.getTime())
                .offsetKm(Eigen::Vector3d(0, 0, distance)));
            for (auto style : { StarStyle::PointStars, StarStyle::ScaledDiscStars })
            {
                CAPTURE(discSize);
                CAPTURE(static_cast<int>(style));
                options.stars.style = style;
                REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
                std::vector<std::byte> pixels;
                REQUIRE(target.readPixels(pixels, error));
                if (style == StarStyle::ScaledDiscStars && discSize < MaxScaledDiscStarSize)
                    CHECK(pixels[center] == std::byte{});
                else
                    CHECK(std::to_integer<int>(pixels[center]) > 200);
            }
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU nearby stellar discs retain limb darkening and planetary occultation")
{
    PlanetFixture fixture;
    auto* star = fixture.universe.findPath("Fixture", {}).star();
    REQUIRE(star != nullptr);
    auto radius = star->getRadius();
    SolarSystemsBuilder planets(fixture.universe, fixture.geometry, fixture.textures,
                                *fixture.universe.getUrlManager());
    std::ostringstream ssc;
    ssc << "\"Transit\" \"Fixture\" { Radius " << radius * 0.2
        << " Color [0 1 0] FixedPosition [0 "
        << -celestia::astro::kilometersToAU(radius * 2) << " 0] }";
    std::istringstream input(ssc.str());
    REQUIRE(planets.parseSsc(input, {}));
    planets.finish();
    auto* transit = fixture.universe.findPath("Fixture/Transit", {}).body();
    auto* planet = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(transit != nullptr);
    REQUIRE(planet != nullptr);
    planet->setVisible(false);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setPosition(star->getPosition(observer.getTime()).offsetKm(Eigen::Vector3d(0, 0, radius * 4)));
    observer.setOrientation(Eigen::Quaterniond::Identity());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    options.showBodies = false;
    options.stars.optimization = 0;
    gpu::RenderTarget target(*context);
    gpu::RenderTarget display(*context);
    gpu::TextureBlitter blitter(*context);
    REQUIRE(blitter.initialize(display.format(), error));
    gpu::DisplayMapping mapping{ gpu::DisplayMapping::Curve::Exponential, 0.5f };
    auto readDisplay = [&](std::vector<std::byte>& pixels)
    {
        auto encoder = context->device().CreateCommandEncoder();
        REQUIRE(blitter.encode(encoder, target.colorView(), display.colorView(), mapping, error));
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        REQUIRE(display.readPixels(pixels, error));
    };
    auto center = (32 * 65 + 32) * 4;
    auto limb = (32 * 65 + 50) * 4;
    auto outside = (32 * 65 + 56) * 4;
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(65, 65, samples, error, wgpu::TextureFormat::RGBA16Float));
        REQUIRE(display.resize(65, 65, 1, error));
        options.showBodies = false;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        CHECK(scene.visibleStarCount() == 1);
        std::vector<std::byte> pixels;
        readDisplay(pixels);
        CHECK(std::to_integer<int>(pixels[center]) > 50);
        CHECK(std::to_integer<int>(pixels[center]) < 110);
        CHECK(std::to_integer<int>(pixels[limb]) < std::to_integer<int>(pixels[center]) - 10);
        CHECK(std::to_integer<int>(pixels[limb + 2]) < std::to_integer<int>(pixels[center + 2]) - 10);
        CHECK(pixels[outside] == std::byte{ 0 });
        auto limbBeforeTransit = pixels[limb];
        options.showBodies = true;
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        readDisplay(pixels);
        CHECK(pixels[center] == std::byte{ 0 });
        CHECK(pixels[center + 1] == std::byte{ 0 });
        CHECK(pixels[limb] == limbBeforeTransit);
    }
    observer.setPosition(star->getPosition(observer.getTime()).offsetKm(Eigen::Vector3d(0, 0, radius * 1000)));
    options.showBodies = false;
    options.stars.exposure = 0.5f / star->getApparentIrradiance(
        celestia::astro::kilometersToLightYears(radius * 1000));
    REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
    CHECK(scene.visibleStarCount() == 1);
    std::vector<std::byte> pixels;
    readDisplay(pixels);
    CHECK(std::to_integer<int>(pixels[center]) > 10);
    CHECK(std::to_integer<int>(pixels[center]) < 100);
    CHECK(pixels[limb] == std::byte{ 0 });
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU catalog honors basic fuzzy scaled and PSF star styles and color tables")
{
    TextureFixture fixture;
    celestia::engine::GeometryPaths geometry;
    celestia::engine::TexturePaths textures;
    celestia::engine::UrlManager urls;
    auto makeCatalog = [&](float absoluteMagnitude)
    {
        StarDatabaseBuilder builder(geometry, textures, urls);
        builder.setNameDatabase(std::make_unique<StarNameDatabase>());
        std::ostringstream source;
        source << "Star 1 \"Style\" { Position [0 0 -10] SpectralType \"M3V\" AbsMag " << absoluteMagnitude << " }";
        std::istringstream input(source.str());
        REQUIRE(builder.load(input, {}));
        return builder.finish();
    };
    auto faint = makeCatalog(8);
    auto bright = makeCatalog(0);
    REQUIRE(faint != nullptr);
    REQUIRE(bright != nullptr);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setPosition(UniversalCoord::Zero());
    observer.setOrientation(Eigen::Quaterniond::Identity());
    observer.setFOV(std::numbers::pi_v<float> / 4);
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    gpu::CatalogStars stars(*context);
    gpu::CatalogStars::Options options;
    gpu::RenderTarget target(*context);
    auto render = [&](const StarDatabase& catalog)
    {
        REQUIRE(stars.render(observer, catalog, options, target, error));
        CHECK(stars.visibleStarCount() == 1);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        return pixels;
    };
    auto at = [](const std::vector<std::byte>& pixels, int x, int channel)
    {
        return std::to_integer<int>(pixels[(32*129+x)*4+channel]);
    };
    for (auto samples : { 1u, 4u })
    {
        CAPTURE(samples);
        REQUIRE(target.resize(129, 65, samples, error));
        std::array<std::vector<std::byte>, 4> frames;
        for (auto style : { StarStyle::PointStars, StarStyle::FuzzyPointStars,
                            StarStyle::ScaledDiscStars, StarStyle::PointSpreadFunction })
        {
            options.style = style;
            frames[static_cast<std::size_t>(style)] = render(*faint);
            CHECK(at(frames[static_cast<std::size_t>(style)],64,0) > 0);
        }
        const auto& basic = frames[static_cast<std::size_t>(StarStyle::PointStars)];
        const auto& fuzzy = frames[static_cast<std::size_t>(StarStyle::FuzzyPointStars)];
        const auto& scaled = frames[static_cast<std::size_t>(StarStyle::ScaledDiscStars)];
        CHECK(at(basic,63,0) == 0);
        CHECK(at(basic,65,0) == 0);
        CHECK(at(fuzzy,63,0) > 0);
        CHECK(at(scaled,64,0) > at(fuzzy,64,0));
        options.style = StarStyle::FuzzyPointStars;
        auto fuzzyBright = render(*bright);
        options.style = StarStyle::ScaledDiscStars;
        auto scaledBright = render(*bright);
        CHECK(at(scaledBright,66,0) > at(fuzzyBright,66,0));
        options.style = StarStyle::PointStars;
        options.colors = ColorTableType::Enhanced;
        auto enhanced = render(*faint);
        options.colors = ColorTableType::SunWhite;
        auto sunWhite = render(*faint);
        CHECK((at(enhanced,64,0) != at(sunWhite,64,0) ||
               at(enhanced,64,1) != at(sunWhite,64,1) ||
               at(enhanced,64,2) != at(sunWhite,64,2)));
        options.distanceLimit = 5;
        REQUIRE(stars.render(observer, *faint, options, target, error));
        CHECK(stars.visibleStarCount() == 0);
        std::vector<std::byte> hidden;
        REQUIRE(target.readPixels(hidden, error));
        CHECK(at(hidden,64,0) == 0);
        options.distanceLimit = StarDistanceLimit;
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU renders the Celestia catalog using the active observer")
{
    celestia::engine::GeometryPaths geometry;
    celestia::engine::TexturePaths textures;
    celestia::engine::UrlManager urls;
    StarDatabaseBuilder builder(geometry, textures, urls);
    builder.setNameDatabase(std::make_unique<StarNameDatabase>());
    std::istringstream input(R"stc(
        Star 1 "WebGPU fixture" {
            Position [0 0 -10]
            SpectralType "G2V"
            AbsMag 6
        }
    )stc");
    REQUIRE(builder.load(input, {}));
    auto catalog = builder.finish();
    REQUIRE(catalog != nullptr);
    REQUIRE(catalog->size() == 1);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    observer.setPosition(UniversalCoord::Zero());
    observer.setOrientation(Eigen::Quaternionf::Identity());
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(65, 65, 4, error));
    gpu::CatalogStars stars(*context);
    gpu::CatalogStars::Options options;
    options.optimization = 0.0f;
    REQUIRE(stars.render(observer, *catalog, options, target, error));
    std::vector<std::byte> pixels;
    REQUIRE(target.readPixels(pixels, error));
    auto center = (32 * 65 + 32) * 4;
    CHECK(std::to_integer<int>(pixels[center]) > 0);
    CHECK(std::to_integer<int>(pixels[center + 1]) > 0);
    CHECK(std::to_integer<int>(pixels[center + 2]) > 0);

    observer.setOrientation(Eigen::Quaternionf(
        Eigen::AngleAxisf(std::numbers::pi_v<float>, Eigen::Vector3f::UnitY())));
    REQUIRE(stars.render(observer, *catalog, options, target, error));
    REQUIRE(target.readPixels(pixels, error));
    for (std::size_t offset = 0; offset < pixels.size(); offset += 4)
    {
        CHECK(pixels[offset] == std::byte{ 0 });
        CHECK(pixels[offset + 1] == std::byte{ 0 });
        CHECK(pixels[offset + 2] == std::byte{ 0 });
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("Live renderer controls update WebGPU body classes night maps ambient light and texture resolution")
{
    PlanetFixture fixture;
    TextureFixture images;
    images.tile(images.directory / "textures/medres/base.png", { 255, 0, 0, 255 });
    images.tile(images.directory / "textures/hires/base.png", { 0, 0, 255, 255 });
    images.tile(images.directory / "textures/medres/night.png", { 0, 255, 0, 255 });
    auto* body = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    auto& surface = body->getSurface();
    surface.appearanceFlags = Surface::Flags::ApplyBaseTexture | Surface::Flags::ApplyNightMap;
    surface.baseTexture = fixture.textures.getHandle("base.png", images.directory);
    surface.nightTexture = fixture.textures.getHandle("night.png", images.directory);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(0.7f);
    auto position = body->getPosition(observer.getTime());
    Eigen::Vector3d outward = position.offsetFromKm(
        body->getSystem()->getStar()->getPosition(observer.getTime())).normalized();
    observer.setPosition(position.offsetKm(outward * 5000));
    observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(outward, Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    REQUIRE(context != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(65, 65, 4, error));
    gpu::Scene scene(*context);
    gpu::Scene::Options options;
    Renderer settings;
    settings.setRenderFlags(RenderFlags::ShowPlanets);
    settings.setAmbientLightLevel(0);
    auto draw = [&]
    {
        options.applyRendererSettings(settings, 8, {}, 0);
        REQUIRE(scene.render(observer, fixture.universe, fixture.textures, options, target, error));
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        std::array<int, 3> center;
        for (std::size_t channel = 0; channel < center.size(); ++channel)
            center[channel] = std::to_integer<int>(pixels[(32 * 65 + 32) * 4 + channel]);
        return center;
    };
    auto dark = draw();
    CHECK(dark == std::array<int, 3>{ 0, 0, 0 });
    CHECK(scene.visibleBodyCount() == 1);
    settings.setRenderFlags(RenderFlags::ShowPlanets | RenderFlags::ShowNightMaps);
    auto night = draw();
    CHECK(night[1] > 200);
    CHECK(night[0] == 0);
    settings.setRenderFlags(RenderFlags::ShowPlanets);
    settings.setAmbientLightLevel(0.5f);
    auto ambient = draw();
    CHECK(ambient[0] > 70);
    CHECK(ambient[1] == 0);
    settings.setResolution(celestia::engine::TextureResolution::hires);
    auto highResolution = draw();
    CHECK(highResolution[0] == 0);
    CHECK(highResolution[2] > 70);
    settings.setRenderFlags(RenderFlags::ShowMoons);
    CHECK(draw() == std::array<int, 3>{ 0, 0, 0 });
    CHECK(scene.visibleBodyCount() == 0);
    body->setClassification(BodyClassification::Moon);
    CHECK(draw()[2] > 70);
    CHECK(scene.visibleBodyCount() == 1);
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU preserves an off-axis ellipsoid inside the field of view")
{
    PlanetFixture fixture;
    const auto* body = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 2.0f);
    auto position = body->getPosition(observer.getTime());
    Eigen::Vector3d light = (-position.offsetFromKm(UniversalCoord::Zero())).normalized();
    observer.setPosition(position.offsetKm(light * 4000.0));
    observer.setOrientation(Eigen::Quaterniond(
        Eigen::AngleAxisd(std::numbers::pi / 6.0, Eigen::Vector3d::UnitY())) *
        Eigen::Quaterniond::FromTwoVectors(light, Eigen::Vector3d::UnitZ()));
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::EllipsoidRenderer renderer(*context);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(65, 65, 1, error));
    auto encoder = context->device().CreateCommandEncoder();
    auto pass = target.beginPass(encoder, { 0, 0, 1, 1 });
    pass.End();
    auto commands = encoder.Finish();
    context->queue().Submit(1, &commands);
    REQUIRE(renderer.render(observer, *body, fixture.textures, target, error));
    std::vector<std::byte> pixels;
    REQUIRE(target.readPixels(pixels, error));
    auto center = (32 * 65 + 13) * 4;
    CHECK(std::to_integer<int>(pixels[center]) > 240);
    CHECK(pixels[center + 2] == std::byte{ 0 });
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU engine image conversion respects RGB row pitch")
{
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    celestia::engine::Image image(celestia::engine::PixelFormat::RGB, 3, 2);
    REQUIRE(image.isValid());
    std::fill_n(image.getPixels(), image.getSize(), std::byte{ 97 });
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 3; ++x)
        {
            auto* pixel = image.getPixelRow(y) + x * 3;
            pixel[0] = y == 0 ? std::byte{ 255 } : std::byte{ 0 };
            pixel[1] = y == 1 ? std::byte{ 255 } : std::byte{ 0 };
            pixel[2] = std::byte{ 0 };
        }
    gpu::Texture2D::Options options;
    options.sRGB = false;
    options.mipmaps = false;
    auto texture = gpu::uploadImage(*context, image, options, error);
    REQUIRE(texture != nullptr);
    gpu::RenderTarget target(*context);
    REQUIRE(target.resize(3, 2, 1, error));
    gpu::TextureBlitter blitter(*context);
    REQUIRE(blitter.initialize(gpu::RenderTarget::ColorFormat, error));
    auto encoder = context->device().CreateCommandEncoder();
    REQUIRE(blitter.encode(encoder, texture->view(), target.colorView(), error));
    auto commands = encoder.Finish();
    context->queue().Submit(1, &commands);
    std::vector<std::byte> pixels;
    REQUIRE(target.readPixels(pixels, error));
    for (std::size_t i = 0; i < 6; ++i)
    {
        CHECK(pixels[i * 4] == (i < 3 ? std::byte{ 255 } : std::byte{ 0 }));
        CHECK(pixels[i * 4 + 1] == (i >= 3 ? std::byte{ 255 } : std::byte{ 0 }));
        CHECK(pixels[i * 4 + 2] == std::byte{ 0 });
        CHECK(pixels[i * 4 + 3] == std::byte{ 255 });
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}

TEST_CASE("WebGPU BC images retain cropped blocks and authored mips without compression features")
{
    using celestia::engine::PixelFormat;
    for (bool enableBC : { true, false })
    {
        CAPTURE(enableBC);
        gpu::Context::Options contextOptions;
        contextOptions.enableBCCompression = enableBC;
        std::string error;
        auto context = gpu::Context::create(contextOptions, error);
        INFO(error);
        REQUIRE(context != nullptr);
        if (!enableBC)
            REQUIRE_FALSE(context->device().HasFeature(wgpu::FeatureName::TextureCompressionBC));
        gpu::RenderTarget target(*context);
        gpu::TextureBlitter blitter(*context);
        REQUIRE(blitter.initialize(gpu::RenderTarget::ColorFormat, error));
        for (auto format : { PixelFormat::DXT1, PixelFormat::DXT3, PixelFormat::DXT5, PixelFormat::BC7 })
        {
            CAPTURE(format);
            for (const auto& dimensions : { std::array<int, 2>{ 8, 4 }, std::array<int, 2>{ 7, 5 } })
            {
                CAPTURE(dimensions[0]);
                CAPTURE(dimensions[1]);
                celestia::engine::Image image(format, dimensions[0], dimensions[1], 3);
                for (int level = 0; level < 3; ++level)
                {
                    int width = std::max(1, dimensions[0] >> level);
                    int height = std::max(1, dimensions[1] >> level);
                    int blocksX = (width + 3) / 4;
                    int blocksY = (height + 3) / 4;
                    for (int by = 0; by < blocksY; ++by)
                    {
                        for (int bx = 0; bx < blocksX; ++bx)
                        {
                            std::array<std::byte, 16> block{};
                            auto channel = (level + bx + by) % 3;
                            int blockSize = format == PixelFormat::DXT1 ? 8 : 16;
                            if (format == PixelFormat::BC7)
                            {
                                unsigned int cursor = 0;
                                auto put = [&](unsigned int value, unsigned int count)
                                {
                                    for (unsigned int bit = 0; bit < count; ++bit, ++cursor)
                                        block[cursor / 8] |= std::byte(((value >> bit) & 1u) << (cursor % 8));
                                };
                                put(0x40, 7); // BC7 mode 6, identical endpoints and zero indices.
                                for (int component = 0; component < 4; ++component)
                                    for (int endpoint = 0; endpoint < 2; ++endpoint)
                                        put(component == channel || component == 3 ? 127 : 0, 7);
                                put(3, 2);
                            }
                            else
                            {
                                int colorOffset = format == PixelFormat::DXT1 ? 0 : 8;
                                const std::array<unsigned int, 3> colors{ 0xf800, 0x07e0, 0x001f };
                                block[colorOffset] = std::byte(colors[channel] & 255);
                                block[colorOffset + 1] = std::byte(colors[channel] >> 8);
                                if (format == PixelFormat::DXT3)
                                    std::fill_n(block.begin(), 8, std::byte{ 255 });
                                else if (format == PixelFormat::DXT5)
                                    block[0] = block[1] = std::byte{ 255 };
                            }
                            std::copy_n(block.begin(), blockSize,
                                image.getMipLevel(level) + (by * blocksX + bx) * blockSize);
                        }
                    }
                }
                for (bool srgb : { true, false })
                {
                    CAPTURE(srgb);
                    gpu::Texture2D::Options options;
                    options.sRGB = srgb;
                    auto texture = gpu::uploadImage(*context, image, options, error);
                    REQUIRE(texture != nullptr);
                    CHECK(texture->texture().GetMipLevelCount() == 3);
                    for (unsigned int level = 0; level < 3; ++level)
                    {
                        CAPTURE(level);
                        unsigned int width = std::max(1, dimensions[0] >> level);
                        unsigned int height = std::max(1, dimensions[1] >> level);
                        REQUIRE(target.resize(width, height, 1, error));
                        wgpu::TextureViewDescriptor view;
                        view.baseMipLevel = level;
                        view.mipLevelCount = 1;
                        auto encoder = context->device().CreateCommandEncoder();
                        REQUIRE(blitter.encode(encoder, texture->texture().CreateView(&view), target.colorView(), error));
                        auto commands = encoder.Finish();
                        context->queue().Submit(1, &commands);
                        std::vector<std::byte> pixels;
                        REQUIRE(target.readPixels(pixels, error));
                        for (unsigned int y = 0; y < height; ++y)
                        {
                            for (unsigned int x = 0; x < width; ++x)
                            {
                                auto pixel = (y * width + x) * 4;
                                auto expected = (level + x / 4 + y / 4) % 3;
                                for (unsigned int channel = 0; channel < 3; ++channel)
                                    CHECK(std::abs(std::to_integer<int>(pixels[pixel + channel]) -
                                                   (channel == expected ? 255 : 0)) <= 2);
                                CHECK(pixels[pixel + 3] == std::byte{ 255 });
                            }
                        }
                    }
                }
            }
        }
        celestia::engine::Image opaqueBlack(PixelFormat::DXT1, 4, 4);
        std::fill_n(opaqueBlack.getPixels(), 8, std::byte{ 255 });
        opaqueBlack.getPixels()[0] = opaqueBlack.getPixels()[1] = std::byte{ 0 };
        auto texture = gpu::uploadImage(*context, opaqueBlack, {}, error);
        REQUIRE(texture != nullptr);
        CHECK_FALSE(texture->hasAlpha());
        REQUIRE(target.resize(4, 4, 1, error));
        auto encoder = context->device().CreateCommandEncoder();
        REQUIRE(blitter.encode(encoder, texture->view(), target.colorView(), error));
        auto commands = encoder.Finish();
        context->queue().Submit(1, &commands);
        std::vector<std::byte> pixels;
        REQUIRE(target.readPixels(pixels, error));
        CHECK(pixels[0] == std::byte{ 0 });
        CHECK(pixels[3] == std::byte{ 255 });
        CHECK(context->healthy());
        CHECK(context->takeErrors().empty());
    }
}

TEST_CASE("WebGPU lights an engine ellipsoid from its host star")
{
    PlanetFixture fixture;
    auto* body = fixture.universe.findPath("Fixture/Planet", {}).body();
    REQUIRE(body != nullptr);
    GetBodyFeaturesManager()->addAlternateSurface(body, "Gray",
        std::make_unique<::Surface>(Color(0.5f, 0.25f, 0.125f)));
    Observer observer(std::make_shared<celestia::engine::ObserverSettings>());
    observer.setFOV(std::numbers::pi_v<float> / 4.0f);
    auto position = body->getPosition(observer.getTime());
    Eigen::Vector3d light = (-position.offsetFromKm(UniversalCoord::Zero())).normalized();
    std::string error;
    auto context = gpu::Context::create({}, error);
    INFO(error);
    REQUIRE(context != nullptr);
    gpu::EllipsoidRenderer renderer(*context);
    gpu::RenderTarget target(*context);
    for (auto samples : { 1u, 4u })
    {
        REQUIRE(target.resize(65, 65, samples, error));
        for (double side : { 1.0, -1.0 })
        {
            CAPTURE(samples);
            CAPTURE(side);
            Eigen::Vector3d direction = light * side;
            observer.setPosition(position.offsetKm(direction * 4000.0));
            observer.setOrientation(Eigen::Quaterniond::FromTwoVectors(direction, Eigen::Vector3d::UnitZ()));
            auto encoder = context->device().CreateCommandEncoder();
            auto pass = target.beginPass(encoder, { 0, 0, 0.25, 1 });
            pass.End();
            auto commands = encoder.Finish();
            context->queue().Submit(1, &commands);
            REQUIRE(renderer.render(observer, *body, fixture.textures, target, error));
            std::vector<std::byte> pixels;
            REQUIRE(target.readPixels(pixels, error));
            auto center = (32 * 65 + 32) * 4;
            CHECK(std::to_integer<int>(pixels[center]) == doctest::Approx(side > 0 ? 255 : 0).epsilon(0.02));
            CHECK(pixels[center + 1] == std::byte{ 0 });
            CHECK(pixels[center + 2] == std::byte{ 0 });
            CHECK(std::to_integer<int>(pixels[2]) == doctest::Approx(64).epsilon(0.02));
            observer.setDisplayedSurface("Gray");
            REQUIRE(renderer.render(observer, *body, fixture.textures, target, error));
            REQUIRE(target.readPixels(pixels, error));
            CHECK(std::abs(std::to_integer<int>(pixels[center]) - (side > 0 ? 55 : 0)) <= 2);
            CHECK(std::abs(std::to_integer<int>(pixels[center + 1]) - (side > 0 ? 13 : 0)) <= 2);
            CHECK(std::abs(std::to_integer<int>(pixels[center + 2]) - (side > 0 ? 4 : 0)) <= 2);
            observer.setDisplayedSurface("Missing");
            REQUIRE(renderer.render(observer, *body, fixture.textures, target, error));
            REQUIRE(target.readPixels(pixels, error));
            CHECK(std::to_integer<int>(pixels[center]) == doctest::Approx(side > 0 ? 255 : 0).epsilon(0.02));
            observer.setDisplayedSurface("");
        }
    }
    CHECK(context->healthy());
    CHECK(context->takeErrors().empty());
}
