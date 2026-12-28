// Copyright (C) 2023-present, Celestia Development Team.
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celengine/glsupport.h>
#include <celrender/buffer.h>

namespace celestia::gl
{

class Buffer final : public gpu::Buffer
{
public:
    explicit Buffer(Type);
    ~Buffer() override;

    GLuint id() const noexcept { return m_id; }
    bool storage() const noexcept { return m_storage; }
    std::size_t size() const noexcept { return static_cast<std::size_t>(m_size); }
    void setData(std::span<const std::byte>, Usage) override;
    void setSubData(std::size_t offset, std::span<const std::byte>) override;
    void allocate(std::size_t size, Usage, const void* data);

private:
    friend class Device;
    GLenum bindForUpload() const;

    GLuint m_id{ 0 };
    bool m_storage{ false };
    GLsizeiptr m_size{ 0 };
};

} // namespace celestia::gl
