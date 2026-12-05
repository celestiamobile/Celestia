// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstdint>

namespace celestia::engine
{

enum class LabelHorizontalAlignment : std::uint8_t
{
    Center,
    Start,
    End,
};

enum class LabelVerticalAlignment : std::uint8_t
{
    Center,
    Bottom,
    Top,
};

} // namespace celestia::engine
