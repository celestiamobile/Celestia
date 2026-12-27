// SPDX-License-Identifier: GPL-2.0-or-later

#include <celengine/shadermanager.h>
#include <celengine/multiscattering.h>
#include <fstream>
#include <iostream>
#include <iterator>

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
    Sources load(const ShaderProperties& props, bool fisheye) override
    {
        auto uses = [&](TexUsage usage) { return util::is_set(props.texUsage, usage); };
        const bool diffuse = uses(TexUsage::DiffuseTexture);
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
            return { code, std::move(code) };
        }
        const bool shell = model == LightingModel::AtmosphereModel;
        if (shell || (uses(TexUsage::TextureCoordTransform) &&
            (model == LightingModel::DiffuseModel || model == LightingModel::StarModel ||
             model == LightingModel::PerPixelSpecularModel || model == LightingModel::UnlitModel)))
        {
            auto supported = TexUsage::TextureCoordTransform | TexUsage::SpecularInDiffuseAlpha |
                             TexUsage::CompressedNormalTexture | TexUsage::CloudShadowTexture |
                             TexUsage::RingShadowTexture | TexUsage::Scattering | TexUsage::ScatteringFallback |
                             TexUsage::TerrainScattering | TexUsage::BelowDatum | TexUsage::PlanetshineScattering;
            const bool cloudShadow = uses(TexUsage::CloudShadowTexture);
            bool textured = cloudShadow;
            for (auto map : SurfaceMaps)
            {
                supported |= map;
                textured |= uses(map);
            }
            if ((props.texUsage & ~supported) != TexUsage::None ||
                (props.shadowCounts & ~(ShadowMask::AnyEclipse | ShadowMask::AnyCloud | ShadowMask::AnyRing)) != ShadowMask::None ||
                (props.effects != LightingEffects::None && props.effects != LightingEffects::SurfacePsf &&
                 props.effects != LightingEffects::AtmosphereTransmission &&
                 props.effects != LightingEffects::SurfaceEmission && props.effects != LightingEffects::CloudLighting))
                return {};
            auto code = readShader("shaders/surface.wgsl");
            if (code.empty())
                return {};
            if (props.surfaceLayout() != 0)
            {
                constexpr std::string_view marker = "// ENVIRONMENT";
                auto pos = code.find(marker);
                if (pos == std::string::npos)
                    return {};
                code.replace(pos, marker.size(), "env: Environment,");
                code += "fn environment() -> Environment { return p.env; }\n";
            }
            else
            {
                code += "fn environment() -> Environment { return Environment(); }\n";
            }
            if (props.hasEclipseShadows())
            {
                auto eclipse = readShader("shaders/eclipse.wgsl");
                constexpr std::string_view marker = "// ECLIPSE_ROWS";
                auto pos = code.find(marker);
                if (eclipse.empty() || pos == std::string::npos)
                    return {};
                code.replace(pos, marker.size(), "eclipses: array<Eclipse, 12>,");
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
            flag("transmissionOnly", props.effects == LightingEffects::AtmosphereTransmission);
            flag("atmospheric", props.usesAtmosphericLighting());
            flag("multiple", props.multipleScattering);
            flag("planetshine", props.usesPlanetshine());
            flag("terrainView", uses(TexUsage::TerrainScattering));
            flag("belowDatum", uses(TexUsage::BelowDatum));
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
fn atmosphere(pos: vec3f, rgb: vec3f) -> vec3f { return rgb; }
)";
            }
            if (uses(TexUsage::RingShadowTexture))
                code += R"(
