// Tests for msbt_text_patch.h: the in-memory MSBT rewrite behind the "Wii U" -> "Switch" text
// replacement (runtime/src/msbt_text_patch.cpp).
#include "msbt_text_patch.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<uint8_t>;

void put16(Bytes& b, size_t at, uint16_t v) {
    b[at] = uint8_t(v >> 8);
    b[at + 1] = uint8_t(v);
}

void put32(Bytes& b, size_t at, uint32_t v) {
    b[at] = uint8_t(v >> 24);
    b[at + 1] = uint8_t(v >> 16);
    b[at + 2] = uint8_t(v >> 8);
    b[at + 3] = uint8_t(v);
}

void align16(Bytes& b) {
    while (b.size() & 15) b.push_back(0);
}

void section(Bytes& b, const char tag[4], const Bytes& body) {
    align16(b);
    const size_t at = b.size();
    b.resize(at + 16);
    std::memcpy(&b[at], tag, 4);
    put32(b, at + 4, uint32_t(body.size()));
    put16(b, at + 8, 0);  // flags
    std::memset(&b[at + 10], 0, 6);
    b.insert(b.end(), body.begin(), body.end());
}

Bytes utf16_raw(const std::u16string& s) {
    Bytes b;
    for (char16_t c : s) {
        b.push_back(uint8_t(uint16_t(c) >> 8));
        b.push_back(uint8_t(c));
    }
    return b;
}

Bytes utf16(const std::u16string& s) {  // with its NUL
    Bytes b = utf16_raw(s);
    b.push_back(0);
    b.push_back(0);
    return b;
}

// A tag: 0E group type parameter-size parameter bytes; `parameters` are copied byte for byte.
Bytes tag_begin(uint16_t group, uint16_t type, const std::string& parameters) {
    Bytes b(8);
    put16(b, 0, 0x000E);  // a 16-bit control code, big-endian
    put16(b, 2, group);
    put16(b, 4, type);
    put16(b, 6, uint16_t(parameters.size()));
    b.insert(b.end(), parameters.begin(), parameters.end());
    return b;
}

Bytes tag_end(uint16_t group, uint16_t type) {
    Bytes b(6, 0);
    put16(b, 0, 0x000F);
    put16(b, 2, group);
    put16(b, 4, type);
    return b;
}

Bytes msbt(const std::vector<Bytes>& texts, bool with_extra = true, uint8_t format = 1) {
    Bytes b(0x20);
    std::memcpy(&b[0], "MsgStdBn", 8);
    b[8] = 0xFE;
    b[9] = 0xFF;
    b[0x0C] = format;
    b[0x0D] = 3;
    put16(b, 0x0E, with_extra ? 3 : 2);
    section(b, "LBL1", Bytes(24, 0xAA));  // the rewriter does not read it
    // TXT2: count, offsets relative to the section data, then the strings
    Bytes txt(4 + texts.size() * 4);
    put32(txt, 0, uint32_t(texts.size()));
    for (size_t i = 0; i < texts.size(); i++) {
        put32(txt, 4 + i * 4, uint32_t(txt.size()));
        txt.insert(txt.end(), texts[i].begin(), texts[i].end());
    }
    section(b, "TXT2", txt);
    if (with_extra) section(b, "TSY1", Bytes(7, 0x5A));  // after TXT2: must move with it
    align16(b);
    put32(b, 0x12, uint32_t(b.size()));
    return b;
}

struct Found {
    const uint8_t* body;
    uint32_t size;
};

Found find_section(const Bytes& b, const char tag[4]) {
    const uint16_t n = msbt_text_patch::read16(&b[0x0E]);
    size_t p = 0x20;
    for (uint16_t i = 0; i < n; i++) {
        const uint32_t size = msbt_text_patch::read32(&b[p + 4]);
        if (!std::memcmp(&b[p], tag, 4)) return {&b[p + 0x10], size};
        p = (p + 0x10 + size + 0x0F) & ~size_t(0x0F);
    }
    return {nullptr, 0};
}

Bytes text_bytes(const Bytes& b, uint32_t index) {  // the raw text, without its NUL
    const Found t = find_section(b, "TXT2");
    assert(t.body);
    assert(index < msbt_text_patch::read32(t.body));
    const uint32_t at = msbt_text_patch::read32(t.body + 4 + index * 4);
    uint32_t end = at;
    while (end + 1 < t.size) {
        const uint16_t c = msbt_text_patch::read16(t.body + end);
        if (!c) break;
        if (c == 0x0E) {
            assert(end + 8 <= t.size);
            end += 8 + msbt_text_patch::read16(t.body + end + 6);
        } else if (c == 0x0F) {
            end += 6;
        } else {
            end += 2;
        }
    }
    return Bytes(t.body + at, t.body + end);
}

