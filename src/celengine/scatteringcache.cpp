// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "scatteringcache.h"
#include <celrender/device.h>

#include <atomic>
#include <cmath>

#include <celrender/sampledtexture.h>
#include <celutil/logger.h>

#include "multiscattering.h"

namespace celestia::engine
{

struct ScatteringCache::Entry
{
    struct Tables
    {
        TransmissionLut transmission;
        ScatterLut diffuse;
        std::atomic<bool> ready{ false };
    };

    Entry(ResourceSystem& system, const ScatteringMedium& medium) :
        key(medium),
        lastUsedFrame(system.currentFrame()),
        pending(std::make_shared<Tables>())
    {
        system.submit([medium, tables = pending]
        {
            tables->transmission = computeSolarTransmission(medium);
            tables->diffuse = computeMultipleScattering(medium, tables->transmission);
            tables->ready.store(true, std::memory_order_release);
        });
    }

    void upload(gpu::Device& device)
    {
        gpu::Sampler sampler;
        sampler.wrapS = sampler.wrapT = gpu::Sampler::AddressMode::EdgeClamp;
        // Share one sampler; each lookup stays within its own texel centers.
        static_assert(TransmissionSize >= ScatterLutSize);
        const gpu::DataTexture::Region tables[] {
            { 0, 0, TransmissionSize, TransmissionSize, std::as_bytes(std::span(pending->transmission)) },
            { 0, TransmissionSize, ScatterLutSize, ScatterLutRows, std::as_bytes(std::span(pending->diffuse)) },
        };
        texture = device.createDataTexture(gpu::DataTexture::Format::RGBA16F, TransmissionSize,
                                           TransmissionSize + ScatterLutRows, sampler, tables);
        // Keep the analytic fallback until eviction after a failed Dawn allocation.
        if (texture || device.requiresExplicitPasses())
            pending.reset();
    }

    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;

    // GL keeps failed uploads for retry, but they remain evictable.
    bool loading() const { return pending && retryFrame == 0; }

    ScatteringMedium key;
    std::uint64_t lastUsedFrame;
    std::uint64_t uploadedFrame{ 0 };
    std::uint64_t retryFrame{ 0 };
    std::shared_ptr<Tables> pending;
    std::unique_ptr<gpu::DataTexture> texture;
};

ScatteringCache::ScatteringCache(ResourceSystem& system) : m_system(system)
{
    system.registerCache(this);
}

ScatteringCache::~ScatteringCache()
{
    m_system.unregisterCache(this);
}

bool
ScatteringCache::validShell(float radius, float height) noexcept
{
    // Match the finite outer radius used by the shader, including float rounding.
    const float outerRadius = radius + height;
    return radius > 0.0f && outerRadius > radius && std::isfinite(outerRadius);
}

std::optional<const gpu::DataTexture*>
ScatteringCache::find(const Atmosphere& atmosphere, float radius, float height)
{
    if (!validShell(radius, height))
    {
        if (!m_warnedInvalidShell)
        {
            util::GetLogger()->warn("Skipping unrepresentable atmosphere shell (radius {}, height {}).\n",
                                    radius, height);
            m_warnedInvalidShell = true;
        }
        return std::nullopt;
    }

    const float outerRadius = radius + height;
    ScatteringMedium medium(atmosphere, radius, outerRadius - radius);
    constexpr std::size_t TargetSize = 8;
    // Keep the previous display's textures until every view has had a chance to reuse them.
    auto oldest = m_system.previousViewFrame();
    std::unique_ptr<Entry>* slot = nullptr;
    bool canGrow = true;
    for (auto& entry : m_entries)
    {
        if (entry->key == medium)
        {
            entry->lastUsedFrame = m_system.currentFrame();
            // All views share the textures available at the start of the display.
            return entry->uploadedFrame <= m_system.firstViewFrame() ? entry->texture.get() : nullptr;
        }
        if (entry->loading())
        {
            if (entry->lastUsedFrame < m_system.firstViewFrame())
                canGrow = false;
        }
        else if (entry->lastUsedFrame < oldest)
        {
            slot = &entry;
            oldest = entry->lastUsedFrame;
        }
    }
    // Grow only for simultaneous demand, not a backlog of obsolete requests.
    if (m_entries.size() >= TargetSize && slot != nullptr)
        *slot = std::make_unique<Entry>(m_system, medium);
    else if (m_entries.size() < TargetSize || canGrow)
        m_entries.push_back(std::make_unique<Entry>(m_system, medium));
    return nullptr;
}

std::size_t
ScatteringCache::drainReady(std::size_t byteBudget)
{
    std::size_t uploaded = 0;
    // Resume where the previous upload budget ran out.
    for (auto remaining = m_entries.size(); remaining > 0 && uploaded < byteBudget; --remaining)
    {
        if (m_drainCursor >= m_entries.size())
            m_drainCursor = 0;
        const auto& entry = m_entries[m_drainCursor++];
        if (entry->pending && entry->retryFrame <= m_system.currentFrame() &&
            entry->pending->ready.load(std::memory_order_acquire))
        {
            entry->upload(m_system.device());
            if (entry->texture)
                entry->uploadedFrame = m_system.currentFrame();
            else if (entry->pending)
                entry->retryFrame = m_system.currentFrame() + 60;
            uploaded += TransmissionSize * (TransmissionSize + ScatterLutRows) * 4 * sizeof(std::uint16_t);
        }
    }
    return uploaded;
}

void
ScatteringCache::purgeStale(std::uint64_t graceFrames)
{
    std::erase_if(m_entries, [this, graceFrames](const auto& entry)
    {
        return !entry->loading() && entry->lastUsedFrame < m_system.firstViewFrame() &&
               m_system.currentFrame() - entry->lastUsedFrame > graceFrames;
    });
}

} // namespace celestia::engine
