// Copyright (C) 2001-2003, Chris Laurel
// Copyright (C) 2026-present, Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>

#include <celengine/glsupport.h>
#include <celimage/image.h>
#include <celrender/capabilities.h>
#include <celrender/gl/texturebinding.h>
#include <celrender/sampledtexture.h>
#include <celutil/color.h>
#include <celutil/logger.h>

namespace celestia::gl
{

class SampledTexture final : public gpu::SampledTexture
{
    friend class DataTexture;
    using Image = engine::Image;
    using PixelFormat = engine::PixelFormat;
    using Sampler = gpu::Sampler;

public:
    SampledTexture(Type type, const Sampler& sampler) :
        target(textureTarget(type))
    {
        glGenTextures(1, &id);
        bind();
        configureSampler(sampler, [this](GLenum param, GLint value) { glTexParameteri(target, param, value); },
                         type == Type::Volume);
    }

    static void configureSampler(const Sampler& sampler, auto set, bool wrapR = true)
    {
        set(GL_TEXTURE_WRAP_S, address(sampler.wrapS));
        set(GL_TEXTURE_WRAP_T, address(sampler.wrapT));
        if (wrapR)
            set(GL_TEXTURE_WRAP_R, address(sampler.wrapS));
        set(GL_TEXTURE_MAG_FILTER, sampler.magFilter == Sampler::Filter::Linear ? GL_LINEAR : GL_NEAREST);
        set(GL_TEXTURE_MIN_FILTER, minFilter(sampler));
        if (EXT_texture_filter_anisotropic && sampler.anisotropy > 1)
            set(GL_TEXTURE_MAX_ANISOTROPY_EXT, std::min(sampler.anisotropy, maxTextureAnisotropy));
    }

    ~SampledTexture() override { glDeleteTextures(1, &id); }

    bool isSampleable() const override { return target != GL_TEXTURE_2D || initialized; }

    Type type() const override
    {
        return target == GL_TEXTURE_2D ? Type::Image2D : target == GL_TEXTURE_3D ? Type::Volume : Type::Cube;
    }

    void bind(gpu::TextureSlot slot = {}) const override { bindTexture(slot, target, id); }

    static void unbind(Type type, gpu::TextureSlot slot)
    {
        bindTexture(slot, textureTarget(type), 0);
    }

    void setBorderColor(Color color) override
    {
        bind();
        SetBorderColor(color, target);
    }

    void upload(const Image& image, Mipmaps mode, int face) override
    {
        if (!beginUpload(image.getWidth(), image.getHeight()) || !image.isValid() ||
            image.getMipLevelCount() <= 0 || (target == GL_TEXTURE_2D && face != 0) ||
            !supportsFormat(image.getFormat()))
            return;
        bind();
        const auto levels = mode == Mipmaps::Supplied ? image.getMipLevelCount() : 1;
        if (face == 0)
        {
            applyLegacyFormatSwizzle(image.getFormat());
            setMaxLevel(levels - 1);
            videoWidth = 0;
        }
        GLenum dest = target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : target;
        uploadLevels(image, dest, levels, mode == Mipmaps::Generate);
        initialized = true;
    }

    void generateMipmaps() override
    {
        bind();
        setMaxLevel(DefaultMaxLevel);
        glGenerateMipmap(target);
    }

