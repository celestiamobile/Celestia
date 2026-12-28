// Fixture geometry in normalized model space. No depth texture or shadow map.
struct Triangle {
    a: vec3f,
    edge1: vec3f,
    edge2: vec3f,
}

// probe.cmod is centered at (0.375, 0, 0) before rendering.
const triangles = array(
    Triangle(vec3f(-0.375, 1, 1), vec3f(0, 0, -2), vec3f(0, -2, -2)),
    Triangle(vec3f(-0.375, -1, 1), vec3f(0, 2, 0), vec3f(0, 0, -2)),
    Triangle(vec3f(0.375, -0.1, 0.3), vec3f(0, 0, -0.8), vec3f(0, -0.6, -0.8)),
    Triangle(vec3f(0.375, -0.7, 0.3), vec3f(0, 0.6, 0), vec3f(0, 0, -0.8)),
    Triangle(vec3f(-0.175, 0.7, 0.3), vec3f(0, 0, -0.8), vec3f(0, -0.6, -0.8)),
    Triangle(vec3f(-0.175, 0.1, 0.3), vec3f(0, 0.6, 0), vec3f(0, 0, -0.8)));

const sinRadius = 695700.0 / 14959787.07; // Sun at 0.1 AU

// Double-sided Moller-Trumbore test, stopping at the first opaque hit.
fn blocked(origin: vec3f, ray: vec3f) -> bool {
    for (var i = 0u; i < 6u; i++) {
        let tri = triangles[i];
        let h = cross(ray, tri.edge2);
        let det = dot(tri.edge1, h);
        if abs(det) < 1e-8 { continue; }
        let s = origin - tri.a;
        let u = dot(s, h) / det;
        if u < 0.0 || u > 1.0 { continue; }
        let q = cross(s, tri.edge1);
        let v = dot(ray, q) / det;
        if v < 0.0 || u + v > 1.0 { continue; }
        let t = dot(tri.edge2, q) / det;
        if t > 1e-5 { return true; }
    }
    return false;
}

fn sunVisibility(origin: vec3f, light: vec3f) -> f32 {
    let axis = select(vec3f(0, 1, 0), vec3f(0, 0, 1), abs(light.y) > 0.9);
    let right = normalize(cross(light, axis));
    let up = cross(right, light);
    var visible = 0u;
    for (var i = 0u; i < rayCount; i++) {
        // Equal projected areas on a uniform stellar disc, in a golden-angle spiral.
        let angle = f32(i) * 2.39996323;
        let r = select(sinRadius * sqrt((f32(i) + 0.5) / f32(rayCount)), 0.0, rayCount == 1u);
        let ray = light * sqrt(1.0 - r*r) + r * (cos(angle) * right + sin(angle) * up);
        if !blocked(origin, ray) { visible++; }
    }
    return f32(visible) / f32(rayCount);
}
