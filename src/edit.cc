#include "edit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace picture {

namespace {

using Kind = Step::Kind;

struct Part { uint32_t x, y, w, h; };
Part partOf(const Step& s, uint32_t w, uint32_t h) noexcept {
    const auto edge = [](double f, uint32_t all) { return static_cast<uint32_t>(std::lround(std::clamp(f, 0.0, 1.0) * all)); };
    const uint32_t x = std::min(edge(s.x, w), w - 1), y = std::min(edge(s.y, h), h - 1);
    return {x, y, std::clamp(edge(s.x + s.w, w), x + 1, w) - x, std::clamp(edge(s.y + s.h, h), y + 1, h) - y};
}

Image turned(const Image& from, Kind k) {
    Image to;
    const bool side = k == Kind::TurnRight || k == Kind::TurnLeft;
    to.w = side ? from.h : from.w;
    to.h = side ? from.w : from.h;
    to.rgba.resize(static_cast<size_t>(to.w) * to.h * 4);
    const auto* in = from.rgba.data();
    auto* out = to.rgba.data();
    for (uint32_t y = 0; y < to.h; ++y)
        for (uint32_t x = 0; x < to.w; ++x, out += 4) {
            uint32_t fx = x, fy = y;
            switch (k) {
            case Kind::TurnRight: fx = y; fy = from.h - 1 - x; break;
            case Kind::TurnLeft: fx = from.w - 1 - y; fy = x; break;
            case Kind::FlipAcross: fx = from.w - 1 - x; break;
            default: fy = from.h - 1 - y; break;
            }
            std::memcpy(out, in + (static_cast<size_t>(fy) * from.w + fx) * 4, 4);
        }
    return to;
}

Image cropped(const Image& from, Part p) {
    Image to;
    to.w = p.w;
    to.h = p.h;
    to.rgba.resize(static_cast<size_t>(p.w) * p.h * 4);
    for (uint32_t y = 0; y < p.h; ++y)
        std::memcpy(&to.rgba[static_cast<size_t>(y) * p.w * 4], &from.rgba[(static_cast<size_t>(p.y + y) * from.w + p.x) * 4], static_cast<size_t>(p.w) * 4);
    return to;
}

// For each pixel of the new line, which of the old make it, and how much each.
struct Share { uint32_t first; std::vector<float> of; };
std::vector<Share> shares(uint32_t from, uint32_t to) {
    std::vector<Share> out(to);
    const double step = static_cast<double>(from) / to, reach = std::max(1.0, step);
    for (uint32_t i = 0; i < to; ++i) {
        const double mid = (i + 0.5) * step;
        const auto a = static_cast<int64_t>(std::max(0.0, std::floor(mid - reach))), b = std::min<int64_t>(from - 1, static_cast<int64_t>(std::ceil(mid + reach)));
        double sum = 0;
        Share s{static_cast<uint32_t>(a), {}};
        for (int64_t k = a; k <= b; ++k) {
            const double f = std::max(0.0, 1 - std::abs(static_cast<double>(k) + 0.5 - mid) / reach);
            s.of.push_back(static_cast<float>(f));
            sum += f;
        }
        for (float& f : s.of) f = static_cast<float>(f / sum);
        out[i] = std::move(s);
    }
    return out;
}

// Lines with round ends, as wide as `thick`. (All of them first, then the colour once:
// where they cross it's no stronger.)
void drawLines(Image& to, const std::vector<std::vector<Step::Point>>& lines, double thick, uint32_t colour) {
    const double r = std::max(0.7, thick / 2);
    double l = 1e9, t = 1e9, rr = -1e9, b = -1e9;
    for (const auto& line : lines) for (const auto& p : line) { l = std::min(l, p.x); t = std::min(t, p.y); rr = std::max(rr, p.x); b = std::max(b, p.y); }
    const auto clampTo = [](double v, uint32_t most) { return static_cast<int>(std::clamp(v, 0.0, static_cast<double>(most))); };
    const int x0 = clampTo(l - r - 1, to.w), y0 = clampTo(t - r - 1, to.h), x1 = clampTo(rr + r + 2, to.w), y1 = clampTo(b + r + 2, to.h);
    if (x1 <= x0 || y1 <= y0) return;
    const int wide = x1 - x0;
    std::vector<uint8_t> cover(static_cast<size_t>(wide) * static_cast<size_t>(y1 - y0));
    const auto segment = [&](Step::Point p, Step::Point q) {
        const double dx = q.x - p.x, dy = q.y - p.y, len2 = dx * dx + dy * dy;
        const int ya = std::max(y0, static_cast<int>(std::floor(std::min(p.y, q.y) - r - 1))), yb = std::min(y1, static_cast<int>(std::ceil(std::max(p.y, q.y) + r + 2)));
        const int xa = std::max(x0, static_cast<int>(std::floor(std::min(p.x, q.x) - r - 1))), xb = std::min(x1, static_cast<int>(std::ceil(std::max(p.x, q.x) + r + 2)));
        for (int y = ya; y < yb; ++y) {
            uint8_t* row = &cover[static_cast<size_t>(y - y0) * static_cast<size_t>(wide)];
            for (int x = xa; x < xb; ++x) {
                const double px = x + 0.5 - p.x, py = y + 0.5 - p.y, k = len2 > 0 ? std::clamp((px * dx + py * dy) / len2, 0.0, 1.0) : 0.0;
                const double in = r + 0.5 - std::hypot(px - k * dx, py - k * dy);
                if (in <= 0) continue;
                uint8_t& c = row[x - x0];
                c = std::max(c, static_cast<uint8_t>(std::min(1.0, in) * 255));
            }
        }
    };
    for (const auto& line : lines) {
        if (line.size() == 1) segment(line[0], line[0]);
        for (size_t i = 1; i < line.size(); ++i) segment(line[i - 1], line[i]);
    }
    const int rgb[] = {static_cast<int>(colour >> 16 & 255), static_cast<int>(colour >> 8 & 255), static_cast<int>(colour & 255)};
    for (int y = y0; y < y1; ++y) {
        uint8_t* out = &to.rgba[(static_cast<size_t>(y) * to.w + static_cast<size_t>(x0)) * 4];
        const uint8_t* row = &cover[static_cast<size_t>(y - y0) * static_cast<size_t>(wide)];
        for (int x = 0; x < wide; ++x, out += 4) {
            const int a = row[x];
            if (!a) continue;
            for (int c = 0; c < 3; ++c) out[c] = static_cast<uint8_t>((rgb[c] * a + out[c] * (255 - a) + 127) / 255);
            out[3] = static_cast<uint8_t>(a + out[3] * (255 - a) / 255);
        }
    }
}

// `over` onto it, its corner at x, y.
void drawOver(Image& to, const Image& over, int64_t x, int64_t y) {
    for (int64_t j = std::max<int64_t>(0, -y); j < over.h && y + j < to.h; ++j)
        for (int64_t i = std::max<int64_t>(0, -x); i < over.w && x + i < to.w; ++i) {
            const uint8_t* in = &over.rgba[static_cast<size_t>((j * over.w + i) * 4)];
            uint8_t* out = &to.rgba[static_cast<size_t>(((y + j) * to.w + x + i) * 4)];
            const int a = in[3];
            if (!a) continue;
            for (int c = 0; c < 3; ++c) out[c] = static_cast<uint8_t>((in[c] * a + out[c] * (255 - a) + 127) / 255);
            out[3] = static_cast<uint8_t>(a + out[3] * (255 - a) / 255);
        }
}

}  // namespace

