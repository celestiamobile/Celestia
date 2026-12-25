#include "gltftexture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include <celimage/image.h>
#include <celimage/imageformats.h>
#include <celutil/color.h>
#include <celutil/filetype.h>
#include <celutil/logger.h>
#include "texmanager.h"

namespace celestia::engine
{
namespace
{
int srgbChannels(PixelFormat format)
{
    switch (format)
    {
    case PixelFormat::sRGB:
    case PixelFormat::sRGB8:
    case PixelFormat::sRGBA:
    case PixelFormat::sRGBA8:
        return 3;
    case PixelFormat::sLuminance:
    case PixelFormat::sLumAlpha:
        return 1;
    default:
        return 0;
    }
}

// Lookup tables keep transfer-function powers out of the resize loop.
struct TransferTables
{
    std::array<std::uint16_t, 256> linear;
    std::array<std::byte, 65536> srgb;

    TransferTables()
    {
        for (std::size_t i = 0; i < linear.size(); ++i)
            linear[i] = static_cast<std::uint16_t>(std::lround(Color::linearizeScalar(i / 255.0f) * 65535));
        for (std::size_t i = 0; i < srgb.size(); ++i)
        {
            float c = i / 65535.0f;
            float encoded = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
            srgb[i] = static_cast<std::byte>(std::lround(encoded * 255));
        }
    }
};
}

util::TextureHandle
TexturePaths::getModelTexture(const std::filesystem::path& path, TextureFlags flags,
                              GltfTextureOptions options, EncodedImage& bytes)
{
    // Model-relative and embedded images have no lores/medres/hires variants.
    std::scoped_lock lock(m_mutex);
    auto [image, added] = m_modelImages.try_emplace(std::make_pair(path, options),
                                                   static_cast<PathSetIndex>(m_pathSets.size()));
    if (added)
    {
        m_pathSets.emplace_back().fill(static_cast<PathIndex>(m_paths.size()));
        m_paths.push_back(path);
        m_gltfOptions.emplace(image->second, options);
    }
    if (bytes)
    {
        // Models own the payload; pending texture decodes take a strong reference in getInfo().
        auto& slot = m_encoded[path];
        if (auto existing = slot.lock())
            bytes = std::move(existing);
        else
            slot = bytes;
    }
    return registerTexture(Info(image->second, flags | TextureFlags::Mesh, 0.0f));
}

std::unique_ptr<Image>
decodeGltfImage(const TextureInfo& info)
{
    if (info.gltf.type == ContentType::PNG)
        return info.encoded ? LoadPNGImage(*info.encoded, info.path) : LoadPNGImage(info.path);
    if (info.gltf.type == ContentType::JPEG)
        return info.encoded ? LoadJPEGImage(*info.encoded, info.path) : LoadJPEGImage(info.path);
    return nullptr;
}

std::unique_ptr<Image>
fitMeshTexture(std::unique_ptr<Image> image, int maxSize)
{
    if (!image || maxSize <= 0)
        return image;
    // Mesh UVs can span arbitrary tile boundaries. Bind one image, never a TiledTexture.
    int width = image->getWidth();
    int height = image->getHeight();
    int level = 0;
    while (std::max(width, height) > maxSize)
    {
        width = std::max(1, width / 2);
        height = std::max(1, height / 2);
        ++level;
    }
    if (level == 0)
        return image;
    if (level < image->getMipLevelCount())
    {
        auto result = std::make_unique<Image>(image->getFormat(), width, height, image->getMipLevelCount() - level);
        result->setSourceAlpha(image->hasSourceAlpha());
        if (!result->isValid())
            return nullptr;
        for (int i = 0; i < result->getMipLevelCount(); ++i)
            std::memcpy(result->getMipLevel(i), image->getMipLevel(i + level), result->getMipLevelSize(i));
        return result;
    }
    if (image->isCompressed())
    {
        util::GetLogger()->error("Oversized compressed mesh texture has no usable mip level\n");
        return nullptr;
    }
    auto result = std::make_unique<Image>(image->getFormat(), width, height);
    result->setSourceAlpha(image->hasSourceAlpha());
    if (!result->isValid())
        return nullptr;
    const int channels = image->getComponents();
    const int colorChannels = srgbChannels(image->getFormat());
    static const TransferTables tables;
    for (int y = 0; y < height; ++y)
    {
        int y0 = y * image->getHeight() / height;
        int y1 = (y + 1) * image->getHeight() / height;
        auto* dst = result->getPixelRow(y);
        for (int x = 0; x < width; ++x)
        {
            int x0 = x * image->getWidth() / width;
            int x1 = (x + 1) * image->getWidth() / width;
            int count = (y1 - y0) * (x1 - x0);
            for (int c = 0; c < channels; ++c)
            {
                std::uint64_t sum = 0;
                for (int row = y0; row < y1; ++row)
                {
                    const auto* src = image->getPixelRow(row);
                    for (int col = x0; col < x1; ++col)
                    {
                        auto sample = std::to_integer<unsigned>(src[col * channels + c]);
                        sum += c < colorChannels ? tables.linear[sample] : sample;
                    }
                }
                auto mean = (sum + count / 2) / count;
                *dst++ = c < colorChannels ? tables.srgb[mean] : static_cast<std::byte>(mean);
            }
        }
    }
    return result;
}
}
