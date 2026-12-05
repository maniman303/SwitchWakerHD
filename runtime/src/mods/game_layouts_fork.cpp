// SwitchWakerHD (this fork, issue #121): see game_layouts_fork.h.
#include "game_layouts_fork.h"

#include "../overlay/hud_scale.h"
#include "nohalo_median.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <list>
#include <map>

namespace game_layouts::fork {
namespace {
uint32_t be16(const Bytes& d, size_t o) { return o + 2 <= d.size() ? uint32_t(d[o]) << 8 | d[o + 1] : 0; }
uint32_t be32(const Bytes& d, size_t o) {
    return o + 4 <= d.size() ? uint32_t(d[o]) << 24 | uint32_t(d[o + 1]) << 16 | uint32_t(d[o + 2]) << 8 | d[o + 3] : 0;
}
std::string cstr(const Bytes& d, size_t o) {
    std::string s;
    for (size_t i = o; i < d.size() && d[i]; i++) s += char(d[i]);
    return s;
}

struct PackEntry { uint64_t offset = 0; uint32_t size = 0; };
std::string g_index_path;                 // the pack g_index belongs to
std::map<std::string, PackEntry> g_index;
struct Picture { std::string key; Image image; };
std::list<Picture> g_pictures;            // most recently used first
size_t g_picture_bytes = 0;
constexpr size_t kMaxPictureBytes = 4u << 20;
}  // namespace

namespace {
double lanczos3(double x) {
    x = std::fabs(x);
    if (x < 1e-9) return 1.0;
    if (x >= 3.0) return 0.0;
    const double px = 3.14159265358979323846 * x;
    return 3.0 * std::sin(px) * std::sin(px / 3.0) / (px * px);
}

// A high-quality downscale to `target` pixels on the long side (premultiplied Lanczos-3, the support widened by the
// ratio so the filter actually low-passes). The GPU's trilinear mip selection is what made the 500 px picture soft
// when the HUD draws it at ~190-450 px: at a 2.6x reduction it samples the 125/250 px mips, below the display size.
Image lanczos_downscale(const Image& in, uint32_t target) {
    const uint32_t w = in.width, h = in.height, longest = std::max(w, h);
    if (!w || !h || target < 2 || target >= longest) return in;
    const double ratio = double(longest) / double(target);  // > 1
    const uint32_t dw = std::max(1u, uint32_t(std::lround(w / ratio)));
    const uint32_t dh = std::max(1u, uint32_t(std::lround(h / ratio)));
    std::vector<float> src(size_t(w) * h * 4), wide(size_t(dw) * h * 4), out(size_t(dw) * dh * 4);
    for (size_t i = 0; i < src.size(); i += 4) {
        const float a = in.rgba[i + 3] / 255.0f;
        src[i] = in.rgba[i] / 255.0f * a, src[i + 1] = in.rgba[i + 1] / 255.0f * a;
        src[i + 2] = in.rgba[i + 2] / 255.0f * a, src[i + 3] = a;
    }
    const double support = 3.0 * ratio;
    // one axis (horizontal when horiz): n -> m
    auto axis = [&](const float* from, uint32_t n, uint32_t m, uint32_t lines, float* to, bool horiz) {
        const double step = double(n) / double(m);
        for (uint32_t line = 0; line < lines; line++)
            for (uint32_t i = 0; i < m; i++) {
                const double centre = (i + 0.5) * step - 0.5;
                const int first = int(std::ceil(centre - support)), last = int(std::floor(centre + support));
                double sum = 0.0, acc[4] = {0, 0, 0, 0};
                for (int k = first; k <= last; k++) {
                    const double weight = lanczos3((k - centre) / ratio);
                    if (weight == 0.0) continue;
                    const uint32_t kk = uint32_t(std::clamp(k, 0, int(n) - 1));
                    const float* p = horiz ? &from[(size_t(line) * n + kk) * 4] : &from[(size_t(kk) * lines + line) * 4];
                    for (int c = 0; c < 4; c++) acc[c] += weight * p[c];
                    sum += weight;
                }
                float* q = horiz ? &to[(size_t(line) * m + i) * 4] : &to[(size_t(i) * lines + line) * 4];
                if (sum == 0.0) {
                    for (int c = 0; c < 4; c++) q[c] = 0.0f;
                } else {
                    for (int c = 0; c < 4; c++) q[c] = float(acc[c] / sum);
                }
            }
    };
    axis(src.data(), w, dw, h, wide.data(), true);
    axis(wide.data(), h, dh, dw, out.data(), false);
    Image result;
    result.width = dw, result.height = dh, result.srgb = in.srgb;
    result.rgba.resize(size_t(dw) * dh * 4);
    for (size_t i = 0; i < out.size(); i += 4) {
        const float a = std::clamp(out[i + 3], 0.0f, 1.0f);
        for (int c = 0; c < 3; c++)
            result.rgba[i + c] = uint8_t(std::lround(std::clamp(a > 1e-4f ? out[i + c] / a : 0.0f, 0.0f, 1.0f) * 255.0f));
        result.rgba[i + 3] = uint8_t(std::lround(a * 255.0f));
    }
    // the premultiplied filter loses the colour under fully transparent texels (it becomes 0); bleed the visible
    // colour back in, or a straight-alpha bilinear edge would darken again (game_layouts.cpp bleeds before the upscale)
    std::vector<uint8_t> prev = result.rgba;
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t y = 0; y < dh; y++)
            for (uint32_t x = 0; x < dw; x++) {
                uint8_t* d = &result.rgba[(size_t(y) * dw + x) * 4];
                if (d[3]) continue;
                uint32_t sr = 0, sg = 0, sb = 0, sa = 0;
                for (int j = -1; j <= 1; j++)
                    for (int i = -1; i <= 1; i++) {
                        if (!i && !j) continue;
                        const int nx = std::clamp(int(x) + i, 0, int(dw) - 1);
                        const int ny = std::clamp(int(y) + j, 0, int(dh) - 1);
                        const uint8_t* s = &prev[(size_t(ny) * dw + nx) * 4];
                        const uint32_t a = s[3];
                        sr += s[0] * a, sg += s[1] * a, sb += s[2] * a, sa += a;
                    }
                if (sa) {
                    d[0] = uint8_t((sr + sa / 2) / sa), d[1] = uint8_t((sg + sa / 2) / sa);
                    d[2] = uint8_t((sb + sa / 2) / sa);
                }
            }
        prev = result.rgba;
    }
    return result;
}
}  // namespace