void test_rewrites_text_and_keeps_everything_else() {
    // The tag's parameter bytes are the ASCII "Wii U": they must survive untouched.
    const Bytes tag = tag_begin(1, 2, std::string("Wii U", 5));
    const Bytes end = tag_end(1, 2);
    Bytes tagged = tag;
    const Bytes word = utf16_raw(u"Wii U");
    tagged.insert(tagged.end(), word.begin(), word.end());
    tagged.insert(tagged.end(), end.begin(), end.end());
    tagged.push_back(0);
    tagged.push_back(0);

    const Bytes input = msbt({utf16(u"Wii U GamePad"), tagged, utf16(u"Hello")});
    uint32_t replaced = 0;
    const Bytes out = msbt_text_patch::replace_wii_u(input.data(), input.size(), &replaced);
    assert(!out.empty());
    assert(replaced == 2);
    assert(out.size() % 16 == 0);
    assert(msbt_text_patch::read32(&out[0x12]) == out.size());
    assert(!std::memcmp(&out[0], "MsgStdBn", 8));
    assert(out[0x0C] == 1);
    assert(text_bytes(out, 0) == utf16_raw(u"Switch screen"));
    assert(text_bytes(out, 2) == utf16_raw(u"Hello"));

    const Bytes switched = utf16_raw(u"Switch");
    Bytes expected = tag;
    expected.insert(expected.end(), switched.begin(), switched.end());
    expected.insert(expected.end(), end.begin(), end.end());
    assert(text_bytes(out, 1) == expected);

    // A section after TXT2 moved but kept its bytes.
    const Found extra = find_section(out, "TSY1");
    assert(extra.body && extra.size == 7);
    assert(std::all_of(extra.body, extra.body + extra.size, [](uint8_t v) { return v == 0x5A; }));
    // LBL1 is byte-identical.
    const Found lbl = find_section(out, "LBL1");
    assert(lbl.body && lbl.size == 24);
    assert(std::all_of(lbl.body, lbl.body + lbl.size, [](uint8_t v) { return v == 0xAA; }));
}

void test_gamepad_priority() {
    // "Wii U GamePad" becomes "Switch screen" before the shorter "Wii U" inside it is considered;
    // everything around it and the other "Wii U" text is untouched/changed separately.
    const Bytes input = msbt({utf16(u"Wii U GamePad"),
                              utf16(u"Wii U GamePad or a Wii U Pro Controller"),
                              utf16(u"Please turn on the Wii U GamePad."),
                              utf16(u"Wii U")});
    uint32_t replaced = 0;
    const Bytes out = msbt_text_patch::replace_wii_u(input.data(), input.size(), &replaced);
    assert(!out.empty());
    assert(replaced == 5);
    assert(text_bytes(out, 0) == utf16_raw(u"Switch screen"));
    assert(text_bytes(out, 1) == utf16_raw(u"Switch screen or a Switch Pro Controller"));
    assert(text_bytes(out, 2) == utf16_raw(u"Please turn on the Switch screen."));
    assert(text_bytes(out, 3) == utf16_raw(u"Switch"));
    // a "Wii U GamePad" inside a control tag's payload is not a match
    const Bytes tag = tag_begin(1, 2, std::string("Wii U GamePad", 13));
    Bytes tagged = tag;
    const Bytes end = tag_end(1, 2);
    tagged.insert(tagged.end(), end.begin(), end.end());
    tagged.push_back(0);
    tagged.push_back(0);
    const Bytes input2 = msbt({tagged});
    assert(msbt_text_patch::replace_wii_u(input2.data(), input2.size()).empty());
}

void test_no_occurrence_is_untouched() {
    const Bytes input = msbt({utf16(u"Wii"), utf16(u"U"), utf16(u"Simply a Switch test")});
    uint32_t replaced = 99;
    const Bytes out = msbt_text_patch::replace_wii_u(input.data(), input.size(), &replaced);
    assert(out.empty());
    assert(replaced == 0);
}

void test_other_encodings_and_bad_files_are_left_alone() {
    const Bytes eight_bit = msbt({utf16(u"Wii U")}, true, 0);
    assert(msbt_text_patch::replace_wii_u(eight_bit.data(), eight_bit.size()).empty());
    assert(msbt_text_patch::replace_wii_u(nullptr, 0).empty());
    Bytes truncated = msbt({utf16(u"Wii U")});
    truncated.resize(0x24);
    assert(msbt_text_patch::replace_wii_u(truncated.data(), truncated.size()).empty());
    Bytes bad_size = msbt({utf16(u"Wii U")});
    put32(bad_size, 0x24, 0xFFFFFFF0u);  // LBL1's body size
    assert(msbt_text_patch::replace_wii_u(bad_size.data(), bad_size.size()).empty());
}

}  // namespace

int main() {
    test_rewrites_text_and_keeps_everything_else();
    test_gamepad_priority();
    test_no_occurrence_is_untouched();
    test_other_encodings_and_bad_files_are_left_alone();
    std::puts("msbt_text_patch: ok");
    return 0;
}
