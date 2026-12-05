// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "overlay.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>
#include <variant>
#include <vector>

#include <celengine/rectangle.h>
#include <celengine/imageoverlay.h>
#ifdef USE_FFMPEG
#include <celengine/videooverlay.h>
#endif
#include <celimage/image.h>
#include <celmath/geomutil.h>
#include <celutil/logger.h>

#include "context.h"
#include "engineuploads.h"
#include "lines.h"
#include "mesh.h"
#include "rendertarget.h"
#include "script.h"
#include "text.h"
#include "texture.h"

namespace celestia::render::webgpu
{

struct OverlayRenderer::Impl
{
    struct Text
    {
        std::shared_ptr<TextRenderer> renderer;
        std::u16string text;
        std::array<float, 2> baseline;
        std::array<float, 4> color;
        Eigen::Matrix4f transform;
        engine::ScriptGraphics::Clip clip;
    };
    struct Rectangle
    {
        Rect rect;
        std::array<float, 4> color;
        std::shared_ptr<Texture2D> texture;
    };
    struct ScriptTexture
    {
        std::shared_ptr<Texture2D> texture;
        wgpu::SamplerDescriptor filtering;
        wgpu::Sampler sampler;
        std::array<unsigned int, 2> address{};
    };
    struct Script
    {
        engine::ScriptGraphics::Primitive primitive;
        std::vector<engine::ScriptGraphics::Vertex> vertices;
        engine::ScriptGraphics::Parameters parameters;
        std::shared_ptr<Texture2D> texture;
        wgpu::Sampler sampler;
        ScriptPipeline::Sampling sampling;
        engine::ScriptGraphics::Clip clip;
    };
    class TextureHandle final : public Texture
    {
    public:
        TextureHandle(std::shared_ptr<Impl> state, std::shared_ptr<ScriptTexture> texture, int width, int height) :
            Texture(width, height, texture->texture->hasAlpha()), m_state(state), m_texture(std::move(texture)) {}
        TextureTile getTile(int, int, int) override { return TextureTile(0); }
        void bind() override
        {
            if (auto state = m_state.lock(); state != nullptr)
                state->boundTexture = m_texture;
            else
                util::GetLogger()->error("Cannot bind a WebGPU script texture after its renderer was destroyed.\n");
        }

    private:
        std::weak_ptr<Impl> m_state;
        std::shared_ptr<ScriptTexture> m_texture;
    };

    class Image final : public ImageOverlay::Backend
    {
    public:
        Image(std::shared_ptr<Impl> state, std::shared_ptr<Texture2D> texture, int width, int height) :
            m_state(std::move(state)), m_texture(std::move(texture)), m_width(width), m_height(height) {}
        int width() const override { return m_width; }
        int height() const override { return m_height; }
        void draw(const Rect& rect) override
        {
            m_state->commands.emplace_back(Rectangle{ rect, m_state->color, m_texture });
        }

    private:
        std::shared_ptr<Impl> m_state;
        std::shared_ptr<Texture2D> m_texture;
        int m_width, m_height;
    };

#ifdef USE_FFMPEG
    class Video final : public VideoOverlay::Backend
    {
    public:
        explicit Video(std::shared_ptr<Impl> state) : m_state(std::move(state)) {}
        bool upload(int width, int height, std::span<const std::uint8_t> pixels) override
        {
            Texture2D::Options options;
            options.mipmaps = false;
            options.addressU = options.addressV = wgpu::AddressMode::ClampToEdge;
            std::string error;
            auto texture = Texture2D::create(m_state->context, width, height, std::as_bytes(pixels), options, error);
            if (texture == nullptr)
            {
                m_state->fail(error);
                return false;
            }
            // Queued commands retain their frame even if playback advances before rendering.
            m_texture = std::move(texture);
            if (m_binding == nullptr)
            {
                m_binding = std::make_shared<ScriptTexture>();
                m_binding->filtering.addressModeU = m_binding->filtering.addressModeV = wgpu::AddressMode::ClampToEdge;
                m_binding->filtering.minFilter = m_binding->filtering.magFilter = wgpu::FilterMode::Linear;
                m_binding->filtering.lodMaxClamp = 0;
                m_binding->sampler = m_state->context.device().CreateSampler(&m_binding->filtering);
                m_binding->texture = m_texture;
                m_handle = std::make_unique<TextureHandle>(m_state, m_binding, width, height);
            }
            else
                m_binding->texture = m_texture;
            return true;
        }
        void draw(const Rect& rect) override
        {
            m_state->commands.emplace_back(Rectangle{ rect, m_state->color, m_texture });
        }
        Texture* texture() const override { return m_handle.get(); }
        bool supportsTextureBinding() const override { return true; }