    void updateR8(int x, int y, int width, int height, std::span<const std::uint8_t> pixels) override
    {
        if (target != GL_TEXTURE_2D || x < 0 || y < 0 || width <= 0 || height <= 0 ||
            pixels.size() / height < static_cast<std::size_t>(width))
            return;
        bind(0);
        GLint alignment;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexSubImage2D(target, 0, x, y, width, height, GL_RED, GL_UNSIGNED_BYTE, pixels.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
    }

    void uploadRGBA8(int width, int height, std::span<const std::uint8_t> pixels) override
    {
        if (!beginUpload(width, height) || target != GL_TEXTURE_2D ||
            pixels.size() / 4 / width < static_cast<std::size_t>(height))
            return;
        bind();
        applyLegacyFormatSwizzle(PixelFormat::RGBA);
        setMaxLevel(0);
        if (width == videoWidth && height == videoHeight)
        {
            glTexSubImage2D(target, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        }
        else
        {
            glTexImage2D(target, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
            videoWidth = width;
            videoHeight = height;
        }
        initialized = true;
    }

    void uploadR8Volume(int width, int height, int depth, std::span<const std::uint8_t> pixels) override
    {
        if (!beginUpload(width, height) || target != GL_TEXTURE_3D || depth <= 0 ||
            pixels.size() / depth / height < static_cast<std::size_t>(width))
            return;
        bind();
        setMaxLevel(0);
        GLint alignment;
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage3D(target, 0, GL_R8, width, height, depth, 0, GL_RED, GL_UNSIGNED_BYTE, pixels.data());
        glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
    }

    void uploadRGBA16F(int width, int height, int depth, std::span<const std::byte> pixels) override
    {
        if (!beginUpload(width, height) || depth <= 0 ||
            pixels.size() / (4 * sizeof(float)) / depth / height < static_cast<std::size_t>(width))
            return;
        bind();
        if (target == GL_TEXTURE_2D && depth == 1)
        {
            applyLegacyFormatSwizzle(PixelFormat::RGBA);
            setMaxLevel(0);
            videoWidth = 0;
            glTexImage2D(target, 0, GL_RGBA16F, width, height, 0, GL_RGBA, GL_FLOAT, pixels.data());
            initialized = true;
        }
        else if (target == GL_TEXTURE_3D)
        {
            setMaxLevel(0);
            glTexImage3D(target, 0, GL_RGBA16F, width, height, depth, 0, GL_RGBA, GL_FLOAT, pixels.data());
        }
    }

private:
    bool beginUpload(int width, int height)
    {
        // A rejected replacement must not expose the previous image to compute.
        initialized = false;
        return width > 0 && height > 0 &&
               (target != GL_TEXTURE_2D || (width <= maxTextureSize && height <= maxTextureSize));
    }

    // An independent sampler may request mipmaps even for a single-level upload.
    void setMaxLevel(GLint level)
    {
        if (maxLevel != level)
        {
            glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, level);
            maxLevel = level;
        }
    }

    static GLenum textureTarget(Type type)
    {
        if (type == Type::Volume)
            return GL_TEXTURE_3D;
        return type == Type::Cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
    }

    static GLint minFilter(const Sampler& sampler)
    {
        bool linear = sampler.minFilter == Sampler::Filter::Linear;
        switch (sampler.mipFilter)
        {
        case Sampler::MipFilter::Nearest: return linear ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;
        case Sampler::MipFilter::Linear:  return linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
        case Sampler::MipFilter::None:    return linear ? GL_LINEAR : GL_NEAREST;
        }
        return GL_LINEAR;
    }

    // When sRGB rendering is disabled, strip sRGB pixel formats to their
    // non-sRGB equivalents so the GPU does not linearize on sample.
    static PixelFormat effectiveFormat(PixelFormat format)
    {
        if (gpu::sRGBRendering())
            return format;

        switch (format)
        {
        case PixelFormat::sRGB:       return PixelFormat::RGB;
        case PixelFormat::sRGB8:      return PixelFormat::RGB8;
        case PixelFormat::sRGBA:      return PixelFormat::RGBA;
        case PixelFormat::sRGBA8:     return PixelFormat::RGBA8;
        case PixelFormat::sLuminance: return PixelFormat::Luminance;
        case PixelFormat::sLumAlpha:  return PixelFormat::LumAlpha;
        case PixelFormat::DXT1_sRGBA: return PixelFormat::DXT1;
        case PixelFormat::DXT3_sRGBA: return PixelFormat::DXT3;
        case PixelFormat::DXT5_sRGBA: return PixelFormat::DXT5;
        case PixelFormat::BC7_sRGBA:  return PixelFormat::BC7;
        default:                      return format;
        }
    }

public:
    static bool needsRGBAExpansion(PixelFormat format, [[maybe_unused]] bool needsMipmap)
    {
        format = effectiveFormat(format);
        switch (format)
        {
#ifdef GL_ES
        case PixelFormat::BGRA:
        case PixelFormat::BGR:
            return true;
#endif
        case PixelFormat::sRGB:
#ifdef GL_ES
            // GLES cannot generate mipmaps for three-channel sRGB.
            if (needsMipmap)
                return true;
#endif
            [[fallthrough]];
        case PixelFormat::RGB:
            return gl::expandRGB8ToRGBA8;
        case PixelFormat::Luminance:
        case PixelFormat::LumAlpha:
            return gl::expandLuminanceToRGBA8;
        case PixelFormat::sLuminance:
#ifdef GL_ES
            // GL_SR8 is filterable but not color-renderable.
            return !gl::EXT_texture_sRGB_R8 || needsMipmap;
#else
            return false; // Desktop GL accepts GL_RED uploads to sRGBA storage.
#endif
        case PixelFormat::sLumAlpha:
            return true; // GL_SRG8 would also decode the alpha channel.
        default:
            return false;
        }
    }

private:
    static GLenum getInternalFormat(PixelFormat format, [[maybe_unused]] bool needsMipmap = false)
    {
        format = effectiveFormat(format);
        if (format == PixelFormat::R8)
            return GL_R8;
#ifdef GL_ES
        switch (format)
        {
        case PixelFormat::RGBA:
        case PixelFormat::RG8:
        case PixelFormat::RGB:
        case PixelFormat::LumAlpha:
        case PixelFormat::Alpha:
        case PixelFormat::Luminance:
        case PixelFormat::DXT1:
        case PixelFormat::DXT3:
        case PixelFormat::DXT5:
        case PixelFormat::DXT1_sRGBA:
        case PixelFormat::DXT3_sRGBA:
        case PixelFormat::DXT5_sRGBA:
        case PixelFormat::BC7:
        case PixelFormat::BC7_sRGBA:
            return static_cast<GLenum>(format);
        case PixelFormat::sRGB:
            return static_cast<GLenum>(PixelFormat::sRGB8);
        case PixelFormat::sRGBA:
            return static_cast<GLenum>(PixelFormat::sRGBA8);
        case PixelFormat::sLuminance:
            return static_cast<GLenum>(PixelFormat::sR8);
        default:
            return GL_NONE;
        }
#else
        switch (format)
        {
        case PixelFormat::BGRA:
            return GL_RGBA;
        case PixelFormat::BGR:
            return GL_RGB;
        case PixelFormat::RGBA:
        case PixelFormat::RG8:
        case PixelFormat::RGB:
        case PixelFormat::DXT1:
        case PixelFormat::DXT3:
        case PixelFormat::DXT5:
        case PixelFormat::BC7:
        case PixelFormat::sRGB:
        case PixelFormat::sRGBA:
        case PixelFormat::DXT1_sRGBA:
        case PixelFormat::DXT3_sRGBA:
        case PixelFormat::DXT5_sRGBA:
        case PixelFormat::BC7_sRGBA:
            return static_cast<GLenum>(format);
        // GL_LUMINANCE/ALPHA/LUMINANCE_ALPHA were removed in 3.2 Core; map to
        // R8/RG8 + ApplyLegacyFormatSwizzle to keep legacy shader visibility.
        case PixelFormat::Luminance:
        case PixelFormat::Alpha:
            return GL_R8;
        case PixelFormat::LumAlpha:
            return GL_RG8;
        case PixelFormat::sLuminance:
            return gl::EXT_texture_sRGB_R8 && !needsMipmap ? static_cast<GLenum>(PixelFormat::sR8)
                                                           : GL_SRGB8_ALPHA8;
        default:
            return GL_NONE;
        }
#endif
    }

    static GLenum getExternalFormat(PixelFormat format)
    {
        format = effectiveFormat(format);
        if (format == PixelFormat::R8)
            return GL_RED;
        if (format == PixelFormat::RG8)
            return GL_RG;
#ifdef GL_ES
        switch (format)
        {
        case PixelFormat::sRGB:
        case PixelFormat::sRGB8:
            return GL_RGB;
        case PixelFormat::sRGBA:
        case PixelFormat::sRGBA8:
            return static_cast<GLenum>(PixelFormat::RGBA);
        case PixelFormat::sLuminance:
            return GL_RED;
        default:
            return getInternalFormat(format);
        }
#else
        switch (format)
        {
        case PixelFormat::RGBA:
        case PixelFormat::BGRA:
        case PixelFormat::RGB:
        case PixelFormat::BGR:
        case PixelFormat::DXT1:
        case PixelFormat::DXT3:
        case PixelFormat::DXT5:
        case PixelFormat::BC7:
            return static_cast<GLenum>(format);
        case PixelFormat::Luminance:
        case PixelFormat::sLuminance:
        case PixelFormat::Alpha:
            return GL_RED;
        case PixelFormat::LumAlpha:
            return GL_RG;
        case PixelFormat::sRGB:
        case PixelFormat::sRGB8:
            return static_cast<GLenum>(PixelFormat::RGB);
        case PixelFormat::sRGBA:
        case PixelFormat::sRGBA8:
            return static_cast<GLenum>(PixelFormat::RGBA);
        case PixelFormat::DXT1_sRGBA:
            return static_cast<GLenum>(PixelFormat::DXT1);
        case PixelFormat::DXT3_sRGBA:
            return static_cast<GLenum>(PixelFormat::DXT3);
        case PixelFormat::DXT5_sRGBA:
            return static_cast<GLenum>(PixelFormat::DXT5);
        case PixelFormat::BC7_sRGBA:
            return static_cast<GLenum>(PixelFormat::BC7);
        default:
            return GL_NONE;
        }
#endif
    }

    static GLenum address(Sampler::AddressMode addressMode)
    {
        switch (addressMode)
        {
        case Sampler::AddressMode::Wrap:
            return GL_REPEAT;

        case Sampler::AddressMode::Mirror:
            return GL_MIRRORED_REPEAT;

        case Sampler::AddressMode::EdgeClamp:
            return GL_CLAMP_TO_EDGE;

        case Sampler::AddressMode::BorderClamp:
#ifndef GL_ES
            return GL_CLAMP_TO_BORDER;
#else
            return GL_CLAMP_TO_BORDER_OES;
#endif
        }

        return 0;
    }

    static void SetBorderColor(Color borderColor, GLenum target)
    {
        float bc[4] = { borderColor.red(), borderColor.green(),
                        borderColor.blue(), borderColor.alpha() };
#ifndef GL_ES
        glTexParameterfv(target, GL_TEXTURE_BORDER_COLOR, bc);
#else
        glTexParameterfv(target, GL_TEXTURE_BORDER_COLOR_OES, bc);
#endif
    }

    // Restore legacy GL_LUMINANCE/ALPHA/LUMINANCE_ALPHA shader visibility via
    // texture swizzle, since those formats are gone in 3.2 Core. On GLES this is
    // also used for the GL_SR8 sLuminance fast path (single-channel sRGB).
    void applyLegacyFormatSwizzle(PixelFormat format)
    {
        format = effectiveFormat(format);
        constexpr std::array<GLint, 4> identity{ GL_RED, GL_GREEN, GL_BLUE, GL_ALPHA };
        auto swizzle = identity;
#ifndef GL_ES
        if (format == PixelFormat::Luminance)
        {
            swizzle = { GL_RED, GL_RED, GL_RED, GL_ONE };
        }
        else if (format == PixelFormat::Alpha)
        {
            swizzle = { GL_ZERO, GL_ZERO, GL_ZERO, GL_RED };
        }
        else if (format == PixelFormat::LumAlpha)
        {
            swizzle = { GL_RED, GL_RED, GL_RED, GL_GREEN };
        }
        else
#endif
        if (format == PixelFormat::sLuminance)
        {
            swizzle = { GL_RED, GL_RED, GL_RED, GL_ONE };
        }
        if (!swizzled && swizzle == identity)
            return;
        swizzled = swizzle != identity;
#ifndef GL_ES
        glTexParameteriv(target, GL_TEXTURE_SWIZZLE_RGBA, swizzle.data());
#else
        // GLES 3.0 lacks the vector form; set each channel individually.
        glTexParameteri(target, GL_TEXTURE_SWIZZLE_R, swizzle[0]);
        glTexParameteri(target, GL_TEXTURE_SWIZZLE_G, swizzle[1]);
        glTexParameteri(target, GL_TEXTURE_SWIZZLE_B, swizzle[2]);
        glTexParameteri(target, GL_TEXTURE_SWIZZLE_A, swizzle[3]);
#endif
    }

    static bool supportsFormat(PixelFormat format)
    {
        switch (effectiveFormat(format))
        {
        case PixelFormat::BC7:
        case PixelFormat::BC7_sRGBA:
            return gl::ARB_texture_compression_bptc;
        case PixelFormat::DXT1:
        case PixelFormat::DXT3:
        case PixelFormat::DXT5:
            return gl::EXT_texture_compression_s3tc;
        case PixelFormat::DXT1_sRGBA:
        case PixelFormat::DXT3_sRGBA:
        case PixelFormat::DXT5_sRGBA:
            return gl::EXT_texture_compression_s3tc && gl::EXT_texture_compression_s3tc_srgb;
#ifdef GL_ES
        case PixelFormat::sLuminance:
            return gl::EXT_texture_sRGB_R8;
#endif
        default:
            return getInternalFormat(format) != GL_NONE && getExternalFormat(format) != GL_NONE;
        }
    }

    static void uploadLevels(const Image& img, GLenum target, int levels, bool generate)
    {
        int internalFormat = getInternalFormat(img.getFormat(), generate);

        for (int mip = 0; mip < levels; mip++)
        {
            int mipWidth  = std::max(img.getWidth() >> mip, 1);
            int mipHeight = std::max(img.getHeight() >> mip, 1);

            if (img.isCompressed())
            {
                glCompressedTexImage2D(target,
                                       mip,
                                       internalFormat,
                                       mipWidth, mipHeight,
                                       0,
                                       img.getMipLevelSize(mip),
                                       img.getMipLevel(mip));
            }
            else
            {
                glTexImage2D(target, mip, internalFormat, mipWidth, mipHeight, 0,
                             getExternalFormat(img.getFormat()), GL_UNSIGNED_BYTE, img.getMipLevel(mip));
            }
        }
    }

    static constexpr GLint DefaultMaxLevel = 1000; // GL_TEXTURE_MAX_LEVEL initial value
    GLint maxLevel{ DefaultMaxLevel };
    GLuint id{ 0 };
    GLenum target;
    int videoWidth{ 0 };
    int videoHeight{ 0 };
    bool initialized{ false };
    bool swizzled{ false };
};

class DataTexture final : public gpu::DataTexture
{
public:
    static std::unique_ptr<DataTexture> create(Format format, int width, int height, gpu::Sampler sampler,
                                               std::span<const Region> initial, bool storageImage = false)
    {
        if (width <= 0 || height <= 0 || width > maxTextureSize || height > maxTextureSize)
            return nullptr;

        GLint previous;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
        for (int i = 0; i < 8; ++i)
        {
            auto error = glGetError();
            if (error == GL_NO_ERROR)
                break;
            util::GetLogger()->warn("GL error {} before data texture allocation\n", error);
        }
        sampler.mipFilter = gpu::Sampler::MipFilter::None;
        auto texture = std::make_unique<DataTexture>(format, width, height, sampler, storageImage);
        for (const auto& region : initial)
            texture->update(region);
        bindTexture({}, GL_TEXTURE_2D, previous);
        if (auto error = glGetError(); error != GL_NO_ERROR)
        {
            util::GetLogger()->error("Failed to allocate data texture (GL error {})\n", error);
            return nullptr;
        }
        return texture;
    }

    DataTexture(Format format, int width, int height, const gpu::Sampler& sampler, bool storageImage) :
        m_texture(gpu::SampledTexture::Type::Image2D, sampler),
        m_width(width), m_height(height),
        m_filterable(format != Format::RGBA32F)
    {
        GLint storage;
        switch (format)
        {
        case Format::R8:
            storage = GL_R8;
            m_channels = GL_RED;
            m_type = GL_UNSIGNED_BYTE;
            break;
        case Format::RG8:
            storage = GL_RG8;
            m_channels = GL_RG;
            m_type = GL_UNSIGNED_BYTE;
            break;
        case Format::RGBA16F:
        case Format::RGBA32F:
            storage = format == Format::RGBA16F ? GL_RGBA16F : GL_RGBA32F;
            m_channels = GL_RGBA;
            m_type = GL_FLOAT;
            break;
        }
        if (storageImage)
        {
            glTexStorage2D(GL_TEXTURE_2D, 1, storage, width, height);
            m_storageImage = m_texture.id;
        }
        else
            glTexImage2D(GL_TEXTURE_2D, 0, storage, width, height, 0, m_channels, m_type, nullptr);
    }

    GLuint storageImage() const { return m_storageImage; }
    bool filterable() const { return m_filterable; }
    void bind(gpu::TextureSlot slot = {}) const override { m_texture.bind(slot); }

    void update(const Region& region) override
    {
        const auto& [x, y, width, height, pixels] = region;
        if (x < 0 || y < 0 || width <= 0 || height <= 0 || x > m_width - width || y > m_height - height)
            return;
        const int components = m_channels == GL_RGBA ? 4 : m_channels == GL_RG ? 2 : 1;
        const int rowBytes = width * components * (m_type == GL_FLOAT ? sizeof(float) : 1);
        const auto pitch = (rowBytes + 3) & ~3;
        if (pixels.size() / pitch < static_cast<std::size_t>(height))
            return;
        bind();
        glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, width, height, m_channels, m_type, pixels.data());
    }

private:
    SampledTexture m_texture;
    GLuint m_storageImage{};
    int m_width;
    int m_height;
    bool m_filterable;
    GLenum m_channels;
    GLenum m_type;
};

} // namespace celestia::gl
