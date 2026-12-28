// SPDX-License-Identifier: GPL-2.0-or-later

@vertex fn vs(@location(0) tile: vec4f, @builtin(vertex_index) id: u32, @builtin(instance_index) instance: u32) -> Vertex {
    let patchVertex = terrainVertex(tile, id, instance);
    let point = patchVertex.point;
    let uv = patchVertex.uv;
    var v = vertex(point.position, patchVertex.offset, point.normal, uv, point.tangent);
    // REGION_VERTEX
    v.groundUV = vec3f(p.groundTransform.xy + uv * p.groundTransform.zw, sign(p.groundTransform.z));
    v.cloudUV = p.cloudTransform.xy + uv * p.cloudTransform.zw + vec2f(p.cloudOffset, 0);
    v.clearance = patchVertex.clearance;
    return v;
}
