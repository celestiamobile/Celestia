// videooverlay.cpp
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "videooverlay.h"

#ifdef USE_FFMPEG

#include "videoplayback.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

#include <celutil/fsutils.h>
#include <celutil/logger.h>
#include "glsupport.h"
#include "rectangle.h"
#include "render.h"
#include "texture.h"

using celestia::util::GetLogger;

namespace
{

class VideoFrameTexture : public Texture
{
public:
    // Allocates a GL texture sized w×h with bilinear filtering, clamp-to-edge
    // wrapping, and an initial RGBA upload from `initialPixels` (may be the
    // pre-allocated upload buffer; its contents will be replaced on the next
    // glTexSubImage2D call).  The GL handle is released by the destructor.
    VideoFrameTexture(int w, int h, const std::uint8_t* initialPixels)
        : Texture(w, h, /*alpha=*/true)
    {
        glGenTextures(1, &m_glName);
        glBindTexture(GL_TEXTURE_2D, m_glName);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h,
                     0, GL_RGBA, GL_UNSIGNED_BYTE, initialPixels);
    }

    ~VideoFrameTexture() override
    {
        if (m_glName != 0) glDeleteTextures(1, &m_glName);
    }

    VideoFrameTexture(const VideoFrameTexture&)            = delete;
    VideoFrameTexture& operator=(const VideoFrameTexture&) = delete;

    TextureTile getTile(int /*lod*/, int /*u*/, int /*v*/) override
    {
        return TextureTile(m_glName, 0.0f, 0.0f, 1.0f, 1.0f);
    }

    void bind() override
    {
        glBindTexture(GL_TEXTURE_2D, m_glName);
    }

private:
    GLuint m_glName { 0 };
};

class GLVideoBackend final : public VideoOverlay::Backend
{
public:
    explicit GLVideoBackend(Renderer* renderer) : m_renderer(renderer) {}
    bool upload(int width, int height, std::span<const std::uint8_t> pixels) override
    {
        if (m_texture == nullptr)
            m_texture = std::make_unique<VideoFrameTexture>(width, height, pixels.data());
        else
        {
            m_texture->bind();
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        }
        return true;
    }
    void draw(const celestia::Rect& rectangle) override
    {
        if (m_renderer == nullptr)
            return;
        auto rect = rectangle;
        rect.tex = m_texture.get();
        m_renderer->drawRectangle(rect, FisheyeOverrideMode::Disabled, m_renderer->getOrthoProjectionMatrix());
    }
    Texture* texture() const override { return m_texture.get(); }
    bool supportsTextureBinding() const override { return true; }
    bool canDraw() const override { return m_renderer != nullptr; }

private:
    Renderer* m_renderer;
    std::unique_ptr<VideoFrameTexture> m_texture;
};

// Number of decoded RGBA frames kept in the ring buffer.  3 gives the decoder
// one slot to write into while the render thread holds one for display and one
// is free as a spare.
constexpr int RING_SIZE = 3;

struct DecodedFrame
{
    std::vector<uint8_t> pixels;
    double pts    { -1.0 };
    double duration { 0.0 };
    bool   ready  { false };
    // Set on the first frame decoded after seeking back to the start so the
    // render thread knows to reset its playback clock.
    bool   looped { false };
};

// Bundles the FFmpeg objects that participate in decoding a single video
// stream.  Owned (and exclusively used) by the decoder thread once the
// containing VideoOverlay has started it.  The destructor releases every
// resource that was allocated, in the right order — moving this out of
// Impl turns a long manual cleanup block into a single member destruction.
class FFmpegContext
{
public:
    AVFormatContext* fmtCtx    { nullptr };
    AVCodecContext*  codecCtx  { nullptr };
    AVFrame*         frame     { nullptr };
    AVFrame*         rgbaFrame { nullptr };
    AVPacket*        packet    { nullptr };
    SwsContext*      swsCtx    { nullptr };
    int        videoStream { -1 };
    int        videoWidth  { 0 };
    int        videoHeight { 0 };
    celestia::engine::VideoTimeline timeline;
    AVPixelFormat pixelFormat { AV_PIX_FMT_NONE };

