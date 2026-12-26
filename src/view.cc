#include "view.h"

#include "xkit/application.h"
#include "xkit/theme.h"
#include "xkit/translator.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace picture {

using namespace fbx::xkit;
using namespace fbx::shared;

namespace {
void rect(fbx::xrender::DisplayList& dl, float x, float y, float w, float h, Color c, float radius = 0) {
    if (w <= 0 || h <= 0) return;
    RectData r{};
    r.x_ = x; r.y_ = y; r.width_ = w; r.height_ = h;
    r.r_ = c.r; r.g_ = c.g; r.b_ = c.b; r.a_ = c.a;
    r.border_radius_ = radius;
    dl.addCommand(CommandType::DrawRect, {reinterpret_cast<const uint8_t*>(&r), sizeof(r)});
}
void image(fbx::xrender::DisplayList& dl, const Image& i, uint32_t id, float x, float y, float w, float h, float u0 = 0, float v0 = 0, float u1 = 1, float v1 = 1) {
    ImageData d;
    std::memset(&d, 0, sizeof(d));
    d.x_ = x; d.y_ = y; d.width_ = w; d.height_ = h;
    d.texture_id_ = id;
    d.pixel_ptr_ = i.rgba.data();
    d.pixel_width_ = i.w;
    d.pixel_height_ = i.h;
    d.uv_x0_ = u0; d.uv_y0_ = v0; d.uv_x1_ = u1; d.uv_y1_ = v1;
    d.opacity_ = 1;
    dl.addCommand(CommandType::DrawImage, {reinterpret_cast<const uint8_t*>(&d), sizeof(d)});
}
}  // namespace

// ── The picture ─────────────────────────────────────────────────────────────────

View::~View() { if (id_) retireImageId(id_); }

void View::set(std::shared_ptr<const Image> i, Size whole, bool fresh) {
    if (id_) retireImageId(id_);
    image_ = std::move(i);
    id_ = image_ ? nextImageId() : 0;
    const bool same_shape = whole == whole_;
    whole_ = whole;
    if (fresh || (!same_shape && fitted_)) fit();
    keepInside();
}

float View::fitScale() const {
    if (!whole_.w || !whole_.h || view_w_ <= 0) return 1;
    const float room_w = view_w_ - (cropping_ ? 48 : 0), room_h = view_h_ - clear_bottom - (cropping_ ? 48 : 0);
    return std::max(0.001f, std::min({room_w / static_cast<float>(whole_.w), room_h / static_cast<float>(whole_.h), 1.0f}));
}

void View::fit() { fitted_ = true; pan_x_ = pan_y_ = 0; scale_ = fitScale(); }
void View::actual() { zoom(1 / displayScale() / scale_); }

void View::zoom(float by, float x, float y) {
    if (!image_ || cropping_) return;
    if (x < 0) { x = view_w_ / 2; y = (view_h_ - clear_bottom) / 2; }
    const float to = std::clamp(scale_ * by, std::min(0.1f, fitScale()), 32.0f), r = to / scale_;
    const float cx = x - view_w_ / 2, cy = y - (view_h_ - clear_bottom) / 2;
    pan_x_ = cx - (cx - pan_x_) * r;
    pan_y_ = cy - (cy - pan_y_) * r;
    scale_ = to;
    fitted_ = false;
    keepInside();
    if (on_zoom) on_zoom();
}

int View::percent() const { return static_cast<int>(std::lround(scale_ * displayScale() * 100)); }

View::Place View::place() const {
    const float w = static_cast<float>(whole_.w) * scale_, h = static_cast<float>(whole_.h) * scale_;
    return {(view_w_ - w) / 2 + pan_x_, (view_h_ - clear_bottom - h) / 2 + pan_y_, w, h};
}

// No further than its edges.
void View::keepInside() {
    const float mx = std::max(0.0f, (static_cast<float>(whole_.w) * scale_ - view_w_) / 2), my = std::max(0.0f, (static_cast<float>(whole_.h) * scale_ - view_h_ + clear_bottom) / 2);
    pan_x_ = std::clamp(pan_x_, -mx, mx);
    pan_y_ = std::clamp(pan_y_, -my, my);
}

void View::mark(std::optional<Step> like) {
    like_ = std::move(like);
    drawn_.reset();
    XApplication::requestFrame();
}

void View::crop(bool on) {
    cropping_ = on;
    frame_ = {};
    fit();
    if (on) setRatio(ratio_);
    if (on_zoom) on_zoom();
}

