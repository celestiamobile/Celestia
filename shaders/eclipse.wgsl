// SPDX-License-Identifier: GPL-2.0-or-later

@group(0) @binding(15) var eclipseProfileTex: texture_2d<f32>;

fn segment(angle: f32) -> f32 {
    if angle < 0.01 {
        let a2 = angle * angle;
        return angle * a2 * (0.666666666667 + a2 * (-0.133333333333 + a2 * 0.012698412698));
    }
    return angle - sin(angle) * cos(angle);
}

fn discVisibility(a: f32, b: f32, d: f32) -> f32 {
    let limb = d - b;
    if b <= 0.0 || limb >= a { return 1.0; }
    if a <= 0.0 { return select(0.0, 1.0, limb >= 0.0); }
    if -limb >= a { return 0.0; }
    if a - b >= d { return (a - b) * (a + b) / (a * a); }
    let x = (limb * (d + b) + a * a) / (2.0 * d);
    let y = sqrt(max(0.0, (a - x) * (a + x)));
    let area = a * a * segment(atan2(y, x)) + b * b * segment(atan2(y, d - x));
    return saturate(1.0 - area / (3.14159265359 * a * a));
}

fn eclipseRadius(center: vec2f) -> f32 {
    let c = abs(center);
    let major = max(c.x, c.y);
    if major == 0.0 { return 0.0; }
    let ratio = min(c.x, c.y) / major;
    return major * sqrt(1.0 + ratio * ratio);
}

fn transmission(center: vec2f, geometry: vec4f, source: f32) -> vec3f {
    if geometry.x < 0.0 {
        // Near a planet's limb keep the small signed offset separate from its radius.
        let axial = source / -geometry.x;
        let angular = asin(min(-geometry.x, 1.0));
        let radius = geometry.y;
        let limb = geometry.w + center.x;
        let offset = eclipseRadius(vec2f(radius + limb, center.y));
        let delta = limb * (2.0 * radius + limb) + center.y * center.y;
        let tangent = sqrt(max(0.0, axial * axial + delta));
        let caster = atan2(radius, tangent);
        let separation = atan2(max(offset, 1e-10), axial);
        var elevation = separation - caster;
        if axial > 0.0 && tangent > 0.0 {
            elevation = atan2(delta, axial * offset + radius * tangent);
        }
        let fraction = segment(acos(clamp(-elevation / angular, -1.0, 1.0))) / 3.14159265359;
        let blend = saturate(2.0 - caster / (64.0 * angular));
        return vec3f(mix(fraction, discVisibility(angular, caster, separation), blend));
    }
    if geometry.z <= 0.0 {
        return vec3f(discVisibility(source, geometry.y, eclipseRadius(center)));
    }
    var radius: f32;
    if geometry.x > 0.0 {
        radius = eclipseRadius(center);
    } else {
        radius = length(center);
    }
    if radius >= geometry.z { return vec3f(1); }
    let row = i32(geometry.w);
    let last = i32(textureDimensions(eclipseProfileTex).x) - 1;
    var i = 0;
    if geometry.x > 0.0 {
        // Adaptive rows have nonuniform distances and can repeat contact points.
        var hi = last;
        while hi - i > 1 {
            let mid = (i + hi) / 2;
            if textureLoad(eclipseProfileTex, vec2i(mid, row), 0).a <= radius {
                i = mid;
            } else {
                hi = mid;
            }
        }
    } else {
        i = min(i32(radius / geometry.z * f32(last)), last - 1);
    }
    let a = textureLoad(eclipseProfileTex, vec2i(i, row), 0);
    let b = textureLoad(eclipseProfileTex, vec2i(i + 1, row), 0);
    return mix(a.rgb, b.rgb, saturate((radius - a.a) / (b.a - a.a)));
}

fn visibility(light: u32, pos: vec3f, air: bool) -> vec3f {
    let count = (eclipseMask >> (8u * light)) & 3u;
    var result = vec3f(1);
    let point = vec4f(pos, 1);
    for (var k = 0u; k < count; k++) {
        let shadow = p.eclipses[3u * light + k];
        if air && shadow.geometry.z < 0.0 { continue; }
        let center = vec2f(dot(point, shadow.s), dot(point, shadow.t));
        var value = transmission(center, shadow.geometry, dot(point, shadow.source));
        if p.eclipseLinear < 0.5 {
            value = pow(max(value, vec3f(0)), vec3f(1.0 / 2.2));
        }
        result *= value;
    }
    return result;
}
