// SPDX-License-Identifier: GPL-2.0-or-later

#include <celengine/shadermanager.h>
#include <celengine/multiscattering.h>
#include <fstream>
#include <iostream>
#include <iterator>
#include "resources.h"

namespace celestia::webgpu
{
std::string readShader(const char* path)
{
    std::ifstream input(path);
    if (!input)
    {
        std::cerr << "Cannot open " << path << '\n';
        return {};
    }
    return { std::istreambuf_iterator<char>(input), {} };
}

namespace
{
class ShaderSources final : public ShaderSourceProvider
{
public:
    explicit ShaderSources(bool meter) : m_meter(meter) {}

private:
    const bool m_meter;

    Sources scene(std::string code, std::string vertex = {}) const
    {
        if (code.empty())
            return {};
        code += readShader("shaders/fragment.wgsl");
        code += m_meter ? "@group(0) @binding(" + std::to_string(MeterState::Binding) +
                          ") var<uniform> physicalLightScale: f32;\n"
                        : "const physicalLightScale = 1.0;\n";
        if (vertex.empty())
            vertex = code;
        return { std::move(vertex), std::move(code), m_meter };
    }

    Sources load(const ShaderProperties& props, bool fisheye) override
    {
        auto uses = [&](TexUsage usage) { return util::is_set(props.texUsage, usage); };
        const bool diffuse = uses(TexUsage::DiffuseTexture);
        const bool sized = uses(TexUsage::PointSprite);
        const bool sizeAttribute = sized || uses(TexUsage::StaticSizeAttribute);
        const bool point = sized || uses(TexUsage::StaticPointSize);
        const bool billboard = uses(TexUsage::Billboard);
        auto addNode = [&](std::string& code)
        {
            if (!props.animatedMesh)
                return true;
            constexpr std::string_view marker = "// NODE";
            auto pos = code.find(marker);
            if (pos == std::string::npos)
                return false;
            code.replace(pos, marker.size(), "node: mat4x4f, nodeNormal: mat3x3f,");
            code += "fn unitOrZero(v: vec3f) -> vec3f { return select(vec3f(0), normalize(v), dot(v,v) > 0.0); }\n";
            return true;
        };
        auto appendPointShader = [&](std::string& code)
        {
            auto source = readShader("shaders/meshpoint.wgsl");
            if (source.empty())
                return false;
            code += source;
            code += billboard ? "const billboard = true;\n" : "const billboard = false;\n";
            code += point || props.lightModel == LightingModel::ParticleModel
                ? "const pointUV = true;\n" : "const pointUV = false;\n";
            code += sized ? "const sized = true;\n" : "const sized = false;\n";
            return true;
        };
        const auto model = props.lightModel & ~LightingModel::LunarLambertModel;
        if (model == LightingModel::RingIllumModel)
        {
            auto code = readShader("shaders/rings.wgsl");
            if (code.empty())
                return {};
            code += fisheye ? "const fisheye = true;\n" : "const fisheye = false;\n";
            code += "const lightCount = " + std::to_string(props.nLights) + "u;\n";
            if (uses(TexUsage::ScreenRing))
            {
                code += "const screen = true;\n@vertex fn vs(@location(0) pos: vec3f) -> Vertex { return Vertex(vec4f(pos.xy, 0.5 * (pos.z + 1), 1), vec3f(0), 0); }\n";
            }
            else
            {
                code += "const screen = false;\n@vertex fn vs(@location(0) pos: vec3f, @location(2) uv: vec2u) -> Vertex { return vertex(pos, f32(uv.x)); }\n";
            }
            code += diffuse ? "fn sampleRing(u: f32) -> vec4f { return textureSample(diffTex, ringSampler, vec2f(u, 0)); }\n"
                            : "fn sampleRing(u: f32) -> vec4f { return vec4f(1); }\n";
            return scene(std::move(code));
        }
        const bool shell = model == LightingModel::AtmosphereModel;
        const bool gltf = model == LightingModel::GltfModel;
        if (shell || props.isLitMesh() || (uses(TexUsage::TextureCoordTransform) &&
            (model == LightingModel::DiffuseModel || model == LightingModel::StarModel ||
             model == LightingModel::PerPixelSpecularModel || model == LightingModel::UnlitModel)))
        {
            auto supported = TexUsage::TextureCoordTransform | TexUsage::SpecularInDiffuseAlpha |
                             TexUsage::CompressedNormalTexture | TexUsage::CloudShadowTexture |
                             TexUsage::RingShadowTexture | TexUsage::Scattering | TexUsage::ScatteringFallback |
                             TexUsage::TerrainScattering | TexUsage::BelowDatum | TexUsage::PlanetshineScattering;
            const bool cloudShadow = uses(TexUsage::CloudShadowTexture);
            const bool terrain = uses(TexUsage::Terrain);
            const bool bounce = uses(TexUsage::GroundAlbedoTexture);
            if (terrain)
                supported |= TexUsage::Terrain | TexUsage::GroundAlbedoTexture | TexUsage::RegionSurface |
                             TexUsage::RegionNormal | TexUsage::RegionAlbedo;
            if (props.isLitMesh())
                supported |= TexUsage::VertexColors | TexUsage::PointSprite | TexUsage::StaticPointSize |
                             TexUsage::Billboard | TexUsage::StaticSizeAttribute | TexUsage::MeshScattering |
                             TexUsage::ShadowMapTexture;
            bool textured = cloudShadow;
            for (auto map : SurfaceMaps)
            {
                supported |= map;
                textured |= uses(map);
            }
            if ((props.texUsage & ~supported) != TexUsage::None ||
                (props.shadowCounts & ~(ShadowMask::AnyEclipse | ShadowMask::AnyCloud | ShadowMask::AnyRing |
                                        (terrain ? ShadowMask::AnySelf : ShadowMask::None))) != ShadowMask::None ||
                (props.effects != LightingEffects::None && props.effects != LightingEffects::SurfacePsf &&
                 props.effects != LightingEffects::AtmosphereTransmission &&
                 props.effects != LightingEffects::SurfaceEmission && props.effects != LightingEffects::CloudLighting &&
                 !(gltf && props.effects == LightingEffects::CalibratedEmission)))
                return {};
            auto code = readShader("shaders/surface.wgsl");
            if (code.empty() || !addNode(code))
                return {};
            auto insert = [&](std::string_view key, std::string_view value)
            {
                auto offset = code.find(key);
                if (offset == std::string::npos)
                    return false;
                code.replace(offset, key.size(), value);
                return true;
            };
            if (uses(TexUsage::Scattering) && !insert("// POSITION_INTERPOLATION", "@interpolate(perspective, centroid)"))
                return {};
            if (props.hasShadowMap())
            {
                auto source = readShader("shaders/meshshadow.wgsl");
                if (source.empty() || !insert("// SHADOW_MATRIX", "shadowMatrix: mat4x4f,") ||
                    !insert("// SHADOW_IO", "@location(11) shadow: vec4f,") ||
                    !insert("// SHADOW_INIT", ", vec4f((p.shadowMatrix * vec4f(pos, 1)).xyz, dot(normal, p.direction[0].xyz))"))
                    return {};
                code += source;
            }
            else
            {
                code += "fn meshShadow(v: Vertex, front: bool) -> f32 { return 1.0; }\n";
            }
            if (props.surfaceLayout() != 0)
            {
                if (!insert("// ENVIRONMENT", "env: Environment,"))
                    return {};
                code += "fn environment() -> Environment { return p.env; }\n";
            }
            else
            {
                code += "fn environment() -> Environment { return Environment(); }\n";
            }
            if (terrain)
            {
                auto source = readShader("shaders/terrain.wgsl");
                auto atlas = readShader("shaders/terrain_atlas.wgsl");
                constexpr std::string_view marker = "// TERRAIN";
                auto pos = code.find(marker);
                if (source.empty() || atlas.empty() || pos == std::string::npos)
                    return {};
                code.replace(pos, marker.size(), "terrainAxes: vec4f, terrainEye: vec4f, heightRange: vec4f, "
                                                 "groundTransform: vec4f, cloudTransform: vec4f, heightTile: vec4f, "
                                                 "heightParent: vec4f, heightSurvey: vec4f, heightPages: vec4i,");
                code += source;
                code += atlas;
                if (props.surfaceLayout() == 4)
                {
                    auto regions = readShader("shaders/terrain_regions.wgsl");
                    if (regions.empty() ||
                        !insert("// REGIONS", "regionTransforms: array<vec4f, 3>, regionLoaded: vec4f, "
                                              "uncoveredColor: vec4f, regionalBase: array<vec4i, 16>,") ||
                        !insert("// REGION_IO", "@location(11) region01: vec4f, @location(12) region2: vec3f,") ||
                        !insert("// REGION_INIT", ", vec4f(0), vec3f(0)") ||
                        !insert("// REGION_VERTEX", "v.region01 = vec4f(regionUV(0, uv), regionUV(1, uv));\n"
                                                  "v.region2 = vec3f(regionUV(2, uv), slopeCoverage(uv));"))
                        return {};
                    code += regions;
                }
                code += props.streamedTerrain ? "const streamed = true;\n" : "const streamed = false;\n";
                code += "fn deriveNormals() -> bool { return ";
                code += !props.derivesTerrainNormals() ? "false" : uses(TexUsage::RegionNormal) ? "p.regionLoaded.y == 0.0" : "true";
                code += "; }\n";
                if (props.hasSelfShadows())
                {
                    auto shadows = readShader("shaders/terrain_shadow.wgsl");
                    if (shadows.empty())
                        return {};
                    code += shadows;
                }
                else
                    code += "fn terrainLight(uv: vec2f, texel: vec2f, up: vec3f, east: vec3f, c: f32, h: f32) -> f32 { return 0.0; }\n";
            }
            if (props.hasEclipseShadows() || terrain)
            {
                constexpr std::string_view marker = "// ECLIPSE_ROWS";
                auto pos = code.find(marker);
                if (pos == std::string::npos)
                    return {};
                code.replace(pos, marker.size(), "eclipses: array<Eclipse, 12>,");
            }
            if (props.hasEclipseShadows())
            {
                auto eclipse = readShader("shaders/eclipse.wgsl");
                if (eclipse.empty())
                    return {};
                code += eclipse;
                code += "const eclipseMask = " + std::to_string(static_cast<unsigned>(props.shadowCounts)) + "u;\n";
            }
            else
            {
                code += "fn visibility(light: u32, pos: vec3f) -> vec3f { return vec3f(1); }\n";
            }
            const bool normal = uses(TexUsage::NormalTexture);
            auto flag = [&](const char* name, bool enabled)
            {
                code += std::string("const ") + name + (enabled ? " = true;\n" : " = false;\n");
            };
            flag("shell", shell);
            flag("gltf", gltf);
            flag("mesh", props.isLitMesh());
            flag("terrain", terrain);
            flag("bounce", bounce || uses(TexUsage::RegionAlbedo));
            flag("regionalSlopes", props.regionalSlopes);
            flag("displaced", props.usesDisplacedAtmosphere());
            flag("particleDiffuse", model == LightingModel::ParticleDiffuseModel);
            flag("transmissionOnly", props.effects == LightingEffects::AtmosphereTransmission);
            flag("atmospheric", props.usesAtmosphericLighting());
            flag("solarLutOnly", props.usesSolarLutOnly());
            flag("multiple", props.multipleScattering);
            flag("planetshine", props.usesPlanetshine());
            flag("terrainView", uses(TexUsage::TerrainScattering));
            flag("extendBelowDatum", props.extendsBelowDatum());
            flag("separateHeights", props.separateRayleighMieScaleHeights);
            if (props.hasScattering())
            {
                auto scatter = readShader("shaders/scattering.wgsl");
                if (scatter.empty())
                    return {};
                code += scatter;
                code += "const lutSize = " + std::to_string(engine::ScatterLutSize) + ".0;\n";
                if (props.multipleScattering)
                    code += R"(
@group(0) @binding(17) var lut: texture_2d<f32>;
@group(0) @binding(18) var lutSampler: sampler;
fn tableSize() -> vec2f { return vec2f(textureDimensions(lut)); }
fn table(pixel: vec2f) -> vec4f { return textureSampleLevel(lut, lutSampler, pixel / tableSize(), 0.0); }
)";
                else
                    code += "fn tableSize() -> vec2f { return vec2f(1); }\nfn table(pixel: vec2f) -> vec4f { return vec4f(0); }\n";
            }
            else
            {
                code += R"(
fn solar(r: f32, mu: f32) -> vec3f { return vec3f(1); }
fn ground(r: f32, mu: f32) -> vec3f { return vec3f(0); }
fn atmosphere(pos: vec3f, eye: vec3f, rgb: vec3f) -> vec3f { return rgb; }
)";
            }
            if (uses(TexUsage::RingShadowTexture))
                code += R"(
@group(0) @binding(19) var ringTex: texture_2d<f32>;
@group(0) @binding(20) var ringSampler: sampler;
fn ringVisibility(u: f32, i: u32) -> f32 {
    if u < 0.0 || u > 1.0 { return 1.0; }
    let lod = p.env.ringLOD[i];
    let uv = vec2f(u, 0);
    if mesh {
        // GL meshes use a transparent radial border. Weight each mip's edge texel before blending.
        let last = textureNumLevels(ringTex) - 1u;
        let lo = min(u32(lod), last);
        let hi = min(lo + 1u, last);
        let edge = min(u, 1.0 - u);
        let highWeight = 0.5 + edge * f32(textureDimensions(ringTex, hi).x);
        if highWeight < 1.0 {
            let lowWeight = min(1.0, 0.5 + edge * f32(textureDimensions(ringTex, lo).x));
            let a = textureSampleLevel(ringTex, ringSampler, uv, f32(lo)).a;
            let b = textureSampleLevel(ringTex, ringSampler, uv, f32(hi)).a;
            return 1.0 - mix(a * lowWeight, b * highWeight, fract(lod));
        }
    }
    return 1.0 - textureSampleLevel(ringTex, ringSampler, uv, lod).a;
}
)";
            else
                code += "fn ringVisibility(u: f32, i: u32) -> f32 { return 1.0; }\n";
            code += "const shadowBits = " + std::to_string(static_cast<unsigned>(props.shadowCounts)) + "u;\n";
            code += props.effects == LightingEffects::CloudLighting || model == LightingModel::UnlitModel
                ? "const clouds = true;\n" : "const clouds = false;\n";
            unsigned int cloudMask = 0;
            for (unsigned int i = 0; i < props.nLights; ++i)
                if (props.hasCloudShadowForLight(i))
                    cloudMask |= 1u << i;
            code += "const cloudMask = " + std::to_string(cloudMask) + "u;\n";
            code += fisheye ? "const fisheye = true;\n" : "const fisheye = false;\n";
            code += "const lightCount = " + std::to_string(props.nLights) + "u;\n";
            code += props.lightModel == LightingModel::StarModel ? "const star = true;\n" : "const star = false;\n";
            code += model == LightingModel::PerPixelSpecularModel ? "const glossy = true;\n" : "const glossy = false;\n";
            code += uses(TexUsage::SpecularInDiffuseAlpha) ? "const alphaGloss = true;\n" : "const alphaGloss = false;\n";
            code += props.effects == LightingEffects::SurfaceEmission ? "const emission = true;\n" : "const emission = false;\n";
            code += normal ? "const bump = true;\n" : "const bump = false;\n";
            code += uses(TexUsage::CompressedNormalTexture)
                ? "const compressed = true;\n" : "const compressed = false;\n";
            if (gltf)
            {
                auto source = readShader("shaders/gltf.wgsl");
                if (source.empty())
                    return {};
                code += source;
                flag("unlit", props.effects == LightingEffects::CalibratedEmission);
                flag("mapped", (props.gltfMaps & 4) != 0);
                flag("animated", props.animatedMesh);
                code += "@vertex fn vs(@location(0) pos: vec3f, @location(1) normal: vec3f, @location(2) uv: vec2f,"
                        " @location(6) tangent: vec4f, @location(8) color: vec4f";
                if (props.gltfSecondaryUV)
                    code += ", @location(3) a: vec4f, @location(4) b: vec4f, @location(5) c: vec2f";
                code += ") -> Vertex { return gltfVertex(";
                code += props.animatedMesh
                    ? "(p.node * vec4f(pos, 1)).xyz, unitOrZero(p.nodeNormal * normal), uv,"
                      " vec4f(unitOrZero((p.node * vec4f(tangent.xyz, 0)).xyz), tangent.w * sign(determinant(p.nodeNormal))), color, "
                    : "pos, normal, uv, tangent, color, ";
                code += props.gltfSecondaryUV ? "a, b, c); }\n" : "vec4f(0), vec4f(0), vec2f(0)); }\n";
                code += "@fragment fn fs(v: Vertex, @builtin(front_facing) front: bool) -> SceneLight { return gltfShade(v, front";
                constexpr std::array coords{ "v.uv01.xy", "v.uv01.zw", "v.uv23.xy", "v.uv23.zw", "v.uv45.xy" };
                unsigned int slot = 0;
                for (unsigned int i = 0; i < coords.size(); ++i)
                {
                    if ((props.gltfMaps & (1u << i)) == 0)
                    {
                        code += ", vec4f(1)";
                    }
                    else
                    {
                        auto id = std::to_string(slot++);
                        code += ", textureSample(tex" + id + ", sampler" + id + ", " + coords[i] + ")";
                    }
                }
                code += "); }\n";
                return scene(std::move(code));
            }
            code += "fn gltfBRDF(n: vec3f, v: vec3f, l: vec3f, base: vec3f, mr: vec2f) -> vec3f { return vec3f(1); }\n";
            const bool particle = model == LightingModel::ParticleModel;
            const bool normals = props.isLitMesh() && !particle && model != LightingModel::ParticleDiffuseModel;
            if ((point || billboard) && !appendPointShader(code))
                return {};
            const bool authoredUV = textured && !props.defaultMeshUV && !particle &&
                                    (!point || normal || uses(TexUsage::EmissiveTexture | TexUsage::SpecularTexture));
            if (!terrain)
            {
                code += "@vertex fn vs(@location(0) pos: vec3f";
                if (normals)
                    code += ", @location(1) normal: vec3f";
                if (authoredUV)
                    code += ", @location(2) uv: vec2f";
                if (normal)
                    code += ", @location(6) tangent: vec3f";
                if (particle)
                    code += ", @location(8) color: vec4f";
                if (sizeAttribute)
                    code += ", @location(7) size: f32";
                if (point || billboard)
                    code += ", @builtin(vertex_index) id: u32";
                code += ") -> Vertex { ";
                if (props.animatedMesh)
                    code += "let position = (p.node * vec4f(pos, 1)).xyz; var v = vertex(position, position, ";
                else
                    code += "var v = vertex(pos, pos, ";
                if (normals && props.animatedMesh)
                    code += "unitOrZero(p.nodeNormal * normal), ";
                else
                    code += normals ? "normal, " : props.isLitMesh() ? "vec3f(0,0,1), " : "pos, ";
                code += authoredUV ? "uv, " : "vec2f(0), ";
                code += normal ? "tangent);\n" : "vec3f(0));\n";
                if (particle)
                    code += "v.tint = color;\n";
                if (point || billboard)
                {
                    code += "let pt = meshPoint(v.clip, vec4f(pos, 1), id, ";
                    code += sizeAttribute ? "size, " : "1.0, ";
                    code += "p.uv[4].xyz, v.uv01.xy);\nv.clip = pt.clip;\n";
                    if (diffuse)
                        code += "v.uv01 = vec4f(pt.uv, v.uv01.zw);\n";
                    if (!particle)
                        code += "v.tint.a = pt.fade;\n";
                }
                code += "return v; }\n";
            }
            if (particle)
            {
                code += "@fragment fn fs(v: Vertex) -> SceneLight { var c = v.tint;\n";
                if (diffuse)
                    code += "c *= textureSample(tex0, sampler0, v.uv01.xy);\n";
                code += "return sceneLight(vec4f(c.rgb * p.exposure, c.a)); }\n";
                return scene(std::move(code));
            }
            code += "@fragment fn fs(v: Vertex) -> SceneLight { return shade(v, true";
            constexpr std::array coords{ "v.uv01.xy", "v.uv01.zw", "v.uv23.xy", "v.uv23.zw", "v.uv45.xy", "v.uv45.zw" };
            unsigned int slot = 0;
            for (auto map : SurfaceMaps)
            {
                const bool regional = map == TexUsage::DiffuseTexture && uses(TexUsage::RegionSurface);
                code += regional ? ", regionColor(v, " : ", ";
                if (uses(map))
                {
                    auto index = std::to_string(slot);
                    code += map == TexUsage::NormalTexture && uses(TexUsage::RegionNormal)
                        ? "globalNormal(" : "textureSample(";
                    code += "tex" + index + ", sampler" + index + ", " + coords[slot++] + ")";
                    if (map == TexUsage::OverlayTexture && !diffuse && uses(TexUsage::RegionSurface))
                        code += " * vec4f(p.uncoveredColor.rgb, 1)";
                }
                else if (regional)
                {
                    code += "vec4f(p.uncoveredColor.rgb, 1)";
                }
                else
                {
                    code += map == TexUsage::DiffuseTexture || (map == TexUsage::SpecularTexture && props.isLitMesh())
                        ? "vec4f(1)" : "vec4f(0)";
                }
                if (regional)
                    code += ")";
            }
            code += uses(TexUsage::RegionAlbedo) ? ", regionGround(v, " : ", ";
            if (bounce)
            {
                auto index = std::to_string(slot++);
                code += "textureSample(tex" + index + ", sampler" + index + ", v.groundUV.xy) * v.groundUV.z";
            }
            else
            {
                code += "vec4f(0)";
            }
            if (uses(TexUsage::RegionAlbedo))
                code += ")";
            if (cloudShadow)
            {
                auto index = std::to_string(slot);
                code += ", textureSample(tex" + index + ", sampler" + index + ", v.cloudUV).a";
            }
            else
            {
                code += ", 0.0";
            }
            code += uses(TexUsage::RegionNormal) ? ", regionNormal(v)); }\n" : ", vec4f(0)); }\n";
            return scene(std::move(code));
        }
        const bool sky = props.lightModel == LightingModel::UnlitModel && props.texUsage == TexUsage::VertexColors;
        if (!sky && props.lightModel != LightingModel::EmissiveModel)
            return {};
        auto code = readShader("shaders/emissive.wgsl");
        if (code.empty() || !addNode(code) || !appendPointShader(code))
            return {};
        const bool emission = uses(TexUsage::EmissiveTexture);
        code += fisheye ? "const fisheye = true;\n" : "const fisheye = false;\n";
        code += "@vertex fn vs(@location(0) pos: vec4f, @builtin(vertex_index) id: u32";
        if (uses(TexUsage::VertexColors))
            code += ", @location(8) color: vec4f";
        if (sizeAttribute)
            code += ", @location(7) size: f32";
        const bool authoredUV = !point && (diffuse || emission);
        if (authoredUV)
            code += ", @location(2) uv: vec2f";
        code += props.animatedMesh ? ") -> Vertex {\nreturn vertex(p.node * pos, id, "
                                   : ") -> Vertex {\nreturn vertex(pos, id, ";
        code += sky ? "color, " : uses(TexUsage::VertexColors) ? "vec4f(color.rgb, p.diffuse.a), " : "p.diffuse, ";
        code += sizeAttribute ? "size, " : "1.0, ";
        code += authoredUV ? "uv); }\n" : "vec2f(0)); }\n";
        code += "@fragment fn fs(v: Vertex) -> SceneLight {\nvar c = v.color;\n";
        if (diffuse)
            code += "c *= textureSample(tex0, sampler0, v.uv);\n";
        if (props.effects == LightingEffects::CalibratedEmission)
        {
            code += "c += vec4f(p.emission.rgb, 0);\n";
            if (emission)
                code += diffuse ? "c += vec4f(textureSample(tex1, sampler1, v.uv).rgb, 0);\n"
                                : "c += vec4f(textureSample(tex0, sampler0, v.uv).rgb, 0);\n";
        }
        code += "return sceneLight(vec4f(c.rgb * p.emission.w * p.exposure, c.a)); }\n";
        return scene(std::move(code));
    }
    Sources error() const override { return {}; }
    Sources load(StaticShaderProperties props, std::string_view name, bool fisheye) override
    {
        using Options = StaticShaderOptions;
        if (props.shader == StaticShader::Depth)
        {
            auto code = readShader("shaders/depth.wgsl");
            if (code.empty())
                return {};
            const bool masked = util::is_set(props.options, Options::AlphaMask);
            const bool textured = util::is_set(props.options, Options::BaseMap);
            const bool billboard = util::is_set(props.options, Options::Billboard);
            code += masked ? "const masked = true;\n" : "const masked = false;\n";
            code += billboard ? "const billboard = true;\n" : "const billboard = false;\n";
            code += textured ? "fn baseAlpha(uv: vec2f) -> f32 { return textureSample(baseMap, baseSampler, uv).a; }\n"
                             : "fn baseAlpha(uv: vec2f) -> f32 { return 1.0; }\n";
            code += "@vertex fn vs(@location(0) pos: vec3f";
            if (masked)
                code += ", @location(8) color: vec4f";
            if (textured)
                code += util::is_set(props.options, Options::SecondaryUV) ? ", @location(3) uv: vec4f" : ", @location(2) uv: vec2f";
            if (billboard)
                code += ", @builtin(vertex_index) id: u32";
            code += ") -> Vertex { return vertex(pos, ";
            code += textured ? "uv.xy, " : "vec2f(0), ";
            code += masked ? "color.a, " : "1.0, ";
            code += billboard ? "id); }\n" : "0u); }\n";
            return { code, std::move(code) };
        }
        if (props.shader == StaticShader::Comet)
        {
            auto code = readShader("shaders/comet.wgsl");
            if (code.empty())
                return {};
            code += fisheye ? "const fisheye = true;\n" : "const fisheye = false;\n";
            return scene(std::move(code));
        }
        if (props.shader == StaticShader::GalaxyVolume)
        {
            auto uses = [&](Options option) { return util::is_set(props.options, option); };
            const bool composite = uses(Options::GalaxyComposite);
            const bool disk = uses(Options::SingleSampleDisk);
            auto code = readShader("shaders/galaxyvolume.wgsl");
            auto fragment = readShader(composite ? "shaders/galaxyvolume_composite.wgsl" : "shaders/galaxyvolume_frag.wgsl");
            if (code.empty() || fragment.empty())
                return {};
            code += fisheye ? "const fisheye = true;\n" : "const fisheye = false;\n";
            code += uses(Options::ConvertToSRGB) ? "const convertToSRGB = true;\n" : "const convertToSRGB = false;\n";
            code += uses(Options::SurfaceBrightness) ? "const surfaceBrightness = true;\n" : "const surfaceBrightness = false;\n";
            code += disk ? "const singleDisk = true;\n" : "const singleDisk = false;\n";
            // Disk-only programs omit the volume texture from their bind group.
            code += "fn sampleVolume(uv: vec3f, level: f32) -> vec4f { return ";
            code += disk ? "vec4f(0); }\n" : "textureSampleLevel(galaxyVolume, volumeSampler, uv, level); }\n";
            if (uses(Options::GalaxyClusters))
            {
                auto cluster = readShader("shaders/galaxyvolume_cluster.wgsl");
                if (cluster.empty())
                    return {};
                code += cluster;
            }
            else if (uses(Options::GalaxyPoints))
            {
                code += "@vertex fn vs(@location(0) pos: vec2f, @location(1) rect: vec4f, "
                        "@location(2) center: vec2f, @location(3) flux: vec3f) -> Vertex {\n"
                        "return Vertex(screenPosition(pos, rect), center, flux, g.pointSigma); }\n";
            }
            else
            {
                code += "@vertex fn vs(@location(0) pos: vec2f) -> Vertex {\n"
                        "return Vertex(screenPosition(pos, g.screenRect), vec2f(0), vec3f(0), g.pointSigma); }\n";
            }
            code += fragment;
            return scene(std::move(code));
        }
        if (props.shader == StaticShader::Globular || props.shader == StaticShader::Tidal)
        {
            const bool calibrated = util::is_set(props.options, Options::CalibratedLighting);
            auto common = readShader("shaders/cluster.wgsl");
            auto variant = props.shader == StaticShader::Globular
                ? readShader(calibrated ? "shaders/globular_calibrated.wgsl" : "shaders/globular.wgsl")
                : readShader(calibrated ? "shaders/tidal_calibrated.wgsl" : "shaders/tidal.wgsl");
            if (common.empty() || variant.empty())
                return {};
            common += fisheye ? "const fisheye = true;\n" : "const fisheye = false;\n";
            common += variant;
            return scene(std::move(common));
        }
        if (props.shader == StaticShader::Galaxy)
        {
            auto galaxy = readShader("shaders/galaxy.wgsl");
            return scene(std::move(galaxy));
        }
        const auto annotationDepth = util::is_set(props.options, Options::MultisampleDepth)
            ? "@group(0) @binding(5) var depthTex: texture_depth_multisampled_2d;\n"
            : "@group(0) @binding(5) var depthTex: texture_depth_2d;\n";
        if (props.shader == StaticShader::Overlay || props.shader == StaticShader::ScriptOverlay)
        {
            auto overlay = readShader(props.shader == StaticShader::Overlay
                                      ? "shaders/overlay.wgsl" : "shaders/scriptoverlay.wgsl");
            if (util::is_set(props.options, Options::BaseMap))
            {
                overlay += R"(
@group(0) @binding(0) var image: texture_2d<f32>;
@group(0) @binding(2) var imageSampler: sampler;
@fragment fn fs(input: Vertex) -> @location(0) vec4f {
)";
                if (util::is_set(props.options, Options::BorderClamp))
                    overlay += "return borderSample(image, imageSampler, input); }";
                else
                    overlay += "return input.color * textureSample(image, imageSampler, input.uv); }";
            }
            else
            {
                overlay += "@fragment fn fs(input: Vertex) -> @location(0) vec4f { return input.color; }";
            }
            return { overlay, std::move(overlay) };
        }
        if (props.shader == StaticShader::Text)
        {
            auto text = readShader("shaders/text.wgsl");
            if (util::is_set(props.options, Options::PreserveDepth))
            {
                text += annotationDepth;
                text += R"(
fn checkDepth(p: vec4f) {
    if text.viewOrigin.z != 0 && p.z > textureLoad(depthTex, vec2i(p.xy - text.viewOrigin.xy), 0) {
        discard;
    }
})";
            }
            else
            {
                text += "fn checkDepth(p: vec4f) {}";
            }
            return { text, std::move(text) };
        }
        if (props.shader == StaticShader::Crosshair && util::is_set(props.options, Options::PreserveDepth))
        {
            auto cursor = annotationDepth + readShader("shaders/crosshair.wgsl");
            return { cursor, std::move(cursor) };
        }
        if (props.shader == StaticShader::SelPointer)
        {
            auto pointer = readShader("shaders/selpointer.wgsl");
            return { pointer, std::move(pointer) };
        }
        if (props.shader == StaticShader::SkyLine)
        {
            auto line = readShader("shaders/skyline.wgsl");
            const bool wide = util::is_set(props.options, Options::LineAsTriangles);
            const bool orbit = util::is_set(props.options, Options::Orbit);
            auto variant = orbit ? readShader(wide ? "shaders/orbit_wide.wgsl" : "shaders/orbit_native.wgsl")
                                 : readShader(wide ? "shaders/skyline_wide.wgsl" : "shaders/skyline_native.wgsl");
            if (line.empty() || variant.empty())
                return {};
            if (util::is_set(props.options, Options::PreserveDepth))
            {
                line += annotationDepth + readShader("shaders/marker_depth.wgsl");
            }
            else
            {
                line += "fn checkDepth(position: vec4f) {}\n";
            }
            line += variant;
            return scene(std::move(line));
        }
        if (props.shader == StaticShader::SurfacePsf)
            return scene(readShader("shaders/surfacepsf.wgsl"));
        if (props.shader == StaticShader::Star && props.options == Options::Billboard)
        {
            auto star = readShader("shaders/star.wgsl");
            return scene(std::move(star));
        }
        if ((props.shader == StaticShader::PsfStarPoint || props.shader == StaticShader::PsfStarGlow) &&
            props.options == Options::Billboard)
            return scene(readShader("shaders/psfstar_frag.wgsl"), readShader("shaders/psfstar_vert.wgsl"));

        if (props.shader == StaticShader::WarpMesh && props.options == Options::None)
        {
            auto warp = readShader("shaders/warpmesh.wgsl");
            return { warp, std::move(warp) };
        }
        auto vertex = readShader("shaders/quad_vert.wgsl");
        if (props.shader == StaticShader::WarpMesh)
        {
            std::string clear = "@fragment fn fs() -> @location(0) vec4f { return vec4f(0, 0, 0, ";
            clear += props.options == Options::ClearTransparent ? "0); }" : "1); }";
            return { std::move(vertex), std::move(clear) };
        }
        if (props.isExposure())
        {
            auto fragment = readShader(("shaders/" + std::string(name) + "_frag.wgsl").c_str());
            if (props.shader == StaticShader::ExposureHistogram || props.shader == StaticShader::ExposureTarget)
                fragment = readShader("shaders/exposureparams.wgsl") + fragment;
            return { std::move(vertex), std::move(fragment) };
        }
        if (props.shader == StaticShader::sRGB && util::is_set(props.options, Options::Bloom))
        {
            auto fragment = readShader("shaders/srgb_frag.wgsl");
            if (util::is_set(props.options, Options::PreserveDepth))
            {
                fragment += annotationDepth;
                fragment += R"(
struct Output {
    @location(0) color: vec4f,
    @builtin(frag_depth) depth: f32,
}
@fragment fn fs(@location(0) uv: vec2f) -> Output {
    let size = vec2i(textureDimensions(depthTex));
    let coord = clamp(vec2i(uv * vec2f(size)), vec2i(0), size - vec2i(1));
    return Output(displayColor(uv), textureLoad(depthTex, coord, 0));
}
)";
            }
            else
            {
                fragment += "@fragment fn fs(@location(0) uv: vec2f) -> @location(0) vec4f { return displayColor(uv); }";
            }
            return { std::move(vertex), std::move(fragment) };
        }
        if (props.shader == StaticShader::BloomDownsample && props.options == Options::BloomPrefilter)
            return { std::move(vertex), readShader("shaders/bloomprefilter_frag.wgsl") };
        if (props.options != Options::None && props.options != Options::BloomCoarse)
            return {};
        const bool coarse = props.options == Options::BloomCoarse;
        if (props.shader == StaticShader::BloomDownsample)
            return { std::move(vertex), readShader(coarse ? "shaders/bloomdownsample_coarse_frag.wgsl"
                                                          : "shaders/bloomdownsample_frag.wgsl") };
        if (props.shader == StaticShader::BloomUpsample)
            return { std::move(vertex), readShader(coarse ? "shaders/bloomupsample_coarse_frag.wgsl"
                                                          : "shaders/bloomupsample_frag.wgsl") };
        return {};
    }
};
} // namespace

std::unique_ptr<ShaderSourceProvider> createShaderSources(bool meter)
{
    return std::make_unique<ShaderSources>(meter);
}

} // namespace celestia::webgpu