// As large as it can be in that shape, in the middle of where it was.
void View::setRatio(double ratio) {
    ratio_ = ratio;
    if (ratio > 0 && whole_.w && whole_.h) {
        const double k = ratio * whole_.h / whole_.w;         // the same, in parts of the picture
        const double cx = frame_.x + frame_.w / 2, cy = frame_.y + frame_.h / 2;
        frame_.w = std::min(1.0, k);
        frame_.h = frame_.w / k;
        frame_.x = std::clamp(cx - frame_.w / 2, 0.0, 1 - frame_.w);
        frame_.y = std::clamp(cy - frame_.h / 2, 0.0, 1 - frame_.h);
    }
    if (on_frame) on_frame();
}

class RenderPicture : public RenderNode {
public:
    explicit RenderPicture(std::weak_ptr<View> v) : view_(std::move(v)) { setKeepColors(true); }
    [[nodiscard]] fbx::xkit::Size performLayout(const Constraints& c) noexcept override {
        const auto s = c.clamp({c.max_width_ < 50000 ? c.max_width_ : 600, c.max_height_ < 50000 ? c.max_height_ : 400});
        if (const auto v = view_.lock()) {
            v->view_w_ = s.width_;
            v->view_h_ = s.height_;
            if (v->fitted_) v->fit();
            v->keepInside();
        }
        return s;
    }
    void paintSelf(fbx::xrender::DisplayList& dl, Offset o) noexcept override {
        const auto v = view_.lock();
        if (!v || !v->image_) return;
        const auto p = v->place();
        ClipScope clip(dl, {o.x_, o.y_, size_.width_, size_.height_});
        // The part of it in the view.
        const float x0 = std::max(0.0f, p.x), y0 = std::max(0.0f, p.y), x1 = std::min(size_.width_, p.x + p.w), y1 = std::min(size_.height_, p.y + p.h);
        if (x1 <= x0 || y1 <= y0) return;
        image(dl, *v->image_, v->id_, o.x_ + x0, o.y_ + y0, x1 - x0, y1 - y0, (x0 - p.x) / p.w, (y0 - p.y) / p.h, (x1 - p.x) / p.w, (y1 - p.y) / p.h);
        if (v->drawn_) drawing(dl, *v->drawn_, o, p);
        if (!v->cropping_) return;
        // Darker outside the frame; thirds and handles on it.
        const auto& f = v->frame_;
        const float px = o.x_ + p.x, py = o.y_ + p.y;
        const float fx = px + static_cast<float>(f.x) * p.w, fy = py + static_cast<float>(f.y) * p.h, fw = static_cast<float>(f.w) * p.w, fh = static_cast<float>(f.h) * p.h;
        const Color dark = fbx::xkit::media::scrim, line = fbx::xkit::withAlpha(fbx::xkit::media::onMedia, 0.45f), bright = fbx::xkit::media::onMedia;
        rect(dl, px, py, p.w, fy - py, dark);
        rect(dl, px, fy + fh, p.w, py + p.h - fy - fh, dark);
        rect(dl, px, fy, fx - px, fh, dark);
        rect(dl, fx + fw, fy, px + p.w - fx - fw, fh, dark);
        for (int i = 1; i < 3; ++i) {
            rect(dl, fx + fw * static_cast<float>(i) / 3, fy, 1, fh, line);
            rect(dl, fx, fy + fh * static_cast<float>(i) / 3, fw, 1, line);
        }
        rect(dl, fx - 1, fy - 1, fw + 2, 2, bright);
        rect(dl, fx - 1, fy + fh - 1, fw + 2, 2, bright);
        rect(dl, fx - 1, fy - 1, 2, fh + 2, bright);
        rect(dl, fx + fw - 1, fy - 1, 2, fh + 2, bright);
        for (const float cx : {fx, fx + fw})
            for (const float cy : {fy, fy + fh}) rect(dl, cx - 6, cy - 6, 12, 12, bright, 3);
    }

private:
    // The one being made, quickly: the picture has it once it's done.
    static void drawing(fbx::xrender::DisplayList& dl, const Step& s, Offset o, const View::Place& p) {
        const float px = o.x_ + p.x, py = o.y_ + p.y;
        if (s.kind == Step::Kind::Blur) {
            const float x = px + static_cast<float>(s.x) * p.w, y = py + static_cast<float>(s.y) * p.h;
            return rect(dl, x, y, static_cast<float>(s.w) * p.w, static_cast<float>(s.h) * p.h, {0.75f, 0.78f, 0.85f, 0.7f}, 2);
        }
        const float t = std::max(1.4f, static_cast<float>(s.thick) * std::max(p.w, p.h));
        const Color c{static_cast<float>(s.colour >> 16 & 255) / 255, static_cast<float>(s.colour >> 8 & 255) / 255, static_cast<float>(s.colour & 255) / 255, 1};
        for (const auto& line : linesOf(s, p.w, p.h))
            for (size_t i = 0; i < line.size(); ++i) {
                const auto& a = line[i];
                const auto& b = line[i + 1 < line.size() ? i + 1 : i];
                const double len = std::hypot(b.x - a.x, b.y - a.y);
                const int n = std::min(1500, static_cast<int>(len / std::max(1.0f, t * 0.2f)));
                for (int k = 0; k <= n; ++k) {
                    const double f = n ? static_cast<double>(k) / n : 0;
                    rect(dl, px + static_cast<float>(a.x + (b.x - a.x) * f) - t / 2, py + static_cast<float>(a.y + (b.y - a.y) * f) - t / 2, t, t, c, t / 2);
                }
            }
    }
    std::weak_ptr<View> view_;
};

