// Bake static glTF scenes on the geometry worker; animated meshes stay in node space.

#include "gltf.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <numeric>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <Eigen/Geometry>
#include <celmodel/model.h>
#include <celutil/filetype.h>
#include <celutil/logger.h>
#include "gltfaccessor.h"
#include "gltfanimation.h"
#include "meshmanager.h"
#include "texmanager.h"

namespace celestia::engine
{
namespace
{
namespace fs = std::filesystem;
using Handle = util::TextureHandle;
using Semantic = cmod::TextureSemantic;

fs::path localPath(std::string uri)
{
    auto length = cgltf_decode_uri(uri.data());
    uri.resize(length);
    if (uri.find_first_of(":\\") != std::string::npos || uri.find('\0') != std::string::npos)
        return {};
    fs::path path = fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(uri.data()), length)).lexically_normal();
    if (path.has_root_path() || path.empty() || *path.begin() == "..")
        return {};
    return path;
}

cgltf_result readFile(const cgltf_memory_options*, const cgltf_file_options*, const char* name,
                      cgltf_size* size, void** result)
{
    std::ifstream in(fs::path(reinterpret_cast<const char8_t*>(name)), std::ios::binary | std::ios::ate);
    if (!in)
        return cgltf_result_file_not_found;
    auto end = in.tellg();
    if (end <= 0 || static_cast<std::uintmax_t>(end) < *size)
        return cgltf_result_data_too_short;
    if (*size == 0)
        *size = static_cast<std::size_t>(end);
    auto* data = static_cast<char*>(std::malloc(*size));
    if (!data)
        return cgltf_result_out_of_memory;
    if (!in.seekg(0).read(data, static_cast<std::streamsize>(*size)))
    {
        std::free(data);
        return cgltf_result_io_error;
    }
    *result = data;
    return cgltf_result_success;
}

EncodedImage embeddedImage(const cgltf_image& image, std::string_view& mime)
{
    if (image.buffer_view && image.mime_type)
    {
        mime = image.mime_type;
        auto* data = cgltf_buffer_view_data(image.buffer_view);
        if (data && image.buffer_view->size)
            return std::make_shared<std::vector<unsigned char>>(data, data + image.buffer_view->size);
        return {};
    }
    if (!image.uri)
        return {};
    std::string_view uri(image.uri);
    auto separator = uri.find(";base64,");
    if (!uri.starts_with("data:") || separator == uri.npos || separator <= 5)
        return {};
    mime = uri.substr(5, separator - 5);
    auto payload = uri.substr(separator + 8);
    if (payload.empty() || payload.size() % 4 != 0)
        return {};
    auto size = payload.size() / 4 * 3 - (payload.ends_with("==") ? 2 : payload.ends_with("=") ? 1 : 0);
    cgltf_options options{};
    void* data = nullptr;
    if (cgltf_load_buffer_base64(&options, size, payload.data(), &data) != cgltf_result_success)
        return {};
    std::unique_ptr<unsigned char, decltype(&std::free)> bytes(static_cast<unsigned char*>(data), std::free);
    return std::make_shared<std::vector<unsigned char>>(bytes.get(), bytes.get() + size);
}

ContentType imageType(std::string_view mime)
{
    if (mime == "image/png")
        return ContentType::PNG;
    if (mime == "image/jpeg")
        return ContentType::JPEG;
    return ContentType::Unknown;
}

struct Images
{
    const fs::path& model;
    const cgltf_data& scene;
    TexturePaths& paths;
    struct Embedded
    {
        EncodedImage bytes;
        std::string_view mime;
    };
    std::vector<Embedded> embedded;

