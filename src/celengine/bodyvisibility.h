// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include "body.h"
#include "renderflags.h"

namespace celestia::engine
{

BodyClassification bodyVisibilityMask(RenderFlags);
bool isBodyVisible(const Body*, BodyClassification);

} // namespace celestia::engine
