#include "details.h"

#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <zlib.h>

namespace picture {

namespace {

uint32_t be32(std::string_view s, size_t at) {
    if (at + 4 > s.size()) return 0;
    const auto* p = reinterpret_cast<const unsigned char*>(s.data()) + at;
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
}
uint32_t be16(std::string_view s, size_t at) {
    if (at + 2 > s.size()) return 0;
    const auto* p = reinterpret_cast<const unsigned char*>(s.data()) + at;
    return static_cast<uint32_t>(p[0]) << 8 | p[1];
}
std::string put32(uint32_t v) { return {static_cast<char>(v >> 24), static_cast<char>(v >> 16), static_cast<char>(v >> 8), static_cast<char>(v)}; }

bool isJpeg(std::string_view s) { return s.starts_with("\xFF\xD8\xFF"); }
bool isPng(std::string_view s) { return s.starts_with(std::string_view("\x89PNG\r\n\x1A\n", 8)); }

// A JPEG's parts before its pixels: which, and what's in it.
void jpegParts(std::string_view s, const std::function<void(uint8_t, std::string_view)>& each) {
    if (!isJpeg(s)) return;
    for (size_t at = 2; at + 4 <= s.size();) {
        if (static_cast<uint8_t>(s[at]) != 0xFF) return;
        const auto kind = static_cast<uint8_t>(s[at + 1]);
        if (kind == 0xFF) { ++at; continue; }                                        // (filling)
        if (kind == 0xD9 || kind == 0xDA) return;
        const size_t size = be16(s, at + 2);
        if (size < 2 || at + 2 + size > s.size()) return;
        each(kind, s.substr(at + 4, size - 2));
        at += 2 + size;
    }
}
void pngParts(std::string_view s, const std::function<void(std::string_view, std::string_view)>& each) {
    if (!isPng(s)) return;
    for (size_t at = 8; at + 12 <= s.size();) {
        const size_t size = be32(s, at);
        if (size > s.size() - at - 12) return;
        each(s.substr(at + 4, 4), s.substr(at + 8, size));
        at += 12 + size;
    }
}

// Exif data: tables of numbered entries, in one byte order or the other.
struct Tiff {
    std::string_view s;
    bool little = false;
    [[nodiscard]] bool open(std::string_view data) {
        if (data.size() < 8) return false;
        s = data;
        little = data[0] == 'I';
        return (data.starts_with("II") || data.starts_with("MM")) && u16(2) == 42;
    }
    [[nodiscard]] uint32_t u16(size_t at) const { const uint32_t v = be16(s, at); return little ? (v >> 8 | (v & 0xFF) << 8) : v; }
    [[nodiscard]] uint32_t u32(size_t at) const { const uint32_t v = be32(s, at); return little ? __builtin_bswap32(v) : v; }

