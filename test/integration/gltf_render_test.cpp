#include <array>
#include <bit>
#include <chrono>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>
#include <thread>

#include <doctest.h>
#include <celengine/geometrytraits.h>
#include <celengine/glsupport.h>
#include <celengine/lightenv.h>
#include <celengine/perspectiveprojectionmode.h>
#include <celengine/rendcontext.h>
#include <celengine/render.h>
#include <celengine/renderglsl.h>
#include <celengine/renderinfo.h>
#include <celengine/virtualtex.h>
#include <celimage/image.h>
#include <celimage/imageformats.h>
#include <celmodel/model.h>
#include <celrender/gl/buffer.h>

#ifdef GL_ES
#include <EGL/egl.h>
#else
#include <OpenGL/OpenGL.h>
#endif

namespace
{
using namespace celestia::engine;
constexpr int Size = 64;

struct Context
{
#ifdef GL_ES
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLContext context;
    EGLSurface surface;
    Context()
    {
        REQUIRE(eglInitialize(display, nullptr, nullptr));
        EGLint config[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE };
        EGLConfig format;
        EGLint count;
        REQUIRE(eglChooseConfig(display, config, &format, 1, &count));
        REQUIRE(count == 1);
        EGLint version[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
        EGLint size[] = { EGL_WIDTH, Size, EGL_HEIGHT, Size, EGL_NONE };
        context = eglCreateContext(display, format, EGL_NO_CONTEXT, version);
        surface = eglCreatePbufferSurface(display, format, size);
        REQUIRE(eglMakeCurrent(display, surface, surface, context));
    }
    ~Context()
    {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(display, surface);
        eglDestroyContext(display, context);
        eglTerminate(display);
    }
#else
    CGLContextObj context{};
    Context()
    {
        CGLPixelFormatAttribute attributes[] = { kCGLPFAOpenGLProfile,
            static_cast<CGLPixelFormatAttribute>(kCGLOGLPVersion_3_2_Core), static_cast<CGLPixelFormatAttribute>(0) };
        CGLPixelFormatObj format;
        GLint count;
        REQUIRE(CGLChoosePixelFormat(attributes, &format, &count) == kCGLNoError);
        REQUIRE(CGLCreateContext(format, nullptr, &context) == kCGLNoError);
        CGLDestroyPixelFormat(format);
        REQUIRE(CGLSetCurrentContext(context) == kCGLNoError);
    }
    ~Context()
    {
        CGLSetCurrentContext(nullptr);
        CGLDestroyContext(context);
    }
#endif
};
}

TEST_CASE("Index uploads do not require or modify a vertex array")
{
    using celestia::gl::Buffer;
    Context context;
    REQUIRE(celestia::gl::init());
    constexpr std::array<GLushort, 3> indices{ 0, 1, 2 };
    auto data = std::as_bytes(std::span{indices});
    glBindVertexArray(0);
    auto buffer = Buffer::create(Buffer::TargetHint::ElementArray, data);
    CHECK(glGetError() == GL_NO_ERROR);

    GLuint vao;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    buffer->bind();
    GLint size;
    glGetBufferParameteriv(GL_ELEMENT_ARRAY_BUFFER, GL_BUFFER_SIZE, &size);
    CHECK(size == static_cast<GLint>(data.size()));

    auto original = Buffer::create(Buffer::TargetHint::ElementArray);
    GLint binding;
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &binding);
    CHECK(static_cast<GLuint>(binding) == buffer->id());
    original->bind();
    buffer->setData(data, Buffer::BufferUsage::StreamDraw);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &binding);
    CHECK(static_cast<GLuint>(binding) == original->id());
    original->bind();
    buffer->setSubData(0, data);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &binding);
    CHECK(static_cast<GLuint>(binding) == original->id());
    CHECK(glGetError() == GL_NO_ERROR);
    original->unbind();
    glDeleteVertexArrays(1, &vao);
}

struct TemporaryDirectory
{
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("celestia-virtual-texture-" + std::to_string(std::random_device{}()));

