// atmosphere.cpp
//
// Copyright (C) 2001-2026, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "atmosphere.h"

#include <algorithm>
#include <cmath>

bool
Atmosphere::hasValidScaleHeights() const noexcept
{
    return mieScaleHeight > 0.0f && std::isfinite(mieScaleHeight) &&
           rayleighScaleHeight > 0.0f && std::isfinite(rayleighScaleHeight);
}

bool
Atmosphere::hasValidScatteringParameters() const noexcept
{
    auto valid = [](const Eigen::Vector3f& coeff)
    {
        return coeff.allFinite() && coeff.minCoeff() >= 0.0f;
    };
    return mieScaleHeight > 0.0f && std::isfinite(mieScaleHeight) &&
           (rayleighScaleHeight == 0.0f || hasValidScaleHeights()) &&
           std::abs(miePhaseAsymmetry) < 1.0f &&
           valid(mieCoeff) && valid(mieAbsorption) && valid(rayleighCoeff) && valid(absorptionCoeff);
}

float
Atmosphere::getLegacyScaleHeight() const noexcept
{
    return hasValidScaleHeights() ? std::max(mieScaleHeight, rayleighScaleHeight) : mieScaleHeight;
}

Atmosphere
Atmosphere::modelExtinction(bool separateHeights) const
{
    Atmosphere result = *this;
    if (mieScaleHeight == 0 && mieCoeff.isZero(0) && mieAbsorption.isZero(0))
    {
        // An absent layer still needs a defined exponential in the beam integral.
        result.mieScaleHeight = rayleighScaleHeight;
    }
    else if (!separateHeights && hasValidScaleHeights())
    {
        // Match setAtmosphereParameters: conserve the vertical Mie column.
        const float merged = getLegacyScaleHeight();
        result.mieCoeff *= mieScaleHeight / merged;
        result.mieAbsorption *= mieScaleHeight / merged;
        result.rayleighScaleHeight = result.mieScaleHeight = merged;
    }
    return result;
}