    private:
        std::shared_ptr<Impl> m_state;
        std::shared_ptr<Texture2D> m_texture;
        std::shared_ptr<ScriptTexture> m_binding;
        std::unique_ptr<TextureHandle> m_handle;
    };
#endif

    class Font final : public TextureFont
    {
    public:
        Font(std::shared_ptr<Impl> state, std::shared_ptr<TextRenderer> renderer, std::filesystem::path path) :
            TextureFont(BackendTag{}), m_state(std::move(state)), m_renderer(std::move(renderer)), m_path(std::move(path)),
            m_ascent(m_renderer->ascent()), m_descent(m_renderer->descent()),
            m_dpi(m_state->dpi), m_scale(m_state->scale) {}

        void setMVPMatrices(const Eigen::Matrix4f& projection, const Eigen::Matrix4f& modelview) override
        {
            m_transform = projection * modelview;
        }
        std::pair<float, float> render(std::u16string_view text, float x, float y) const override
        {
            std::pair<float, float> advance;
            if (!measure(text, advance))
                return { x, y };
            m_state->commands.emplace_back(Text{ m_renderer, std::u16string(text), { x, y }, m_state->color,
                                                 m_transform, m_state->clip });
            return { x + advance.first, y + advance.second };
        }
        int getWidth(std::u16string_view text) const override
        {
            std::pair<float, float> advance;
            return measure(text, advance) ? static_cast<int>(std::lround(advance.first)) : 0;
        }
        int getHeight() const override { return m_ascent + m_descent; }
        int getMaxAscent() const override { return m_ascent; }
        int getMaxDescent() const override { return m_descent; }
        void setMaxAscent(int value) override { m_ascent = value; }
        void setMaxDescent(int value) override { m_descent = value; }
        void bind() override {}
        void unbind() override {}
        void flush() override {}
        bool update() override
        {
            if (m_dpi == m_state->dpi && m_scale == m_state->scale)
                return false;
            std::string error;
            auto renderer = TextRenderer::create(m_state->context, m_path, error, m_state->dpi, m_state->scale);
            if (renderer == nullptr)
            {
                m_state->fail(error);
                return false;
            }
            m_renderer = std::move(renderer);
            m_ascent = m_renderer->ascent();
            m_descent = m_renderer->descent();
            m_dpi = m_state->dpi;
            m_scale = m_state->scale;
            return true;
        }

    private:
        bool measure(std::u16string_view text, std::pair<float, float>& advance) const
        {
            std::string error;
            if (!m_renderer->measure(text, advance, error))
            {
                m_state->fail(error);
                return false;
            }
            return true;
        }
        std::shared_ptr<Impl> m_state;
        std::shared_ptr<TextRenderer> m_renderer;
        std::filesystem::path m_path;
        Eigen::Matrix4f m_transform{ Eigen::Matrix4f::Identity() };
        int m_ascent, m_descent, m_dpi;
        float m_scale;
    };

    explicit Impl(Context& value) : context(value), fills(value), borders(value), scripts(value) {}

    void fail(const std::string& message)
    {
        if (error.empty())
            error = message;
    }

