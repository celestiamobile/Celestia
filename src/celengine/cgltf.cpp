#include <cstring>
#include <cmath>
#include <limits>
#include <string_view>
#include <celcompat/charconv.h>

static float parseFloat(const char* text)
{
    float value;
    const char* end = text + std::strlen(text);
    auto [ptr, ec] = celestia::compat::from_chars(text, end, value);
    return ec == std::errc{} && ptr == end ? value : std::numeric_limits<float>::quiet_NaN();
}

#define CGLTF_ATOF parseFloat
#define CGLTF_IMPLEMENTATION
#include "gltfaccessor.h"
#include "gltfanimation.h"

namespace celestia::engine
{
// cgltf stores JSON numbers as floats. Read node transforms from the original
// JSON so nearby instances retain their separation at large world coordinates.
bool readGltfTransforms(const cgltf_data& data, std::vector<Eigen::Affine3d>& transforms, cmod::Animation* animation)
{
    jsmn_parser parser{};
    int count = jsmn_parse(&parser, data.json, data.json_size, nullptr, 0);
    if (count <= 0)
        return false;
    std::vector<jsmntok_t> tokens(count);
    jsmn_init(&parser);
    if (jsmn_parse(&parser, data.json, data.json_size, tokens.data(), tokens.size()) != count)
        return false;

    auto text = [&](int index)
    {
        const auto& token = tokens[index];
        return std::string_view(data.json + token.start, token.end - token.start);
    };
    auto read = [&](int index, auto& value)
    {
        if (tokens[index].type != JSMN_ARRAY || tokens[index].size != value.size())
            return false;
        for (int i = 0; i < value.size(); ++i)
        {
            auto number = text(index + 1 + i);
            const char* end = number.data() + number.size();
            auto& component = value.data()[i];
            auto [ptr, ec] = compat::from_chars(number.data(), end, component);
            if (ec != std::errc{} || ptr != end || !std::isfinite(component))
                return false;
        }
        return true;
    };

    transforms.resize(data.nodes_count);
    int index = 1;
    for (int i = 0; i < tokens[0].size; ++i)
    {
        if (text(index) != "nodes")
        {
            index = cgltf_skip_json(tokens.data(), index + 1);
            continue;
        }
        ++index;
        if (tokens[index].type != JSMN_ARRAY || tokens[index].size != static_cast<int>(data.nodes_count))
            return false;
        ++index;
        for (auto& transform : transforms)
        {
            Eigen::Vector3d translation = Eigen::Vector3d::Zero();
            Eigen::Vector3d scale = Eigen::Vector3d::Ones();
            Eigen::Quaterniond rotation = Eigen::Quaterniond::Identity();
            bool matrix = false;
            const int fields = tokens[index++].size;
            for (int field = 0; field < fields; ++field)
            {
                auto key = text(index++);
                if (key == "matrix")
                {
                    if (!read(index, transform.matrix()))
                        return false;
                    matrix = true;
                }
                else if ((key == "translation" && !read(index, translation)) ||
                         (key == "rotation" && !read(index, rotation.coeffs())) ||
                         (key == "scale" && !read(index, scale)))
                    return false;
                index = cgltf_skip_json(tokens.data(), index);
            }
            if (!matrix)
            {
                const double norm2 = rotation.squaredNorm();
                if (!(norm2 > 0.0) || !std::isfinite(norm2))
                    return false;
                // Use the homogeneous quaternion formula: equal components cancel
                // exactly for quarter turns, even before a large parent scale.
                const auto q = rotation.vec();
                Eigen::Matrix3d r;
                for (int i = 0; i < 3; ++i)
                {
                    int j = (i + 1) % 3;
                    int k = (i + 2) % 3;
                    r(i, i) = (rotation.w() * rotation.w() + q[i] * q[i]) - (q[j] * q[j] + q[k] * q[k]);
                    r(i, j) = 2 * (q[i] * q[j] - rotation.w() * q[k]);
                    r(j, i) = 2 * (q[i] * q[j] + rotation.w() * q[k]);
                }
                transform.setIdentity();
                transform.linear() = (r / norm2) * scale.asDiagonal();
                transform.translation() = translation;
            }
            if (animation)
            {
                auto& node = animation->nodes[&transform - transforms.data()];
                node.rest = transform;
                node.rotation = rotation.normalized();
                node.scale = scale;
            }
        }
        return true;
    }
    return transforms.empty();
}

bool readGltfFloats(const cgltf_accessor& accessor, cgltf_size index, float* dest, cgltf_size size)
{
    if (!accessor.is_sparse)
        return cgltf_accessor_read_float(&accessor, index, dest, size);

    // cgltf uses the base stride for both streams, but sparse values are tightly packed.
    auto view = accessor;
    view.stride = cgltf_calc_size(view.type, view.component_type);
    if (const auto* value = cgltf_find_sparse_index(&view, index))
        return cgltf_element_read_float(value, view.type, view.component_type, view.normalized, dest, size);

    view.is_sparse = false;
    view.stride = accessor.stride;
    return cgltf_accessor_read_float(&view, index, dest, size);
}
}
