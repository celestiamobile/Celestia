#include "gltfanimation.h"

#include <algorithm>
#include <cmath>
#include <string>

#include <celmodel/model.h>
#include "gltfaccessor.h"
#include "meshmanager.h"

namespace cmod
{
Eigen::Vector4d
Animation::Track::sample(double time, Path path) const
{
    const bool cubic = interpolation == Cubic;
    auto next = std::upper_bound(times.begin(), times.end(), time);
    if (next == times.begin())
        return values[cubic ? 1 : 0];
    auto i = static_cast<std::size_t>(next - times.begin() - 1);
    const auto& a = values[cubic ? 3 * i + 1 : i];
    if (next == times.end() || interpolation == Step)
        return a;
    double dt = *next - times[i];
    double u = (time - times[i]) / dt;
    const auto& b = values[cubic ? 3 * i + 4 : i + 1];
    if (cubic)
    {
        double v = 1.0 - u;
        Eigen::Vector4d p = v * v * (1.0 + 2.0 * u) * a + u * u * (1.0 + 2.0 * v) * b
                          + dt * u * v * (v * values[3 * i + 2] - u * values[3 * i + 3]);
        if (path == Rotation)
        {
            if (p.squaredNorm() == 0.0)
                return a;
            p.normalize();
        }
        return p;
    }
    if (path == Rotation)
        return Eigen::Quaterniond(a).slerp(u, Eigen::Quaterniond(b)).normalized().coeffs();
    return a + u * (b - a);
}

Eigen::AlignedBox3d
Animation::Track::range() const
{
    Eigen::AlignedBox3d box;
    for (std::size_t i = 0; i < times.size(); ++i)
    {
        auto p = values[interpolation == Cubic ? 3 * i + 1 : i].head<3>();
        box.extend(p);
        // The equivalent Bezier control hull also contains Hermite overshoot.
        if (interpolation == Cubic)
        {
            if (i > 0)
                box.extend(p - (times[i] - times[i - 1]) / 3.0 * values[3 * i].head<3>());
            if (i + 1 < times.size())
                box.extend(p + (times[i + 1] - times[i]) / 3.0 * values[3 * i + 2].head<3>());
        }
    }
    return box;
}

Eigen::Affine3d
Animation::Node::local(double time) const
{
    Eigen::Affine3d result = rest;
    if (tracks[Translation])
        result.translation() = tracks[Translation]->sample(time, Translation).head<3>();
    if (tracks[Rotation] || tracks[Scale])
    {
        auto r = tracks[Rotation] ? Eigen::Quaterniond(tracks[Rotation]->sample(time, Rotation)) : rotation;
        Eigen::Vector3d s = scale;
        if (tracks[Scale])
            s = tracks[Scale]->sample(time, Scale).head<3>();
        result.linear() = r.toRotationMatrix() * s.asDiagonal();
    }
    return result;
}

double
Animation::clipTime(double seconds) const
{
    double time = std::max(0.0, (seconds - epoch) * rate);
    if (loop && duration > 0.0 && std::isfinite(time))
        return std::fmod(time, duration);
    return std::min(time, duration);
}

void
Animation::evaluate(double seconds, std::vector<Eigen::Affine3d>& pose, std::vector<int>* winding) const
{
    double time = clipTime(seconds);
    pose.resize(nodes.size());
    if (winding)
        winding->resize(nodes.size());
    for (auto i : order)
    {
        const auto& node = nodes[i];
        auto local = node.local(time);
        if (node.parent == nodes.size())
        {
            local.translation() -= origin;
            pose[i] = local;
        }
        else
            pose[i] = pose[node.parent] * local;
        if (winding)
        {
            // Composing rotations around a zero scale can round a singular determinant away from zero.
            double det = local.linear().determinant();
            int parent = node.parent == nodes.size() ? 1 : (*winding)[node.parent];
            (*winding)[i] = parent * ((det > 0.0) - (det < 0.0));
        }
    }
    // Apply the same offset and uniform scale as the static importer, after
    // distant node translations have cancelled against the scene origin.
    for (auto& transform : pose)
    {
        transform.translation() += offset;
        transform.matrix().topRows<3>() *= scale;
    }
}

Eigen::Affine3d
Animation::meshPose(std::size_t mesh, std::span<const Eigen::Affine3d> pose) const
{
    auto transform = pose[meshNodes[mesh]];
    return transform.translate(meshOrigins[mesh]);
}

bool
Animation::prepareMeshes(Model& model)
{
    // Only traversal needs the full clip envelope. Rotation preserves distance
    // to the pivot, so one conservative reach per node suffices.
    std::vector<double> reach(nodes.size(), -1.0);
    meshOrigins.resize(model.getMeshCount(), Eigen::Vector3d::Zero());
    for (unsigned int i = 0; i < model.getMeshCount(); ++i)
    {
        auto* mesh = model.getMesh(i);
        auto box = mesh->getBoundingBox().cast<double>();
        // Keep distant local coordinates out of the float vertex shader.
        Eigen::Vector3d anchor = box.min().cwiseMax(0.0) + box.max().cwiseMin(0.0);
        box.translate(meshOrigins[i]);
        if (!anchor.isZero(0.0))
        {
            mesh->transform(-anchor.cast<float>(), 1.0f);
            meshOrigins[i] += anchor;
        }
        auto& r = reach[meshNodes[i]];
        r = std::max(r, box.min().cwiseAbs().cwiseMax(box.max().cwiseAbs()).norm());
    }
    double limit = 0.0;
    for (auto it = order.rbegin(); it != order.rend(); ++it)
    {
        double r = reach[*it];
        if (r < 0.0)
            continue;
        const auto& node = nodes[*it];
        if (const auto& scaleTrack = node.tracks[Scale])
        {
            auto range = scaleTrack->range();
            r *= std::max(range.min().cwiseAbs().maxCoeff(), range.max().cwiseAbs().maxCoeff());
        }
        else
        {
            // The maximum absolute row sum of A^T A bounds its largest eigenvalue.
            Eigen::Matrix3d gram = node.rest.linear().transpose() * node.rest.linear();
            r *= std::sqrt(gram.cwiseAbs().rowwise().sum().maxCoeff());
        }
        Eigen::AlignedBox3d translations(node.rest.translation());
        if (node.tracks[Translation])
            translations = node.tracks[Translation]->range();
        if (node.parent == nodes.size())
            translations.translate(-origin);
        r += translations.min().cwiseAbs().cwiseMax(translations.max().cwiseAbs()).norm();
        if (!std::isfinite(r))
            return false;
        if (node.parent == nodes.size())
            limit = std::max(limit, r);
        else
            reach[node.parent] = std::max(reach[node.parent], r);
    }
    cullingRadius = static_cast<float>((limit + offset.norm()) * scale);
    return std::isfinite(cullingRadius) && cullingRadius > 0.0f;
}
}

