// SPDX-License-Identifier: GPL-2.0-or-later
@group(0) @binding(0) var tex: texture_2d<f32>;

@fragment fn fs(@builtin(position) pixel: vec4f) -> @location(0) vec4f {
    const grid = 256u;
    let size = textureDimensions(tex);
    let coord = vec2u(pixel.xy);
    let start = coord * size / grid;
    let end = (coord + 1u) * size / grid;
    var sum = 0.0;
    var squared = 0.0;
    var peak = 0.0;
    for (var y = start.y; y < end.y; y++) {
        for (var x = start.x; x < end.x; x++) {
            // Partition from the bottom as in GL, including partial tiles.
            let rgb = textureLoad(tex, vec2u(x, size.y - 1u - y), 0).rgb;
            if any((bitcast<vec3u>(rgb) & vec3u(0x7fffffffu)) > vec3u(0x7f800000u)) { continue; }
            let c = clamp(rgb, vec3f(0), vec3f(65504));
            peak = max(peak, max(c.r, max(c.g, c.b)));
            let lum = dot(c, vec3f(0.2126, 0.7152, 0.0722));
            sum += lum;
            squared += lum * lum;
        }
    }
    let d = pixel.xy / f32(grid) * 2.0 - 1.0;
    let weight = 0.25 + 0.75 * exp(-1.5 * dot(d, d));
    let scale = 16384.0 / (f32(size.x) * f32(size.y));
    if sum <= 0.0 { return vec4f(0, 0, -60, peak); }
    let lum = squared / sum;
    let flux = sum * scale * weight;
    return vec4f(log2(lum), (sum / lum) * scale * weight, max(log2(flux), -60.0), peak);
}
