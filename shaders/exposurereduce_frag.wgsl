// SPDX-License-Identifier: GPL-2.0-or-later
@group(0) @binding(0) var tex: texture_2d<f32>;

@fragment fn fs(@builtin(position) pixel: vec4f) -> @location(0) vec4f {
    let col = i32(pixel.x);
    let height = i32(textureDimensions(tex).y);
    if col == 16 {
        var sums = vec3f(0);
        var peak = 0.0;
        for (var y = 0; y < height; y++) {
            let row = textureLoad(tex, vec2i(col, y), 0);
            sums += select(vec3f(0), exp2(row.rgb), row.rgb > vec3f(-60));
            peak = max(peak, row.a);
        }
        return vec4f(log2(max(sums, vec3f(exp2(-60.0)))), peak);
    }
    var bins = vec4f(0);
    for (var y = 0; y < height; y++) {
        bins += textureLoad(tex, vec2i(col, y), 0);
    }
    return bins;
}
