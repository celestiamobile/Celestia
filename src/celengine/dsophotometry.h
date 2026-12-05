// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

namespace celestia::engine::detail
{

double dsoIrradianceScale(double distanceLightYears);
float dsoDisplayBrightness(double logReferenceIrradiance, double irradianceScale,
                           double averageLogIrradiance, double minimumLogIrradiance, float correction);

} // namespace celestia::engine::detail
