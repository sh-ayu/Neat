// Label text helpers. Pure functions, tested on the host by tests/HealthReaderTest.cpp.
#pragma once

#include <cstddef>
#include <string>

namespace neat::android {

// Cuts `text` to at most `maxBytes` without splitting a UTF-8 sequence, and turns control
// characters (line breaks from name tags) into spaces.
inline void sanitizeLabel(std::string& text, std::size_t maxBytes) {
    for (auto& c : text)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';
    if (text.size() <= maxBytes) return;
    auto end = maxBytes;
    // Step back over continuation bytes (10xxxxxx) to the start of the cut sequence.
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
    text.resize(end);
}

// True when the string keeps its characters in a heap buffer rather than inline (SSO).
// An empty string reports the inline capacity of this standard library.
inline bool usesHeapBuffer(std::string const& text) { return text.capacity() > std::string().capacity(); }

} // namespace neat::android
