// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <array>
#include <vector>

#include <doctest.h>

#include <celengine/curveplot.h>
#include <celengine/depthpartition.h>
#include <celmath/geomutil.h>

namespace
{

RenderListEntry entry(RenderListEntry::RenderableType type, float nearDistance, float farDistance)
{
    RenderListEntry result{};
    result.renderableType = type;
    result.nearZ = -nearDistance;
    result.farZ = -farDistance;
    result.discSizeInPixels = 100.0f;
    return result;
}

} // namespace

TEST_CASE("Rings span independent moon and planet depth intervals in compositing order")
{
    const std::array entries{
        entry(RenderListEntry::RenderableBody, 0.0587f, 219.7f),
        entry(RenderListEntry::RenderableBody, 45000.0f, 200000.0f),
        entry(RenderListEntry::RenderableRingSystemNear, 70.0f, 252000.0f),
        entry(RenderListEntry::RenderableAtmosphere, 41743.0f, 198682.0f),
        entry(RenderListEntry::RenderableRingSystemFar, 70.0f, 252000.0f),
    };
    std::vector<const RenderListEntry*> depthEntries;
    std::vector<celestia::engine::DepthBufferPartition> partitionStorage;
    std::vector<std::vector<const RenderListEntry*>> groupStorage;
    auto partitions = celestia::engine::detail::buildDepthPartitions(entries, {}, {}, depthEntries, partitionStorage);
    auto groups = celestia::engine::detail::partitionRenderList(entries, partitions, groupStorage);
    REQUIRE(partitions.size() == 5);
    for (std::size_t i = 1; i < partitions.size(); ++i)
        CHECK(partitions[i].farZ == partitions[i - 1].nearZ);

    CHECK(partitions[1].nearZ == entries[3].nearZ);
    CHECK(partitions[1].farZ == entries[1].farZ);
    CHECK(partitions[3].nearZ == entries[0].nearZ);
    CHECK(partitions[3].farZ == entries[0].farZ);

    const std::vector<const RenderListEntry*> planetOrder{
        &entries[4], &entries[3], &entries[2], &entries[1],
    };
    CHECK(groups[1] == planetOrder);
    const std::vector<const RenderListEntry*> moonOrder{
        &entries[4], &entries[2], &entries[0],
    };
    CHECK(groups[3] == moonOrder);
    CHECK(groups[4].empty());
    for (std::size_t i : {0u, 2u})
    {
        const std::vector<const RenderListEntry*> ringOrder{&entries[4], &entries[2]};
        CHECK(groups[i] == ringOrder);
    }
}

TEST_CASE("Subpixel entries use gaps without merging depth intervals")
{
    std::array entries{
        entry(RenderListEntry::RenderableBody, 1.0f, 100.0f),
        entry(RenderListEntry::RenderableStar, 1000.0f, 1000.0f),
        entry(RenderListEntry::RenderableBody, 10000.0f, 20000.0f),
    };
    entries[1].discSizeInPixels = 0.5f;
    std::vector<const RenderListEntry*> depthEntries;
    std::vector<celestia::engine::DepthBufferPartition> partitionStorage;
    std::vector<std::vector<const RenderListEntry*>> groupStorage;
    auto partitions = celestia::engine::detail::buildDepthPartitions(entries, {}, {}, depthEntries, partitionStorage);
    auto groups = celestia::engine::detail::partitionRenderList(entries, partitions, groupStorage);
    REQUIRE(partitions.size() == 5);
    REQUIRE(groups[2].size() == 1);
    CHECK(groups[2].front() == &entries[1]);
    CHECK(partitions[2].farZ == entries[2].nearZ);
    CHECK(partitions[2].nearZ == entries[0].farZ);
}

TEST_CASE("Ring-only depth coverage includes near rings and external annotations")
{
    const std::array entries{
        entry(RenderListEntry::RenderableRingSystem, 0.01f, 500000.0f),
    };
    std::vector<const RenderListEntry*> depthEntries;
    std::vector<celestia::engine::DepthBufferPartition> partitionStorage;
    std::vector<std::vector<const RenderListEntry*>> groupStorage;
    auto partitions = celestia::engine::detail::buildDepthPartitions(entries, {}, {}, depthEntries, partitionStorage);
    REQUIRE(partitions.size() == 1);
    CHECK(partitions.front().nearZ == entries[0].nearZ);
    CHECK(partitions.front().farZ < entries[0].farZ);
    auto groups = celestia::engine::detail::partitionRenderList(entries, partitions, groupStorage);
    REQUIRE(groups.front().size() == 1);
    CHECK(groups.front().front() == &entries[0]);

    partitions = celestia::engine::detail::buildDepthPartitions(entries, -0.001f, -600000.0f, depthEntries, partitionStorage);
    REQUIRE(partitions.size() == 1);
    CHECK(partitions.front().nearZ == -0.001f);
    CHECK(partitions.front().farZ == -600000.0f);
}