@group(0) @binding(19) var ringTex: texture_2d<f32>;
@group(0) @binding(20) var ringSampler: sampler;
fn ringVisibility(u: f32, i: u32) -> f32 {
    if u < 0.0 || u > 1.0 { return 1.0; }
    return 1.0 - textureSampleLevel(ringTex, ringSampler, vec2f(u, 0), p.env.ringLOD[i]).a;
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
            code += "@vertex fn vs(@location(0) pos: vec3f";
            if (textured)
                code += ", @location(2) uv: vec2f";
            if (normal)
                code += ", @location(6) tangent: vec3f";
            code += ") -> Vertex { return vertex(pos, ";
            code += textured ? "uv, " : "vec2f(0), ";
            code += normal ? "tangent); }\n" : "vec3f(0)); }\n";
            code += "@fragment fn fs(v: Vertex) -> @location(0) vec4f { return shade(v";
            constexpr std::array coords{ "v.uv01.xy", "v.uv01.zw", "v.uv23.xy", "v.uv23.zw", "v.uv45.xy", "v.uv45.zw" };
            unsigned int slot = 0;
            for (auto map : SurfaceMaps)
            {
                if (uses(map))
                {
                    auto index = std::to_string(slot);
                    code += ", textureSample(tex" + index + ", sampler" + index + ", " + coords[slot++] + ")";
                }
                else
                {
                    code += map == TexUsage::DiffuseTexture ? ", vec4f(1)" : ", vec4f(0)";
                }
            }
            if (cloudShadow)
            {
                auto index = std::to_string(slot);
                code += ", textureSample(tex" + index + ", sampler" + index + ", v.cloudUV).a";
            }
            else
            {
                code += ", 0.0";
            }
            code += "); }\n";
            return { code, std::move(code) };
        }
        const bool sky = props.lightModel == LightingModel::UnlitModel && props.texUsage == TexUsage::VertexColors;
        if (!sky && props.lightModel != LightingModel::EmissiveModel)
            return {};
        auto code = readShader("shaders/emissive.wgsl");
        if (code.empty())
            return {};
        const bool sprite = uses(TexUsage::PointSprite);
        const bool sizeAttribute = sprite || uses(TexUsage::StaticSizeAttribute);
        const bool point = sprite || uses(TexUsage::StaticPointSize);
        const bool emission = uses(TexUsage::EmissiveTexture);
        code += fisheye ? "const fisheye = true;\n" : "const fisheye = false;\n";
        code += uses(TexUsage::Billboard) ? "const billboard = true;\n" : "const billboard = false;\n";
        code += point ? "const pointUV = true;\n" : "const pointUV = false;\n";
        code += sprite ? "const sized = true;\n" : "const sized = false;\n";
        code += "@vertex fn vs(@location(0) pos: vec4f, @builtin(vertex_index) id: u32";
        if (uses(TexUsage::VertexColors))
            code += ", @location(8) color: vec4f";
        if (sizeAttribute)
            code += ", @location(7) size: f32";
        const bool authoredUV = !point && (diffuse || emission);
        if (authoredUV)
            code += ", @location(2) uv: vec2f";
        code += ") -> Vertex {\nreturn vertex(pos, id, ";
        code += sky ? "color, " : uses(TexUsage::VertexColors) ? "vec4f(color.rgb, p.diffuse.a), " : "p.diffuse, ";
        code += sizeAttribute ? "size, " : "1.0, ";
        code += authoredUV ? "uv); }\n" : "vec2f(0)); }\n";
        code += "@fragment fn fs(v: Vertex) -> @location(0) vec4f {\nvar c = v.color;\n";
        if (diffuse)
            code += "c *= textureSample(tex0, sampler0, v.uv);\n";
        if (props.effects == LightingEffects::CalibratedEmission)
        {
            code += "c += vec4f(p.emission.rgb, 0);\n";
            if (emission)
                code += diffuse ? "c += vec4f(textureSample(tex1, sampler1, v.uv).rgb, 0);\n"
                                : "c += vec4f(textureSample(tex0, sampler0, v.uv).rgb, 0);\n";
        }
        code += "return vec4f(c.rgb * p.emission.w * p.exposure, c.a); }\n";
        return { code, std::move(code) };
    }
    Sources error() const override { return {}; }
    Sources load(StaticShaderProperties props, std::string_view, bool fisheye) override
    {
        using Options = StaticShaderOptions;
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
            return { code, std::move(code) };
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
            return { common, std::move(common) };
        }
        if (props.shader == StaticShader::Galaxy)
        {
            auto galaxy = readShader("shaders/galaxy.wgsl");
            return { galaxy, std::move(galaxy) };
        }
        if (props.shader == StaticShader::Text && props.options == Options::PreserveDepth)
        {
            auto text = readShader("shaders/text.wgsl");
            return { text, std::move(text) };
        }
        if (props.shader == StaticShader::Crosshair && props.options == Options::PreserveDepth)
        {
            auto cursor = readShader("shaders/crosshair.wgsl");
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
                line += readShader("shaders/marker_depth.wgsl");
            }
            else
            {
                line += "fn checkDepth(position: vec4f) {}\n";
            }
            line += variant;
            return { line, std::move(line) };
        }
        if (props.shader == StaticShader::Star && props.options == Options::Billboard)
        {
            auto star = readShader("shaders/star.wgsl");
            return { star, std::move(star) };
        }
        if ((props.shader == StaticShader::PsfStarPoint || props.shader == StaticShader::PsfStarGlow) &&
            props.options == Options::Billboard)
            return { readShader("shaders/psfstar_vert.wgsl"), readShader("shaders/psfstar_frag.wgsl") };

        auto vertex = readShader("shaders/quad_vert.wgsl");
        if (props.shader == StaticShader::sRGB && props.options == Options::Bloom)
            return { std::move(vertex), readShader("shaders/srgb_frag.wgsl") };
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

std::unique_ptr<ShaderSourceProvider> createShaderSources()
{
    return std::make_unique<ShaderSources>();
}

} // namespace celestia::webgpu