class ViewElement : public Element {
public:
    explicit ViewElement(std::shared_ptr<View> v) {
        renderNode_ = std::make_shared<RenderPicture>(v);
        renderNode_->setAccessibilityRole("Image");
        renderNode_->setAccessibilityLabel(fbx::xkit::tr("Picture"));
        widget_ = std::move(v);
    }
    void mount(std::shared_ptr<Element> parent) noexcept override { parent_ = parent; renderNode_->setOwnerElement(shared_from_this()); }
    void update(std::shared_ptr<Widget>) noexcept override {}
    void unmount() noexcept override { parent_.reset(); }
    void syncState() noexcept override { Element::syncState(); renderNode_->setFlexGrow(widget_->flexGrow()); }

    [[nodiscard]] bool handleEvent(const InputMessage& e) noexcept override {
        View& v = *std::static_pointer_cast<View>(widget_);
        const Offset at = renderNode_->getAbsoluteOffset();
        const float x = static_cast<float>(e.value_a_) - at.x_, y = static_cast<float>(e.value_b_) - at.y_;
        const bool inside = x >= 0 && y >= 0 && x < renderNode_->getSize().width_ && y < renderNode_->getSize().height_;
        switch (e.type_) {
        case InputEventType::MouseWheel: {
            if (e.value_b_ == 0) return false;
            float cx = 0, cy = 0;
            XApplication::cursorPosition(cx, cy);
            v.zoom(std::exp(std::clamp(-static_cast<float>(e.value_b_), -15.0f, 15.0f) * 0.03f), cx - at.x_, cy - at.y_);
            XApplication::requestFrame();
            return true;
        }
        case InputEventType::MouseButton:
            if (e.char_value_ == 0) return std::exchange(held_, 0) != 0 && up(v, x, false);
            if (!inside || !v.image_ || (e.modifiers_ >> 16 != 0 && e.modifiers_ >> 16 != 272)) return false;
            down(v, x, y);
            XApplication::capturePointer(shared_from_this());
            return true;
        case InputEventType::MouseMove:
            if (!held_) { renderNode_->setCursor(cursor(v, x, y)); return false; }
            move(v, x, y);
            return true;
        case InputEventType::TouchDown:
            if (e.modifiers_ != 0 || !v.image_) break;
            down(v, x, y);
            return true;
        case InputEventType::TouchMove:
            if (e.modifiers_ != 0 || !held_) break;
            move(v, x, y);
            return true;
        case InputEventType::TouchUp:
            if (e.modifiers_ != 0 || !held_) break;
            held_ = 0;
            return up(v, last_x_, true);
        case InputEventType::GesturePinchBegin:
        case InputEventType::GesturePinchEnd: pinched_ = 1; return true;
        case InputEventType::GesturePinchUpdate: {
            const float s = static_cast<float>(e.modifiers_) / 1000.0f;
            if (s <= 0) return true;
            v.pan_x_ += static_cast<float>(e.value_a_) / 100.0f;
            v.pan_y_ += static_cast<float>(e.value_b_) / 100.0f;
            v.zoom(s / std::exchange(pinched_, s));
            return true;
        }
        default: break;
        }
        return false;
    }

private:
    enum : int { kPan = 1, kLeft = 2, kRight = 4, kTop = 8, kBottom = 16, kWhole = 32, kMark = 64 };

