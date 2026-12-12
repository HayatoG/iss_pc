// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <string_view>
namespace SmokePreference {
inline bool Parse(std::string_view value) {
    const auto first=value.find_first_not_of(" \t\r\n");
    if(first==std::string_view::npos)return false;
    const auto last=value.find_last_not_of(" \t\r\n");
    return value.substr(first,last-first+1)=="1";
}
}
