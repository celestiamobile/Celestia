# SPDX-License-Identifier: GPL-2.0-or-later
"""Assemble the engine's WGSL modules for native, offline compilation."""

from itertools import product
from pathlib import Path
import re
import sys


here = Path(__file__).resolve().parent
shaders = here.parents[1] / "shaders"


def metal_bindings(path):
    # WGSL uses one binding namespace; Metal has separate, smaller tables.
    buffers = {16: 0, 33: 6, 34: 7}
    samplers = {binding: i for i, binding in enumerate([*range(7, 14), *range(18, 33, 2)])}

    def remap(match):
        kind, index = match.groups()
        table = buffers if kind == "buffer" else samplers
        return f"[[{kind}({table.get(int(index), index)})]]"

    source = path.read_text(encoding="utf-8")
    path.write_text(re.sub(r"\[\[(buffer|sampler)\((\d+)\)\]\]", remap, source), encoding="utf-8")


def read(name):
    return (shaders / (name + ".wgsl")).read_text(encoding="utf-8") + "\n"


def emit(name, code, scene=False):
    if scene:
        code += read("fragment") + "@group(0) @binding(33) var<uniform> physicalLightScale: f32;\n"
    code = code.replace("fn main(", "fn fs(")
    path = output / (name + ".wgsl")
    if not path.exists() or path.read_text(encoding="utf-8") != code:
        path.write_text(code, encoding="utf-8")
    modules.append(name)


def static_shaders():
    for name in ("quad_vert", "psfstar_vert", "warpmesh", "selpointer", "bloomprefilter_frag",
                 "bloomdownsample_frag", "bloomdownsample_coarse_frag", "bloomupsample_frag",
                 "bloomupsample_coarse_frag", "exposuresample_frag", "exposurereduce_frag"):
        emit(name, read(name))
    if sys.argv[2] == "d3d12":
        emit("mipmap", read("mipmap"))
    for name in ("exposurehistogram_frag", "exposuretarget_frag"):
        emit(name, read("exposureparams") + read(name))
    for name in ("star", "psfstar_frag", "galaxy", "surfacepsf"):
        emit(name, read(name), True)
    for alpha, name in enumerate(("transparent", "opaque")):
        emit(name + "_frag", "@fragment fn fs() -> @location(0) vec4f { return vec4f(0,0,0,%d); }" % alpha)
    for name in ("overlay", "scriptoverlay"):
        for suffix in ("", "_texture", "_border"):
            if name == "overlay" and suffix == "_border":
                continue
            code = read(name)
            color = "v.color"
            if suffix:
                code += "@group(0) @binding(0) var image: texture_2d<f32>;\n@group(0) @binding(2) var smp: sampler;\n"
                color = "borderSample(image, smp, v)" if suffix == "_border" else "v.color * textureSample(image, smp, v.uv)"
            emit(name + suffix, code + "@fragment fn fs(v: Vertex) -> @location(0) vec4f { return " + color + "; }")
    for suffix, kind in (("", ""), ("_depth", "depth_2d"), ("_ms", "depth_multisampled_2d")):
        declaration = f"@group(0) @binding(5) var depthTex: texture_{kind};\n" if kind else ""
        check = "fn checkDepth(p: vec4f) {}\n"
        display = "@fragment fn fs(@location(0) uv: vec2f) -> @location(0) vec4f { return displayColor(uv); }"
        if kind:
            emit("crosshair" + suffix, declaration + read("crosshair"))
            check = """fn checkDepth(p: vec4f) {
    if text.viewOrigin.z != 0 && p.z > textureLoad(depthTex, vec2i(p.xy - text.viewOrigin.xy), 0) { discard; }
}
"""
            display = """
struct Output { @location(0) color: vec4f, @builtin(frag_depth) depth: f32 }
@fragment fn fs(@location(0) uv: vec2f) -> Output {
    let size = vec2i(textureDimensions(depthTex));
    let coord = clamp(vec2i(uv * vec2f(size)), vec2i(0), size - vec2i(1));
    return Output(displayColor(uv), textureLoad(depthTex, coord, 0));
}"""
        emit("text" + suffix, declaration + read("text") + check)
        emit("srgb" + suffix + "_frag", declaration + read("srgb_frag") + display)
        for name in ("skyline_native", "skyline_wide", "orbit_native", "orbit_wide"):
            marker = read("marker_depth") if kind else check
            emit(name + suffix, read("skyline") + declaration + marker + read(name), True)
    for mask, uv, point in product(("", "_mask"), ("", "_uv", "_uv2"), ("", "_point")):
        args = "@location(0) pos: vec3f"
        if mask:
            args += ", @location(8) color: vec4f"
        if uv:
            args += ", @location(3) uv: vec4f" if uv == "_uv2" else ", @location(2) uv: vec2f"
        if point:
            args += ", @builtin(vertex_index) id: u32"
        values = ["pos", "uv.xy" if uv else "vec2f(0)", "color.a" if mask else "1.0", "id" if point else "0u"]
        code = read("depth") + f"const masked = {boolean(mask)};\nconst billboard = {boolean(point)};\n"
        sample = "textureSample(baseMap, baseSampler, uv).a" if uv else "1.0"
        code += "fn baseAlpha(uv: vec2f) -> f32 { return " + sample + "; }\n"
        emit("depth" + mask + uv + point, code + "@vertex fn vs(" + args + ") -> Vertex { return vertex(" +
             ", ".join(values) + "); }")