    Handle texture(const cgltf_texture_view& view, bool linear)
    {
        const auto* texture = view.texture;
        if (!texture || !texture->image)
            return Handle::Invalid;
        const auto& image = *texture->image;
        TextureFlags flags = linear ? TextureFlags::LinearColorspace : TextureFlags::None;
        MeshSampler sampler;
        if (const auto* s = texture->sampler)
        {
            auto address = [](cgltf_wrap_mode mode)
            {
                if (mode == cgltf_wrap_mode_clamp_to_edge)
                    return MeshSampler::AddressMode::EdgeClamp;
                if (mode == cgltf_wrap_mode_mirrored_repeat)
                    return MeshSampler::AddressMode::Mirror;
                return MeshSampler::AddressMode::Wrap;
            };
            sampler.wrapS = address(s->wrap_s);
            sampler.wrapT = address(s->wrap_t);
            if (s->mag_filter == cgltf_filter_type_nearest)
                sampler.magFilter = MeshSampler::Filter::Nearest;
            if (s->min_filter == cgltf_filter_type_nearest ||
                s->min_filter == cgltf_filter_type_nearest_mipmap_nearest ||
                s->min_filter == cgltf_filter_type_nearest_mipmap_linear)
                sampler.minFilter = MeshSampler::Filter::Nearest;
            if (s->min_filter == cgltf_filter_type_linear || s->min_filter == cgltf_filter_type_nearest)
            {
                sampler.mipFilter = MeshSampler::MipFilter::None;
                flags |= TextureFlags::NoMipMaps;
            }
            else if (s->min_filter == cgltf_filter_type_linear_mipmap_nearest ||
                     s->min_filter == cgltf_filter_type_nearest_mipmap_nearest)
            {
                sampler.mipFilter = MeshSampler::MipFilter::Nearest;
            }
        }
        if (image.uri && !std::string_view(image.uri).starts_with("data:"))
        {
            auto relative = localPath(image.uri);
            auto type = image.mime_type ? imageType(image.mime_type) : DetermineFileType(relative);
            std::error_code ec;
            auto path = model.parent_path() / relative;
            if (!fs::is_regular_file(path, ec))
                return Handle::Invalid;
            if (!image.mime_type && type != ContentType::PNG && type != ContentType::JPEG)
            {
                std::ifstream file(path, std::ios::binary);
                char header[8];
                if (!file.read(header, sizeof(header)))
                    return Handle::Invalid;
                if (std::memcmp(header, "\x89PNG\r\n\x1a\n", 8) == 0)
                    type = ContentType::PNG;
                else if (std::memcmp(header, "\xff\xd8\xff", 3) == 0)
                    type = ContentType::JPEG;
            }
            if (type != ContentType::PNG && type != ContentType::JPEG)
                return Handle::Invalid;
            EncodedImage external;
            return paths.getModelTexture(path, flags, { sampler, type }, external);
        }
        auto index = static_cast<std::size_t>(&image - scene.images);
        auto& [bytes, mime] = embedded[index];
        if (!bytes)
            bytes = embeddedImage(image, mime);
        auto type = imageType(mime);
        if (!bytes || type == ContentType::Unknown)
            return Handle::Invalid;
        auto key = model / (std::to_string(index) + (type == ContentType::PNG ? ".png" : ".jpg"));
        return paths.getModelTexture(key, flags, { sampler, type }, bytes);
    }
};

float emissiveStrength(const cgltf_material& material)
{
    return material.has_emissive_strength ? material.emissive_strength.emissive_strength : 1.0f;
}

bool validMaterial(const cgltf_material& material)
{
    const auto& mr = material.pbr_metallic_roughness;
    const float strength = emissiveStrength(material);
    auto finite = [](float value) { return std::isfinite(value); };
    return std::ranges::all_of(mr.base_color_factor, finite) &&
           strength >= 0.0f && finite(strength) &&
           std::ranges::all_of(material.emissive_factor, [strength](float value) { return std::isfinite(value * strength); }) &&
           finite(mr.metallic_factor) && finite(mr.roughness_factor) &&
           finite(material.alpha_cutoff) && finite(material.normal_texture.scale) &&
           finite(material.occlusion_texture.scale);
}

struct TextureCoordinate
{
    const cgltf_accessor* accessor{};
    std::optional<Eigen::Affine2f> transform;
};

using TextureCoordinates = std::array<TextureCoordinate, 5>;

