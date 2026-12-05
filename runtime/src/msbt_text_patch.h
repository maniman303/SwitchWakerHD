// In-memory Message Studio text binary ("MsgStdBn") rewriting: the port's hardware name in every
// message text, with the control tags left exactly as the game wrote them. The caller is
// msbt_text_patch.cpp's hook on lms::MessageBinary::open (0x0273A0C4), i.e. this runs once per loaded
// MSBT archive (every dialogue/menu message set, layout message and fan-translation pack, in every
// language), not once per drawn text.
//
// The game's MSBTs are 16-bit text (header bit 0x0C == 1). Strings are NUL-terminated UTF-16BE code
// units; a control tag is 0x0E, u16 group, u16 type, u16 parameter size, that many bytes, and 0x0F,
// u16 group, u16 type. The replacements only run on ordinary code units, so a tag's parameters can
// never be altered. The phrase "Wii U GamePad" becomes "Switch screen" first, then the remaining
// "Wii U" becomes "Switch". TXT2 is rebuilt (u32 text count, one u32 offset per text relative to the
// section data, then the strings) because "Switch" is one code unit longer than "Wii U"; every other
// section keeps its bytes. The declared size at 0x12 and the TXT2 section size are updated.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace msbt_text_patch {

inline uint16_t read16(const uint8_t* p) {
    return uint16_t((uint16_t(p[0]) << 8) | p[1]);
}

inline uint32_t read32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

inline void write32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v >> 24);
    p[1] = uint8_t(v >> 16);
    p[2] = uint8_t(v >> 8);
    p[3] = uint8_t(v);
}

// The code units "Wii U" in big-endian UTF-16.
inline bool has_hardware_name(const uint8_t* data, size_t size) {
    static const uint8_t need[10] = {0x00, 0x57, 0x00, 0x69, 0x00, 0x69, 0x00, 0x20, 0x00, 0x55};
    if (size < sizeof need) return false;
    for (size_t i = 0; i + sizeof need <= size; i++)
        if (data[i] == 0 && std::memcmp(data + i, need, sizeof need) == 0) return true;
    return false;
}

// One text: copy its code units and tags, replacing the exact code units "Wii U GamePad" with
// "Switch screen" (a longer match first) and "Wii U" with "Switch". `size` is the section bytes left
// from `text`; false when the text has no terminator (malformed).
inline bool rewrite_text(const uint8_t* text, size_t size, std::vector<uint8_t>& out, uint32_t& replaced) {
    static const uint16_t kSwitch[] = {'S', 'w', 'i', 't', 'c', 'h'};
    static const uint16_t kSwitchScreen[] = {'S', 'w', 'i', 't', 'c', 'h', ' ', 's', 'c', 'r', 'e', 'e', 'n'};
    static const uint16_t kGamePad[] = {' ', 'G', 'a', 'm', 'e', 'P', 'a', 'd'};
    out.clear();
    size_t p = 0;
    while (p + 2 <= size) {
        const uint16_t c = read16(text + p);
        if (c == 0) {  // end of this text
            out.push_back(0);
            out.push_back(0);
            return true;
        }
        if (c == 0x0E) {  // a tag: 0E, group, type, size, size bytes
            if (p + 8 > size) return false;
            const size_t n = 8 + size_t(read16(text + p + 6));
            if (p + n > size) return false;
            out.insert(out.end(), text + p, text + p + n);
            p += n;
            continue;
        }
        if (c == 0x0F) {  // an end tag: 0F, group, type
            if (p + 6 > size) return false;
            out.insert(out.end(), text + p, text + p + 6);
            p += 6;
            continue;
        }
        if (c == 'W' && p + 10 <= size && read16(text + p + 2) == 'i' && read16(text + p + 4) == 'i' &&
            read16(text + p + 6) == ' ' && read16(text + p + 8) == 'U') {
            // "Wii U GamePad" (13 units) takes priority over the shorter "Wii U" inside it
            if (p + 26 <= size && read16(text + p + 10) == kGamePad[0] && read16(text + p + 12) == kGamePad[1] &&
                read16(text + p + 14) == kGamePad[2] && read16(text + p + 16) == kGamePad[3] &&
                read16(text + p + 18) == kGamePad[4] && read16(text + p + 20) == kGamePad[5] &&
                read16(text + p + 22) == kGamePad[6] && read16(text + p + 24) == kGamePad[7]) {
                for (uint16_t u : kSwitchScreen) {
                    out.push_back(uint8_t(u >> 8));
                    out.push_back(uint8_t(u));
                }
                p += 26;
                replaced++;
                continue;
            }
            for (uint16_t u : kSwitch) {
                out.push_back(uint8_t(u >> 8));
                out.push_back(uint8_t(u));
            }
            p += 10;
            replaced++;
            continue;
        }
        out.push_back(text[p]);
        out.push_back(text[p + 1]);
        p += 2;
    }
    return false;
}

