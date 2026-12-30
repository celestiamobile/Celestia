// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace celestia::scripts
{

struct TextRequestOptions
{
    std::string_view scriptPath;
    std::string_view title;
    std::string_view message;
    std::string_view placeholder;
    std::string_view initial;
};

enum class TextRequestError { Cancelled, Failed };
using TextResponse = std::variant<std::string, TextRequestError>;

// The handler and request run on the scripting thread. Never block or call Lua.
// Copy any options needed after returning. Destroying a request dismisses its UI.
class TextRequest
{
public:
    virtual ~TextRequest() = default;
    virtual std::optional<TextResponse> takeResponse() = 0;
};

using TextRequestHandler = std::function<std::unique_ptr<TextRequest>(const TextRequestOptions&)>;

} // namespace celestia::scripts
