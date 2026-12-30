#include <algorithm>
#include <bit>
#include <filesystem>
#include <fstream>
#include <vector>

#include <doctest.h>

#include <celengine/geometrytraits.h>
#include <celmodel/model.h>

TEST_CASE("Mesh LOD accounts for perspective magnification away from the optical axis")
{
    using cmod::meshUnitsPerPixel;
    const auto center = meshUnitsPerPixel(100, 100, 0, 0.01f);
    CHECK(meshUnitsPerPixel(100, 50, 0, 0.01f) == doctest::Approx(center / 4));
    CHECK(meshUnitsPerPixel(100, 10, 11, 0.01f) < 0);
}

TEST_CASE("Mesh LOD preserves original groups and selects by object-space error")
{
    cmod::Mesh mesh;
    using S = cmod::VertexAttributeSemantic;
    using F = cmod::VertexAttributeFormat;
    REQUIRE(mesh.setVertexDescription(cmod::VertexDescription({ { S::Texture0, F::Float2, 0 },
                                                               { S::Position, F::Float3, 2 } })));
    constexpr unsigned int side = 33;
    std::vector<cmod::VWord> vertices;
    std::vector<cmod::Index32> indices;
    for (unsigned int y = 0; y < side; ++y)
    {
        for (unsigned int x = 0; x < side; ++x)
        {
            float u = static_cast<float>(x) / (side - 1);
            float v = static_cast<float>(y) / (side - 1);
            for (float value : { u, v, u, v, u * u + v * v })
                vertices.push_back(std::bit_cast<cmod::VWord>(value));
            if (x + 1 < side && y + 1 < side)
            {
                auto i = y * side + x;
                indices.insert(indices.end(), { i, i + 1, i + side, i + 1, i + side + 1, i + side });
            }
        }
    }
    SUBCASE("Unindexed faces share identical vertices across multiple material groups")
    {
        std::vector<cmod::VWord> expanded;
        for (unsigned int group = 0; group < 2; ++group)
        {
            std::vector<cmod::Index32> faces;
            for (auto index : indices)
            {
                faces.push_back(static_cast<cmod::Index32>(expanded.size() / 5));
                auto start = vertices.begin() + index * 5;
                expanded.insert(expanded.end(), start, start + 5);
            }
            mesh.addGroup(cmod::PrimitiveGroupType::TriList, group, std::move(faces));
        }
        const auto count = static_cast<unsigned int>(expanded.size() / 5);
        mesh.setVertices(count, std::move(expanded));
        mesh.rebuildIndexMetadata();
        cmod::Model model;
        model.addMesh(std::move(mesh));
        auto levels = cmod::generateMeshLods(model);
        REQUIRE(levels.size() == 1);
        for (unsigned int i = 0; i < 2; ++i)
        {
            auto* draw = levels[0].select(i, 1.0f);
            REQUIRE(draw);
            CHECK(draw->materialIndex == i);
            CHECK(draw->indicesCount < static_cast<int>(indices.size()));
        }
    }
    SUBCASE("Indexed faces with mixed coverage and primitives")
    {
        mesh.addGroup(cmod::PrimitiveGroupType::TriList, 0, std::vector(indices));
        mesh.addGroup(cmod::PrimitiveGroupType::TriList, 1, std::vector(indices));
        mesh.addGroup(cmod::PrimitiveGroupType::LineList, 0, { 0, 1 });
        mesh.setVertices(side * side, std::move(vertices));
        mesh.rebuildIndexMetadata();
        cmod::Model model;
        model.addMaterial({});
        cmod::Material transparent;
        transparent.opacity = 0.5f;
        model.addMaterial(transparent);
        model.addMesh(std::move(mesh));

        auto levels = cmod::generateMeshLods(model);
        REQUIRE(levels.size() == 1);
        const auto& lod = levels.front();
        REQUIRE(lod.groups.size() == 3);
        REQUIRE(lod.groups[0].size() == 4);
        CHECK_FALSE(lod.select(1, 1.0f));
        CHECK_FALSE(lod.select(2, 1.0f));
        CHECK_FALSE(lod.select(0, -1.0f));
        CHECK_FALSE(lod.select(0, lod.groups[0].front().error * 0.5f));
        CHECK(lod.select(0, 1.0f) == &lod.groups[0].back().draw);
        CHECK(model.getMesh(0)->getGroup(0)->indices == indices);
        const int first = model.getMesh(0)->getIndexCount();
        int offset = first;
        int previous = static_cast<int>(indices.size());
        for (const auto& level : lod.groups[0])
        {
            CHECK(level.draw.indicesOffset == offset);
            CHECK(level.draw.indicesCount < previous);
            previous = level.draw.indicesCount;
            offset += previous;
        }
        CHECK(static_cast<std::size_t>(offset - first) == lod.indices.size());
        CHECK(*std::max_element(lod.indices.begin(), lod.indices.end()) < side * side);
    }
}

TEST_CASE("Models load with mesh LODs only when enabled")
{
    using namespace celestia::engine;
    GeometryInfo info;
    info.path = std::filesystem::temp_directory_path() / "celestia-meshlod-test.cmod";
    {
        constexpr int side = 17;
        std::ofstream out(info.path);
        out << "#celmodel__ascii\n\nmaterial\nend_material\n\nmesh\nvertexdesc\nposition f3\nend_vertexdesc\n"
            << "vertices " << side * side << '\n';
        for (int i = 0; i < side * side; ++i)
            out << i % side << ' ' << i / side << " 0\n";
        out << "trilist 0 " << 6 * (side - 1) * (side - 1) << '\n';
        for (int i = 0; i < side * (side - 1); ++i)
        {
            if (i % side != side - 1)
                out << i << ' ' << i + 1 << ' ' << i + side << ' ' << i + 1 << ' ' << i + side + 1 << ' ' << i + side << '\n';
        }
        out << "end_mesh\n";
    }
    auto paths = std::make_shared<TexturePaths>();
    auto original = GeometryTraits({}, paths).decode(info);
    auto reduced = GeometryTraits({}, paths, true).decode(info);
    std::filesystem::remove(info.path);
    REQUIRE((original && reduced));
    CHECK((*original)->lods.empty());
    REQUIRE((*reduced)->lods.size() == 1);
    CHECK_FALSE((*reduced)->lods[0].indices.empty());
    CHECK((*reduced)->getPrimitiveCount() == (*original)->getPrimitiveCount());
}