    [[nodiscard]] static Step::Point spot(const View& v, float x, float y) {
        const auto p = v.place();
        return {std::clamp(static_cast<double>((x - p.x) / p.w), 0.0, 1.0), std::clamp(static_cast<double>((y - p.y) / p.h), 0.0, 1.0)};
    }

    // What of the frame is there: its sides, its corners, or all of it.
    [[nodiscard]] static int partAt(const View& v, float x, float y) {
        const auto p = v.place();
        const float l = p.x + static_cast<float>(v.frame_.x) * p.w, t = p.y + static_cast<float>(v.frame_.y) * p.h;
        const float r = l + static_cast<float>(v.frame_.w) * p.w, b = t + static_cast<float>(v.frame_.h) * p.h;
        constexpr float kNear = 14;
        if (x < l - kNear || x > r + kNear || y < t - kNear || y > b + kNear) return 0;
        int part = 0;
        if (std::abs(x - l) < kNear) part |= kLeft; else if (std::abs(x - r) < kNear) part |= kRight;
        if (std::abs(y - t) < kNear) part |= kTop; else if (std::abs(y - b) < kNear) part |= kBottom;
        return part ? part : kWhole;
    }
    [[nodiscard]] static CursorShape cursor(const View& v, float x, float y) {
        if (!v.image_) return CursorShape::Default;
        if (v.like_) return CursorShape::Crosshair;
        if (!v.cropping_) return CursorShape::Grab;
        const int p = partAt(v, x, y);
        return p == 0 ? CursorShape::Default : p == kWhole ? CursorShape::Grab : CursorShape::Crosshair;
    }

    void down(View& v, float x, float y) {
        press_x_ = last_x_ = x;
        press_y_ = last_y_ = y;
        moved_ = false;
        if (v.like_ && !v.cropping_) {
            held_ = kMark;
            v.drawn_ = v.like_;
            v.drawn_->points = {spot(v, x, y)};
            if (v.like_->kind == Step::Kind::Text) v.drawn_->x = v.drawn_->points[0].x, v.drawn_->y = v.drawn_->points[0].y;
            if (v.like_->kind != Step::Kind::Pen) v.drawn_->points.push_back(v.drawn_->points[0]);
            if (v.like_->kind == Step::Kind::Blur) v.drawn_->w = v.drawn_->h = 0;
            return;
        }
        held_ = v.cropping_ ? partAt(v, x, y) : kPan;
        from_ = v.frame_;
        if (!held_) held_ = kPan;
    }

    [[nodiscard]] bool up(View& v, float x, bool finger) {
        using Clock = std::chrono::steady_clock;
        if (v.drawn_) {
            const Step s = *std::exchange(v.drawn_, std::nullopt);
            XApplication::requestFrame();
            // (A press is a dot of the pen, or where words go; the others need a drag.)
            if (v.on_mark && (moved_ || s.kind == Step::Kind::Pen || s.kind == Step::Kind::Text)) v.on_mark(s);
            return true;
        }
        if (v.cropping_) return true;
        if (moved_) {
            if (finger && v.fitted_ && std::abs(x - press_x_) > 80 && v.on_swipe) v.on_swipe(x < press_x_ ? 1 : -1);
            return true;
        }
        const auto now = Clock::now();
        if (now - tapped_ < std::chrono::milliseconds(350)) { tapped_ = {}; if (v.on_twice) v.on_twice(); }
        else tapped_ = now;
        return true;
    }