Image upscale_smoothed(const Image& in) {
    const uint32_t longest = std::max(in.width, in.height);
    if (!longest || !in.rgba.size() || longest >= 500) return in;
    // The HUD draws the expanded minimap panel at 300 of its 1280 HUD units, the compact one at 190. Match the picture
    // to those physical pixels: the target (at least 500 when the window is unknown) is what NoHalo enlarges toward,
    // then a real Lanczos filter reduces it to the panel's size. What is left for the GPU is a small reduction at
    // most, not the 2.6x mip-skipping that made a 500 px picture soft in a 190 px panel.
    const float tv = overlay::hud_scale::tv_pixels_wide.load(std::memory_order_relaxed);
    const uint32_t panel = tv > 0 ? std::clamp(uint32_t(std::lround(300.0f * tv / 1280.0f)), 96u, 1000u) : 0u;
    const uint32_t need = std::max(500u, panel);
    Image out = nohalo_median(in, need);
    if (panel && panel < out.width) out = lanczos_downscale(out, panel);
    return out;
}

bool pack_member(const std::string& pack_path, const std::string& name, Bytes& out, std::string& error) {
    std::ifstream f(pack_path, std::ios::binary);
    if (!f) {
        error = "can't read the game's 2D pack";
        return false;
    }
    auto read_at = [&f](uint64_t offset, size_t size, Bytes& data) {
        data.assign(size, 0);
        f.seekg(std::streamoff(offset));
        return !size || bool(f.read(reinterpret_cast<char*>(data.data()), std::streamsize(size)));
    };
    if (g_index_path != pack_path) {
        // SARC (big-endian): header, SFAT (16 bytes an entry), SFNT names; the members' data starts at the header's
        // data offset, so everything before it is the index
        Bytes head, d;
        if (!read_at(0, 0x14, head) || std::memcmp(head.data(), "SARC", 4)) {
            error = "the game's 2D pack is not a SARC";
            return false;
        }
        const uint32_t start = be32(head, 12);
        if (start < 0x20 || start > (16u << 20) || !read_at(0, start, d)) {
            error = "bad SARC header";
            return false;
        }
        const uint32_t hs = be16(d, 4), n = be16(d, hs + 6);
        const size_t names = hs + 12 + 16 * size_t(n) + 8;
        if (size_t(hs) + 12 > d.size() || names > d.size()) {
            error = "bad SARC table";
            return false;
        }
        std::map<std::string, PackEntry> index;
        for (uint32_t i = 0; i < n; i++) {
            const size_t e = hs + 12 + 16 * size_t(i);
            const uint32_t attr = be32(d, e + 4), b = be32(d, e + 8), en = be32(d, e + 12);
            const size_t name_at = names + size_t(attr & 0xFFFF) * 4;
            if (en < b || name_at >= d.size()) {
                error = "bad SARC entry";
                return false;
            }
            index[cstr(d, name_at)] = {uint64_t(start) + b, en - b};
        }
        g_index = std::move(index);
        g_index_path = pack_path;
    }
    const auto it = g_index.find(name);
    if (it == g_index.end()) {
        error = "no layout " + name.substr(0, name.size() > 4 ? name.size() - 4 : name.size());
        return false;
    }
    if (!read_at(it->second.offset, it->second.size, out)) {
        error = "can't read the game's 2D pack";
        return false;
    }
    return true;
}

bool cached(const std::string& key, Image& out) {
    for (auto p = g_pictures.begin(); p != g_pictures.end(); ++p)
        if (p->key == key) {
            g_pictures.splice(g_pictures.begin(), g_pictures, p);
            out = p->image;
            return true;
        }
    return false;
}

void remember(const std::string& key, const Image& image) {
    if (image.rgba.size() > kMaxPictureBytes / 4) return;
    g_pictures.push_front({key, image});
    g_picture_bytes += image.rgba.size();
    while (g_picture_bytes > kMaxPictureBytes) {
        g_picture_bytes -= g_pictures.back().image.rgba.size();
        g_pictures.pop_back();
    }
}

void clear() {
    g_index.clear(), g_index_path.clear();
    g_pictures.clear(), g_picture_bytes = 0;
}

}  // namespace game_layouts::fork
