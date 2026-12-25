// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <map>
#include <optional>
#include <string>

namespace celestia::gpu
{

bool sRGBRendering() noexcept;
void setSRGBRendering(bool) noexcept;
// Linear scene passes must not change another renderer's output policy.
class ScopedLinearRendering
{
public:
    explicit ScopedLinearRendering(bool enabled = true) noexcept;
    ~ScopedLinearRendering();
    ScopedLinearRendering(const ScopedLinearRendering&) = delete;
    ScopedLinearRendering& operator=(const ScopedLinearRendering&) = delete;

private:
    std::optional<bool> previous;
};
unsigned int maxSamples() noexcept;
bool colorBufferHalfFloat() noexcept;
bool dualSourceBlending() noexcept;
bool supportsWireframe() noexcept;
int maxPointSize() noexcept;
float maxLineWidth() noexcept;
bool getInfo(std::map<std::string, std::string>&);
void clearErrors();
bool hasError();

#ifdef DEPTH_STATE_DEBUG
void logDepthState();
#endif

} // namespace celestia::gpu
