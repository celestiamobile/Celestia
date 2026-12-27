// SPDX-License-Identifier: GPL-2.0-or-later
@fragment fn fs(v: Vertex) -> SceneLight {
    let pixel = vec2f(v.position.x, g.targetHeight - v.position.y);
    if fisheye && length(pixel - g.viewport.xy - 0.5 * g.viewport.zw) > 0.5 * g.viewport.w {
        return sceneLight(vec4f(0));
    }
    return fieldLight(pixel);
}
