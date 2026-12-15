// Optional macOS loopback test using MobileCelestia's actual NSURLSession adapter.
#include <OpenGL/OpenGL.h>
#include <celengine/glsupport.h>
#include <celengine/remotetexture.h>
#include <celengine/resourcesystem.h>
#include <celengine/texmanager.h>
#include <celengine/texture.h>
#include <celengine/virtualtex.h>
#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

std::unique_ptr<celestia::scripts::HttpRequest>
CelestiaCreateScriptHTTPRequest(const celestia::scripts::HttpRequestOptions &);

namespace
{
using namespace celestia::engine;
using namespace std::chrono_literals;

void
require(bool condition, const char *message)
{
    if (!condition)
        throw std::runtime_error(message);
}

class Context
{
public:
    Context()
    {
        CGLPixelFormatAttribute attributes[] = {
            kCGLPFAOpenGLProfile,
            static_cast<CGLPixelFormatAttribute>(kCGLOGLPVersion_3_2_Core),
            kCGLPFAColorSize,
            static_cast<CGLPixelFormatAttribute>(24),
            static_cast<CGLPixelFormatAttribute>(0),
        };
        CGLPixelFormatObj format = nullptr;
        GLint             count  = 0;
        require(
            CGLChoosePixelFormat(attributes, &format, &count) == kCGLNoError && format,
            "No GL pixel format");
        auto error = CGLCreateContext(format, nullptr, &context);
        CGLDestroyPixelFormat(format);
        require(error == kCGLNoError && context, "Cannot create GL context");
        require(CGLSetCurrentContext(context) == kCGLNoError, "Cannot bind GL context");
        require(celestia::gl::init(), "GL initialization failed");
    }

    ~Context()
    {
        CGLSetCurrentContext(nullptr);
        if (context)
            CGLDestroyContext(context);
    }

private:
    CGLContextObj context{ nullptr };
};

struct Shutdown
{
    ResourceSystem &system;
    ~Shutdown()
    {
        system.shutdown();
    }
};

template<typename Predicate>
void
waitFor(RemoteTextureCache &remote, ResourceSystem &system, Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    for (;;)
    {
        remote.tick();
        system.beginFrame();
        system.drainCaches();
        if (predicate())
            return;
        require(std::chrono::steady_clock::now() < deadline, "Texture load timed out");
        std::this_thread::sleep_for(2ms);
    }
}

void
checkPixels(unsigned int texture)
{
    glBindTexture(GL_TEXTURE_2D, texture);
    GLint width = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &width);
    require(width == 64, "Wrong uploaded texture width");
    std::vector<unsigned char> pixels(64 * 64 * 4);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    require(
        pixels[0] == 20 && pixels[1] == 80 && pixels[2] == 160 && pixels[3] == 255,
        "Downloaded texture pixels differ from the server image");
    require(glGetError() == GL_NO_ERROR, "GL error reading uploaded texture");
}

void
run(const std::string           &base,
    const std::filesystem::path &directory,
    bool                         offline,
    bool                         purge = false)
{
    RemoteTextureOptions options;
    options.cacheDirectory = directory;
    options.offline        = offline;
    auto remote            = std::make_shared<RemoteTextureCache>(options);
    if (!offline)
        remote->setHandler(CelestiaCreateScriptHTTPRequest);
    auto paths = std::make_shared<TexturePaths>();
    paths->setRemoteCache(remote);
    ResourceSystem system(2);
    TextureManager textures(paths, TextureResolution::hires, system);
    Shutdown       shutdown{ system };
    const auto raster = paths->getHandle(celestia::util::U8Path(base + "/map.png?version=1"), {});
    textures.find(raster);
    waitFor(*remote, system, [&] { return !textures.isLoading(raster); });
    Texture *image = textures.find(raster);
    require(image != nullptr, "One-shot preload did not upload the texture");
    checkPixels(image->getTile(0, 0, 0).texID);
    require(textures.findShadow(raster) == image, "Remote shadow texture was loaded twice");

    const auto endpointUrl = base + "/image?id=1";
    const auto endpoint    = paths->getHandle(celestia::util::U8Path(endpointUrl), {});
    if (purge)
    {
        waitFor(*remote, system, [&] { return remote->request(endpointUrl).file != nullptr; });
        auto file = remote->request(endpointUrl).file;
        require(file && std::filesystem::remove(file->path), "Cannot simulate raster purge");
    }
    waitFor(
        *remote,
        system,
        [&]
        {
            image = textures.find(endpoint);
            return image != nullptr;
        });
    checkPixels(image->getTile(0, 0, 0).texID);

    const auto handle = paths->getHandle(celestia::util::U8Path(base + "/earth.ctx"), {});
    Texture   *vt     = nullptr;
    waitFor(
        *remote,
        system,
        [&]
        {
            vt = textures.find(handle);
            return vt != nullptr;
        });
    require(vt->getLODCount() == 3, "Wrong remote VT level count");
    bool        fallbackSeen = false;
    TextureTile tile(0);
    waitFor(
        *remote,
        system,
        [&]
        {
            tile = vt->getTile(2, 3, 1);
            if (tile.texID && tile.du < 1.0f)
                fallbackSeen = true;
            return tile.texID && tile.du == 1.0f;
        });
    require(fallbackSeen, "No coarse fallback while remote VT tiles loaded");
    checkPixels(tile.texID);

    auto *pyramid = dynamic_cast<VirtualTexture *>(vt);
    require(pyramid != nullptr, "Expected a virtual texture");
    if (purge)
    {
        auto file
            = remote
                  ->request(base + "/tiles/v1/level2/tx_3_1.png", 2, RemoteTextureCache::Kind::Tile)
                  .file;
        require(file && std::filesystem::remove(file->path), "Cannot simulate tile purge");
    }
    system.beginFrame();
    pyramid->purgeStale(0);
    require(!vt->getTile(2, 3, 1).texID, "Stale remote tiles were not purged");
    waitFor(
        *remote,
        system,
        [&]
        {
            tile = vt->getTile(2, 3, 1);
            return tile.texID && tile.du == 1.0f;
        });
    checkPixels(tile.texID);

    // The intermediate tile is missing both online and in the offline cache.
    waitFor(
        *remote,
        system,
        [&]
        {
            tile = vt->getTile(2, 0, 0);
            return tile.texID && tile.du == 1.0f;
        });
    checkPixels(tile.texID);

    if (!offline)
    {
        waitFor(
            *remote,
            system,
            [&]
            {
                tile = vt->getTile(2, 7, 3);
                return tile.texID != 0;
            });
        for (int i = 0; i < 80; ++i)
        {
            remote->tick();
            system.beginFrame();
            system.drainCaches();
            tile = vt->getTile(2, 7, 3);
            std::this_thread::sleep_for(2ms);
        }
        require(tile.texID && tile.du < 1.0f, "Missing fine tile lost its coarse fallback");
    }
}
} // namespace

int
main(int argc, char **argv)
{
    try
    {
        require(argc == 3, "usage: httptexture-native BASE_URL CACHE_DIRECTORY");
        celestia::util::CreateLogger();
        Context context;
        run(argv[1], argv[2], false, true);
        run(argv[1], argv[2], false);
        run(argv[1], argv[2], true);
        std::cout << "Native HTTP raster/VT GPU uploads, coarse fallback, revalidation, and "
                     "offline cache passed\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