def boolean(value):
    return "true" if value else "false"


def sky_shaders():
    for fish in ("false", "true"):
        projection = f"const fisheye = {fish};\n"
        emit("comet_" + fish, projection + read("comet"), True)
        for name in ("globular", "globular_calibrated", "tidal", "tidal_calibrated"):
            emit(name + "_" + fish, projection + read("cluster") + read(name), True)
        for lighting, kind in product(("linear", "calibrated", "srgb"),
                                      ("general", "points", "disk", "cluster", "disk_cluster", "composite")):
            disk = "disk" in kind
            code = read("galaxyvolume") + projection
            code += f"const surfaceBrightness = {boolean(lighting != 'calibrated')};\n"
            code += f"const convertToSRGB = {boolean(lighting == 'srgb')};\nconst singleDisk = {boolean(disk)};\n"
            sample = "vec4f(0)" if disk else "textureSampleLevel(galaxyVolume, volumeSampler, uv, level)"
            code += "fn sampleVolume(uv: vec3f, level: f32) -> vec4f { return " + sample + "; }\n"
            if "cluster" in kind:
                code += read("galaxyvolume_cluster")
            elif kind == "points":
                code += """@vertex fn vs(@location(0) pos: vec2f, @location(1) rect: vec4f,
    @location(2) center: vec2f, @location(3) flux: vec3f) -> Vertex {
    return Vertex(screenPosition(pos, rect), center, flux, g.pointSigma);
}\n"""
            else:
                code += """@vertex fn vs(@location(0) pos: vec2f) -> Vertex {
    return Vertex(screenPosition(pos, g.screenRect), vec2f(0), vec3f(0), g.pointSigma);
}\n"""
            code += read("galaxyvolume_composite" if kind == "composite" else "galaxyvolume_frag")
            emit(f"volume_{kind}_{lighting}_{fish}", code, True)


def specialize(code):
    flags = re.findall(r"^FLAG\((\w+),", (here / "offscreenflags.inc").read_text(encoding="utf-8"), re.M)
    values = {name: f"((variant[0][{i // 32}] & {1 << (i % 32)}u) != 0u)" for i, name in enumerate(flags)}
    values.update(shadowBits="variant[0].z", eclipseMask="variant[0].z", lightCount="variant[0].w",
                  mapMask="variant[1].x", cloudMask="variant[1].y")
    pattern = r"(?<!\.)\b(" + "|".join(values) + r")\b(?!\s*:)"
    return ("@group(0) @binding(34) var<uniform> variant: array<vec4u, 4>;\n" +
            re.sub(pattern, lambda m: values[m[0]], code))


