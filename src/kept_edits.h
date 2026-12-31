#pragma once
// Edits as bytes, to be kept aside until they're saved (xkit/kept_aside.h), and back again.
// Read as if anybody had written them: what no tool here makes is refused, whole.

#include "edit.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

namespace picture {

[[nodiscard]] inline std::string written(const Edits& e) {
    std::string out = "edits 1\n";
    const auto put = [&out](const auto& v) {
        static_assert(std::is_arithmetic_v<std::remove_cvref_t<decltype(v)>>);
        out.append(reinterpret_cast<const char*>(&v), sizeof v);
    };
    for (const float v : {e.look.brightness, e.look.contrast, e.look.colour, e.look.warmth}) put(v);
    put(static_cast<uint32_t>(e.steps.size()));
    for (const Step& s : e.steps) {
        put(static_cast<uint8_t>(s.kind));
        for (const double v : {s.x, s.y, s.w, s.h, s.thick}) put(v);
        for (const uint32_t v : {s.to_w, s.to_h, s.colour}) put(v);
        put(static_cast<uint32_t>(s.points.size()));
        for (const Step::Point& p : s.points) put(p.x), put(p.y);
        const bool text = s.text && !s.text->empty();
        put(text ? s.text->w : 0u);
        put(text ? s.text->h : 0u);
        if (text) out.append(reinterpret_cast<const char*>(s.text->rgba.data()), s.text->rgba.size());
    }
    return out;
}

[[nodiscard]] inline std::optional<Edits> readEdits(std::string_view in) {
    constexpr std::string_view kFirst = "edits 1\n";
    if (!in.starts_with(kFirst)) return std::nullopt;
    in.remove_prefix(kFirst.size());
    bool ok = true;
    const auto get = [&]<typename T>(T& v) {
        if (in.size() < sizeof v) { ok = false; return; }
        std::memcpy(&v, in.data(), sizeof v);
        in.remove_prefix(sizeof v);
        if constexpr (std::is_floating_point_v<T>) ok = ok && std::isfinite(v) && std::abs(v) <= 8;
    };
    Edits e;
    for (float* v : {&e.look.brightness, &e.look.contrast, &e.look.colour, &e.look.warmth}) get(*v), ok = ok && std::abs(*v) <= 1;
    uint32_t steps = 0;
    get(steps);
    if (!ok || steps > 100'000) return std::nullopt;
    for (uint32_t i = 0; i < steps && ok; ++i) {
        Step s{};
        uint8_t kind = 0;
        get(kind);
        if (kind > static_cast<uint8_t>(Step::Kind::Blur)) return std::nullopt;
        s.kind = static_cast<Step::Kind>(kind);
        for (double* v : {&s.x, &s.y, &s.w, &s.h, &s.thick}) get(*v);
        for (uint32_t* v : {&s.to_w, &s.to_h, &s.colour}) get(*v);
        uint32_t points = 0, w = 0, h = 0;
        get(points);
        if (!ok || points > in.size() / (2 * sizeof(double))) return std::nullopt;
        s.points.resize(points);
        for (Step::Point& p : s.points) get(p.x), get(p.y);
        get(w), get(h);
        if (!ok) return std::nullopt;
        if (w || h) {
            const uint64_t bytes = uint64_t{w} * h * 4;
            if (!w || !h || w > 65535 || h > 65535 || bytes > in.size()) return std::nullopt;
            auto text = std::make_shared<Image>();
            text->w = w, text->h = h;
            text->rgba.assign(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(bytes));
            in.remove_prefix(bytes);
            s.text = std::move(text);
        }
        if (s.kind == Step::Kind::Crop && !(s.x >= 0 && s.y >= 0 && s.w > 0 && s.h > 0 && s.x + s.w <= 1.001 && s.y + s.h <= 1.001)) return std::nullopt;
        if (s.kind == Step::Kind::Resize && (!s.to_w || !s.to_h || s.to_w > 65535 || s.to_h > 65535)) return std::nullopt;
        if (s.kind == Step::Kind::Text && !s.text) return std::nullopt;
        e.steps.push_back(std::move(s));
    }
    if (!ok || !in.empty()) return std::nullopt;
    return e;
}

}  // namespace picture
