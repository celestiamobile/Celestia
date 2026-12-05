// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <array>
#include <cstdint>

#include <webgpu/webgpu_cpp.h>

#include "shadows.h"

namespace celestia::render::webgpu
{

struct ScatteringParameters
{
    std::array<float, 16> atmosphereFromView{
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1,
    };
    std::array<float, 4> radiusScaleHeights{ 0, 1, 1, 1 };
    std::array<float, 4> mieRayleigh{ 0, 0, 0, 0 };
    std::array<float, 4> absorptionPhase{ 0, 0, 0, 0 };
    std::array<float, 4> lightDirection{ 0, 0, 1, 0 };
    std::array<float, 4> lightColor{ 1, 1, 1, 0 };
    std::array<float, 4> integration{ 3, 0, 0, 0 };
    EclipseShadows eclipses;
    RingShadowParameters rings;
    std::array<AdditionalLight, 7> additionalLights;

    bool valid() const;
};

static_assert(sizeof(ScatteringParameters) == 2800);

struct ScatteringSpecialization
{
    explicit ScatteringSpecialization(const ScatteringParameters&);
    std::uint32_t key;
    std::array<wgpu::ConstantEntry, 9> constants;
};

} // namespace celestia::render::webgpu
