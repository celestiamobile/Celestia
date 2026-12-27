@group(0) @binding(0) var source: texture_2d<f32>;
@group(0) @binding(1) var linearSampler: sampler;

struct Vertex {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
}

@vertex fn vs(@builtin(vertex_index) index: u32) -> Vertex {
    let uv = array(vec2f(0, 0), vec2f(2, 0), vec2f(0, 2))[index];
    return Vertex(vec4f(uv * vec2f(2, -2) + vec2f(-1, 1), 0, 1), uv);
}

@fragment fn fs(input: Vertex) -> @location(0) vec4f {
    let size = textureDimensions(source);
    if (all((size % vec2u(2) == vec2u(0)) | (size == vec2u(1)))) {
        return textureSampleLevel(source, linearSampler, input.uv, 0.0);
    }

    // An odd source dimension spans three texels per destination pixel.
    let targetSize = max(size / vec2u(2), vec2u(1));
    let pixel = vec2u(input.position.xy);
    let start = pixel * size;
    let end = start + size;
    var sum = vec4f(0);
    for (var y = start.y / targetSize.y; y * targetSize.y < end.y; y++) {
        for (var x = start.x / targetSize.x; x * targetSize.x < end.x; x++) {
            let p = vec2u(x, y) * targetSize;
            let weight = min(end, p + targetSize) - max(start, p);
            sum += textureLoad(source, vec2u(x, y), 0) * f32(weight.x * weight.y);
        }
    }
    return sum / f32(size.x * size.y);
}