    void move(View& v, float x, float y) {
        if (!moved_ && std::hypot(x - press_x_, y - press_y_) < 4) return;
        moved_ = true;
        const float dx = x - last_x_, dy = y - last_y_;
        last_x_ = x;
        last_y_ = y;
        XApplication::requestFrame();
        if (held_ == kMark) {
            if (!v.drawn_) return;
            Step& s = *v.drawn_;
            const auto q = spot(v, x, y);
            if (s.kind == Step::Kind::Pen) s.points.push_back(q);
            else if (s.kind == Step::Kind::Blur) {
                const auto a = s.points[0];
                s.x = std::min(a.x, q.x); s.y = std::min(a.y, q.y); s.w = std::abs(a.x - q.x); s.h = std::abs(a.y - q.y);
            } else if (s.kind == Step::Kind::Text) s.x = q.x, s.y = q.y;
            else s.points[1] = q;
            return;
        }
        if (held_ == kPan) {
            if (v.cropping_) return;
            v.pan_x_ += dx;
            v.pan_y_ += dy;
            v.keepInside();
            return;
        }
        const auto p = v.place();
        const double mx = (x - press_x_) / p.w, my = (y - press_y_) / p.h;
        View::Frame f = from_;
        if (held_ == kWhole) {
            f.x = std::clamp(f.x + mx, 0.0, 1 - f.w);
            f.y = std::clamp(f.y + my, 0.0, 1 - f.h);
        } else {
            const double least_w = std::min(1.0, 16.0 / p.w), least_h = std::min(1.0, 16.0 / p.h);
            double l = f.x, t = f.y, r = f.x + f.w, b = f.y + f.h;
            if (held_ & kLeft) l = std::clamp(l + mx, 0.0, r - least_w);
            if (held_ & kRight) r = std::clamp(r + mx, l + least_w, 1.0);
            if (held_ & kTop) t = std::clamp(t + my, 0.0, b - least_h);
            if (held_ & kBottom) b = std::clamp(b + my, t + least_h, 1.0);
            if (v.ratio_ > 0) {
                // The shape is kept: the side across from the one held stays, and it goes no
                // further than the picture does.
                const double k = v.ratio_ * v.whole_.h / v.whole_.w;
                const bool across = held_ & (kLeft | kRight);
                double w = across ? r - l : (b - t) * k;
                const double most_w = held_ & kLeft ? r : held_ & kRight ? 1 - l : 1.0, most_h = held_ & kTop ? b : held_ & kBottom ? 1 - t : 1.0;
                w = std::min({w, most_w, most_h * k});
                const double h = w / k;
                if (held_ & kLeft) l = r - w; else if (!(held_ & kRight)) l = std::clamp(from_.x + (from_.w - w) / 2, 0.0, 1 - w);
                if (held_ & kTop) t = b - h; else if (!(held_ & kBottom)) t = std::clamp(from_.y + (from_.h - h) / 2, 0.0, 1 - h);
                r = l + w;
                b = t + h;
            }
            f = {l, t, r - l, b - t};
        }
        v.frame_ = f;
        if (v.on_frame) v.on_frame();
    }

    int held_ = 0;
    bool moved_ = false;
    float press_x_ = 0, press_y_ = 0, last_x_ = 0, last_y_ = 0, pinched_ = 1;
    View::Frame from_;
    std::chrono::steady_clock::time_point tapped_{};
};

std::shared_ptr<Element> View::createElement() noexcept { return std::make_shared<ViewElement>(std::static_pointer_cast<View>(shared_from_this())); }

// ── The strip ───────────────────────────────────────────────────────────────────

void Strip::set(std::vector<std::string> names) {
    for (auto& s : all_) if (s.id) retireImageId(s.id);
    all_.clear();
    for (auto& n : names) all_.push_back({std::move(n), nullptr, 0});
    at_ = 0;
    aside_ = 0;
}

void Strip::setImage(const std::string& name, Image i) {
    for (auto& s : all_) {
        if (s.name != name) continue;
        if (s.id) retireImageId(s.id);
        s.image = i.empty() ? nullptr : std::make_shared<const Image>(std::move(i));
        s.id = s.image ? nextImageId() : 0;
        return;
    }
}

float Strip::first(float w) const {
    const float all = static_cast<float>(all_.size()) * kCell;
    if (all <= w) return (w - all) / 2;
    return std::clamp(w / 2 - (static_cast<float>(at_) + 0.5f) * kCell + aside_, w - all, 0.0f);
}

