// SPDX-License-Identifier: GPL-2.0-or-later
@group(0) @binding(5) var depthTex: texture_depth_2d;

fn checkDepth(p: vec4f) {
    if line.annotation.z != 0 && p.z > textureLoad(depthTex, vec2i(p.xy - line.annotation.xy), 0) {
        discard;
    }
}