def simple_materials():
    for screen in (False, True):
        code = read("rings") + f"const screen = {boolean(screen)};\n"
        code += """fn sampleRing(u: f32) -> vec4f {
    if hasDiffuse { return textureSample(diffTex, ringSampler, vec2f(u,0)); }
    return vec4f(1);
}\n"""
        if screen:
            code += "@vertex fn vs(@location(0) pos: vec3f) -> Vertex { return Vertex(vec4f(pos.xy,0.5*(pos.z+1),1),vec3f(0),0); }"
        else:
            code += "@vertex fn vs(@location(0) pos: vec3f, @location(2) uv: vec2u) -> Vertex { return vertex(pos,f32(uv.x)); }"
        emit("ring_screen" if screen else "ring", specialize(code), True)
    for node, color, size, uv in product(("", "_node"), ("", "_color"), ("", "_size"), ("", "_uv")):
        code = read("emissive") + read("meshpoint")
        if node:
            code = code.replace("// NODE", "node: mat4x4f, nodeNormal: mat3x3f,")
        args = "@location(0) pos: vec4f, @builtin(vertex_index) id: u32"
        if color:
            args += ", @location(8) color: vec4f"
        if size:
            args += ", @location(7) size: f32"
        if uv:
            args += ", @location(2) uv: vec2f"
        values = ["p.node * pos" if node else "pos", "id",
                  "select(vec4f(color.rgb,p.diffuse.a),color,skyColor)" if color else "p.diffuse",
                  "size" if size else "1.0", "uv" if uv else "vec2f(0)"]
        code += "@vertex fn vs(" + args + ") -> Vertex { return vertex(" + ", ".join(values) + "); }\n"
        code += """@fragment fn fs(v: Vertex) -> SceneLight {
    var c = v.color;
    if hasDiffuse { c *= textureSample(tex0, sampler0, v.uv); }
    if unlit {
        c += vec4f(p.emission.rgb, 0);
        if hasEmission {
            if hasDiffuse { c += vec4f(textureSample(tex1, sampler1, v.uv).rgb, 0); }
            else { c += vec4f(textureSample(tex0, sampler0, v.uv).rgb, 0); }
        }
    }
    return sceneLight(vec4f(c.rgb * p.emission.w * p.exposure, c.a));
}"""
        emit("emissive" + node + color + size + uv, specialize(code), True)


def surface_layout(layout, node, shadow):
    source = read("surface")
    if layout:
        source = source.replace("// ENVIRONMENT", "env: Environment,")
        source = source.replace("// POSITION_INTERPOLATION", "@interpolate(perspective, centroid)")
    if layout >= 2:
        source = source.replace("// ECLIPSE_ROWS", "eclipses: array<Eclipse, 12>,")
    if node:
        source = source.replace("// NODE", "node: mat4x4f, nodeNormal: mat3x3f,")
    if shadow:
        source = source.replace("// SHADOW_MATRIX", "shadowMatrix: mat4x4f,")
        source = source.replace("// SHADOW_IO", "@location(11) shadow: vec4f,")
        source = source.replace("// SHADOW_INIT", ", vec4f((p.shadowMatrix * vec4f(pos,1)).xyz, dot(normal,p.direction[0].xyz))")
    if layout >= 3:
        source = source.replace("// TERRAIN", """terrainAxes: vec4f, terrainEye: vec4f, heightRange: vec4f,
    groundTransform: vec4f, cloudTransform: vec4f, heightTile: vec4f,
    heightParent: vec4f, heightSurvey: vec4f, heightPages: vec4i,""")
    if layout == 4:
        source = source.replace("// REGIONS", """regionTransforms: array<vec4f, 3>, regionLoaded: vec4f,
    uncoveredColor: vec4f, regionalBase: array<vec4i, 16>,""")
        source = source.replace("// REGION_IO", "@location(11) region01: vec4f, @location(12) region2: vec3f,")
        source = source.replace("// REGION_INIT", ", vec4f(0), vec3f(0)")
    env = "p.env" if layout else "Environment()"
    return "fn environment() -> Environment { return " + env + "; }\n" + source


