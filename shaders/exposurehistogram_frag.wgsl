// SPDX-License-Identifier: GPL-2.0-or-later
@fragment fn fs(@builtin(position) pixel: vec4f) -> @location(0) vec4f {
    let col = i32(pixel.x);
    let y = i32(pixel.y);
    let width = i32(textureDimensions(tex).x);
    if col == 16 {
        let whiteEV = log2(p.whiteRadiance) + p.cameraEV;
        var sums = vec3f(0);
        var peak = 0.0;
        for (var x = 0; x < width; x++) {
            let tile = textureLoad(tex, vec2i(x, y), 0);
            peak = max(peak, tile.a);
            if tile.g > 0.0 {
                let light = exp2(min(tile.r - whiteEV, 0.0));
                let visibility = min(light * 64.0, 1.0);
                let weight = tile.g * visibility * visibility;
                sums += vec3f(weight, weight * light, exp2(tile.b));
            }
        }
        return vec4f(log2(max(sums, vec3f(exp2(-60.0)))), peak);
    }
    let centers = f32(col * 4) + vec4f(0, 1, 2, 3);
    let offset = p.cameraEV - 24.0;
    var bins = vec4f(0);
    for (var x = 0; x < width; x++) {
        let tile = textureLoad(tex, vec2i(x, y), 0);
        let pos = clamp(tile.r - offset, 0.0, 63.0);
        bins += tile.g * max(1.0 - abs(vec4f(pos) - centers), vec4f(0));
    }
    return bins;
}
