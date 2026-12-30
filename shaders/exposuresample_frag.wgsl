// SPDX-License-Identifier: GPL-2.0-or-later
@group(0) @binding(0) var tex: texture_2d<f32>;

@fragment fn fs(@builtin(position) pixel: vec4f) -> @location(0) vec4f {
    return sampleTile(vec2u(pixel.xy));
}
