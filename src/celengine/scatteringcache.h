// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <optional>
#include <vector>

#include "resourcesystem.h"

struct Atmosphere;

namespace celestia::gpu { class DataTexture; }

namespace celestia::engine
{

// Shared by surface, cloud and sky programs in one GL context.
class ScatteringCache final : public ResourceCacheBase
{
public:
    explicit ScatteringCache(ResourceSystem&);
    ~ScatteringCache() override;

    static bool validShell(float radius, float height) noexcept;
    // Invalid shells have no result; null selects the fallback until ready.
    std::optional<const gpu::DataTexture*> find(const Atmosphere&, float radius, float height);
    std::size_t size() const noexcept { return m_entries.size(); }
    std::size_t drainReady(std::size_t byteBudget) override;
    void purgeStale(std::uint64_t graceFrames) override;

private:
    struct Entry;
    ResourceSystem& m_system;
    std::vector<std::unique_ptr<Entry>> m_entries;
    std::size_t m_drainCursor{ 0 };
    bool m_warnedInvalidShell{ false };
};

} // namespace celestia::engine
