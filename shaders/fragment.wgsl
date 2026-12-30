// SPDX-License-Identifier: GPL-2.0-or-later
struct SceneLight {
    @location(0) color: vec4f,
    @location(1) meter: vec4f,
}

fn sceneLight(color: vec4f) -> SceneLight {
    return SceneLight(color, vec4f(color.rgb * physicalLightScale, color.a));
}
