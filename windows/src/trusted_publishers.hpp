#pragma once

#include <string>
#include <string_view>

namespace premote {

// Match the verified certificate's legal publisher exactly. A substring such
// as "NotOpenAI" or "OpenAI Example LLC" does not establish publisher identity.
inline bool trusted_codex_publisher(std::wstring_view publisher) {
    const auto first = publisher.find_first_not_of(L" \t\r\n");
    if (first == std::wstring_view::npos) return false;
    const auto last = publisher.find_last_not_of(L" \t\r\n");
    std::wstring normalized(publisher.substr(first, last - first + 1));
    for (auto& ch : normalized) {
        if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
    }
    return normalized == L"openai opco, llc" || normalized == L"openai";
}

} // namespace premote