void materialFor(const cgltf_primitive& prim, Images& images, TextureCoordinates& coords, cmod::Material& result)
{
    auto* source = prim.material;
    auto& pbr = result.pbr.emplace();
    result.diffuse = cmod::Color(1, 1, 1);
    if (!source)
        return;
    const auto& mr = source->pbr_metallic_roughness;
    const auto& color = mr.base_color_factor;
    result.diffuse = cmod::Color(color[0], color[1], color[2]);
    pbr.unlit = source->unlit;
    pbr.doubleSided = source->double_sided;
    pbr.blend = source->alpha_mode == cgltf_alpha_mode_blend;
    if (source->alpha_mode != cgltf_alpha_mode_opaque)
        result.opacity = color[3];
    if (source->alpha_mode == cgltf_alpha_mode_mask)
        pbr.alphaCutoff = source->alpha_cutoff;
    auto map = [&](const cgltf_texture_view& view, Handle& handle, bool linear, unsigned slot)
    {
        if (!view.texture)
            return;
        const auto& tr = view.transform;
        const auto set = view.has_transform && tr.has_texcoord ? tr.texcoord : view.texcoord;
        auto* accessor = cgltf_find_accessor(&prim, cgltf_attribute_type_texcoord, set);
        if (accessor || set == 0)
            handle = images.texture(view, linear);
        if (handle == Handle::Invalid)
        {
            util::GetLogger()->warn("glTF '{}': skipping missing or unsupported texture (UV{})\n",
                                    images.model, set);
            return;
        }
        if (!accessor)
            util::GetLogger()->warn("glTF '{}': no UVs; using (0, 0) before texture transforms\n", images.model);
        coords[slot].accessor = accessor;
        if (view.has_transform && (tr.offset[0] != 0.0f || tr.offset[1] != 0.0f || tr.rotation != 0.0f ||
                                   tr.scale[0] != 1.0f || tr.scale[1] != 1.0f))
        {
            // glTF's V axis points down, so counterclockwise rotation uses a negative angle.
            coords[slot].transform = Eigen::Translation2f(tr.offset[0], tr.offset[1]) *
                                     Eigen::Rotation2Df(-tr.rotation) *
                                     Eigen::Scaling(tr.scale[0], tr.scale[1]);
        }
    };
    map(mr.base_color_texture, result.maps[static_cast<std::size_t>(Semantic::DiffuseMap)], false, 0);
    if (pbr.unlit)
        return;

    const auto& emission = source->emissive_factor;
    const float strength = emissiveStrength(*source);
    result.emissive = cmod::Color(emission[0] * strength, emission[1] * strength, emission[2] * strength);
    pbr.metallic = mr.metallic_factor;
    pbr.roughness = mr.roughness_factor;
    pbr.normalScale = source->normal_texture.scale;
    pbr.occlusionStrength = source->occlusion_texture.scale;
    map(mr.metallic_roughness_texture, pbr.metallicRoughnessMap, true, 1);
    map(source->normal_texture, result.maps[static_cast<std::size_t>(Semantic::NormalMap)], true, 2);
    map(source->occlusion_texture, pbr.occlusionMap, true, 3);
    map(source->emissive_texture, result.maps[static_cast<std::size_t>(Semantic::EmissiveMap)], false, 4);
}

bool readAttribute(const cgltf_accessor* accessor, std::size_t index, float* dest)
{
    if (!accessor)
        return true;
    const auto size = cgltf_num_components(accessor->type);
    if (!readGltfFloats(*accessor, index, dest, size))
        return false;
    // cgltf divides by the positive maximum, so the most negative SNORM
    // code needs saturation (e.g. both -128 and -127 represent -1).
    if (accessor->normalized && (accessor->component_type == cgltf_component_type_r_8 ||
                                 accessor->component_type == cgltf_component_type_r_16))
    {
        for (std::size_t i = 0; i < size; ++i)
            dest[i] = std::max(dest[i], -1.0f);
    }
    return true;
}

struct Primitive
{
    const cgltf_primitive& source;
    Eigen::Affine3d transform;
    bool flattened;
    std::vector<cmod::Index32> indices;
    Eigen::Vector3d anchor = Eigen::Vector3d::Zero();
};