    TemporaryDirectory() { REQUIRE(std::filesystem::create_directory(path)); }
    ~TemporaryDirectory()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

TEST_CASE("Refined virtual texture tiles are mipmapped")
{
    const TemporaryDirectory directory;
    const auto& root = directory.path;
    Context context;
    REQUIRE(celestia::gl::init());
    constexpr int size = 16;
    Image stripes(PixelFormat::RGB, size, size);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            for (int c = 0; c < 3; ++c)
                stripes.getPixelRow(y)[x * 3 + c] = x % 2 == 0 ? std::byte{ 0 } : std::byte{ 255 };
    for (auto level : { "level0", "level1" })
    {
        std::filesystem::create_directory(root / level);
        REQUIRE(SavePNGImage(root / level / "tx_0_0.png", stripes, false));
    }

    ResourceSystem resources(1);
    VirtualTexture texture(root, 0, size, "tx_", "png", Texture::LinearColorspace);
    texture.attachToResourceSystem(resources);
    for (int lod : { 0, 1 })
    {
        CAPTURE(lod);
        texture.getTile(lod, 0, 0);
        TextureTile tile(0);
        for (int i = 0; i < 1000 && (tile.texID == 0 || tile.du != 1.0f); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            resources.drainCaches();
            tile = texture.getTile(lod, 0, 0);
        }
        REQUIRE(tile.texID != 0);
        REQUIRE(tile.du == 1.0f);
        glBindTexture(GL_TEXTURE_2D, tile.texID);
        GLint filter;
        glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &filter);
        CHECK(filter == GL_LINEAR_MIPMAP_LINEAR);

        GLuint framebuffer;
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tile.texID, 4);
        CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        std::array<GLubyte, 4> pixel{};
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
        CHECK(pixel[0] > 120);
        CHECK(pixel[0] < 136);
        glDeleteFramebuffers(1, &framebuffer);
    }
    CHECK(glGetError() == GL_NO_ERROR);
}