std::vector<std::vector<Step::Point>> linesOf(const Step& s, double w, double h) {
    std::vector<Step::Point> p;
    for (const auto& q : s.points) p.push_back({q.x * w, q.y * h});
    if (p.empty()) return {};
    if (s.kind == Kind::Pen || p.size() < 2) return {p};
    const Step::Point a = p.front(), b = p.back();
    if (s.kind == Kind::Box) return {{a, {b.x, a.y}, b, {a.x, b.y}, a}};
    // The arrow's head, no longer than the arrow.
    const double len = std::hypot(b.x - a.x, b.y - a.y), head = std::min(len * 0.6, std::max(w, h) * s.thick * 5), at = std::atan2(b.y - a.y, b.x - a.x);
    const auto side = [&](double turn) { return Step::Point{b.x - head * std::cos(at + turn), b.y - head * std::sin(at + turn)}; };
    return {{a, b}, {side(0.52), b, side(-0.52)}};
}

Image resized(const Image& from, uint32_t w, uint32_t h) {
    if (from.empty() || !w || !h || (w == from.w && h == from.h)) return from;
    const auto across = shares(from.w, w), down = shares(from.h, h);
    // (Colour counts as much as it's seen: the colour of clear pixels doesn't leak out.)
    std::vector<float> lines(static_cast<size_t>(w) * from.h * 4);
    for (uint32_t y = 0; y < from.h; ++y) {
        const uint8_t* in = &from.rgba[static_cast<size_t>(y) * from.w * 4];
        float* out = &lines[static_cast<size_t>(y) * w * 4];
        for (uint32_t x = 0; x < w; ++x, out += 4) {
            const uint8_t* p = in + static_cast<size_t>(across[x].first) * 4;
            for (const float f : across[x].of) {
                const float a = f * static_cast<float>(p[3]);
                out[0] += a * static_cast<float>(p[0]);
                out[1] += a * static_cast<float>(p[1]);
                out[2] += a * static_cast<float>(p[2]);
                out[3] += a;
                p += 4;
            }
        }
    }
    Image to;
    to.w = w;
    to.h = h;
    to.rgba.resize(static_cast<size_t>(w) * h * 4);
    std::vector<float> sum(static_cast<size_t>(w) * 4);
    for (uint32_t y = 0; y < h; ++y) {
        std::fill(sum.begin(), sum.end(), 0.0f);
        const float* in = &lines[static_cast<size_t>(down[y].first) * w * 4];
        for (const float f : down[y].of) {
            for (size_t i = 0; i < sum.size(); ++i) sum[i] += f * in[i];
            in += sum.size();
        }
        uint8_t* out = &to.rgba[static_cast<size_t>(y) * w * 4];
        for (uint32_t x = 0; x < w; ++x, out += 4) {
            const float* s = &sum[static_cast<size_t>(x) * 4];
            const float a = s[3];
            for (int c = 0; c < 3; ++c) out[c] = a > 0.001f ? static_cast<uint8_t>(std::clamp(std::lround(s[c] / a), 0L, 255L)) : 0;
            out[3] = static_cast<uint8_t>(std::clamp(std::lround(a), 0L, 255L));
        }
    }
    return to;
}

