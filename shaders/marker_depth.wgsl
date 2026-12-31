// SPDX-License-Identifier: GPL-2.0-or-later

fn checkDepth(p: vec4f) {
    if line.annotation.z != 0 && occluded(p.z, textureLoad(depthTex, vec2i(p.xy - line.annotation.xy), 0)) {
        discard;
    }
}