// Accumulate the low bits of each product and sum so a shared ancestor's
// scale cannot magnify the rounding of a distant translation.
void composeTranslation(const Eigen::Affine3d& step, Eigen::Vector3d& translation, Eigen::Vector3d& residual)
{
    Eigen::Vector3d sum = step.translation();
    Eigen::Vector3d error = step.linear() * residual;
    for (int i = 0; i < 3; ++i)
    {
        for (int j = 0; j < 3; ++j)
        {
            double product = step(i, j) * translation[j];
            double next = sum[i] + product;
            double delta = next - sum[i];
            error[i] += std::fma(step(i, j), translation[j], -product);
            error[i] += (sum[i] - (next - delta)) + (product - delta);
            sum[i] = next;
        }
    }
    translation = sum;
    residual = error;
}

struct SceneBounds
{
    Eigen::AlignedBox3d box;
    Eigen::AlignedBox3d folded;
    Eigen::Vector3d origin = Eigen::Vector3d::Zero();
    Eigen::Vector3d residual = Eigen::Vector3d::Zero();
    bool normalize;
};

bool preparePrimitive(Primitive& item, const Eigen::Matrix3d& errorScale,
                      const Eigen::Vector3d& residual, SceneBounds& scene, bool animated,
                      const Eigen::Affine3d* unfolded)
{
    const auto& prim = item.source;
    const bool strip = prim.type == cgltf_primitive_type_triangle_strip;
    const bool fan = prim.type == cgltf_primitive_type_triangle_fan;
    if (!strip && !fan && prim.type != cgltf_primitive_type_triangles)
    {
        util::GetLogger()->warn("glTF: skipping non-triangle primitive\n");
        return true;
    }
    if (prim.has_draco_mesh_compression)
    {
        // Optional Draco can be ignored only when ordinary fallback data exists.
        auto missing = [](const cgltf_accessor* a) { return a && !a->buffer_view && !a->is_sparse; };
        if (missing(prim.indices))
            return false;
        const auto& draco = prim.draco_mesh_compression;
        for (std::size_t i = 0; i < draco.attributes_count; ++i)
        {
            const auto& attr = draco.attributes[i];
            if (missing(cgltf_find_accessor(&prim, attr.type, attr.index)))
                return false;
        }
    }
    auto* pos = cgltf_find_accessor(&prim, cgltf_attribute_type_position, 0);
    if (!pos || pos->type != cgltf_type_vec3)
        return false;
    const auto count = prim.indices ? prim.indices->count : pos->count;
    if (count < 3 || (!strip && !fan && count % 3) || count > std::numeric_limits<int>::max() ||
        pos->count > std::numeric_limits<cmod::Index32>::max())
        return false;

    // Filter before compacting vertices so unused positions cannot affect scene bounds.
    const auto triangles = strip || fan ? count - 2 : count / 3;
    if (triangles > std::numeric_limits<int>::max() / 3)
        return false;
    item.indices.reserve(triangles * 3);
    const auto linear = item.transform.linear();
    const bool mirrored = !animated && !item.flattened && linear.determinant() < 0;
    bool anchored = false;
    for (std::size_t i = 0; i < triangles; ++i)
    {
        std::array<cmod::Index32, 3> face;
        std::array<Eigen::Vector3d, 3> triangle;
        for (std::size_t j = 0; j < 3; ++j)
        {
            auto slot = strip || fan ? i + j : 3 * i + j;
            if (fan && j == 0)
                slot = 0;
            auto index = prim.indices ? cgltf_accessor_read_index(prim.indices, slot) : slot;
            Eigen::Vector3f p;
            if (index >= pos->count || !readAttribute(pos, index, p.data()) || !p.allFinite())
                return false;
            face[j] = static_cast<cmod::Index32>(index);
            triangle[j] = p.cast<double>();
        }
        Eigen::Vector3d u = triangle[1] - triangle[0];
        Eigen::Vector3d v = triangle[2] - triangle[0];
        Eigen::Vector3d a = linear * u;
        Eigen::Vector3d b = linear * v;
        // A projected edge can be only rotation roundoff, yet perpendicular to the other edge.
        double areaScale = a.norm() * b.norm();
        if (item.flattened)
            areaScale += (errorScale * u.cwiseAbs()).norm() * b.norm()
                       + (errorScale * v.cwiseAbs()).norm() * a.norm();
        bool visibleAtRest = a.cross(b).norm() > 8 * std::numeric_limits<double>::epsilon() * areaScale;
        // A folded face can open later. Keep it in node space, but don't size the model with it.
        if (!visibleAtRest && (!unfolded || u.cross(v).isZero(0.0)))
            continue;
        if (mirrored != (strip && i % 2 != 0))
            std::swap(face[1], face[2]);
        item.indices.insert(item.indices.end(), face.begin(), face.end());
        if (!visibleAtRest)
        {
            if (scene.normalize && scene.box.isEmpty())
                for (const auto& p : triangle)
                    scene.folded.extend(*unfolded * p);
            continue;
        }
        if (!anchored)
        {
            anchored = true;
            // Anchor on geometry, not a potentially distant node pivot.
            item.anchor = triangle[0];
            Eigen::Vector3d point = item.anchor;
            Eigen::Vector3d error = Eigen::Vector3d::Zero();
            composeTranslation(item.transform, point, error);
            error += residual;
            if (scene.normalize && scene.box.isEmpty())
            {
                scene.origin = point;
                scene.residual = error;
            }
            item.transform.translation() = (point - scene.origin) + (error - scene.residual);
        }
        for (const auto& p : triangle)
            scene.box.extend(item.transform * (p - item.anchor));
    }
    if (animated)
    {
        item.transform.setIdentity();
        item.anchor.setZero();
        item.flattened = false;
    }
    return true;
}

