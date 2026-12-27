// SPDX-License-Identifier: GPL-2.0-or-later
struct FontInstance {
    position: vec2f,
    size: vec2f,
    texCoord: vec2f,
    texSize: vec2f,
    color: vec4f,
}
struct AnnotationText {
    mvp: mat4x4f,
    viewOrigin: vec4f,
    glyphs: array<FontInstance, 128>,
}
struct Glyph {
    @builtin(position) position: vec4f,
    @location(0) texCoord: vec2f,
    @location(1) color: vec4f,
}
@group(0) @binding(0) var atlasTex: texture_2d<f32>;
@group(0) @binding(1) var<uniform> text: AnnotationText;
@group(0) @binding(2) var atlasSampler: sampler;
@group(0) @binding(5) var depthTex: texture_depth_2d;

@vertex fn vs(@location(0) corner: vec2f, @builtin(instance_index) index: u32) -> Glyph {
    let glyph = text.glyphs[index];
    let p = text.mvp * vec4f(glyph.position + glyph.size * corner, 0, 1);
    let uv = glyph.texCoord + glyph.texSize * vec2f(corner.x, 1 - corner.y);
    return Glyph(vec4f(p.xy, 0.5 * (p.z + p.w), p.w), uv, glyph.color);
}

@fragment fn fs(input: Glyph) -> @location(0) vec4f {
    let alpha = textureSample(atlasTex, atlasSampler, input.texCoord).r;
    let p = input.position;
    if text.viewOrigin.z != 0 && p.z > textureLoad(depthTex, vec2i(p.xy - text.viewOrigin.xy), 0) {
        discard;
    }
    return vec4f(input.color.rgb, input.color.a * alpha);
}
