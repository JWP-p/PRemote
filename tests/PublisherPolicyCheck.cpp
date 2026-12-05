#include "../windows/src/trusted_publishers.hpp"

#include <cassert>
#include <iostream>

int main() {
    using premote::trusted_codex_publisher;
    assert(trusted_codex_publisher(L"OpenAI OpCo, LLC"));
    assert(trusted_codex_publisher(L"  OPENAI OPCO, LLC  "));
    assert(trusted_codex_publisher(L"OpenAI"));
    assert(!trusted_codex_publisher(L"NotOpenAI"));
    assert(!trusted_codex_publisher(L"OpenAI Example LLC"));
    assert(!trusted_codex_publisher(L"OpenAI OpCo, LLC test"));
    assert(!trusted_codex_publisher(L""));
    assert(!trusted_codex_publisher(std::wstring_view(L"OpenAI\0Example", 14)));
    std::cout << "Publisher identity rejects lookalike and truncated names.\n";
}