TEST_CASE("glTF GPU material and shadow passes")
{
    Context context;
    REQUIRE(celestia::gl::init());
    celestia::gl::sRGBRendering = true;
    auto resources = std::make_shared<ResourceSystem>(2);
    auto paths = std::make_shared<TexturePaths>();
    auto models = std::make_shared<GeometryManager>(std::make_shared<GeometryPaths>(), paths, *resources);
    Renderer renderer;
    renderer.setProjectionMode(std::make_shared<PerspectiveProjectionMode>(Size, Size, 400, 96));
    REQUIRE(renderer.init(Size, Size, {}, TextureResolution::medres, models, paths, resources));
    struct Shutdown
    {
        ResourceSystem& resources;
        ~Shutdown() { resources.shutdown(); }
    } shutdown{ *resources };

    GLuint framebuffer, target;
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glGenRenderbuffers(1, &target);
    glBindRenderbuffer(GL_RENDERBUFFER, target);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, Size, Size);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, target);
    REQUIRE(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, Size, Size);
    LightingState lights;
    lights.nLights = 1;
    lights.eyePos_obj = Eigen::Vector3f(0, 0, 5);
    lights.eyeDir_obj = Eigen::Vector3f::UnitZ();
    lights.lights[0].color = Color(1.0f, 1.0f, 1.0f);
    lights.lights[0].direction_obj = Eigen::Vector3f(0.55f, 0.55f, 1.0f).normalized();
    lights.lights[0].irradiance = 0.5f;
    lights.ambientColor.setConstant(0.1f);
    Eigen::Matrix4f identity = Eigen::Matrix4f::Identity();
    GeometryTraits geometry({}, paths);
    {
        ResourceSystem cache(1);
        auto files = std::make_shared<GeometryPaths>();
        auto handle = files->getHandle(std::filesystem::absolute("gltf/cubesat.gltf"), {},
                                       Eigen::Vector3f::Zero(), false, MeshAnimation{ "deploy" });
        auto cpu = std::make_shared<GeometryManager>(files, paths, cache);
        RenderGeometryManager gpu(cpu, cache);
        cache.beginFrame();
        gpu.find(handle);
        cache.shutdown();
        cache.drainCaches();
        REQUIRE(gpu.find(handle));
        cache.setPurgeIntervalFrames(1);
        cache.setGraceFrames(1);
        for (int i = 0; i < 3; ++i)
        {
            cache.beginFrame();
            REQUIRE(gpu.find(handle));
            cache.purgeIfDue();
        }
        auto* visible = cpu->find(handle);
        REQUIRE(visible);
        double distance;
        Eigen::ParametrizedLine<double, 3> ray({ 1.5, 0.0, 3.0 }, -Eigen::Vector3d::UnitZ());
        CHECK(visible->pick(ray, distance, 10.0));
    }
    {
        GeometryInfo animated;
        animated.path = "gltf/flat.gltf";
        animated.isNormalized = false;
        animated.animation = MeshAnimation{ "show" };
        auto model = geometry.decode(animated);
        REQUIRE(model);
        auto scene = geometry.upload(std::move(*model))->createRenderGeometry();
        CHECK(scene->poseRadius(0.0) < 10.0f);
        CHECK(scene->poseRadius(2.0) > 100.0f);
    }
    {
        GeometryInfo animated;
        animated.path = "gltf/cubesat.gltf";
        animated.isNormalized = false;
        animated.animation = MeshAnimation{ "deploy" };
        auto model = geometry.decode(animated);
        REQUIRE(model);
        auto scene = geometry.upload(std::move(*model))->createRenderGeometry();
        CHECK(scene->animationDuration() == 10.0);
        CHECK(scene->poseRadius(0.0) < scene->boundingRadius());
        CHECK(scene->poseRadius(10.0) > 1.5f);
        auto bytes = scene->gpuBytes();
        glClearColor(0, 0, 0, 0);
        for (double time : { 0.0, 10.0, 0.0 })
        {
            GLSL_RenderContext lit(&renderer, lights, 1.0f, Eigen::Quaternionf::Identity(), &identity, &identity);
            GLSLUnlit_RenderContext unlitContext(&renderer, &identity, &identity);
            for (RenderContext* context : { static_cast<RenderContext*>(&lit), static_cast<RenderContext*>(&unlitContext) })
            {
                glClear(GL_COLOR_BUFFER_BIT);
                scene->render(*context, time);
                std::array<unsigned char, 4> pixel{};
                glReadPixels(Size * 7 / 8, Size / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
                REQUIRE(glGetError() == GL_NO_ERROR);
                CHECK(pixel[3] == (time == 0.0 ? 0 : 255));
            }
            auto* depth = renderer.getShaderManager().getShader(StaticShader::Depth);
            REQUIRE(depth);
            depth->use();
            depth->setMVPMatrices(identity, identity);
            Shadow_RenderContext shadow(&renderer, *depth);
            glEnable(GL_SCISSOR_TEST);
            glScissor(Size * 7 / 8, Size / 2, 1, 1);
            GLuint query, samples;
            glGenQueries(1, &query);
            glBeginQuery(GL_ANY_SAMPLES_PASSED, query);
            scene->render(shadow, time);
            glEndQuery(GL_ANY_SAMPLES_PASSED);
            glGetQueryObjectuiv(query, GL_QUERY_RESULT, &samples);
            glDeleteQueries(1, &query);
            glDisable(GL_SCISSOR_TEST);
            glCullFace(GL_BACK);
            REQUIRE(glGetError() == GL_NO_ERROR);
            CHECK((samples != 0) == (time == 10.0));
            CHECK(scene->gpuBytes() == bytes);
        }
    }
    enum class Pass { Lit, Unlit, Shadow };
    enum class Tangent { Generated, Authored, FlippedV, FlippedVAuthored };
    auto draw = [&](std::string_view name, Pass pass = Pass::Lit, float cutoff = -1.0f,
                    Tangent tangent = Tangent::Generated, bool pending = false, float scale = 1.0f)
    {
        GeometryInfo info;
        info.path = std::filesystem::path("gltf") / name;
        if (name == "flat.gltf")
            info.isNormalized = false;
        auto model = geometry.decode(info);
        REQUIRE(model);
        auto* mat = (*model)->getMaterial(0);
        REQUIRE(mat);
        REQUIRE(mat->pbr);
        auto material = *mat;
        material.pbr->alphaCutoff = cutoff;
        material.pbr->blend = cutoff == -2.0f;
        if (pass == Pass::Shadow)
            material.pbr->doubleSided = false;
        REQUIRE((*model)->setMaterial(0, material));
        Eigen::Matrix4f projection = identity;
        if (tangent != Tangent::Generated || scale != 1.0f)
        {
            auto* quad = (*model)->getMesh(0);
            quad->transform(Eigen::Vector3f::Zero(), scale);
            projection(0, 0) = projection(1, 1) = 1.0f / scale;
            const auto& desc = quad->getVertexDescription();
            auto stride = quad->getVertexStrideWords();
            auto uv = desc.getAttribute(cmod::VertexAttributeSemantic::Texture0).offsetWords;
            auto t = desc.getAttribute(cmod::VertexAttributeSemantic::Tangent).offsetWords;
            auto* data = quad->getVertexData();
            std::vector<cmod::VWord> vertices(data, data + stride * quad->getVertexCount());
            for (std::size_t i = 0; i < vertices.size(); i += stride)
            {
                for (unsigned k = 0; k < 2; ++k)
                    vertices[i + uv + k] = std::bit_cast<cmod::VWord>(std::bit_cast<float>(vertices[i + uv + k]) * scale);
                bool flip = tangent == Tangent::FlippedV || tangent == Tangent::FlippedVAuthored;
                if (flip)
                    vertices[i + uv + 1] = std::bit_cast<cmod::VWord>(1.0f - std::bit_cast<float>(vertices[i + uv + 1]));
                if (tangent == Tangent::Authored || tangent == Tangent::FlippedVAuthored)
                {
                    vertices[i + t] = std::bit_cast<cmod::VWord>(1.0f);
                    // As in Khronos NormalTangentMirrorTest, +V down corresponds to w = +1.
                    vertices[i + t + 3] = std::bit_cast<cmod::VWord>(flip ? 1.0f : -1.0f);
                }
            }
            quad->setVertices(quad->getVertexCount(), std::move(vertices));
        }
        auto cpu = geometry.upload(std::move(*model));
        auto mesh = cpu->createRenderGeometry();
        REQUIRE(mesh);
        auto* manager = renderer.getTextureManager();
        for (auto handle : { mat->getMap(cmod::TextureSemantic::DiffuseMap), mat->pbr->metallicRoughnessMap,
                             mat->getMap(cmod::TextureSemantic::NormalMap), mat->pbr->occlusionMap,
                             mat->getMap(cmod::TextureSemantic::EmissiveMap) })
        {
            if (pending || handle == celestia::util::TextureHandle::Invalid)
                continue;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!manager->find(handle) && std::chrono::steady_clock::now() < deadline)
            {
                resources->beginFrame();
                resources->drainCaches();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            REQUIRE(manager->find(handle));
        }
        if (name == "samplers.gltf")
        {
            CHECK(mat->getMap(cmod::TextureSemantic::NormalMap) == celestia::util::TextureHandle::Invalid);
            CHECK(mat->pbr->occlusionMap == celestia::util::TextureHandle::Invalid);
            auto* base = manager->find(mat->getMap(cmod::TextureSemantic::DiffuseMap));
            auto* emission = manager->find(mat->getMap(cmod::TextureSemantic::EmissiveMap));
            REQUIRE(base);
            REQUIRE(emission);
            auto param = [](GLenum key) {
                GLint value;
                glGetTexParameteriv(GL_TEXTURE_2D, key, &value);
                return value;
            };
            base->bind();
            CHECK(param(GL_TEXTURE_WRAP_S) == GL_MIRRORED_REPEAT);
            CHECK(param(GL_TEXTURE_WRAP_T) == GL_CLAMP_TO_EDGE);
            CHECK(param(GL_TEXTURE_MIN_FILTER) == GL_NEAREST);
            CHECK(param(GL_TEXTURE_MAG_FILTER) == GL_NEAREST);
            emission->bind();
            CHECK(param(GL_TEXTURE_WRAP_S) == GL_REPEAT);
            CHECK(param(GL_TEXTURE_WRAP_T) == GL_REPEAT);
        }
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        if (pass == Pass::Shadow)
        {
            auto* prog = renderer.getShaderManager().getShader(StaticShader::Depth);
            REQUIRE(prog);
            prog->use();
            prog->setMVPMatrices(identity, identity);
            Shadow_RenderContext rc(&renderer, *prog);
            glEnable(GL_CULL_FACE);
            glCullFace(GL_FRONT);
            GLuint query, samples;
            glGenQueries(1, &query);
            glBeginQuery(GL_ANY_SAMPLES_PASSED, query);
            mesh->render(rc);
            glEndQuery(GL_ANY_SAMPLES_PASSED);
            glGetQueryObjectuiv(query, GL_QUERY_RESULT, &samples);
            glDeleteQueries(1, &query);
            GLint cullMode;
            glGetIntegerv(GL_CULL_FACE_MODE, &cullMode);
            CHECK(cullMode == GL_FRONT);
            glCullFace(GL_BACK);
            REQUIRE(glGetError() == GL_NO_ERROR);
            CHECK((samples != 0) == (!pending && !material.pbr->blend && cutoff < 0.5f));
            return std::array<unsigned char, 4>{};
        }
        if (pass == Pass::Unlit)
        {
            GLSLUnlit_RenderContext rc(&renderer, &identity, &identity);
            mesh->render(rc);
        }
        else
        {
            GLSL_RenderContext rc(&renderer, lights, 1.0f, Eigen::Quaternionf::Identity(), &identity, &projection);
            mesh->render(rc);
        }
        std::array<unsigned char, 4> pixel{};
        glReadPixels(Size / 2, Size / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
        REQUIRE(glGetError() == GL_NO_ERROR);
        CHECK(pixel[3] == (pending || cutoff > 0.5f ? 0 : 255));
        return pixel;
    };
    // Queued textures cannot be uploaded before drainCaches().
    draw("pbr-probe.glb", Pass::Shadow, -1.0f, Tangent::Generated, true);
    draw("pbr-probe.glb", Pass::Shadow, 0.4f, Tangent::Generated, true);
    draw("pbr-probe.glb", Pass::Lit, 0.4f, Tangent::Generated, true);
    draw("pbr-probe.glb", Pass::Unlit, -2.0f, Tangent::Generated, true);
    draw("pbr-probe.glb", Pass::Unlit, -1.0f, Tangent::Generated, true);
    auto unlit = draw("pbr-probe.glb", Pass::Unlit);
    // 0.8 * linear(128/255) + 0.2 * linear(204/255).
    CHECK(std::abs(int(unlit[0]) - 75) <= 2);
    // KHR_materials_unlit uses only the tinted gray base, not the blue fallback emission.
    for (auto pass : { Pass::Lit, Pass::Unlit })
    {
        auto tinted = draw("flat.gltf", pass, 0.4f);
        CHECK(std::abs(int(tinted[0]) - 55) <= 2);
        CHECK(std::abs(int(tinted[1]) - 28) <= 2);
        CHECK(std::abs(int(tinted[2]) - 55) <= 2);
        draw("flat.gltf", pass, 0.6f);
    }
    // Transformed U = 0.375 filters to 0.25 instead of 0.5, before the HDR factor (2, 1, 0.5).
    for (auto pass : { Pass::Lit, Pass::Unlit })
    {
        auto filtered = draw("samplers.gltf", pass);
        CHECK(std::abs(int(filtered[0]) - 128) <= 10);
        CHECK(std::abs(int(filtered[1]) - 64) <= 5);
        CHECK(std::abs(int(filtered[2]) - 32) <= 3);
    }
    draw("pbr-probe.glb", Pass::Unlit, 0.6f);
    draw("pbr-probe.glb", Pass::Shadow);
    draw("pbr-probe.glb", Pass::Shadow, 0.4f);
    draw("pbr-probe.glb", Pass::Shadow, 0.6f);
    draw("pbr-probe.glb", Pass::Shadow, -2.0f);
    auto probe = draw("pbr-probe.glb");
    auto authored = draw("pbr-probe.glb", Pass::Lit, -1, Tangent::Authored);
    auto flipped = draw("pbr-probe.glb", Pass::Lit, -1, Tangent::FlippedV);
    auto flippedAuthored = draw("pbr-probe.glb", Pass::Lit, -1, Tangent::FlippedVAuthored);
    CHECK(std::abs(int(probe[0]) - int(authored[0])) <= 1);
    CHECK(std::abs(int(flipped[0]) - int(flippedAuthored[0])) <= 1);
    CHECK(probe[0] != flipped[0]);
    auto close = draw("pbr-probe.glb", Pass::Lit, -1, Tangent::Generated, false, 1e-5f);
    auto closeAuthored = draw("pbr-probe.glb", Pass::Lit, -1, Tangent::Authored, false, 1e-5f);
    CHECK(std::abs(int(close[0]) - int(closeAuthored[0])) <= 1);
    auto rough = draw("pbr-rough.glb");
    auto dielectric = draw("pbr-dielectric.glb");
    auto metal = draw("pbr-metal.glb");
    INFO("red: ", int(probe[0]), ", ", int(rough[0]), ", ", int(dielectric[0]), ", ", int(metal[0]));
    CHECK(probe[0] > rough[0]);
    CHECK(probe[0] > dielectric[0]);
    CHECK(metal[0] > 0);
    CHECK(metal[0] == metal[1]);
    lights.calibrated = true;
    lights.radianceScale = 0.5f;
    lights.surfaceReflectanceScale = 3.0f;
    auto calibrated = draw("pbr-metal.glb");
    CHECK(std::abs(int(calibrated[0]) * 2 - int(metal[0])) <= 1);

    GeometryInfo info;
    info.path = "gltf/pbr-probe.glb";
    auto sheet = geometry.decode(info);
    REQUIRE(sheet);
    cmod::Material surface;
    surface.pbr.emplace().doubleSided = true;
    surface.pbr->metallic = 0.0f;
    surface.diffuse = cmod::Color(1, 1, 1);
    REQUIRE((*sheet)->setMaterial(0, surface));
    auto receiver = geometry.upload(std::move(*sheet))->createRenderGeometry();
    // The sheet is at depth 0.5, with an occluder just 0.005 closer to the light.
    GLuint depth;
    glGenTextures(1, &depth);
    glBindTexture(GL_TEXTURE_2D, depth);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    std::array<GLushort, Size * Size> depths;
    depths.fill(static_cast<GLushort>(0.495f * 65535));
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT16, Size, Size, 0,
                 GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, depths.data());
    auto shade = [&](RenderGeometry& mesh, float side, bool shadow)
    {
        auto light = lights;
        light.ambientColor.setZero();
        light.lights[0].direction_obj = Eigen::Vector3f(0, 0, side);
        light.eyePos_obj.z() = 5.0f * side;
        light.eyeDir_obj.z() = side;
        Eigen::Matrix4f view = Eigen::Matrix4f::Identity();
        view(0, 0) = view(2, 2) = side;
        GLSL_RenderContext rc(&renderer, light, 1.0f, Eigen::Quaternionf::Identity(), &view, &identity);
        if (shadow)
            rc.setShadowMap(depth, Size, &view);
        glClear(GL_COLOR_BUFFER_BIT);
        mesh.render(rc);
        std::array<unsigned char, 4> pixel{};
        glReadPixels(Size / 2, Size / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
        REQUIRE(glGetError() == GL_NO_ERROR);
        return pixel;
    };
    for (float side : { 1.0f, -1.0f })
    {
        auto lit = shade(*receiver, side, false);
        auto shadowed = shade(*receiver, side, true);
        CHECK(lit[3] == 255);
        CHECK(lit[0] > 0);
        CHECK(shadowed[3] == 255);
        CHECK(shadowed[0] == 0);
    }

    auto layers = geometry.decode(info);
    REQUIRE(layers);
    cmod::Material layer;
    layer.pbr.emplace();
    layer.pbr->blend = true;
    layer.pbr->doubleSided = true;
    layer.opacity = 0.5f;
    layer.diffuse = cmod::Color(1, 0, 0);
    REQUIRE((*layers)->setMaterial(0, layer));
    layer.pbr->unlit = true;
    layer.diffuse = cmod::Color(0, 0, 1);
    (*layers)->addMaterial(layer);
    auto blue = (*layers)->getMesh(0)->clone();
    blue.getGroup(0)->materialIndex = 1;
    blue.transform(Eigen::Vector3f(0, 0, 0.25f), 1.0f);
    (*layers)->addMesh(std::move(blue));
    (*layers)->uniquifyMaterials();
    (*layers)->sortMeshes();
    auto geometryLayers = geometry.upload(std::move(*layers))->createRenderGeometry();
    for (float side : { 1.0f, -1.0f })
    {
        Eigen::Matrix4f view = Eigen::Matrix4f::Identity();
        view(0, 0) = view(2, 2) = side;
        GLSLUnlit_RenderContext rc(&renderer, &view, &identity);
        glClear(GL_COLOR_BUFFER_BIT);
        geometryLayers->render(rc);
        std::array<unsigned char, 4> pixel{};
        glReadPixels(Size / 2, Size / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel.data());
        REQUIRE(glGetError() == GL_NO_ERROR);
        CHECK(std::abs(int(pixel[0]) - (side > 0 ? 64 : 128)) <= 1);
        CHECK(std::abs(int(pixel[2]) - (side > 0 ? 128 : 64)) <= 1);

        // Only the red PBR layer receives shadows. Reversing the view switches shader order.
        pixel = shade(*geometryLayers, side, true);
        CHECK(pixel[0] == 0);
        CHECK(std::abs(int(pixel[2]) - (side > 0 ? 128 : 64)) <= 1);
    }
    glDeleteTextures(1, &depth);

    struct OverrideProbe final : RenderGeometry
    {
        std::vector<celestia::util::TextureHandle> handles;
        float boundingRadius() const override { return 8.0f; }
        void render(RenderContext& rc, double) override
        {
            if (handles.empty())
            {
                GLint binding;
                glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
                CHECK(binding == 0);
                GLint program;
                glGetIntegerv(GL_CURRENT_PROGRAM, &program);
                auto location = glGetUniformLocation(program, "MVPMatrix");
                REQUIRE(location >= 0);
                Eigen::Matrix4f mvp;
                glGetUniformfv(program, location, mvp.data());
                for (int axis = 0; axis < 3; ++axis)
                    CHECK(mvp.row(axis).head<3>().norm() == doctest::Approx(1.0f / boundingRadius()));
            }
            cmod::Material blend;
            blend.pbr.emplace().blend = true;
            rc.setMaterial(&blend, RenderContext::MaterialColorSpace::sRGB);
            handles.push_back(rc.getMaterial()->getMap(cmod::TextureSemantic::DiffuseMap));
        }
    } overrideProbe;
    auto original = geometry.decode(info);
    REQUIRE(original);
    auto overrideMap = (*original)->getMaterial(0)->getMap(cmod::TextureSemantic::DiffuseMap);
    REQUIRE(overrideMap != celestia::util::TextureHandle::Invalid);
    renderer.setShadowMapSize(Size);
    renderGeometry_GLSL(&overrideProbe, RenderInfo{}, overrideMap, lights, nullptr,
                        Eigen::Vector3f::Ones(), RenderFlags{}, Eigen::Quaternionf::Identity(),
                        0.0, { &identity, &identity }, &renderer);
    REQUIRE(overrideProbe.handles.size() == 2);
    CHECK(overrideProbe.handles[0] == overrideMap);
    CHECK(overrideProbe.handles[1] == overrideMap);
    glDeleteRenderbuffers(1, &target);
    glDeleteFramebuffers(1, &framebuffer);
}