bool appendPrimitive(cmod::Model& model, Primitive& item, Images& images,
                     const Eigen::Vector3d& offset, double scale, std::vector<cmod::Index32>& remap)
{
    auto& [prim, transform, flattened, indices, anchor] = item;
    auto* pos = cgltf_find_accessor(&prim, cgltf_attribute_type_position, 0);
    // A rank-two transform can preserve faces, but has no inverse normal matrix.
    auto* normal = flattened ? nullptr : cgltf_find_accessor(&prim, cgltf_attribute_type_normal, 0);
    auto* uv = cgltf_find_accessor(&prim, cgltf_attribute_type_texcoord, 0);
    auto* tangent = normal ? cgltf_find_accessor(&prim, cgltf_attribute_type_tangent, 0) : nullptr;
    auto* color = cgltf_find_accessor(&prim, cgltf_attribute_type_color, 0);
    if ((normal && normal->type != cgltf_type_vec3) ||
        (uv && uv->type != cgltf_type_vec2) || (tangent && tangent->type != cgltf_type_vec4) ||
        (color && color->type != cgltf_type_vec3 && color->type != cgltf_type_vec4))
        return false;

    cmod::Material material;
    TextureCoordinates coords{};
    materialFor(prim, images, coords, material);
    for (unsigned slot = 0; slot < coords.size(); ++slot)
    {
        const auto& coord = coords[slot];
        if (coord.accessor && coord.accessor->type != cgltf_type_vec2)
            return false;
        if (coord.transform || (coord.accessor && coord.accessor != uv))
            material.pbr->secondaryUV |= 1 << slot;
    }

    const auto count = indices.size();
    auto vertexCount = count;
    const unsigned int stride = material.pbr->secondaryUV ? 26 : 16;
    bool mirrored = !flattened && transform.linear().determinant() < 0;

    // Primitives may share accessors. Only referenced vertices belong in
    // this primitive's bounds, which also drive transparent draw ordering.
    std::vector<cmod::Index32> sourceIndices;
    if (normal && prim.indices)
    {
        constexpr auto unused = std::numeric_limits<cmod::Index32>::max();
        if (remap.size() < pos->count)
            remap.resize(pos->count, unused);
        sourceIndices.reserve(std::min(count, pos->count));
        for (auto& index : indices)
        {
            auto& mapped = remap[index];
            if (mapped == unused)
            {
                mapped = static_cast<cmod::Index32>(sourceIndices.size());
                sourceIndices.push_back(index);
            }
            index = mapped;
        }
        for (auto index : sourceIndices)
            remap[index] = unused;
        vertexCount = sourceIndices.size();
    }
    if (vertexCount > std::numeric_limits<unsigned int>::max() / (stride * sizeof(float)))
        return false;

    using S = cmod::VertexAttributeSemantic;
    using F = cmod::VertexAttributeFormat;
    cmod::Mesh mesh;
    std::vector<cmod::VertexAttribute> attributes{
        { S::Position, F::Float3, 0 }, { S::Normal, F::Float3, 3 }, { S::Texture0, F::Float2, 6 },
        { S::Tangent, F::Float4, 8 }, { S::Color0, F::Float4, 12 } };
    if (material.pbr->secondaryUV)
    {
        attributes.emplace_back(S::Texture1, F::Float4, 16);
        attributes.emplace_back(S::Texture2, F::Float4, 20);
        attributes.emplace_back(S::Texture3, F::Float2, 24);
    }
    if (!mesh.setVertexDescription(cmod::VertexDescription(std::move(attributes))))
        return false;

    Eigen::Matrix3d normalMatrix;
    if (normal)
        normalMatrix = transform.linear().inverse().transpose();
    std::vector<cmod::VWord> vertices(vertexCount * stride);
    std::array<Eigen::Vector3d, 3> triangle;
    for (std::size_t i = 0; i < vertexCount; ++i)
    {
        // Without authored normals each face must have its own vertices.
        auto index = normal && prim.indices ? sourceIndices[i] : indices[i];
        std::array<float, 26> v{};
        std::fill_n(v.begin() + 12, 4, 1.0f);
        for (unsigned slot = 0; slot < coords.size(); ++slot)
        {
            if (!(material.pbr->secondaryUV & (1 << slot)))
                continue;
            const auto& coord = coords[slot];
            Eigen::Map<Eigen::Vector2f> st(v.data() + 16 + 2 * slot);
            if (!readAttribute(coord.accessor, index, st.data()))
                return false;
            if (coord.transform)
                st = *coord.transform * st;
        }
        if (!readAttribute(pos, index, v.data()) ||
            !readAttribute(normal, index, v.data() + 3) ||
            !readAttribute(uv, index, v.data() + 6) ||
            !readAttribute(tangent, index, v.data() + 8) ||
            !readAttribute(color, index, v.data() + 12))
            return false;
        Eigen::Map<Eigen::Vector3f> p(v.data()), n(v.data() + 3), t(v.data() + 8);
        if (normal)
            n = (normalMatrix * n.cast<double>()).normalized().cast<float>();
        else
            triangle[i % 3] = p.cast<double>();
        p = ((transform * (p.cast<double>() - anchor) + offset) * scale).cast<float>();
        if (tangent)
        {
            if (std::abs(v[11]) != 1.0f)
                return false;
            t = (transform.linear() * t.cast<double>()).normalized().cast<float>();
            if (mirrored)
                v[11] = -v[11];
        }
        if (!std::all_of(v.begin(), v.end(), [](float x) { return std::isfinite(x); }))
            return false;
        std::memcpy(vertices.data() + i * stride, v.data(), stride * sizeof(float));
        if (!normal && i % 3 == 2)
        {
            // Translation must not affect the face area or normal.
            Eigen::Vector3d a = transform.linear() * (triangle[1] - triangle[0]);
            Eigen::Vector3d b = transform.linear() * (triangle[2] - triangle[0]);
            Eigen::Vector3f face = a.cross(b).normalized().cast<float>();
            for (std::size_t j = i - 2; j <= i; ++j)
                std::memcpy(vertices.data() + j * stride + 3, face.data(), 3 * sizeof(float));
        }
    }
    if (!normal || !prim.indices)
        std::iota(indices.begin(), indices.end(), 0U);
    mesh.setVertices(static_cast<unsigned int>(vertexCount), std::move(vertices));
    mesh.addGroup(cmod::PrimitiveGroupType::TriList, model.getMaterialCount(), std::move(indices));
    model.addMaterial(material);
    model.addMesh(std::move(mesh));
    return true;
}
} // namespace

