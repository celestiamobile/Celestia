// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celengine/glsupport.h>
#include <celrender/sampledtexture.h>

namespace celestia::gl
{

class SamplerState final : public gpu::SamplerState
{
public:
    SamplerState() { glGenSamplers(1, &id); }
    ~SamplerState() override { glDeleteSamplers(1, &id); }

    GLuint id{};
};

} // namespace celestia::gl