def surface_fragment(layout, shadow):
    code = surface_layout(layout, False, shadow) + read("gltf")
    code += "const terrain = " + boolean(layout >= 3) + ";\n"
    code += read("meshshadow") if shadow else "fn meshShadow(v: Vertex, front: bool) -> f32 { return 1.0; }\n"
    code += read("eclipse") if layout >= 2 else "fn visibility(i: u32, pos: vec3f) -> vec3f { return vec3f(1); }\n"
    if layout:
        code += read("ringshadow") + read("scattering").replace(
            "fn atmosphere(pos: vec3f, eye: vec3f, rgb: vec3f) -> vec3f {",
            "fn atmosphere(pos: vec3f, eye: vec3f, rgb: vec3f) -> vec3f {\n    if !scatter { return rgb; }")
        code += """
const lutSize = 32.0;
@group(0) @binding(17) var lut: texture_2d<f32>;
@group(0) @binding(18) var lutSampler: sampler;
fn tableSize() -> vec2f { return vec2f(textureDimensions(lut)); }
fn table(pixel: vec2f) -> vec4f { return textureSampleLevel(lut, lutSampler, pixel / tableSize(), 0.0); }
"""
    else:
        code += """
fn solar(r: f32, mu: f32) -> vec3f { return vec3f(1); }
fn ground(r: f32, mu: f32) -> vec3f { return vec3f(0); }
fn atmosphere(pos: vec3f, eye: vec3f, rgb: vec3f) -> vec3f { return rgb; }
fn ringVisibility(u: f32, i: u32) -> f32 { return 1.0; }
"""
    fragment = (here / "offscreen_surface.wgsl").read_text(encoding="utf-8")
    if layout == 4:
        code += "fn regionColor" + read("terrain_regions").split("fn regionColor", 1)[1]
        code += read("terrain_regions").split("fn regionOwner", 1)[0]
        fragment = fragment.replace("// REGIONAL_MAPS", """if regionBase {
        if !hasDiffuse {
            base = vec4f(p.uncoveredColor.rgb, 1);
            overlay *= base;
        }
        base = regionColor(v, base);
    }
    if regionBump { regional = regionNormal(v); }
    if regionBounce { albedo = regionGround(v, albedo); }""")
    samples = []
    for slot in range(7):
        enabled = f"count > {slot}u"
        if layout == 4:
            enabled += f" && !(regionBump && p.regionLoaded.y > 0.0 && mapIndex(1u) == {slot}u)"
        samples.append(f"if {enabled} {{ maps[{slot}] = textureSample(tex{slot}, sampler{slot}, mapUV(v, {slot}u)); }}")
    return specialize(code + fragment.replace("// SAMPLES", "\n    ".join(samples)))


