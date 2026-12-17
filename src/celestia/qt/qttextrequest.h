// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <celscript/common/textrequest.h>

class QWidget;

namespace celestia::qt
{

std::unique_ptr<scripts::TextRequest> showTextRequest(QWidget*, const scripts::TextRequestOptions&);

} // namespace celestia::qt
