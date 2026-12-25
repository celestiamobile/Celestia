// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

namespace celestia::gl
{

#ifdef GL_ES
inline constexpr bool IsEmbedded = true;
#else
inline constexpr bool IsEmbedded = false;
#endif

inline constexpr int RequiredMinorVersion = IsEmbedded ? 0 : 3;
inline constexpr bool SupportsBGR = !IsEmbedded;

} // namespace celestia::gl