    FFmpegContext() = default;
    ~FFmpegContext();

    FFmpegContext(const FFmpegContext&)            = delete;
    FFmpegContext& operator=(const FFmpegContext&) = delete;
};

FFmpegContext::~FFmpegContext()
{
    if (swsCtx)   sws_freeContext(swsCtx);
    if (rgbaFrame)
    {
        av_freep(&rgbaFrame->data[0]);
        av_frame_free(&rgbaFrame);
    }
    if (frame)    av_frame_free(&frame);
    if (packet)   av_packet_free(&packet);
    if (codecCtx) avcodec_free_context(&codecCtx);
    if (fmtCtx)   avformat_close_input(&fmtCtx);
}

} // namespace

struct VideoOverlay::Impl
{
    // FFmpeg resources — exclusively used by the decoder thread once it is
    // running.  Owned by this sub-struct so cleanup is automatic.
    FFmpegContext ff;

    // Ring buffer shared between the decoder thread (writer) and the render
    // thread (reader).  Access is serialised by `mutex`.
    std::array<DecodedFrame, RING_SIZE> ring;
    // Scratch buffer used by the render thread to copy a frame out of the ring
    // before handing it to the backend. Owned exclusively by the render thread.
    std::vector<uint8_t>    uploadBuffer;
    std::mutex              mutex;
    std::condition_variable slotFree;   // decoder waits here when ring is full

    std::unique_ptr<Backend> backend;
    bool hasFrame{ false };

    // Decoder thread.
    std::thread       decoderThread;
    std::atomic<bool> stop { false };
    // Pending seek target in seconds; -1 means "no seek requested". The
    // render thread writes, the decoder thread reads-and-clears with
    // exchange(). Wake the decoder via slotFree after a write.
    std::atomic<double> seekRequest { -1.0 };
    // Render-thread only: wait for the displayed frame to expire before looping.
    bool loop { false };
    std::optional<double> frameEnd;
    // Zero while decoding, AVERROR_EOF on clean EOF, otherwise a decoder error.
    std::atomic<int> endStatus { 0 };

    ~Impl();

    bool open(const std::filesystem::path& path);
    void startDecoder();
    void decoderLoop();
    // Decode one video frame into rgbaFrame; returns an FFmpeg status code.
    // Called from the decoder thread only.
    int decodeOneFrame(double& outPts);

    // decoderLoop() helpers, called only by the decoder thread.
    bool processPendingSeek(std::optional<double>& seekTarget, double& lastPts);
    void parkAtEof();
    DecodedFrame* acquireFreeSlot();
    void publishFrame(DecodedFrame* slot, double pts, double endPts, bool afterSeek,
                      const uint8_t* pixels);

};

// ---------------------------------------------------------------------------
// Impl lifecycle
// ---------------------------------------------------------------------------

VideoOverlay::Impl::~Impl()
{
    // Signal the decoder thread to exit and wait for it.  This MUST happen
    // before FFmpeg state is destroyed (so the decoder isn't using any of
    // it) — explicit join here, then ~FFmpegContext runs as `ff` is
    // destroyed at the end of this scope.
    {
        std::scoped_lock lock(mutex);
        stop.store(true, std::memory_order_relaxed);
    }
    slotFree.notify_all();
    if (decoderThread.joinable())
        decoderThread.join();

}

