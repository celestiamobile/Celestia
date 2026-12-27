@group(0) @binding(0) var source: texture_3d<f32>;
@group(0) @binding(1) var destination: texture_storage_3d<rgba16float, write>;

@compute @workgroup_size(4, 4, 4)
fn main(@builtin(global_invocation_id) pixel: vec3u) {
    let targetSize = textureDimensions(destination);
    if (any(pixel >= targetSize)) {
        return;
    }
    // Weight covered texels by their overlap, including odd-sized and unit axes.
    let size = textureDimensions(source);
    let start = pixel * size;
    let end = start + size;
    var sum = vec4f(0);
    for (var z = start.z / targetSize.z; z * targetSize.z < end.z; z++) {
        for (var y = start.y / targetSize.y; y * targetSize.y < end.y; y++) {
            for (var x = start.x / targetSize.x; x * targetSize.x < end.x; x++) {
                let p = vec3u(x, y, z) * targetSize;
                let weight = vec3f(min(end, p + targetSize) - max(start, p)) / vec3f(size);
                sum += textureLoad(source, vec3u(x, y, z), 0) * (weight.x * weight.y * weight.z);
            }
        }
    }
    textureStore(destination, pixel, sum);
}
