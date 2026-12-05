// videooverlay.h
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#ifdef USE_FFMPEG

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>

class Renderer;
class Texture;
namespace celestia { class Rect; }

// VideoOverlay plays a video file as a 2D screen overlay using FFmpeg for
// decoding. A worker decodes frames and the render thread uploads them to a
// backend texture. Looping is optional. Audio is not handled here.
class VideoOverlay
{
public:
    // Opaque handle assigned by Hud::addVideoOverlay at insertion time.
    // 0 is reserved as "no id."
    using Id = std::uint64_t;

    class Backend
    {
    public:
        virtual ~Backend() = default;
        virtual bool upload(int width, int height, std::span<const std::uint8_t>) = 0;
        virtual void draw(const celestia::Rect&) = 0;
        virtual Texture* texture() const { return nullptr; }
        virtual bool supportsTextureBinding() const { return false; }
        virtual bool canDraw() const { return true; }
    };

    VideoOverlay(const std::filesystem::path& path, Renderer* renderer);
    VideoOverlay(const std::filesystem::path& path, std::unique_ptr<Backend>);
    ~VideoOverlay();

    VideoOverlay()               = delete;
    VideoOverlay(VideoOverlay&)  = delete;
    VideoOverlay(VideoOverlay&&) = delete;

    // Advance playback to currentTime and draw the current frame. currentTime
    // is Celestia's real-time clock (seconds), matching what ImageOverlay
    // receives.
    void render(double currentTime, int vpWidth, int vpHeight);
    // Render-thread only. Null until the decoder supplies its first frame.
    Texture* updateFrame(double currentTime);
    bool supportsTextureBinding() const;
    int width() const;
    int height() const;

    void setOffset(float x, float y) { m_offsetX = x; m_offsetY = y; }
    // Override the drawn size in pixels. 0 on either axis uses the video's
    // native dimension for that axis.
    void setSize(float w, float h) { m_displayWidth = w; m_displayHeight = h; }

    // Seek to `seconds` from the start of the video. Asynchronously signals
    // the decoder thread; the next frame to be displayed will be at or just
    // before the requested time, and the playback clock is then realigned so
    // playback continues from that point. Negative values clamp to 0.
    // Returns false if the target cannot be represented in stream ticks.
    bool seek(double seconds);

    // When true the video loops back to the beginning on EOF.
    // When false, decoding stops at EOF and the last decoded frame remains
    // on screen until the overlay is removed or seek() is called.
    void setLoop(bool b);

    // Pause/resume playback. While paused the currently-displayed frame stays
    // on screen; the decoder thread continues to fill the ring buffer until
    // it is full and then blocks naturally.  seek() still works while paused
    // and lands on the seeked-to frame without resuming playback.
    void pause();
    void resume();
    void pause(double currentTime)
    {
        pause();
        advanceClock(currentTime);
    }
    void resume(double currentTime)
    {
        if (!m_paused) return;
        advanceClock(currentTime);
        resume();
    }
    bool isPaused() const { return m_paused; }

    // True once a non-looping video has played all the way through and the
    // last frame has been displayed.  Hud uses this to auto-remove the
    // overlay after EOF. A pass that produces no frames also ends playback.
    bool isFinished() const { return m_finished; }

    void setId(Id id) { m_id = id; }
    Id   id()    const { return m_id; }
    bool isValid() const { return m_valid; }

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;

    // render() helpers, split out to keep render() readable.
    void advanceClock(double currentTime);
    bool updatePlayback(double currentTime);
    bool pickFrame(double currentTime, double elapsed, bool& ringEmpty);
    void drawRect(int vpWidth, int vpHeight) const;

    float  m_offsetX       { 0.0f };
    float  m_offsetY       { 0.0f };
    float  m_displayWidth  { 0.0f };
    float  m_displayHeight { 0.0f };
    std::optional<double> m_startTime; // Clock origin can be negative after a forward seek.
    // Frozen elapsed value while paused.  -1 means "not currently paused or
    // pause hasn't been observed by render() yet."
    double m_pauseElapsed  { -1.0 };
    bool   m_paused        { false };
    // Set once by render() when a non-looping video has shown its last
    // frame.  Hud polls this to schedule auto-removal.
    bool   m_finished      { false };
    Id     m_id            { 0 };
    bool   m_valid         { false };
};

#endif // USE_FFMPEG