class RenderStrip : public RenderNode {
public:
    explicit RenderStrip(std::weak_ptr<Strip> s) : strip_(std::move(s)) { setKeepColors(true); }
    [[nodiscard]] fbx::xkit::Size performLayout(const Constraints& c) noexcept override { return c.clamp({c.max_width_ < 50000 ? c.max_width_ : 600, Strip::kHeight}); }
    void paintSelf(fbx::xrender::DisplayList& dl, Offset o) noexcept override {
        const auto s = strip_.lock();
        if (!s) return;
        const Color accent = ThemeManager::getInstance().getCurrentTheme().accent;
        ClipScope clip(dl, {o.x_, o.y_, size_.width_, size_.height_});
        rect(dl, o.x_, o.y_, size_.width_, size_.height_, fbx::xkit::withAlpha(fbx::xkit::media::bar, 0.95f));
        float x = o.x_ + s->first(size_.width_);
        for (size_t i = 0; i < s->all_.size(); ++i, x += Strip::kCell) {
            if (x + Strip::kCell < o.x_ || x > o.x_ + size_.width_) continue;
            const float bx = x + 4, by = o.y_ + 6, bw = Strip::kCell - 8, bh = size_.height_ - 12;
            if (i == s->at_) rect(dl, bx - 3, by - 3, bw + 6, bh + 6, accent, 5);
            rect(dl, bx, by, bw, bh, {0.18f, 0.18f, 0.20f, 1}, 2);
            const auto& k = s->all_[i];
            if (!k.image) continue;
            const float f = std::min({bw / static_cast<float>(k.image->w), bh / static_cast<float>(k.image->h)});
            const float w = static_cast<float>(k.image->w) * f, h = static_cast<float>(k.image->h) * f;
            image(dl, *k.image, k.id, bx + (bw - w) / 2, by + (bh - h) / 2, w, h);
        }
    }

private:
    std::weak_ptr<Strip> strip_;
};

class StripElement : public Element {
public:
    explicit StripElement(std::shared_ptr<Strip> s) {
        renderNode_ = std::make_shared<RenderStrip>(s);
        renderNode_->setAccessibilityRole("List");
        renderNode_->setAccessibilityLabel(fbx::xkit::tr("Pictures in this folder"));
        renderNode_->setCursor(CursorShape::Pointer);
        widget_ = std::move(s);
    }
    void mount(std::shared_ptr<Element> parent) noexcept override { parent_ = parent; renderNode_->setOwnerElement(shared_from_this()); }
    void update(std::shared_ptr<Widget>) noexcept override {}
    void unmount() noexcept override { parent_.reset(); }
    void syncState() noexcept override { Element::syncState(); renderNode_->setStackAnchor(widget_->stackAnchor()); renderNode_->setFixedSize(widget_->fixedWidth(), widget_->fixedHeight()); }
    [[nodiscard]] bool handleEvent(const InputMessage& e) noexcept override {
        Strip& s = *std::static_pointer_cast<Strip>(widget_);
        const Offset at = renderNode_->getAbsoluteOffset();
        const float x = static_cast<float>(e.value_a_) - at.x_, y = static_cast<float>(e.value_b_) - at.y_, w = renderNode_->getSize().width_;
        const bool inside = x >= 0 && y >= 0 && x < w && y < renderNode_->getSize().height_;
        const auto aside = [&](float by) {
            const float before = s.first(w);
            s.aside_ += by;
            const float now = s.first(w);
            if (now == before) s.aside_ -= by;                // (at its end: it doesn't pile up)
            XApplication::requestFrame();
        };
        switch (e.type_) {
        case InputEventType::MouseWheel: aside(static_cast<float>(-e.value_b_ - e.value_a_) * 24); return true;
        case InputEventType::MouseButton:
            if (e.char_value_ == 0) return std::exchange(held_, false) && up(s, x, w);
            if (!inside) return false;
            press_ = last_ = x;
            held_ = true;
            XApplication::capturePointer(shared_from_this());
            return true;
        case InputEventType::TouchDown:
            if (e.modifiers_ != 0) return false;
            press_ = last_ = x;
            held_ = true;
            return true;
        case InputEventType::MouseMove:
        case InputEventType::TouchMove:
            if (!held_) return false;
            if (std::abs(x - press_) > 5 || last_ != press_) { aside(x - last_); last_ = x; }
            return true;
        case InputEventType::TouchUp: return std::exchange(held_, false) && up(s, last_, w);
        default: return false;
        }
    }

private:
    [[nodiscard]] bool up(Strip& s, float x, float w) {
        if (last_ != press_) return true;
        const float i = (x - s.first(w)) / Strip::kCell;
        if (i >= 0 && i < static_cast<float>(s.all_.size()) && s.on_pressed) s.on_pressed(static_cast<size_t>(i));
        return true;
    }
    bool held_ = false;
    float press_ = 0, last_ = 0;
};

std::shared_ptr<Element> Strip::createElement() noexcept { return std::make_shared<StripElement>(std::static_pointer_cast<Strip>(shared_from_this())); }

}  // namespace picture
