// SPDX-License-Identifier: GPL-2.0-or-later
@fragment fn fs(v: Vertex) -> SceneLight {
    let pixel = vec2f(v.position.x, g.targetHeight - v.position.y);
    return fieldLight(pixel);
}