std::unique_ptr<cmod::Model>
LoadGltf(const GeometryInfo& info, TexturePaths& paths)
{
    const auto& path = info.path;
    auto fail = [&](const char* reason) -> std::unique_ptr<cmod::Model>
    {
        util::GetLogger()->error("Cannot load glTF '{}': {}\n", path, reason);
        return nullptr;
    };
    cgltf_options options{};
    options.file.read = readFile;
    cgltf_data* raw = nullptr;
    auto filename = path.u8string();
    auto* name = reinterpret_cast<const char*>(filename.c_str());
    if (cgltf_parse_file(&options, name, &raw) != cgltf_result_success)
        return fail("invalid document");
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data(raw, cgltf_free);
    const auto& asset = data->asset;
    if (!asset.version || !std::string_view(asset.version).starts_with("2.") ||
        std::string_view(asset.min_version ? asset.min_version : asset.version) != "2.0")
        return fail("unsupported asset version");
    for (std::size_t i = 0; i < data->extensions_required_count; ++i)
    {
        std::string_view extension = data->extensions_required[i];
        if (extension != "KHR_mesh_quantization" && extension != "KHR_materials_emissive_strength" &&
            extension != "KHR_texture_transform" && extension != "KHR_materials_unlit")
            return fail("unsupported required extension");
    }
    auto decodeString = [](char* text)
    {
        if (!text)
            return true;
        auto length = cgltf_decode_string(text);
        return std::memchr(text, '\0', length) == nullptr;
    };
    for (std::size_t i = 0; i < data->images_count; ++i)
        if (!decodeString(data->images[i].uri) || !decodeString(data->images[i].mime_type))
            return fail("invalid image URI or MIME type");
    for (std::size_t i = 0; i < data->buffers_count; ++i)
    {
        auto* uri = data->buffers[i].uri;
        if (!decodeString(uri) || (uri && !std::string_view(uri).starts_with("data:") && localPath(uri).empty()))
            return fail("expected a model-relative buffer");
    }
    if (cgltf_load_buffers(&options, data.get(), name) != cgltf_result_success)
        return fail("cannot read buffers");
    for (std::size_t i = 0; i < data->buffers_count; ++i)
        if (!data->buffers[i].data)
            return fail("missing buffer");
    if (cgltf_validate(data.get()) != cgltf_result_success)
        return fail("invalid scene or accessor");

    for (std::size_t i = 0; i < data->materials_count; ++i)
        if (!validMaterial(data->materials[i]))
            return fail("invalid material parameter");

    std::vector<Eigen::Affine3d> transforms;
    if (!info.animation && !readGltfTransforms(*data, transforms))
        return fail("invalid node transforms");
    std::shared_ptr<cmod::Animation> animation;
    if (info.animation)
    {
        animation = readGltfAnimation(*data, info, transforms);
        if (!animation)
            return fail("missing, invalid or unsupported animation clip");
    }
    std::vector<Primitive> primitives;
    const auto* scene = data->scene ? data->scene : data->scenes;
    std::unordered_set<const cgltf_node*> roots;
    if (scene)
        for (std::size_t i = 0; i < scene->nodes_count; ++i)
            roots.insert(scene->nodes[i]);
    SceneBounds bounds;
    bounds.normalize = info.isNormalized;
    for (std::size_t i = 0; i < data->nodes_count; ++i)
    {
        auto* node = &data->nodes[i];
        if (!node->mesh)
            continue;
        auto* root = node;
        while (root->parent)
            root = root->parent;
        if (scene && !roots.contains(root))
            continue;
        if (node->skin)
            return fail("skinned meshes are not supported");
        const auto* weights = node->weights ? node->weights : node->mesh->weights;
        auto weightCount = node->weights ? node->weights_count : node->mesh->weights_count;
        for (std::size_t j = 0; j < weightCount; ++j)
            if (weights[j] != 0.0f)
                return fail("nonzero morph weights are not supported");
        // Detect zero scales before rotations mix the axes. Relative world-matrix
        // rank thresholds can mistake a large nonuniform scale for a collapse.
        Eigen::Affine3d transform = Eigen::Affine3d::Identity();
        Eigen::Vector3d translation = Eigen::Vector3d::Zero();
        Eigen::Vector3d residual = Eigen::Vector3d::Zero();
        Eigen::Matrix3d errorScale = Eigen::Matrix3d::Zero();
        bool flattened = false;
        bool changesShape = false;
        Eigen::Affine3d unfolded = Eigen::Affine3d::Identity();
        for (auto* current = node; current; current = current->parent)
        {
            const auto& step = transforms[current - data->nodes];
            const auto linear = step.linear();
            flattened |= linear.determinant() == 0;
            // Keep the error scale of each rotation even if a later projection
            // removes an axis or magnifies its rounding residual.
            errorScale = linear.cwiseAbs() * (errorScale + transform.linear().cwiseAbs());
            composeTranslation(step, translation, residual);
            transform.linear() = linear * transform.linear();
            if (animation)
            {
                const auto& joint = animation->nodes[current - data->nodes];
                const auto& tracks = joint.tracks;
                if (!tracks[cmod::Animation::Scale] && linear.isZero(0.0))
                {
                    // No ancestor can unfold a permanently zero-scaled part.
                    changesShape = false;
                    break;
                }
                changesShape |= tracks[cmod::Animation::Rotation] || tracks[cmod::Animation::Scale];
                // Preserve ancestor transforms, including unit conversions, when unfolding a hidden mesh.
                auto reference = step;
                if (tracks[cmod::Animation::Scale])
                    reference.linear() = joint.rotation.toRotationMatrix() *
                        (joint.scale.array() == 0.0).select(1.0, joint.scale).matrix().asDiagonal();
                unfolded = reference * unfolded;
            }
        }
        transform.translation() = translation;
        if (!transform.matrix().allFinite())
            return fail("invalid node transform");
        flattened |= transform.linear().determinant() == 0;
        for (std::size_t j = 0; j < node->mesh->primitives_count; ++j)
        {
            Primitive item{ node->mesh->primitives[j], transform, flattened, {} };
            if (!preparePrimitive(item, errorScale, residual, bounds, animation != nullptr,
                                  changesShape ? &unfolded : nullptr))
                return fail("invalid or unsupported triangle primitive");
            if (!item.indices.empty())
            {
                if (animation)
                    animation->meshNodes.push_back(i);
                primitives.push_back(std::move(item));
            }
        }
    }
    // Only use the unfolded hierarchy if the entire rest pose is hidden.
    if (bounds.box.isEmpty() && info.isNormalized)
        bounds.box = bounds.folded;
    if (primitives.empty() || (bounds.box.isEmpty() && info.isNormalized))
        return fail("empty or degenerate scene");

    // Match Model::normalize, but narrow positions only after centering the entire scene.
    auto model = std::make_unique<cmod::Model>();
    Eigen::Vector3d offset = info.center.cast<double>();
    double scale = 1.0;
    if (info.isNormalized)
    {
        if (!bounds.box.sizes().allFinite() || bounds.box.sizes().maxCoeff() <= 0)
            return fail("invalid scene extent");
        offset = -bounds.box.center() - offset;
        scale = 2.0 / bounds.box.sizes().maxCoeff();
        model->markNormalized();
    }
    Images images{ path, *data, paths, std::vector<Images::Embedded>(data->images_count) };
    std::vector<cmod::Index32> remap;
    std::vector<std::size_t> order;
    if (animation)
    {
        animation->origin = bounds.origin;
        animation->scale = scale;
        animation->offset = offset - bounds.residual;
        offset.setZero();
        scale = 1.0;
        order.resize(primitives.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_partition(order.begin(), order.end(), [&](std::size_t i)
        {
            const auto* material = primitives[i].source.material;
            return !material || material->alpha_mode != cgltf_alpha_mode_blend;
        });
    }
    for (std::size_t i = 0; i < primitives.size(); ++i)
        if (!appendPrimitive(*model, primitives[animation ? order[i] : i], images, offset, scale, remap))
            return fail("invalid vertex attributes or material");
    if (animation)
    {
        for (auto& index : order)
            index = animation->meshNodes[index];
        animation->meshNodes = std::move(order);
        if (!animation->prepareMeshes(*model))
            return fail("invalid animation bounds");
        model->animation = std::move(animation);
    }
    for (const auto& image : images.embedded)
        if (image.bytes)
            model->retainImage(image.bytes);
    return model;
}
} // namespace celestia::engine
