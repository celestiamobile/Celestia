// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include <celengine/videoplayback.h>
#include <doctest.h>
#include <cmath>

TEST_CASE("Video timestamps use the stream origin without overflowing or losing frame offsets")
{
    celestia::engine::VideoTimeline timeline{{1, 1000}, {25, 1}, INT64_MAX - 1000};
    CHECK(timeline.seekTick(1.0) == INT64_MAX);
    CHECK_FALSE(timeline.seekTick(2.0).has_value());
    CHECK_FALSE(timeline.seekTick(1e300).has_value());
    CHECK(timeline.seconds(INT64_MAX - 999) == doctest::Approx(0.001));
    timeline.start = -5000;
    CHECK(timeline.seekTick(0.25) == -4750);
    CHECK(timeline.seconds(-4750) == doctest::Approx(0.25));
    timeline = {{1, 12800}, {25, 1}, 0};
    CHECK(timeline.seconds(17920) == 1.4); // Exact frame boundary for a paused seek.
    timeline = {{1, 30}, {30, 1}, 0};
    CHECK(timeline.seekTick(std::nextafter(0.1, 0.0)) == 2);
}

TEST_CASE("Video frame duration falls back to frame rate rather than a single stream tick")
{
    celestia::engine::VideoTimeline timeline{{1, 90000}, {25, 1}, 0};
    AVFrame frame{};
    CHECK(timeline.duration(frame) == doctest::Approx(0.04));
#if LIBAVUTIL_VERSION_MAJOR >= 58
    frame.duration = 9000;
#else
    frame.pkt_duration = 9000;
#endif
    CHECK(timeline.duration(frame) == doctest::Approx(0.1));
}