bool VideoOverlay::Impl::open(const std::filesystem::path& path)
{
    if (avformat_open_input(&ff.fmtCtx, celestia::util::PathToString(path).c_str(), nullptr, nullptr) < 0)
    {
        GetLogger()->error("VideoOverlay: failed to open '{}'\n", path);
        return false;
    }

    if (avformat_find_stream_info(ff.fmtCtx, nullptr) < 0)
    {
        GetLogger()->error("VideoOverlay: no stream info in '{}'\n", path);
        return false;
    }

    ff.videoStream = av_find_best_stream(ff.fmtCtx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (ff.videoStream < 0)
    {
        GetLogger()->error("VideoOverlay: no video stream in '{}'\n", path);
        return false;
    }

    const AVStream* stream = ff.fmtCtx->streams[ff.videoStream];
    if (stream->time_base.num <= 0 || stream->time_base.den <= 0)
    {
        GetLogger()->error("VideoOverlay: invalid stream time base in '{}'\n", path);
        return false;
    }
    ff.timeline = {stream->time_base, stream->avg_frame_rate,
                   stream->start_time == AV_NOPTS_VALUE ? 0 : stream->start_time};

    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    if (!codec)
    {
        GetLogger()->error("VideoOverlay: no decoder for codec {}\n",
                           static_cast<int>(stream->codecpar->codec_id));
        return false;
    }

    ff.codecCtx = avcodec_alloc_context3(codec);
    if (!ff.codecCtx) return false;

    if (avcodec_parameters_to_context(ff.codecCtx, stream->codecpar) < 0) return false;

    if (avcodec_open2(ff.codecCtx, codec, nullptr) < 0)
    {
        GetLogger()->error("VideoOverlay: avcodec_open2 failed\n");
        return false;
    }

    ff.videoWidth  = ff.codecCtx->width;
    ff.videoHeight = ff.codecCtx->height;
    ff.pixelFormat = ff.codecCtx->pix_fmt;

    ff.frame     = av_frame_alloc();
    ff.rgbaFrame = av_frame_alloc();
    ff.packet    = av_packet_alloc();
    if (!ff.frame || !ff.rgbaFrame || !ff.packet) return false;

    int bufSize = av_image_get_buffer_size(AV_PIX_FMT_RGBA, ff.videoWidth, ff.videoHeight, 1);
    if (bufSize <= 0)
    {
        GetLogger()->error("VideoOverlay: invalid video dimensions in '{}'\n", path);
        return false;
    }
    auto* buf = static_cast<uint8_t*>(av_malloc(static_cast<size_t>(bufSize))); // NOSONAR S5350: av_image_fill_arrays takes uint8_t* (non-const)
    if (!buf) return false;

    av_image_fill_arrays(ff.rgbaFrame->data, ff.rgbaFrame->linesize,
                         buf, AV_PIX_FMT_RGBA, ff.videoWidth, ff.videoHeight, 1);

    ff.swsCtx = sws_getContext(ff.videoWidth, ff.videoHeight, ff.codecCtx->pix_fmt,
                            ff.videoWidth, ff.videoHeight, AV_PIX_FMT_RGBA,
                            SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!ff.swsCtx)
    {
        GetLogger()->error("VideoOverlay: sws_getContext failed\n");
        return false;
    }

    // Pre-allocate ring-buffer pixel storage and the render-thread upload
    // buffer now that we know the ff.frame size.
    auto frameBytes = static_cast<std::size_t>(bufSize);
    for (auto& f : ring)
        f.pixels.resize(frameBytes);
    uploadBuffer.resize(frameBytes);

    return true;
}

void VideoOverlay::Impl::startDecoder()
{
    decoderThread = std::thread(&Impl::decoderLoop, this);
}

// ---------------------------------------------------------------------------
// Decoder thread
// ---------------------------------------------------------------------------

int VideoOverlay::Impl::decodeOneFrame(double& outPts)
{
    while (true)
    {
        int ret = avcodec_receive_frame(ff.codecCtx, ff.frame);
        if (ret == AVERROR(EAGAIN))
        {
            if (stop.load() || seekRequest.load() >= 0.0) return AVERROR_EXIT;
            ret = celestia::engine::FeedVideoDecoder(ff.fmtCtx, ff.videoStream, ff.codecCtx, ff.packet);
            if (ret < 0) return ret;
            continue;
        }
        if (ret < 0) return ret;

        if (ff.frame->width != ff.videoWidth || ff.frame->height != ff.videoHeight ||
            ff.frame->format != ff.pixelFormat)
        {
            return AVERROR_INPUT_CHANGED;
        }
        if (sws_scale(ff.swsCtx, ff.frame->data, ff.frame->linesize, 0, ff.videoHeight,
                      ff.rgbaFrame->data, ff.rgbaFrame->linesize) != ff.videoHeight)
            return AVERROR_INVALIDDATA;

        const auto pts = ff.frame->best_effort_timestamp;
        if (pts != AV_NOPTS_VALUE) outPts = ff.timeline.seconds(pts);

        return 0;
    }
}

bool VideoOverlay::Impl::processPendingSeek(std::optional<double>& seekTarget, double& lastPts)
{
    double pending = seekRequest.exchange(-1.0, std::memory_order_acq_rel); // NOSONAR S6004: used after the if
    if (pending < 0.0) return false;

    auto ts = ff.timeline.seekTick(pending);
    int status = ts ? av_seek_frame(ff.fmtCtx, ff.videoStream, *ts, AVSEEK_FLAG_BACKWARD) : AVERROR(EINVAL);
    if (status < 0)
    {
        std::scoped_lock lock(mutex);
        if (seekRequest.load() < 0.0) endStatus.store(status == AVERROR_EOF ? AVERROR(EIO) : status);
        return false;
    }
    avcodec_flush_buffers(ff.codecCtx);
    lastPts   = pending;
    seekTarget = pending;
    endStatus.store(0, std::memory_order_release);
    return true;
}

void VideoOverlay::Impl::parkAtEof()
{
    std::unique_lock lock(mutex);
    slotFree.wait(lock, [this]
    {
        return stop.load() || seekRequest.load() >= 0.0;
    });
}

DecodedFrame* VideoOverlay::Impl::acquireFreeSlot()
{
    // Wait until a free slot is available in the ring buffer, or a seek
    // is requested, or we're being torn down.
    DecodedFrame* slot = nullptr;
    std::unique_lock lock(mutex);
    slotFree.wait(lock, [this, &slot]
    {
        if (stop.load()) return true;
        if (seekRequest.load(std::memory_order_acquire) >= 0.0) return true;
        for (auto& f : ring)
            if (!f.ready) { slot = &f; return true; }
        return false;
    });
    return slot;
}

void VideoOverlay::Impl::publishFrame(DecodedFrame* slot, double pts, double endPts, bool afterSeek,
                                      const uint8_t* pixels)
{
    std::scoped_lock lock(mutex);
    if (seekRequest.load() >= 0.0) return;
    std::memcpy(slot->pixels.data(), pixels, slot->pixels.size());
    slot->pts    = pts;
    slot->duration = endPts - pts;
    slot->looped = afterSeek;
    slot->ready  = true;
}

void VideoOverlay::Impl::decoderLoop()
{
    std::optional<double> seekTarget;
    std::vector<uint8_t> preroll;
    double lastPts = 0.0;

    while (!stop.load(std::memory_order_relaxed))
    {
        if (processPendingSeek(seekTarget, lastPts))
            preroll.clear();

        if (endStatus.load(std::memory_order_acquire) < 0)
        {
            parkAtEof();
            continue;
        }

        DecodedFrame* slot = acquireFreeSlot();
        if (stop.load()) break;
        if (slot == nullptr) continue;  // woken by a seek — go process it

        // Decode one ff.frame outside the lock — all FFmpeg resources are
        // exclusively owned by this thread.
        double pts = lastPts;
        if (int status = decodeOneFrame(pts); status < 0)
        {
            if (status == AVERROR_EOF && !preroll.empty())
                publishFrame(slot, std::min(*seekTarget, lastPts), lastPts, true, preroll.data());
            std::scoped_lock lock(mutex);
            if (seekRequest.load() < 0.0)
                endStatus.store(status, std::memory_order_release);
            continue;
        }
        lastPts = pts + ff.timeline.duration(*ff.frame);

        // A variable-rate image stays on screen until the next timestamp, even
        // when its nominal frame duration is shorter. Keep the last preroll image.
        if (seekTarget && pts < *seekTarget)
        {
            preroll.assign(ff.rgbaFrame->data[0], ff.rgbaFrame->data[0] + slot->pixels.size());
            continue;
        }
        if (seekTarget && pts > *seekTarget && !preroll.empty())
        {
            publishFrame(slot, *seekTarget, pts, true, preroll.data());
            seekTarget.reset();
            preroll.clear();
            slot = acquireFreeSlot();
            if (!slot) continue;
        }
        publishFrame(slot, seekTarget.value_or(pts), lastPts, seekTarget.has_value(), ff.rgbaFrame->data[0]);
        seekTarget.reset();
        preroll.clear();
    }
}

// ---------------------------------------------------------------------------
// VideoOverlay public API
// ---------------------------------------------------------------------------

VideoOverlay::VideoOverlay(const std::filesystem::path& path, Renderer* renderer)
    : VideoOverlay(path, std::make_unique<GLVideoBackend>(renderer))
{
}

VideoOverlay::VideoOverlay(const std::filesystem::path& path, std::unique_ptr<Backend> backend)
    : m_impl(std::make_unique<Impl>())
{
    if (backend == nullptr)
    {
        GetLogger()->error("VideoOverlay: no rendering backend supplied.\n");
        return;
    }
    m_impl->backend = std::move(backend);
    m_valid = m_impl->open(path);
    if (m_valid)
        m_impl->startDecoder();
}

VideoOverlay::~VideoOverlay() = default;

bool VideoOverlay::seek(double seconds)
{
    if (!m_valid || !std::isfinite(seconds)) return false;
    if (seconds < 0.0) seconds = 0.0;
    if (!m_impl->ff.timeline.seekTick(seconds)) return false;
    {
        std::scoped_lock lock(m_impl->mutex);
        m_impl->endStatus.store(0, std::memory_order_release);
        for (auto& frame : m_impl->ring) frame.ready = false;
        m_impl->seekRequest.store(seconds, std::memory_order_release);
    }
    m_impl->slotFree.notify_all();
    // Force the render thread to realign its playback clock on the next
    // frame even if decode finishes before that frame arrives.  Seeking
    // also revives a previously-finished overlay.
    m_startTime.reset();
    m_impl->frameEnd.reset();
    m_finished  = false;
    return true;
}

void VideoOverlay::setLoop(bool b)
{
    if (!m_valid) return;
    if (m_impl->loop == b) return;
    m_impl->loop = b;
    if (b && m_finished)
        seek(0.0);
}

void VideoOverlay::pause()
{
    if (!m_valid) return;
    m_paused = true;
}

void VideoOverlay::resume()
{
    if (!m_valid) return;
    m_paused       = false;
    m_pauseElapsed = -1.0;
}

void VideoOverlay::advanceClock(double currentTime)
{
    if (!m_startTime)
        m_startTime = currentTime;

    // While paused, hold the playback clock at the elapsed value it had
    // when pause() was first observed.  Frame selection still runs so
    // that seek-while-paused can land on the new frame, but with elapsed
    // frozen no untouched-by-seek future frames will match.
    if (m_paused)
    {
        if (m_pauseElapsed < 0.0) m_pauseElapsed = currentTime - *m_startTime;
        m_startTime = currentTime - m_pauseElapsed;
    }
    else
    {
        m_pauseElapsed = -1.0;
    }
}

bool VideoOverlay::pickFrame(double currentTime, double elapsed, bool& ringEmpty)
{
    // Find the ready frame with the highest PTS that does not exceed
    // elapsed.  Copy its pixels into the upload buffer so the decoder
    // thread can reuse the slot immediately without contending with the
    // backend upload.
    std::scoped_lock lock(m_impl->mutex);

    DecodedFrame* best = nullptr;
    for (auto& f : m_impl->ring)
    {
        if (!f.ready) continue;
        ringEmpty = false;
        if (f.looped)
        {
            // The old clock cannot be used to select frames on the new pass.
            best = &f;
            break;
        }
        if (f.pts > elapsed) continue;
        if (best == nullptr || f.pts > best->pts)
            best = &f;
    }

    if (best == nullptr) return false;
    m_impl->frameEnd = best->pts + best->duration;

    if (best->looped)
    {
        // Align the playback clock so that PTS=0 maps to now.  If a seek
        // landed while we're paused, refresh the freeze point so resume()
        // continues from the seeked-to position.
        m_startTime = currentTime - best->pts;
        if (m_paused) m_pauseElapsed = best->pts;
    }

    std::memcpy(m_impl->uploadBuffer.data(),
                best->pixels.data(),
                best->pixels.size());

    // Free this slot and every older one so the decoder can proceed.
    double uploadedPts = best->pts;
    for (auto& f : m_impl->ring)
        if (f.ready && f.pts <= uploadedPts)
            f.ready = false;

    return true;
}

void VideoOverlay::drawRect(int vpWidth, int vpHeight) const
{
    float xSize = (m_displayWidth  > 0.0f) ? m_displayWidth  : static_cast<float>(m_impl->ff.videoWidth);
    float ySize = (m_displayHeight > 0.0f) ? m_displayHeight : static_cast<float>(m_impl->ff.videoHeight);

    float left   = (static_cast<float>(vpWidth)  * (1.0f + m_offsetX) - xSize) / 2.0f;
    float bottom = (static_cast<float>(vpHeight) * (1.0f + m_offsetY) - ySize) / 2.0f;

    celestia::Rect r(left, bottom, xSize, ySize);
    r.colors.fill(Color::White);
    r.hasColors = true;
    m_impl->backend->draw(r);
}

int VideoOverlay::width() const { return m_impl->ff.videoWidth; }
int VideoOverlay::height() const { return m_impl->ff.videoHeight; }

Texture* VideoOverlay::updateFrame(double currentTime)
{
    return updatePlayback(currentTime) ? m_impl->backend->texture() : nullptr;
}

bool VideoOverlay::supportsTextureBinding() const
{
    return m_impl->backend != nullptr && m_impl->backend->supportsTextureBinding();
}

bool VideoOverlay::updatePlayback(double currentTime)
{
    if (!m_valid) return false;

    advanceClock(currentTime);
    double elapsed = m_paused ? m_pauseElapsed : currentTime - *m_startTime;

    // Once EOF is observed no more frames can arrive on this pass.
    const int endStatus = m_impl->endStatus.load();
    bool ringEmpty = true;
    if (pickFrame(currentTime, elapsed, ringEmpty))
    {
        m_impl->slotFree.notify_all();
        if (!m_impl->backend->upload(width(), height(), m_impl->uploadBuffer))
        {
            GetLogger()->error("VideoOverlay: backend frame upload failed.\n");
            m_valid = false;
            m_impl->stop.store(true);
            m_impl->slotFree.notify_all();
            return false;
        }
        m_impl->hasFrame = true;
    }

    if (!m_finished && !m_paused && endStatus < 0 && ringEmpty &&
        (!m_impl->frameEnd || elapsed >= *m_impl->frameEnd))
    {
        if (endStatus != AVERROR_EOF)
            GetLogger()->warn("VideoOverlay: playback stopped (FFmpeg error {})\n", endStatus);
        // A pass with no decodable frames must not spin retrying a failed rewind.
        if (endStatus != AVERROR_EOF || !m_impl->loop || !m_impl->frameEnd || !seek(0.0))
            m_finished = true;
    }

    return m_impl->hasFrame;
}

void VideoOverlay::render(double currentTime, int vpWidth, int vpHeight)
{
    if (m_impl->backend != nullptr && m_impl->backend->canDraw() && updatePlayback(currentTime))
        drawRect(vpWidth, vpHeight);
}

#endif // USE_FFMPEG
