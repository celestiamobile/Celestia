// Copyright (C) 2026, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <span>
#include <vector>

namespace celestia::engine
{
struct EclipseProfile;

class EclipseTexture
{
public:
    EclipseTexture() = default;
    ~EclipseTexture();
    EclipseTexture(const EclipseTexture&) = delete;
    EclipseTexture& operator=(const EclipseTexture&) = delete;

    using Row = std::shared_ptr<const EclipseProfile>;
    void bind(std::span<const Row> rows);

private:
    unsigned int m_id{};
    std::vector<Row> m_rows;
};
}