    struct Entry { uint32_t tag, type, count; size_t at; };   // at: where its value is
    void entries(size_t table, const std::function<void(const Entry&)>& each) const {
        if (table == 0 || table + 2 > s.size()) return;
        const uint32_t n = u16(table);
        for (uint32_t i = 0; i < n; ++i) {
            const size_t at = table + 2 + static_cast<size_t>(i) * 12;
            if (at + 12 > s.size()) return;
            Entry e{u16(at), u16(at + 2), u32(at + 4), at + 8};
            static constexpr uint8_t kSizes[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};
            const size_t each_size = e.type < sizeof(kSizes) ? kSizes[e.type] : 0;
            if (!each_size || e.count > s.size()) continue;
            if (each_size * e.count > 4) e.at = u32(at + 8);
            if (e.at > s.size() || each_size * e.count > s.size() - e.at) continue;
            each(e);
        }
    }
    [[nodiscard]] std::string text(const Entry& e) const {
        std::string t(s.substr(e.at, e.count));
        t.resize(std::strlen(t.c_str()));
        while (!t.empty() && t.back() == ' ') t.pop_back();
        for (char& c : t) if (static_cast<unsigned char>(c) < 32) c = ' ';
        return e.type == 2 ? t : std::string{};
    }
    [[nodiscard]] uint32_t number(const Entry& e) const { return e.type == 3 ? u16(e.at) : e.type == 4 ? u32(e.at) : 0; }
    [[nodiscard]] double fraction(const Entry& e) const { const uint32_t d = e.type == 5 ? u32(e.at + 4) : 0; return d ? static_cast<double>(u32(e.at)) / d : 0; }
};

// Where in an Exif part the data begins: after its name.
constexpr std::string_view kExif("Exif\0\0", 6), kIcc("ICC_PROFILE\0", 12);

void readExif(std::string_view data, Details& d) {
    Tiff t;
    if (!t.open(data)) return;
    size_t photo = 0;
    const auto take = [&](const Tiff::Entry& e) {
        switch (e.tag) {
        case 0x010F: d.make = t.text(e); break;
        case 0x0110: d.model = t.text(e); break;
        case 0x0132: if (d.taken.empty()) d.taken = t.text(e); break;
        case 0x9003: if (const auto s = t.text(e); !s.empty()) d.taken = s; break;    // when it was taken, not changed
        case 0x8769: photo = t.number(e); break;
        case 0x829A: if (const double s = t.fraction(e); s > 0) d.exposure = s < 0.4 ? std::format("1/{:.0f} s", 1 / s) : std::format("{:g} s", s); break;
        case 0x829D: if (const double f = t.fraction(e); f > 0) d.aperture = std::format("f/{:.3g}", f); break;
        case 0x920A: if (const double f = t.fraction(e); f > 0) d.length = std::format("{:.3g} mm", f); break;
        case 0x8827: if (const uint32_t n = t.number(e)) d.iso = std::to_string(n); break;
        default: break;
        }
    };
    t.entries(t.u32(4), take);
    t.entries(std::exchange(photo, 0), take);
    // "2026:12:16 20:10:00", as people write it.
    if (d.taken.size() >= 10 && d.taken[4] == ':' && d.taken[7] == ':') d.taken[4] = d.taken[7] = '-';
}

std::string inflated(std::string_view s) {
    std::string out;
    z_stream z{};
    if (inflateInit(&z) != Z_OK) return out;
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(s.data()));
    z.avail_in = static_cast<uInt>(s.size());
    char part[16384];
    int rc = Z_OK;
    while (rc == Z_OK && out.size() < (4u << 20)) {
        z.next_out = reinterpret_cast<Bytef*>(part);
        z.avail_out = sizeof(part);
        rc = inflate(&z, Z_NO_FLUSH);
        out.append(part, sizeof(part) - z.avail_out);
    }
    inflateEnd(&z);
    return rc == Z_STREAM_END ? out : std::string{};
}

}  // namespace

Details detailsOf(std::string_view file) {
    Details d;
    jpegParts(file, [&](uint8_t kind, std::string_view part) {
        if (kind >= 0xC0 && kind <= 0xCF && kind != 0xC4 && kind != 0xC8 && kind != 0xCC) { d.h = be16(part, 1); d.w = be16(part, 3); }
        if (kind == 0xE1 && part.starts_with(kExif)) readExif(part.substr(6), d);
    });
    pngParts(file, [&](std::string_view kind, std::string_view part) {
        if (kind == "IHDR") { d.w = be32(part, 0); d.h = be32(part, 4); }
        if (kind == "eXIf") readExif(part, d);
        if (kind == "tEXt")
            if (const size_t nul = part.find('\0'); nul != std::string_view::npos) {
                const auto key = part.substr(0, nul);
                const std::string value(part.substr(nul + 1));
                if (key == "Author") d.make = value;
                if (key == "Software") d.model = value;
                if (key == "Creation Time" && d.taken.empty()) d.taken = value;
            }
    });
    return d;
}

