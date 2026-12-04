// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <optional>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace celestia::engine
{

struct VideoTimeline
{
    AVRational timeBase{};
    AVRational frameRate{};
    int64_t start{};

    std::optional<int64_t> seekTick(double seconds) const
    {
        const double ticks = seconds / av_q2d(timeBase);
        if (!(ticks >= 0.0 && ticks < 0x1p63)) return std::nullopt;
        const auto offset = static_cast<int64_t>(ticks);
        if (start > INT64_MAX - offset) return std::nullopt;
        const auto pts = start + offset;
        return offset > 0 && this->seconds(pts) > seconds ? pts - 1 : pts;
    }

    double seconds(int64_t pts) const
    {
        // Subtract before converting to double; signed subtraction can overflow.
        const auto p = static_cast<uint64_t>(pts), s = static_cast<uint64_t>(start);
        const double ticks = pts >= start ? static_cast<double>(p - s) : -static_cast<double>(s - p);
        return ticks * timeBase.num / timeBase.den;
    }

    double duration(const AVFrame& frame) const
    {
#if LIBAVUTIL_VERSION_MAJOR >= 58
        const auto ticks = frame.duration;
#else
        const auto ticks = frame.pkt_duration;
#endif
        if (ticks > 0) return static_cast<double>(ticks) * av_q2d(timeBase);
        if (frameRate.num > 0 && frameRate.den > 0) return av_q2d(av_inv_q(frameRate));
        return av_q2d(timeBase);
    }
};

// Called only when the decoder needs input. A null packet drains delayed
// frames; the caller continues receiving frames until the decoder reports EOF.
inline int FeedVideoDecoder(AVFormatContext* input, int stream, AVCodecContext* decoder, AVPacket* packet)
{
    int ret = av_read_frame(input, packet);
    if (ret == AVERROR_EOF)
        return avcodec_send_packet(decoder, nullptr);
    if (ret < 0)
        return ret;
    if (packet->stream_index == stream)
        ret = avcodec_send_packet(decoder, packet);
    av_packet_unref(packet);
    return ret == AVERROR_INVALIDDATA ? 0 : ret;
}

} // namespace celestia::engine
