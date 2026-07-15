// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <string_view>
#include "REL/Version.h"

namespace Plugin
{
    inline constexpr std::string_view NAME = "SimpleLoadscreenPlus";
    // Synced with xmake.lua by tools/build-skse-plugin.ps1 refresh builds.
    inline constexpr REL::Version VERSION{ 1, 0, 0, 0 };
}