TEST_CASE("A foreground point remains visible in front of spanning rings and annotations")
{
    std::array entries{
        entry(RenderListEntry::RenderableStar, 1.0f, 1.0f),
        entry(RenderListEntry::RenderableRingSystem, 10.0f, 2000.0f),
        entry(RenderListEntry::RenderableBody, 1000.0f, 1500.0f),
    };
    entries[0].discSizeInPixels = 0.5f;
    std::vector<const RenderListEntry*> depthEntries;
    std::vector<celestia::engine::DepthBufferPartition> partitionStorage;
    std::vector<std::vector<const RenderListEntry*>> groupStorage;
    auto partitions = celestia::engine::detail::buildDepthPartitions(entries, -5.0f, {}, depthEntries, partitionStorage);
    auto groups = celestia::engine::detail::partitionRenderList(entries, partitions, groupStorage);
    CHECK(partitions.back().nearZ > entries[0].nearZ);
    const std::vector<const RenderListEntry*> foreground{&entries[1], &entries[0]};
    CHECK(groups.back() == foreground);
}

TEST_CASE("Depth partition buffers survive shrinking and regrowing without stale entries")
{
    const std::array entries{
        entry(RenderListEntry::RenderableBody, 1.0f, 2.0f),
        entry(RenderListEntry::RenderableBody, 10.0f, 20.0f),
        entry(RenderListEntry::RenderableBody, 100.0f, 200.0f),
        entry(RenderListEntry::RenderableRingSystem, 0.5f, 1000.0f),
    };
    std::vector<const RenderListEntry*> depthEntries;
    std::vector<celestia::engine::DepthBufferPartition> partitionStorage;
    std::vector<std::vector<const RenderListEntry*>> groupStorage;
    auto partitions = celestia::engine::detail::buildDepthPartitions(entries, {}, {}, depthEntries, partitionStorage);
    auto groups = celestia::engine::detail::partitionRenderList(entries, partitions, groupStorage);
    REQUIRE(partitions.size() == 7);
    const auto* depthData = depthEntries.data();
    const auto* partitionData = partitionStorage.data();
    std::vector<const RenderListEntry* const*> groupData;
    for (const auto& group : groups)
        groupData.push_back(group.data());

    partitions = celestia::engine::detail::buildDepthPartitions({}, {}, {}, depthEntries, partitionStorage);
    groups = celestia::engine::detail::partitionRenderList({}, partitions, groupStorage);
    REQUIRE(partitions.size() == 1);
    REQUIRE(groups.size() == 1);
    CHECK(groups.front().empty());
    CHECK(depthEntries.empty());

    const auto movedEntries = entries;
    partitions = celestia::engine::detail::buildDepthPartitions(movedEntries, {}, {}, depthEntries, partitionStorage);
    groups = celestia::engine::detail::partitionRenderList(movedEntries, partitions, groupStorage);
    REQUIRE(partitions.size() == 7);
    REQUIRE(groups.size() == 7);
    CHECK(depthEntries.data() == depthData);
    CHECK(partitionStorage.data() == partitionData);
    for (std::size_t i = 0; i < groups.size(); ++i)
    {
        CHECK(groups[i].data() == groupData[i]);
        REQUIRE(!groups[i].empty());
        CHECK(groups[i].front() == &movedEntries.back());
        if (i % 2 == 1)
        {
            REQUIRE(groups[i].size() == 2);
            CHECK(groups[i].back() == &movedEntries[2 - i / 2]);
        }
        else
            CHECK(groups[i].size() == 1);
    }
}

TEST_CASE("Nearby orbit bounds retain the physical foreground gap across spanning rings")
{
    const std::array entries{
        entry(RenderListEntry::RenderableBody, 193000.0f, 474000.0f),
        entry(RenderListEntry::RenderableRingSystemNear, 149000.0f, 552000.0f),
        entry(RenderListEntry::RenderableAtmosphere, 192000.0f, 472000.0f),
        entry(RenderListEntry::RenderableRingSystemFar, 149000.0f, 552000.0f),
    };
    std::vector<const RenderListEntry*> depthEntries;
    std::vector<celestia::engine::DepthBufferPartition> partitionStorage;
    std::vector<std::vector<const RenderListEntry*>> groupStorage;
    auto partitions = celestia::engine::detail::buildDepthPartitions(
        entries, -0.0001f, -3.5e9f, depthEntries, partitionStorage);
    auto groups = celestia::engine::detail::partitionRenderList(entries, partitions, groupStorage);

    CHECK(partitions.back().nearZ == -0.0001f);
    CHECK(partitions.back().farZ == entries[2].nearZ);
    const std::vector<const RenderListEntry*> ringOrder{&entries[3], &entries[1]};
    CHECK(groups.back() == ringOrder);
}

