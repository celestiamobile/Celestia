#include "meshlod.h"

#include <config.h>

#include <algorithm>
#include <array>
#include <cmath>

#ifdef HAVE_MESHOPTIMIZER
#include <meshoptimizer.h>
#endif

#include "model.h"

namespace cmod
{
#if defined(MESHOPTIMIZER_VERSION) && MESHOPTIMIZER_VERSION >= 220
namespace
{

bool
canSimplify(const PrimitiveGroup& group, const Material* material)
{
    if (group.prim != PrimitiveGroupType::TriList || group.indices.size() < 3 * 256 ||
        group.indices.size() % 3 != 0)
        return false;
    if (!material)
        return true;
    if (material->pbr)
        return !material->pbr->blend && material->pbr->alphaCutoff < 0.0f;
    return material->opacity == 1.0f && material->blend == BlendMode::NormalBlend;
}

MeshLods
generateLods(const Model& model, const Mesh& mesh)
{
    MeshLods lods;
    lods.groups.resize(mesh.getGroupCount());
    const auto& desc = mesh.getVertexDescription();
    const auto& position = desc.getAttribute(VertexAttributeSemantic::Position);
    std::array<float, 32> weights{};
    if (position.format != VertexAttributeFormat::Float3 || mesh.getVertexCount() == 0 ||
        desc.getAttribute(VertexAttributeSemantic::Color0).format == VertexAttributeFormat::UByte4 ||
        mesh.getVertexStrideWords() > weights.size())
        return lods;

    // Zero weights let meshoptimizer read the interleaved vertex data directly.
    for (const auto& attr : desc.attributes())
    {
        if (attr.format == VertexAttributeFormat::UByte4)
            continue;
        float weight = 0.0f;
        if (attr.semantic == VertexAttributeSemantic::Normal || attr.semantic == VertexAttributeSemantic::Tangent)
            weight = 0.5f;
        else if (attr.semantic == VertexAttributeSemantic::Color0 ||
                 (attr.semantic >= VertexAttributeSemantic::Texture0 && attr.semantic <= VertexAttributeSemantic::Texture3))
            weight = 1.0f;
        std::fill_n(weights.begin() + attr.offsetWords, VertexAttribute::getFormatSizeWords(attr.format), weight);
    }

    const auto* vertices = reinterpret_cast<const float*>(mesh.getVertexData());
    const auto* positions = vertices + position.offsetWords;
    const auto stride = desc.strideBytes();
    const float maxError = 0.05f * meshopt_simplifyScale(positions, mesh.getVertexCount(), stride);
    std::size_t offset = 0;
    for (unsigned int i = 0; i < mesh.getGroupCount(); ++i)
        offset += mesh.getGroup(i)->indices.size();

    std::vector<Index32> welded;
    std::vector<Index32> simplified;
    for (unsigned int i = 0; i < mesh.getGroupCount(); ++i)
    {
        const auto& group = *mesh.getGroup(i);
        const auto& indices = group.indices;
        if (!canSimplify(group, model.getMaterial(group.materialIndex)) ||
            *std::max_element(indices.begin(), indices.end()) >= mesh.getVertexCount())
            continue;

        // 3DS and unindexed glTF duplicate vertices per face. Weld only identical records.
        welded.resize(indices.size());
        simplified.resize(indices.size());
        meshopt_generateShadowIndexBuffer(welded.data(), indices.data(), indices.size(),
                                          vertices, mesh.getVertexCount(), stride, stride);
        std::size_t previous = indices.size();
        for (unsigned int divisor : { 2u, 4u, 8u, 16u })
        {
            // Simplify from the original so errors are directly comparable across levels.
            float error;
            const auto count = meshopt_simplifyWithAttributes(
                simplified.data(), welded.data(), welded.size(), positions, mesh.getVertexCount(), stride,
                vertices, stride, weights.data(), mesh.getVertexStrideWords(), nullptr,
                welded.size() / (3 * divisor) * 3, maxError,
                meshopt_SimplifySparse | meshopt_SimplifyLockBorder | meshopt_SimplifyErrorAbsolute, &error);
            if (count == 0 || count > previous * 0.9 || !std::isfinite(error))
                break;

            auto& level = lods.groups[i].emplace_back();
            level.error = error;
            level.draw.prim = group.prim;
            level.draw.materialIndex = group.materialIndex;
            level.draw.indicesOffset = static_cast<int>(offset + lods.indices.size());
            level.draw.indicesCount = static_cast<int>(count);
            lods.indices.insert(lods.indices.end(), simplified.begin(), simplified.begin() + count);
            previous = count;
        }
    }
    return lods;
}

} // namespace

std::vector<MeshLods>
generateMeshLods(const Model& model)
{
    std::vector<MeshLods> result;
    for (unsigned int i = 0; i < model.getMeshCount(); ++i)
        result.push_back(generateLods(model, *model.getMesh(i)));
    return result;
}
#else
std::vector<MeshLods> generateMeshLods(const Model&) { return {}; }
#endif

} // namespace cmod
