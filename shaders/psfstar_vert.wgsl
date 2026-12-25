struct Billboard {
    @builtin(position) position: vec4f,
    @location(0) offset: vec2f,
    @location(1) @interpolate(flat) tint: vec4f,
    @location(2) @interpolate(flat) glow: vec4f,
}

@vertex fn vs(@location(0) corner: vec2f, @location(1) bounds: vec4f,
              @location(2) tint: vec4f, @location(3) glow: vec4f) -> Billboard {
    let pos = bounds.xy + corner * bounds.zw;
    return Billboard(vec4f(pos.x, -pos.y, 0, 1), corner * glow.w, tint, glow);
}
