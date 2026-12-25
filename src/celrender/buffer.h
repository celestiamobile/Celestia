// Copyright (C) 2023-present, Celestia Development Team.
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

#include <boost/smart_ptr/intrusive_ptr.hpp>

#include <celutil/classops.h>

namespace celestia::gpu
{

class Buffer : private util::NoMove
{
public:
    using SharedPtr = boost::intrusive_ptr<Buffer>;

    enum class Type : std::uint8_t { Vertex, Index };
    enum class Usage : std::uint8_t { Static, Dynamic, Stream };

    static SharedPtr create(Type);
    static SharedPtr create(Type, std::size_t size, Usage);
    static SharedPtr create(Type, std::span<const std::byte> data, Usage = Usage::Static);

    Type type() const noexcept { return m_type; }

    // Replace the entire store, including its size and update policy.
    virtual void setData(std::span<const std::byte> data, Usage = Usage::Static) = 0;
    virtual void setSubData(std::size_t offset, std::span<const std::byte> data) = 0;
    // Discard the contents without changing the size or update policy.
    virtual void invalidateData() = 0;

protected:
    explicit Buffer(Type type) : m_type(type) {}
    virtual ~Buffer() = default;

private:
    friend void intrusive_ptr_add_ref(Buffer* p)
    {
        p->m_refCount.fetch_add(1, std::memory_order_relaxed);
    }

    friend void intrusive_ptr_release(Buffer* p)
    {
        if (p->m_refCount.fetch_sub(1, std::memory_order_acq_rel) == 1)
            delete p; //NOSONAR
    }

    std::atomic<std::uint32_t> m_refCount{ 1 };
    Type m_type;
};

} // namespace celestia::gpu