TEST_CASE("Points on ring near bounds stay inside their assigned clip interval")
{
    std::array entries{
        entry(RenderListEntry::RenderableRingSystem, 1.0f, 10.0f),
        entry(RenderListEntry::RenderableStar, 1.0f, 1.0f),
    };
    entries[1].discSizeInPixels = 0.5f;
    SUBCASE("Exactly on the ring bound") {}
    SUBCASE("One ULP in front of the ring bound")
    {
        entries[1].nearZ = std::nextafter(entries[1].nearZ, 0.0f);
        entries[1].farZ = entries[1].nearZ;
    }
    std::vector<const RenderListEntry*> depthEntries;
    std::vector<celestia::engine::DepthBufferPartition> partitionStorage;
    std::vector<std::vector<const RenderListEntry*>> groupStorage;
    auto partitions = celestia::engine::detail::buildDepthPartitions(
        entries, -0.1f, {}, depthEntries, partitionStorage);
    auto groups = celestia::engine::detail::partitionRenderList(entries, partitions, groupStorage);
    REQUIRE_FALSE(groups.back().empty());
    CHECK(groups.back().front() == &entries[1]);
    const auto& partition = partitions.back();
    Eigen::Vector4f point(0.0f, 0.0f, entries[1].nearZ, 1.0f);
    Eigen::Vector4f clip = celestia::math::Perspective(90.0f, 1.0f, -partition.nearZ, -partition.farZ) * point;
    CHECK(clip.z() >= -clip.w());
    CHECK(clip.z() <= clip.w());
}

TEST_CASE("Emitted orbit segments behind ring near bounds render in only one interval")
{
    const std::array entries{
        entry(RenderListEntry::RenderableBody, 121735.6002586f, 300000.0f),
        entry(RenderListEntry::RenderableRingSystem, 94010.2098329f, 400000.0f),
    };
    std::vector<const RenderListEntry*> depthEntries;
    std::vector<celestia::engine::DepthBufferPartition> partitionStorage;
    auto partitions = celestia::engine::detail::buildDepthPartitions(
        entries, -0.0001f, {}, depthEntries, partitionStorage);
    const Eigen::Vector4f start(23247.8508035f, 0.0f, -97386.0002472f, 1.0f);
    const Eigen::Vector4f end(22408.2492279f, 0.0f, -95695.9961626f, 1.0f);
    unsigned int visibleIntervals = 0;
    for (const auto& partition : partitions)
    {
        auto projection = celestia::math::Perspective(90.0f, 1280.0f / 720.0f, -partition.nearZ, -partition.farZ);
        Eigen::Vector4f clipStart = projection * start;
        Eigen::Vector4f clipEnd = projection * end;
        if (clipStart.z() >= -clipStart.w() && clipStart.z() <= clipStart.w() &&
            clipEnd.z() >= -clipEnd.w() && clipEnd.z() <= clipEnd.w())
            ++visibleIntervals;
    }
    CHECK(visibleIntervals == 1);
}

TEST_CASE("Orbit clipping assigns each depth to one interval with shared endpoints")
{
    // Witness depths that previously failed float projection clipping.
    const std::array<std::array<float, 3>, 5> witnesses{{
        {0.0001f, 750.0f, 600.0f},
        {0.43f, 4300.0f, 4299.14013671875f},
        {0.0001f, 0.075f, 0.0749998f},
        {45.0f, 45.000038146972656f, 45.000003814697266f},
        {0.0001f, 1000.0f, 1001.0f},
    }};
    for (const auto& [nearDist, farDist, dist] : witnesses)
    {
        Eigen::Vector4d a(-1.0, 0.0, -dist, 0.25);
        Eigen::Vector4d b(1.0, 0.0, -dist, 0.75);
        CHECK(celestia::engine::detail::clipOrbitSegment(a, b, -nearDist, -farDist) ==
              (dist >= nearDist && dist < farDist));
    }

    // Adjacent intervals share an identical crossing endpoint and interpolate opacity.
    Eigen::Vector4d s0(7.1, 13.3, -2300.0, 0.2);
    Eigen::Vector4d e0(-9.7, 2.1, 1.0, 0.8);
    Eigen::Vector4d fs = s0, fe = e0, bs = s0, be = e0;
    REQUIRE(celestia::engine::detail::clipOrbitSegment(fs, fe, -0.0001f, -750.0f));
    REQUIRE(celestia::engine::detail::clipOrbitSegment(bs, be, -750.0f, -2000.0f));
    CHECK(fs == be);
    CHECK(fs.z() == -750.0);
    CHECK(fs.w() == doctest::Approx(0.2 + ((-750.0 - s0.z()) / (e0.z() - s0.z())) * 0.6));

    // Segments touching nearZ from in front belong only to the nearer interval.
    Eigen::Vector4d ns(0.0, 0.0, -1.0, 0.2), ne(1.0, 0.0, -0.5, 0.8);
    CHECK_FALSE(celestia::engine::detail::clipOrbitSegment(ns, ne, -1.0, -10.0));
    CHECK(celestia::engine::detail::clipOrbitSegment(ns, ne, -0.1, -1.0));
}