    bool drawScript(const Script& command, const RenderTarget& target, std::string& error)
    {
        if (command.texture == nullptr && white == nullptr)
        {
            const std::array<std::byte, 4> pixel{ std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 } };
            Texture2D::Options options;
            options.mipmaps = false;
            white = Texture2D::create(context, 1, 1, pixel, options, error);
            if (white == nullptr)
                return false;
        }
        const auto& texture = command.texture != nullptr ? *command.texture : *white;
        return scripts.draw(command.primitive, command.vertices, command.parameters, texture.view(),
                            command.sampler != nullptr ? command.sampler : texture.sampler(),
                            command.sampling, command.clip, target, error);
    }

    bool drawRectangle(const Rectangle& command, const RenderTarget& target, std::string& error)
    {
        const auto& rect = command.rect;
        if (rect.tex != nullptr)
        {
            error = "An OpenGL texture cannot be used in a WebGPU overlay rectangle.";
            return false;
        }
        if (!std::isfinite(rect.x) || !std::isfinite(rect.y) || !std::isfinite(rect.w) || !std::isfinite(rect.h) ||
            !std::isfinite(rect.lw) || rect.lw <= 0 ||
            (rect.type != Rect::Type::Filled && rect.type != Rect::Type::BorderOnly))
        {
            error = "Invalid WebGPU overlay rectangle dimensions, width, or type.";
            return false;
        }
        if (samples != target.samples() || format != target.format())
        {
            LitMeshPipeline::Options options;
            options.samples = target.samples();
            options.colorFormat = target.format();
            options.blend = LitMeshPipeline::Options::Blend::Alpha;
            options.cullMode = wgpu::CullMode::None;
            options.depthTest = options.depthWrite = false;
            LinePipeline::Options lineOptions;
            lineOptions.samples = target.samples();
            lineOptions.colorFormat = target.format();
            lineOptions.depthTest = false;
            if (!fills.initialize(options, error) || !borders.initialize(lineOptions, error))
                return false;
            samples = target.samples();
            format = target.format();
        }
        Eigen::Matrix4f projection = math::Ortho2D(0.0f, static_cast<float>(target.width()),
                                                   0.0f, static_cast<float>(target.height()));
        auto encoder = context.device().CreateCommandEncoder();
        auto pass = target.beginPass(encoder, {}, false);
        bool success;
        const std::array<Eigen::Vector2f, 4> positions{
            Eigen::Vector2f(rect.x, rect.y), Eigen::Vector2f(rect.x + rect.w, rect.y),
            Eigen::Vector2f(rect.x + rect.w, rect.y + rect.h), Eigen::Vector2f(rect.x, rect.y + rect.h),
        };
        if (rect.type == Rect::Type::BorderOnly)
        {
            auto color = rect.colors[0].linearize(context.linearRendering()).toVector4();
            std::array<LineSegment, 4> lines;
            for (std::size_t i = 0; i < lines.size(); ++i)
            {
                const auto& a = positions[i];
                const auto& b = positions[(i + 1) % positions.size()];
                lines[i] = { { a.x(), a.y(), 0 }, { b.x(), b.y(), 0 },
                             { color.x(), color.y(), color.z(), color.w() } };
            }
            LinePipeline::Parameters parameters;
            std::copy_n(projection.data(), 16, parameters.clipFromWorld.begin());
            parameters.viewport = { static_cast<float>(target.width()), static_cast<float>(target.height()) };
            parameters.width = rect.lw;
            success = borders.draw(pass, lines, parameters, error);
        }
        else
        {
            if (command.texture == nullptr && white == nullptr)
            {
                const std::array<std::byte, 4> pixel{ std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 }, std::byte{ 255 } };
                Texture2D::Options options;
                options.mipmaps = false;
                white = Texture2D::create(context, 1, 1, pixel, options, error);
                if (white == nullptr)
                {
                    pass.End();
                    return false;
                }
            }
            std::array<MeshVertex, 4> vertices;
            constexpr std::array<std::array<float, 2>, 4> uv{{
                { 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 },
            }};
            for (std::size_t i = 0; i < vertices.size(); ++i)
            {
                auto color = command.color;
                if (rect.hasColors)
                {
                    auto rgba = rect.colors[i].linearize(context.linearRendering()).toVector4();
                    std::copy_n(rgba.data(), 4, color.begin());
                }
                vertices[i] = { { positions[i].x(), positions[i].y(), 0 }, { 0, 0, 1 }, uv[i], color };
            }
            constexpr std::array<std::uint32_t, 6> indices{ 0, 1, 2, 0, 2, 3 };
            auto mesh = Mesh::create(context, vertices, indices, error);
            if (mesh == nullptr)
            {
                pass.End();
                return false;
            }
            LitMeshPipeline::Parameters parameters;
            parameters.lighting = LitMeshPipeline::Parameters::Lighting::Unlit;
            std::copy_n(projection.data(), 16, parameters.clipFromModel.begin());
            success = fills.draw(pass, *mesh, command.texture != nullptr ? *command.texture : *white, parameters, error);
        }
        pass.End();
        if (!success)
            return false;
        auto commands = encoder.Finish();
        context.queue().Submit(1, &commands);
        return true;
    }

    Context& context;
    std::vector<std::variant<Text, Rectangle, Script>> commands;
    std::array<float, 4> color{ 1, 1, 1, 1 };
    std::string error;
    int dpi{ 96 };
    float scale{ 1 };
    LitMeshPipeline fills;
    LinePipeline borders;
    ScriptPipeline scripts;
    engine::ScriptGraphics::Clip clip;
    std::shared_ptr<ScriptTexture> boundTexture;
    bool framePending{ false };
    std::unique_ptr<Texture2D> white;
    std::uint32_t samples{ 0 };
    wgpu::TextureFormat format{ wgpu::TextureFormat::Undefined };
};

