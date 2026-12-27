// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <bit>
#include <cstring>
#include <span>
#include <vector>

#include <Eigen/Core>

namespace celestia::gpu
{

inline bool validRaster(int w, int h, int d, std::size_t pixels, int limit)
{
    return w > 0 && h > 0 && d > 0 && std::max({ w, h, d }) <= limit &&
           pixels / d / h >= static_cast<std::size_t>(w);
}

inline std::vector<Eigen::half> halfPixels(std::span<const std::byte> data, std::size_t count)
{
    std::vector<Eigen::half> result(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        float value;
        std::memcpy(&value, data.data() + i * sizeof(float), sizeof(float));
        result[i] = Eigen::half(value);
    }
    return result;
}

// The raster is immutable. Build its volume levels once during upload, using
// mipmap3d.wgsl's overlap weights even for odd dimensions and single slices.
template<typename Write>
bool uploadVolumeLevels(int w, int h, int d, std::vector<Eigen::half> pixels, Write write)
{
    using Pixel = Eigen::Matrix<Eigen::half, 4, 1>;
    for (unsigned int level = 0; ; ++level)
    {
        if (!write(level, w, h, d, pixels.data()))
            return false;
        if (w == 1 && h == 1 && d == 1)
            return true;
        const int nw = std::max(1, w / 2), nh = std::max(1, h / 2), nd = std::max(1, d / 2);
        std::vector<Eigen::half> next(std::size_t(nw) * nh * nd * 4);
        auto axis = [](int i, int size, int target, auto sample)
        {
            int start = i * size, end = start + size;
            for (int j = start / target; j * target < end; ++j)
            {
                int overlap = std::min(end, (j + 1) * target) - std::max(start, j * target);
                sample(j, float(overlap) / float(size));
            }
        };
        for (int z = 0; z < nd; ++z)
            for (int y = 0; y < nh; ++y)
                for (int x = 0; x < nw; ++x)
                {
                    Eigen::Vector4f sum = Eigen::Vector4f::Zero();
                    axis(z, d, nd, [&](int k, float wz) {
                        axis(y, h, nh, [&](int j, float wy) {
                            axis(x, w, nw, [&](int i, float wx) {
                                const auto* p = pixels.data() + ((std::size_t(k) * h + j) * w + i) * 4;
                                sum += Eigen::Map<const Pixel>(p).cast<float>() * (wx * wy * wz);
                            });
                        });
                    });
                    Eigen::Map<Pixel>(next.data() + ((std::size_t(z) * nh + y) * nw + x) * 4) = sum.cast<Eigen::half>();
                }
        pixels = std::move(next);
        w = nw;
        h = nh;
        d = nd;
    }
}

} // namespace celestia::gpu