Size sizeAfter(Size s, const std::vector<Step>& steps) noexcept {
    for (const Step& k : steps) {
        if (!s.w || !s.h) return s;
        switch (k.kind) {
        case Kind::TurnRight:
        case Kind::TurnLeft: std::swap(s.w, s.h); break;
        case Kind::Crop: { const Part p = partOf(k, s.w, s.h); s = {p.w, p.h}; break; }
        case Kind::Resize: s = {std::max(1u, k.to_w), std::max(1u, k.to_h)}; break;
        default: break;
        }
    }
    return s;
}

Image apply(const Image& from, Size original, const std::vector<Step>& steps) {
    Image now = from;
    Size whole = original;
    for (const Step& k : steps) {
        if (now.empty()) break;
        const Size next = sizeAfter(whole, {k});
        switch (k.kind) {
        case Kind::Crop: now = cropped(now, partOf(k, now.w, now.h)); break;
        case Kind::Resize: {
            // The whole one gets its size; a copy the shape, no larger than there are pixels for.
            const bool copy = now.w != whole.w || now.h != whole.h;
            uint32_t w = next.w, h = next.h;
            if (copy) {
                const double k2 = std::min({1.0, std::max(static_cast<double>(now.w) / next.w, static_cast<double>(now.h) / next.h), 4096.0 / std::max(next.w, next.h)});
                w = std::max(1u, static_cast<uint32_t>(std::lround(next.w * k2)));
                h = std::max(1u, static_cast<uint32_t>(std::lround(next.h * k2)));
            }
            now = resized(now, w, h);
            break;
        }
        case Kind::Arrow:
        case Kind::Box:
        case Kind::Pen: drawLines(now, linesOf(k, now.w, now.h), k.thick * std::max(now.w, now.h), k.colour); break;
        case Kind::Blur: {
            // As few colours as there are squares: what was written there can't be got back.
            const Part p = partOf(k, now.w, now.h);
            const double square = std::max(2.0, std::max(now.w, now.h) / 90.0);
            const auto few = [&](uint32_t n) { return std::max(1u, static_cast<uint32_t>(std::lround(n / square))); };
            drawOver(now, resized(resized(cropped(now, p), few(p.w), few(p.h)), p.w, p.h), p.x, p.y);
            break;
        }
        case Kind::Text: {
            if (!k.text || k.text->empty()) break;
            const double f = static_cast<double>(now.w) / whole.w;
            const auto part = [&](uint32_t n) { return std::max(1u, static_cast<uint32_t>(std::lround(n * f))); };
            drawOver(now, resized(*k.text, part(k.text->w), part(k.text->h)), std::llround(k.x * now.w), std::llround(k.y * now.h));
            break;
        }
        default: now = turned(now, k.kind); break;
        }
        whole = next;
    }
    return now;
}

void apply(Image& to, const Look& look) noexcept {
    if (look == Look{} || to.empty()) return;
    std::array<std::array<uint8_t, 256>, 3> table;
    const double bright = std::pow(2.0, -static_cast<double>(look.brightness)), steep = look.contrast >= 0 ? 1 + look.contrast * 1.2 : 1 + look.contrast * 0.8;
    for (int c = 0; c < 3; ++c) {
        const double warm = 1 + (c == 0 ? 0.22 : c == 2 ? -0.22 : 0.0) * look.warmth;
        for (int i = 0; i < 256; ++i) {
            const double v = std::clamp(std::pow(i / 255.0, bright) * warm, 0.0, 1.0);
            table[static_cast<size_t>(c)][static_cast<size_t>(i)] = static_cast<uint8_t>(std::lround(std::clamp(0.5 + (v - 0.5) * steep, 0.0, 1.0) * 255));
        }
    }
    const int colour = static_cast<int>(std::lround((1 + look.colour) * 256));
    uint8_t* p = to.rgba.data();
    for (size_t n = static_cast<size_t>(to.w) * to.h; n > 0; --n, p += 4) {
        int r = table[0][p[0]], g = table[1][p[1]], b = table[2][p[2]];
        if (colour != 256) {
            const int grey = (r * 77 + g * 150 + b * 29) >> 8;
            r = std::clamp(grey + (((r - grey) * colour) >> 8), 0, 255);
            g = std::clamp(grey + (((g - grey) * colour) >> 8), 0, 255);
            b = std::clamp(grey + (((b - grey) * colour) >> 8), 0, 255);
        }
        p[0] = static_cast<uint8_t>(r);
        p[1] = static_cast<uint8_t>(g);
        p[2] = static_cast<uint8_t>(b);
    }
}

}  // namespace picture