OverlayRenderer::OverlayRenderer(Context& context) : Overlay(96), m_impl(std::make_shared<Impl>(context)) {}
OverlayRenderer::~OverlayRenderer() = default;

std::shared_ptr<TextureFont>
OverlayRenderer::loadFont(const std::filesystem::path& path, std::string& error)
{
    auto text = TextRenderer::create(m_impl->context, path, error, m_impl->dpi, m_impl->scale);
    if (text == nullptr)
        return nullptr;
    return std::make_shared<Impl::Font>(m_impl, std::move(text), path);
}

std::unique_ptr<Texture>
OverlayRenderer::loadTexture(const std::filesystem::path& path, Texture::AddressMode address,
                              Texture::MipMapMode mipmaps, std::string& error)
{
    error.clear();
    if (address != Texture::Wrap && address != Texture::EdgeClamp && address != Texture::BorderClamp)
    {
        error = "Invalid WebGPU script texture address mode.";
        return nullptr;
    }
    auto image = engine::Image::load(path, true);
    if (image == nullptr)
    {
        error = "Script texture image decoding failed.";
        return nullptr;
    }
    Texture2D::Options options;
    options.mipmaps = mipmaps == Texture::DefaultMipMaps;
    options.sRGB = m_impl->context.linearRendering();
    options.addressU = options.addressV = address == Texture::Wrap ? wgpu::AddressMode::Repeat : wgpu::AddressMode::ClampToEdge;
    auto texture = uploadImage(m_impl->context, *image, options, error);
    if (texture == nullptr)
        return nullptr;
    auto binding = std::make_shared<Impl::ScriptTexture>();
    binding->texture = std::move(texture);
    binding->address.fill(address == Texture::Wrap ? 1u : address == Texture::BorderClamp ? 2u : 0u);
    binding->filtering.addressModeU = binding->filtering.addressModeV = options.addressU;
    binding->filtering.minFilter = binding->filtering.magFilter = wgpu::FilterMode::Linear;
    binding->filtering.mipmapFilter = wgpu::MipmapFilterMode::Linear;
    binding->filtering.lodMaxClamp = options.mipmaps ? 32.0f : 0.0f;
    binding->sampler = m_impl->context.device().CreateSampler(&binding->filtering);
    return std::make_unique<Impl::TextureHandle>(m_impl, std::move(binding), image->getWidth(), image->getHeight());
}