def surface_vertices(layout, node, shadow, prefix):
    # Fragment stages need no node transforms. Vertex stages require the exact
    # attribute set: Metal does not supply defaults for absent inputs.
    code = surface_layout(layout, node, shadow).split("fn shade(", 1)[0]
    if layout >= 3:
        code += read("terrain") + read("terrain_atlas")
        code += read("terrain_shadow").replace("    let light = p.direction[0].xyz;",
                                              "    if (shadowBits & 8u) == 0u { return 0.0; }\n    let light = p.direction[0].xyz;")
        if layout == 4:
            code += read("terrain_regions").split("fn regionColor", 1)[0]
            code = code.replace("// REGION_VERTEX", """v.region01 = vec4f(regionUV(0, uv), regionUV(1, uv));
    v.region2 = vec3f(regionUV(2, uv), slopeCoverage(uv));""")
            code += "fn deriveNormals() -> bool { return derive && (!regionBump || p.regionLoaded.y == 0.0); }\n"
        else:
            code += "fn deriveNormals() -> bool { return derive; }\n"
        emit(prefix + "_vert", specialize(code))
        return
    code += read("meshpoint")
    code += "fn unitOrZero(v: vec3f) -> vec3f { return select(vec3f(0), normalize(v), dot(v,v) > 0.0); }\n"
    pos = "(p.node * vec4f(pos,1)).xyz" if node else "pos"
    normal = "unitOrZero(p.nodeNormal * normal)" if node else "normal"
    for secondary in (False, True):
        args = "@location(0) pos: vec3f, @location(1) normal: vec3f, @location(2) uv: vec2f, @location(6) tangent: vec4f, @location(8) color: vec4f"
        if secondary:
            args += ", @location(3) a: vec4f, @location(4) b: vec4f, @location(5) c: vec2f"
        tangent = "vec4f(unitOrZero((p.node * vec4f(tangent.xyz,0)).xyz), tangent.w * sign(determinant(p.nodeNormal)))" if node else "tangent"
        values = [pos, normal, "uv", tangent, "color", "a,b,c" if secondary else "vec4f(0),vec4f(0),vec2f(0)"]
        entry = "@vertex fn vs(" + args + ") -> Vertex { return gltfVertex(" + ", ".join(values) + "); }"
        emit(prefix + ("_gltf2_vert" if secondary else "_gltf_vert"),
             specialize(code + read("gltf").split("fn mappedNormal", 1)[0] + entry))
    for kind, uv, tangent, size in product(("", "_normal", "_particle"), ("", "_uv"), ("", "_tangent"), ("", "_size")):
        if kind == "_particle" and (uv or tangent):
            continue
        args = "@location(0) pos: vec3f, @builtin(vertex_index) id: u32"
        if kind == "_normal":
            args += ", @location(1) normal: vec3f"
        if kind == "_particle":
            args += ", @location(8) color: vec4f"
        if uv:
            args += ", @location(2) uv: vec2f"
        if tangent:
            args += ", @location(6) tangent: vec3f"
        if size:
            args += ", @location(7) size: f32"
        values = [pos, pos, normal if kind == "_normal" else "select(pos,vec3f(0,0,1),mesh)",
                  "uv" if uv else "vec2f(0)", "tangent" if tangent else "vec3f(0)"]
        entry = "@vertex fn vs(" + args + ") -> Vertex {\n    var v = vertex(" + ", ".join(values) + ");\n"
        if kind == "_particle":
            entry += "    v.tint = color;\n"
        entry += """    if expandPoint {
        let pt = meshPoint(v.clip, vec4f(pos,1), id, SIZE, p.uv[4].xyz, v.uv01.xy);
        v.clip = pt.clip;
        if hasDiffuse { v.uv01 = vec4f(pt.uv, v.uv01.zw); }
        if !particle { v.tint.a = pt.fade; }
    }
    return v;
}""".replace("SIZE", "size" if size else "1.0")
        emit(prefix + kind + uv + tangent + size + "_vert", specialize(code + entry))


def surfaces():
    for layout in range(5):
        for shadow in (False, True) if layout < 3 else (False,):
            name = f"surface_{layout}"
            suffix = "_shadow" if shadow else ""
            emit(name + suffix + "_frag", surface_fragment(layout, shadow), True)
            for node in (False, True) if layout < 3 else (False,):
                surface_vertices(layout, node, shadow, name + ("_node" if node else "") + suffix)


if __name__ == "__main__":
    if sys.argv[1] == "--metal":
        metal_bindings(Path(sys.argv[2]))
    else:
        output = Path(sys.argv[1])
        output.mkdir(parents=True, exist_ok=True)
        modules = []
        static_shaders()
        sky_shaders()
        simple_materials()
        surfaces()
        print(";".join(modules))
