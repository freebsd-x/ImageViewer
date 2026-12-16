#pragma once
// The picture on the screen: as large as fits, scaled and moved; with a frame to crop it
// by. And the strip of small ones.

#include "edit.h"

#include "xkit/element.h"
#include "xkit/render_node.h"
#include "xkit/widget.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace picture {

class View : public fbx::xkit::Widget {
public:
    [[nodiscard]] std::shared_ptr<fbx::xkit::Element> createElement() noexcept override;
    ~View() override;

    // `whole`: how large it is in its file. A new one is shown fitted; the same one,
    // changed, stays where it was.
    void set(std::shared_ptr<const Image> image, Size whole, bool fresh);
    void clear() { set(nullptr, {}, true); }
    [[nodiscard]] const std::shared_ptr<const Image>& image() const noexcept { return image_; }

    void fit();                                               // all of it, no larger than it is
    void actual();                                            // a pixel for a pixel
    void zoom(float by, float x = -1, float y = -1);          // what's at x, y of the view stays
    [[nodiscard]] int percent() const;
    [[nodiscard]] bool fitted() const noexcept { return fitted_; }

    // The frame: in parts of the whole, 0 to 1. `ratio` across : down; 0: any.
    struct Frame { double x = 0, y = 0, w = 1, h = 1; };
    void crop(bool on);
    void setRatio(double ratio);
    [[nodiscard]] bool cropping() const noexcept { return cropping_; }
    [[nodiscard]] const Frame& frame() const noexcept { return frame_; }

    // Marks drawn over it with the pointer, like `like` (its kind, colour and width); none:
    // the pointer moves the picture again. on_mark gets each when it's done.
    void mark(std::optional<Step> like);
    [[nodiscard]] bool marking() const noexcept { return like_.has_value(); }
    std::function<void(const Step&)> on_mark;

    std::function<void()> on_zoom, on_frame, on_twice;
    std::function<void(int by)> on_swipe;                     // the next, or the one before
    float clear_bottom = 0;

private:
    friend class RenderPicture;
    friend class ViewElement;
    struct Place { float x, y, w, h; };
    [[nodiscard]] Place place() const;
    void keepInside();
    [[nodiscard]] float fitScale() const;

    std::shared_ptr<const Image> image_;
    Size whole_;
    uint32_t id_ = 0;
    float scale_ = 1;                                         // the window's pixels to the file's
    bool fitted_ = true;
    float pan_x_ = 0, pan_y_ = 0, view_w_ = 0, view_h_ = 0;
    bool cropping_ = false;
    Frame frame_;
    double ratio_ = 0;
    std::optional<Step> like_, drawn_;                        // drawn_: the one being made
};

class Strip : public fbx::xkit::Widget {
public:
    struct Small { std::string name; std::shared_ptr<const Image> image; uint32_t id = 0; };
    [[nodiscard]] std::shared_ptr<fbx::xkit::Element> createElement() noexcept override;
    ~Strip() override { set({}); }

    void set(std::vector<std::string> names);
    void setImage(const std::string& name, Image image);
    void setCurrent(size_t at) { at_ = at; aside_ = 0; }
    [[nodiscard]] size_t count() const noexcept { return all_.size(); }
    std::function<void(size_t)> on_pressed;
    static constexpr float kHeight = 84, kCell = 92;

private:
    friend class RenderStrip;
    friend class StripElement;
    [[nodiscard]] float first(float w) const;                 // where the first one's left side is

    std::vector<Small> all_;
    size_t at_ = 0;
    float aside_ = 0;
};

}  // namespace picture