std::unique_ptr<ImageOverlay>
OverlayRenderer::createImageOverlay(const std::filesystem::path& filename) const
{
    auto path = filename.is_relative() ? "images" / filename : filename;
    auto image = engine::Image::load(path, true);
    std::string error;
    std::unique_ptr<Texture2D> texture;
    if (image != nullptr)
    {
        Texture2D::Options options;
        options.mipmaps = false;
        options.sRGB = m_impl->context.linearRendering();
        options.addressU = options.addressV = wgpu::AddressMode::ClampToEdge;
        texture = uploadImage(m_impl->context, *image, options, error);
    }
    if (texture == nullptr)
    {
        util::GetLogger()->error("Could not load WebGPU image overlay {}: {}\n", path,
                                image == nullptr ? "image decoding failed" : error);
        return nullptr;
    }
    return std::make_unique<ImageOverlay>(
        std::make_unique<Impl::Image>(m_impl, std::move(texture), image->getWidth(), image->getHeight()));
}

#ifdef USE_FFMPEG
std::unique_ptr<VideoOverlay>
OverlayRenderer::createVideoOverlay(const std::filesystem::path& filename) const
{
    return std::make_unique<VideoOverlay>(filename, std::make_unique<Impl::Video>(m_impl));
}
#endif

bool
OverlayRenderer::setMetrics(int dpi, float scale, std::string& error)
{
    error.clear();
    if (dpi <= 0 || !std::isfinite(scale) || scale <= 0)
    {
        error = "Invalid WebGPU overlay DPI or text scale.";
        return false;
    }
    m_impl->dpi = dpi;
    m_impl->scale = scale;
    return true;
}

void OverlayRenderer::begin()
{
    if (!std::exchange(m_impl->framePending, false))
        m_impl->commands.clear();
    beginLayout(m_impl->dpi);
}
void OverlayRenderer::end() { flushText(); }

void OverlayRenderer::beginFrame()
{
    flushText();
    m_impl->commands.clear();
    m_impl->framePending = true;
    m_impl->clip.reset();
}

void OverlayRenderer::draw(Primitive primitive, std::span<const Vertex> vertices, const Parameters& parameters)
{
    if (parameters.textured && m_impl->boundTexture == nullptr)
    {
        m_impl->fail("A WebGPU script textured primitive requires a bound texture.");
        return;
    }
    const auto* binding = parameters.textured ? m_impl->boundTexture.get() : nullptr;
    ScriptPipeline::Sampling sampling;
    if (binding != nullptr)
    {
        std::copy_n(binding->address.begin(), 2, sampling.address.begin());
        sampling.filtering = {
            binding->filtering.magFilter == wgpu::FilterMode::Linear,
            binding->filtering.minFilter == wgpu::FilterMode::Linear,
            binding->filtering.mipmapFilter == wgpu::MipmapFilterMode::Linear,
            binding->filtering.lodMaxClamp > 0,
        };
    }
    m_impl->commands.emplace_back(Impl::Script{
        primitive, { vertices.begin(), vertices.end() }, parameters,
        binding != nullptr ? binding->texture : nullptr, binding != nullptr ? binding->sampler : nullptr,
        sampling, m_impl->clip,
    });
}

void OverlayRenderer::color(const std::array<float, 4>& color)
{
    setColor(color[0], color[1], color[2], color[3]);
}

void OverlayRenderer::clip(const Clip& clip)
{
    if (clip && ((*clip)[2] < 0 || (*clip)[3] < 0))
    {
        m_impl->fail("Invalid WebGPU script clip dimensions.");
        return;
    }
    m_impl->clip = clip;
}