// A rebuilt MSBT, or an empty vector when the file is not a 16-bit MSBT, has no TXT2, contains no
// "Wii U", or is malformed. `replaced` receives the number of occurrences (0 when none).
inline std::vector<uint8_t> replace_wii_u(const uint8_t* data, size_t size, uint32_t* replaced_count = nullptr) {
    if (replaced_count) *replaced_count = 0;
    if (!data || size < 0x20 || std::memcmp(data, "MsgStdBn", 8) != 0) return {};
    if (data[8] != 0xFE || data[9] != 0xFF) return {};  // big-endian MSBT
    if (data[0x0C] != 1) return {};                    // 16-bit texts only (every pack of this game)
    // Cheap no-match exit: most MSBTs (all layout and most message sets) have no such text.
    if (!has_hardware_name(data, size)) return {};
    const uint16_t section_count = read16(data + 0x0E);
    if (section_count == 0 || section_count > 64) return {};

    struct Section {
        const uint8_t* header;
        const uint8_t* body;
        uint32_t body_size;
    };
    std::vector<Section> sections;
    sections.reserve(section_count);
    size_t offset = 0x20;
    int text_section = -1;
    for (uint16_t i = 0; i < section_count; i++) {
        if (offset + 0x10 > size) return {};
        const uint32_t body_size = read32(data + offset + 4);
        if (body_size > size || offset + 0x10 + body_size > size) return {};
        if (!std::memcmp(data + offset, "TXT2", 4)) {
            if (text_section >= 0) return {};
            text_section = int(sections.size());
        }
        sections.push_back({data + offset, data + offset + 0x10, body_size});
        offset = (offset + 0x10 + body_size + 0x0F) & ~size_t(0x0F);
    }
    if (text_section < 0) return {};

    const Section& text = sections[size_t(text_section)];
    if (text.body_size < 4) return {};
    const uint32_t count = read32(text.body);
    if (count == 0 || count > (text.body_size - 4) / 4) return {};

    std::vector<uint8_t> txt2(4 + size_t(count) * 4);
    write32(txt2.data(), count);
    uint32_t replaced = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t at = read32(text.body + 4 + size_t(i) * 4);
        // Valid MSBTs keep the strings after the offset table; anything else is not ours to touch.
        if (at < 4 + size_t(count) * 4 || at >= text.body_size) return {};
        std::vector<uint8_t> rewritten;
        if (!rewrite_text(text.body + at, text.body_size - at, rewritten, replaced)) return {};
        write32(txt2.data() + 4 + size_t(i) * 4, uint32_t(txt2.size()));
        txt2.insert(txt2.end(), rewritten.begin(), rewritten.end());
    }
    if (replaced == 0) return {};

    std::vector<uint8_t> out;
    out.reserve(size + txt2.size() - text.body_size);
    out.insert(out.end(), data, data + 0x20);
    for (size_t i = 0; i < sections.size(); i++) {
        while (out.size() & 0x0F) out.push_back(0);
        uint8_t header[0x10];
        std::memcpy(header, sections[i].header, sizeof header);
        const uint32_t body_size =
            i == size_t(text_section) ? uint32_t(txt2.size()) : sections[i].body_size;
        write32(header + 4, body_size);
        out.insert(out.end(), header, header + sizeof header);
        if (i == size_t(text_section))
            out.insert(out.end(), txt2.begin(), txt2.end());
        else
            out.insert(out.end(), sections[i].body, sections[i].body + body_size);
    }
    while (out.size() & 0x0F) out.push_back(0);
    if (out.size() > 0xFFFFFFFFu) return {};
    write32(out.data() + 0x12, uint32_t(out.size()));  // sead chunk_resource::Header::mDeclaredSize
    if (replaced_count) *replaced_count = replaced;
    return out;
}

}  // namespace msbt_text_patch
