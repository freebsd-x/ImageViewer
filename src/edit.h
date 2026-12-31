#pragma once
// What can be done to a picture. Nothing is done to the picture itself: the steps are
// kept and made again from the original, small for the window and whole for the file.

#include <cstdint>
#include <memory>
#include <vector>

namespace picture {

struct Image {
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    [[nodiscard]] bool empty() const noexcept { return rgba.empty() || !w || !h; }
};

struct Step {
    enum class Kind : uint8_t { TurnRight, TurnLeft, FlipAcross, FlipDown, Crop, Resize, Arrow, Box, Pen, Text, Blur } kind;
    double x = 0, y = 0, w = 1, h = 1;    // Crop: the part kept, of the whole; Blur: where; Text: its corner
    uint32_t to_w = 0, to_h = 0;          // Resize: in the file's pixels
    // Arrow: from and to; Box: two corners; Pen: the line. Parts of the whole.
    struct Point { double x, y; bool operator==(const Point&) const = default; };
    std::vector<Point> points = {};
    uint32_t colour = 0;                  // 0xRRGGBB
    double thick = 0;                     // of its longer side
    std::shared_ptr<const Image> text = nullptr;   // drawn already, in the whole one's pixels
    bool operator==(const Step&) const = default;
};

// Each from -1 to 1; 0 is as it was.
struct Look {
    float brightness = 0, contrast = 0, colour = 0, warmth = 0;
    bool operator==(const Look&) const = default;
};

struct Edits {
    std::vector<Step> steps;
    Look look;
    [[nodiscard]] bool none() const noexcept { return steps.empty() && look == Look{}; }
    bool operator==(const Edits&) const = default;
};

struct Size { uint32_t w = 0, h = 0; bool operator==(const Size&) const = default; };
// How large it is after the steps.
[[nodiscard]] Size sizeAfter(Size original, const std::vector<Step>& steps) noexcept;

// The lines an arrow, a box or the pen is made of, in a picture `w` × `h` large.
[[nodiscard]] std::vector<std::vector<Step::Point>> linesOf(const Step& s, double w, double h);

// The steps made to `from`, which is the original or a smaller copy of it. (A copy
// gets the new shape, as large as it has pixels for.)
[[nodiscard]] Image apply(const Image& from, Size original, const std::vector<Step>& steps);
void apply(Image& to, const Look& look) noexcept;

[[nodiscard]] Image resized(const Image& from, uint32_t w, uint32_t h);

// Edits with a way back and forward.
class History {
public:
    [[nodiscard]] const Edits& now() const noexcept { return all_[at_]; }
    void add(Step s) { Edits e = now(); e.steps.push_back(s); push(std::move(e)); }
    // A slider being moved is one change: `again` while it's the same one.
    void look(const Look& l, bool again) {
        if (l == now().look) return;
        Edits e = now();
        e.look = l;
        if (again && at_ > 0 && at_ + 1 == all_.size() && all_[at_ - 1].steps == e.steps && saved_ != at_) all_[at_] = std::move(e);
        else push(std::move(e));
    }
    [[nodiscard]] bool canUndo() const noexcept { return at_ > 0; }
    [[nodiscard]] bool canRedo() const noexcept { return at_ + 1 < all_.size(); }
    void undo() noexcept { if (canUndo()) --at_; }
    void redo() noexcept { if (canRedo()) ++at_; }
    void startOver() { if (!now().none()) push({}); }
    // Those brought back: undone, the picture is as its file has it.
    void bringBack(Edits e) { clear(); if (!e.none()) push(std::move(e)); }
    void clear() { all_ = {Edits{}}; at_ = saved_ = 0; }
    // Changes there are that no file has.
    [[nodiscard]] bool unsaved() const noexcept { return saved_ >= all_.size() ? !now().none() : now() != all_[saved_]; }
    void saved() noexcept { saved_ = at_; }

private:
    void push(Edits e) {
        all_.resize(at_ + 1);
        if (saved_ > at_) saved_ = static_cast<size_t>(-1);   // (what was saved can't be gone back to)
        all_.push_back(std::move(e));
        ++at_;
    }
    std::vector<Edits> all_{Edits{}};
    size_t at_ = 0, saved_ = 0;
};

}  // namespace picture