bool OverlayRenderer::textureParameter(unsigned int name, int value)
{
    if (m_impl->boundTexture == nullptr)
        return false;
    auto& binding = *m_impl->boundTexture;
    auto filtering = binding.filtering;
    auto addressing = binding.address;
    switch (name)
    {
    case 0x2802: // GL_TEXTURE_WRAP_S
    case 0x2803: // GL_TEXTURE_WRAP_T
    {
        if (value != 0x2901 && value != 0x812f && value != 0x812d)
            return false;
        auto mode = value == 0x2901 ? wgpu::AddressMode::Repeat : wgpu::AddressMode::ClampToEdge;
        (name == 0x2802 ? filtering.addressModeU : filtering.addressModeV) = mode;
        addressing[name == 0x2802 ? 0 : 1] = value == 0x2901 ? 1u : value == 0x812d ? 2u : 0u;
        break;
    }
    case 0x2800: // GL_TEXTURE_MAG_FILTER
        if (value != 0x2600 && value != 0x2601)
            return false;
        filtering.magFilter = value == 0x2600 ? wgpu::FilterMode::Nearest : wgpu::FilterMode::Linear;
        break;
    case 0x2801: // GL_TEXTURE_MIN_FILTER
        if (value != 0x2600 && value != 0x2601 && (value < 0x2700 || value > 0x2703))
            return false;
        filtering.minFilter = (value == 0x2600 || value == 0x2700 || value == 0x2702)
            ? wgpu::FilterMode::Nearest : wgpu::FilterMode::Linear;
        filtering.mipmapFilter = value >= 0x2702 ? wgpu::MipmapFilterMode::Linear : wgpu::MipmapFilterMode::Nearest;
        filtering.lodMaxClamp = value >= 0x2700 ? 32.0f : 0.0f;
        break;
    default:
        return false;
    }
    binding.filtering = filtering;
    binding.address = addressing;
    binding.sampler = m_impl->context.device().CreateSampler(&binding.filtering);
    return m_impl->context.healthy();
}

void
OverlayRenderer::setColor(float r, float g, float b, float a)
{
    flushText();
    const std::array<float, 4> color{ r, g, b, a };
    if (!std::ranges::all_of(color, [](float value) { return std::isfinite(value) && value >= 0 && value <= 1; }))
    {
        m_impl->fail("Invalid WebGPU overlay color.");
        return;
    }
    auto linear = Color(r, g, b, a).linearize(m_impl->context.linearRendering()).toVector4();
    std::copy_n(linear.data(), 4, m_impl->color.begin());
}

void OverlayRenderer::setColor(const Color& color) { setColor(color.red(), color.green(), color.blue(), color.alpha()); }
void OverlayRenderer::setColor(const Color& color, float alpha) { setColor(color.red(), color.green(), color.blue(), alpha); }

void
OverlayRenderer::drawRectangle(const Rect& rect) const
{
    flushText();
    m_impl->commands.emplace_back(Impl::Rectangle{ rect, m_impl->color, nullptr });
}

bool
OverlayRenderer::render(const RenderTarget& target, std::string& error)
{
    error = m_impl->error;
    if (!error.empty())
        return false;
    if (target.width() == 0 || target.height() == 0 || !m_impl->context.healthy())
    {
        error = "Invalid WebGPU overlay target or unhealthy device.";
        return false;
    }
    const auto& commands = m_impl->commands;
    for (std::size_t i = 0; i < commands.size();)
    {
        if (const auto* rect = std::get_if<Impl::Rectangle>(&commands[i]); rect != nullptr)
        {
            if (!m_impl->drawRectangle(*rect, target, error))
                return false;
            ++i;
            continue;
        }
        if (const auto* script = std::get_if<Impl::Script>(&commands[i]); script != nullptr)
        {
            if (!m_impl->drawScript(*script, target, error))
                return false;
            ++i;
            continue;
        }
        const auto& first = std::get<Impl::Text>(commands[i]);
        std::vector<TextRenderer::ShapedRun> runs;
        do
        {
            const auto& text = std::get<Impl::Text>(commands[i]);
            runs.push_back({ text.text, text.baseline, text.color, engine::LabelHorizontalAlignment::Start,
                             text.transform, text.clip });
            ++i;
        }
        while (i < commands.size() && std::holds_alternative<Impl::Text>(commands[i]) &&
               std::get<Impl::Text>(commands[i]).renderer == first.renderer);
        if (!first.renderer->renderShaped(runs, target, error))
            return false;
    }
    if (!m_impl->context.healthy())
    {
        error = "WebGPU overlay rendering failed.";
        return false;
    }
    return true;
}

} // namespace celestia::render::webgpu