std::string exifToKeep(std::string_view file) {
    std::string out;
    jpegParts(file, [&](uint8_t kind, std::string_view part) {
        if (!out.empty() || kind != 0xE1 || !part.starts_with(kExif)) return;
        std::string mine(part);
        Tiff t;
        if (!t.open(std::string_view(mine).substr(6))) return;
        const size_t first = t.u32(4);
        if (first + 2 > t.s.size()) return;
        const auto put = [&](size_t at, uint32_t v, size_t bytes) {
            for (size_t i = 0; i < bytes && 6 + at + i < mine.size(); ++i) mine[6 + at + i] = static_cast<char>(v >> (t.little ? i * 8 : (bytes - 1 - i) * 8));
        };
        std::vector<size_t> ways;
        t.entries(first, [&](const Tiff::Entry& e) { if (e.tag == 0x0112 && e.type == 3) ways.push_back(e.at); });
        const size_t next = first + 2 + static_cast<size_t>(t.u16(first)) * 12;
        for (const size_t at : ways) put(at, 1, 2);      // upright
        if (next + 4 <= t.s.size()) put(next, 0, 4);     // no table after it: that's the small picture's
        out = std::move(mine);
    });
    return out;
}

std::string coloursOf(std::string_view file) {
    std::map<int, std::string> parts;   // (a long one is in several)
    jpegParts(file, [&](uint8_t kind, std::string_view part) {
        if (kind == 0xE2 && part.starts_with(kIcc) && part.size() > 14) parts[static_cast<unsigned char>(part[12])] = std::string(part.substr(14));
    });
    std::string out;
    for (const auto& [n, p] : parts) out += p;
    pngParts(file, [&](std::string_view kind, std::string_view part) {
        if (kind != "iCCP") return;
        if (const size_t nul = part.find('\0'); nul != std::string_view::npos && nul + 2 < part.size()) out = inflated(part.substr(nul + 2));
    });
    // (Its own size and mark are in it: anything else isn't one.)
    if (out.size() < 128 || be32(out, 0) != out.size() || out.compare(36, 4, "acsp") != 0) return {};
    return out;
}

std::string withKept(std::string made, const std::string& exif, const std::string& colours) {
    if (isJpeg(made)) {
        std::string add;
        const auto part = [&](uint8_t kind, std::string_view what) {
            if (what.size() > 65533) return;
            const size_t n = what.size() + 2;
            add += {static_cast<char>(0xFF), static_cast<char>(kind), static_cast<char>(n >> 8), static_cast<char>(n)};
            add += what;
        };
        if (!exif.empty()) part(0xE1, exif);
        constexpr size_t kMost = 65000;
        const size_t n = (colours.size() + kMost - 1) / kMost;
        for (size_t i = 0; i < n && n < 256; ++i)
            part(0xE2, std::string(kIcc) + static_cast<char>(i + 1) + static_cast<char>(n) + colours.substr(i * kMost, kMost));
        made.insert(2, add);
    } else if (isPng(made) && made.size() > 33) {
        std::string add;
        const auto chunk = [&](std::string_view kind, const std::string& what) {
            const std::string body = std::string(kind) + what;
            add += put32(static_cast<uint32_t>(what.size())) + body + put32(static_cast<uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(body.data()), static_cast<uInt>(body.size()))));
        };
        if (!colours.empty()) {
            uLongf n = compressBound(static_cast<uLong>(colours.size()));
            std::string small(n, '\0');
            if (compress(reinterpret_cast<Bytef*>(small.data()), &n, reinterpret_cast<const Bytef*>(colours.data()), static_cast<uLong>(colours.size())) == Z_OK)
                chunk("iCCP", std::string("Colours\0\0", 9) + small.substr(0, n));
        }
        if (exif.size() > 6) chunk("eXIf", exif.substr(6));
        made.insert(33, add);       // (after the first part, which has its size)
    }
    return made;
}

}  // namespace picture
