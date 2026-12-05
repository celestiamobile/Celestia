// Copyright (C) 2026-present, Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <cstddef>
#include <span>
#include <string>

#include <webgpu/webgpu_cpp.h>

namespace celestia::render::webgpu
{

class Context;

wgpu::Buffer uploadBuffer(Context&, std::span<const std::byte>, wgpu::BufferUsage, std::string& error);

} // namespace celestia::render::webgpu