namespace celestia::engine
{
namespace
{
std::string clipName(char* name)
{
    // cgltf decodes each JSON UTF-16 escape separately. Combine surrogate pairs.
    std::string text(name, cgltf_decode_string(name));
    for (std::size_t i = 0; i + 6 <= text.size(); ++i)
    {
        const auto* p = reinterpret_cast<const unsigned char*>(text.data() + i);
        if (p[0] != 0xed || (p[1] & 0xf0) != 0xa0 || p[3] != 0xed || (p[4] & 0xf0) != 0xb0)
            continue;
        unsigned high = ((p[1] & 15) << 6) | (p[2] & 63);
        unsigned low = ((p[4] & 15) << 6) | (p[5] & 63);
        unsigned scalar = 0x10000 + (high << 10) + low;
        text[i] = static_cast<char>(0xf0 | (scalar >> 18));
        text[i + 1] = static_cast<char>(0x80 | ((scalar >> 12) & 63));
        text[i + 2] = static_cast<char>(0x80 | ((scalar >> 6) & 63));
        text[i + 3] = static_cast<char>(0x80 | (scalar & 63));
        text.erase(i + 4, 2);
        i += 3;
    }
    return text;
}
}

std::shared_ptr<cmod::Animation>
readGltfAnimation(const cgltf_data& data, const GeometryInfo& info, std::vector<Eigen::Affine3d>& transforms)
{
    using Animation = cmod::Animation;
    const auto& settings = *info.animation;
    const cgltf_animation* clip = nullptr;
    for (std::size_t i = 0; i < data.animations_count; ++i)
    {
        const auto& candidate = data.animations[i];
        if (settings.clip.empty() || (candidate.name && settings.clip == clipName(candidate.name)))
        {
            clip = &candidate;
            break;
        }
    }
    if (!clip || !clip->channels_count)
        return nullptr;
    auto result = std::make_shared<Animation>();
    result->epoch = settings.epoch;
    result->rate = settings.rate;
    result->loop = settings.loop;
    result->nodes.resize(data.nodes_count);
    if (!readGltfTransforms(data, transforms, result.get()))
        return nullptr;
    for (std::size_t i = 0; i < data.nodes_count; ++i)
    {
        const auto& src = data.nodes[i];
        auto& node = result->nodes[i];
        node.parent = src.parent ? src.parent - data.nodes : data.nodes_count;
        if (!src.parent)
            result->order.push_back(i);
    }
    for (std::size_t i = 0; i < result->order.size(); ++i)
    {
        const auto& parent = data.nodes[result->order[i]];
        if (parent.children_count > data.nodes_count - result->order.size())
            return nullptr;
        for (std::size_t j = 0; j < parent.children_count; ++j)
            result->order.push_back(parent.children[j] - data.nodes);
    }
    if (result->order.size() != data.nodes_count)
        return nullptr;
    std::vector<std::shared_ptr<Animation::Track>> samplers(clip->samplers_count);
    for (std::size_t i = 0; i < clip->channels_count; ++i)
    {
        const auto& channel = clip->channels[i];
        if (!channel.target_node)
            continue;
        if (channel.target_node->has_matrix || !channel.sampler)
            return nullptr;
        Animation::Path path;
        switch (channel.target_path)
        {
        case cgltf_animation_path_type_translation: path = Animation::Translation; break;
        case cgltf_animation_path_type_rotation: path = Animation::Rotation; break;
        case cgltf_animation_path_type_scale: path = Animation::Scale; break;
        default: return nullptr;
        }
        auto& track = result->nodes[channel.target_node - data.nodes].tracks[path];
        if (track)
            return nullptr;
        const auto& sampler = *channel.sampler;
        auto& cached = samplers[channel.sampler - clip->samplers];
        if (cached)
        {
            if (sampler.output->type != (path == Animation::Rotation ? cgltf_type_vec4 : cgltf_type_vec3))
                return nullptr;
            track = cached;
            continue;
        }
        track = cached = std::make_shared<Animation::Track>();
        switch (sampler.interpolation)
        {
        case cgltf_interpolation_type_step: track->interpolation = Animation::Track::Step; break;
        case cgltf_interpolation_type_linear: track->interpolation = Animation::Track::Linear; break;
        case cgltf_interpolation_type_cubic_spline: track->interpolation = Animation::Track::Cubic; break;
        default: return nullptr;
        }
        const auto* input = sampler.input;
        const auto* output = sampler.output;
        const bool cubic = track->interpolation == Animation::Track::Cubic;
        if (!input || !output || !input->count || input->type != cgltf_type_scalar || input->normalized ||
            input->component_type != cgltf_component_type_r_32f ||
            output->type != (path == Animation::Rotation ? cgltf_type_vec4 : cgltf_type_vec3) ||
            (cubic ? output->count % 3 != 0 || output->count / 3 != input->count : output->count != input->count))
            return nullptr;
        const bool packedRotation = path == Animation::Rotation && output->normalized &&
            (output->component_type == cgltf_component_type_r_8 || output->component_type == cgltf_component_type_r_8u ||
             output->component_type == cgltf_component_type_r_16 || output->component_type == cgltf_component_type_r_16u);
        if (!packedRotation && (output->component_type != cgltf_component_type_r_32f || output->normalized))
            return nullptr;
        for (std::size_t j = 0; j < input->count; ++j)
        {
            float t;
            if (!readGltfFloats(*input, j, &t, 1) || !std::isfinite(t) || t < 0 ||
                (j && t <= track->times.back()))
                return nullptr;
            track->times.push_back(t);
        }
        result->duration = std::max(result->duration, track->times.back());
        for (std::size_t j = 0; j < output->count; ++j)
        {
            Eigen::Vector4f v = Eigen::Vector4f::Zero();
            if (!readGltfFloats(*output, j, v.data(), cgltf_num_components(output->type)) || !v.allFinite())
                return nullptr;
            if (packedRotation)
                v = v.cwiseMax(-1.0f);
            auto& value = track->values.emplace_back(v.cast<double>());
            if (path == Animation::Rotation && (!cubic || j % 3 == 1))
            {
                if (value.squaredNorm() == 0.0)
                    return nullptr;
                value.normalize();
            }
        }
    }
    return result;
}
}
