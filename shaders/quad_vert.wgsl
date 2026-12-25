struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
}

@vertex fn vs(@location(0) pos: vec2f, @location(2) uv: vec2f) -> Vertex {
    return Vertex(vec4f(pos.x, -pos.y, 0, 1), uv);
}
