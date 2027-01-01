// ImageViewer.xapp — pictures.
//
// Opens what the user picks, drops on it or opens from Files, and the others of its folder
// once the user has chosen the folder their pictures are in. Moving ones move. Turned,
// cropped, resized and lightened, with a way back; saved as a new file, or in the place of
// the old one after asking. Reading and writing are on a thread of their own (loader.h).

#include "details.h"
#include "edit.h"
#include "kept_edits.h"
#include "loader.h"
#include "save.h"
#include "view.h"
#include "words.h"
#include "shared/icons.h"

#include "shared/protocol.h"
#include "xrender/font_manager.h"
#include "xkit/app_settings.h"
#include "xkit/application.h"
#include "xkit/translator.h"
#include "xkit/clipboard.h"
#include "xkit/dialog.h"
#include "xkit/file_dialog.h"
#include "xkit/folder_walk.h"
#include "xkit/kept_aside.h"
#include "xkit/media_file.h"
#include "xkit/media_folder.h"
#include "xkit/natural_order.h"
#include "xkit/overlay.h"
#include "xkit/print.h"
#include "xkit/widget.h"
#include "xkit/xbus_client.h"
#include "xkit/open_files.h"
#include "xrender/svg_engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <format>
#include <memory>
#include <string>
#include <sys/capsicum.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace fbx::xkit;
using namespace fbx::shared;
using Clock = std::chrono::steady_clock;
using fbx::xserver::UniqueFd;
using Kind = picture::Step::Kind;

namespace {

constexpr float kBarH = 44, kPanelW = 264;
constexpr ThemeRole kBar = ThemeRole::Surface, kPanel = ThemeRole::Surface, kDim = ThemeRole::TextSecondary, kBright = ThemeRole::Text;
// Where the picture is stays dark in either theme, as photos are best seen; so do the words on it.
constexpr Color kOnPicture = fbx::xkit::media::onMediaDim, kWrongOnPicture{0.95f, 0.60f, 0.55f, 1.0f};

struct Tool { Kind kind; const char* name; const char* how; };
constexpr Tool kTools[] = {{Kind::Arrow, "Arrow", "Drag to where it points."}, {Kind::Box, "Box", "Drag from corner to corner."}, {Kind::Pen, "Pen", "Draw."},
                           {Kind::Text, "Text", "Press where the words go."}, {Kind::Blur, "Blur", "Drag over what's not to be seen."}};
constexpr uint32_t kInks[] = {0xE5322D, 0xF59E0B, 0xFACC15, 0x22A559, 0x2F6FED, 0x111111, 0xFFFFFF};
constexpr const char* kInkNames[] = {"Red", "Orange", "Yellow", "Green", "Blue", "Black", "White"};
constexpr double kWidths[] = {0.0016, 0.0032, 0.0064}, kLetters[] = {0.014, 0.024, 0.042};   // of the longer side

std::string nameOf(const std::string& path) { return path.substr(path.rfind('/') + 1); }
std::string folderOf(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string{} : path.substr(0, slash);
}
std::string lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return s;
}
std::string uriToPath(std::string p) {
    if (p.starts_with("file://")) p = p.substr(7);
    while (!p.empty() && (p.back() == '\n' || p.back() == '\r' || p.back() == ' ')) p.pop_back();
    return p;
}
bool isPicture(std::string_view name) {
    const std::string n = lower(std::string(name));
    for (const char* end : {".jpg", ".jpeg", ".jpe", ".png", ".gif", ".webp", ".bmp", ".tiff", ".tif", ".avif", ".svg"})
        if (n.ends_with(end)) return true;
    return false;
}
std::string sizeText(size_t bytes) {
    const auto n = static_cast<double>(bytes);
    return n < 1024 ? std::format("{} B", bytes) : n < 1024 * 1024 ? std::format("{:.0f} KB", n / 1024) : std::format("{:.1f} MB", n / (1024 * 1024));
}

class App {
public:
    std::shared_ptr<Widget> build();
    void start(XBusClient& bus, const std::string& first, bool to_mark);

private:
    // Opening
    void openPicked(const std::string& dir);
    void openFd(UniqueFd fd, const std::string& path);
    void openHere(size_t which);                    // of the folder's
    void load(picture::Loader::Fd fd, const std::string& path);
    void loaded(picture::Loaded l);
    void step(int by);
    void slideshow(bool on);
    // Asks first, if there are changes that would be lost.
    void leave(std::function<void()> then);

    // The folder
    void haveFolder(MediaFolder::Got got, bool asked);
    void lookAround();
    void listFolder(picture::Loader::Fd dir, const std::string& folder);

    // Changing
    void add(picture::Step s);
    void look(int which, float to);
    void show(bool fresh);                          // the picture with its edits
    void crop(bool on);
    void applyCrop();
    void askSize();
    void tool(int which);                           // of kTools; -1: none
    void marked(const picture::Step& s);
    void askWords(picture::Step s);
    void copy();
    void paste();
    void undo() { if (view_->cropping()) return; edits_.undo(); show(false); }
    void redo() { if (view_->cropping()) return; edits_.redo(); show(false); }
    void saveCopy(std::function<void()> then = nullptr);
    void replace();
    void write(UniqueFd fd, const std::string& path, picture::Format as, bool same_file, std::function<void()> then);

    void print();
    void panel(int which);                          // 0 none, 1 what it is, 2 changing it, 3 marking it
    void fillPanel();
    void tell();
    void fillTitle();
    bool key(const InputMessage& m);
    void frame();
    void note(const std::string& text) { note_->setText(fbx::xkit::tr(text)); note_until_ = Clock::now() + std::chrono::seconds(4); XApplication::requestFrame(); XApplication::wakeIn(4100); }

    XBusClient* bus_ = nullptr;
    picture::Loader loader_{[](std::function<void()> f) { XApplication::post(std::move(f)); }};

    // What's open
    OpenFilesNow open_now_;
    std::string path_, error_;
    picture::Loader::Fd fd_;                        // the user's own, when they picked it: may be written to
    std::vector<std::shared_ptr<const picture::Image>> frames_;
    std::vector<int> times_;
    size_t frame_ = 0;
    Clock::time_point next_frame_{};
    picture::Size whole_;
    std::shared_ptr<const std::string> file_;
    bool loading_ = false, writing_ = false;

    picture::History edits_;
    // Those that aren't saved are kept aside, for the next time the picture is opened if
    // this window ends without asking.
    KeptAside aside_;
    Aside     kept_;
    void keepAside(bool all);
    void bringBack();
    [[nodiscard]] std::string whichFile() const {   // the same picture, not another of its name
        return file_ ? std::format("{} {}", file_->size(), std::hash<std::string_view>{}(*file_)) : "";
    }
    std::vector<picture::Step> made_for_;           // the steps `made_` has
    std::shared_ptr<const picture::Image> small_, made_;   // to work on: no larger than a screen
    int sliding_ = -1;
    Clock::time_point slid_{};

    // Its folder
    UniqueFd folder_;                               // the one the user chose
    std::string folder_name_;
    picture::Loader::Fd here_;
    std::string here_name_;
    std::vector<std::string> names_;
    size_t at_ = 0;

    int tool_ = -1;                                 // what a drag draws, and how
    size_t colour_ = 0;
    int width_ = 1;
    int panel_shown_ = 0;
    bool strip_on_ = true, slides_ = false;
    Clock::time_point next_slide_{}, note_until_{}, moved_{};
    float mouse_x_ = -1, mouse_y_ = -1, titled_for_ = 0;

    std::shared_ptr<picture::View> view_;
    std::shared_ptr<picture::Strip> strip_;
    std::shared_ptr<TextWidget> title_, count_, note_, middle_;
    std::shared_ptr<ButtonWidget> percent_, prev_, next_, slides_button_, edit_, mark_, info_, full_, undo_, redo_, replace_, folder_button_;
    std::shared_ptr<SliderWidget> sliders_[4];
    std::shared_ptr<SegmentedControlWidget> ratio_;
    std::shared_ptr<FlexRow> bar_, body_, note_box_, title_box_, more_box_;
    std::shared_ptr<FlexColumn> side_, middle_box_;
    std::shared_ptr<ScrollViewWidget> side_scroll_;
};

// ── Opening ─────────────────────────────────────────────────────────────────────

void App::leave(std::function<void()> then) {
    if (!edits_.unsaved()) return then();
    Dialog::show(fbx::xkit::trf("Save the changes to {0}?", {nameOf(path_)}), "They're lost if you don't save them.", {
        {"Don't Save", [this, then] { edits_.clear(); then(); }},
        {"Cancel", nullptr},
        {"Save a Copy…", [this, then] { saveCopy(then); }, true},
    });
}

void App::openPicked(const std::string& dir) {
    if (!bus_) return;
    XFileDialog::pickToOpen(*bus_, fbx::xkit::tr("Open Picture"), dir, [this](XFileDialog::Picked p) {
        if (p.cancelled) return;
        if (!p.fd) return note(fbx::xkit::trf("Couldn't open that file: {0}", {p.error}));
        auto fd = std::make_shared<UniqueFd>(std::move(p.fd));
        leave([this, fd, path = p.path] { openFd(std::move(*fd), path); });
    });
}

void App::openFd(UniqueFd fd, const std::string& path) {
    slideshow(false);
    fd_ = std::make_shared<UniqueFd>(std::move(fd));
    load(fd_, path);
    lookAround();
}

void App::openHere(size_t which) {
    if (which >= names_.size() || !here_) return;
    const std::string path = here_name_ + "/" + names_[which];
    auto fd = std::make_shared<UniqueFd>(::openat(here_->get(), names_[which].c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (!*fd) return note(fbx::xkit::trf("Couldn't open {0}", {names_[which]}));
    fd_ = nullptr;                                  // (this one is for reading only)
    at_ = which;
    strip_->setCurrent(which);
    load(fd, path);
}

void App::load(picture::Loader::Fd fd, const std::string& path) {
    path_ = path;
    loading_ = true;
    crop(false);
    edits_.clear();
    aside_.drop(kept_);
    loader_.load(std::move(fd), nameOf(path), [this](picture::Loaded l) { loaded(std::move(l)); });
    tell();
}

void App::loaded(picture::Loaded l) {
    loading_ = false;
    error_ = l.error;
    file_ = l.file;
    whole_ = l.whole;
    frames_.clear();
    times_.clear();
    frame_ = 0;
    small_ = made_ = nullptr;
    made_for_.clear();
    if (file_ && l.frames.empty() && lower(path_).ends_with(".svg")) {
        int w = 0, h = 0;
        XApplication::windowSize(w, h);
        const auto room = [](int n) { return static_cast<uint32_t>(std::clamp(static_cast<float>(n) * displayScale(), 512.0f, 4096.0f)); };
        if (auto svg = fbx::xrender::SvgEngine::decode(*file_, room(w), room(h))) {
            whole_ = {svg->width_, svg->height_};
            frames_.push_back(std::make_shared<picture::Image>(picture::Image{std::move(svg->pixels_), svg->width_, svg->height_}));
            times_.push_back(0);
        } else error_ = "it couldn't be drawn";
    }
    for (auto& f : l.frames) {
        frames_.push_back(std::make_shared<picture::Image>(picture::Image{std::move(f.rgba), l.shown.w, l.shown.h}));
        times_.push_back(f.ms);
    }
    if (!frames_.empty()) next_frame_ = Clock::now() + std::chrono::milliseconds(times_[0]);
    else if (error_.empty()) error_ = "there's no picture in it";
    bringBack();
    show(true);
    if (panel_shown_ == 3) tool(std::max(0, tool_));
    fillPanel();
    tell();
    XApplication::setTitle(fbx::xkit::tr("Image Viewer") + " — " + nameOf(path_));
}

void App::keepAside(bool all) {
    if (!edits_.unsaved()) aside_.drop(kept_);
    else if (file_ && (all ? kept_.due : kept_.isDue())) (void)aside_.keep(kept_, {nameOf(path_), folderOf(path_), whichFile(), picture::written(edits_.now())});
    aside_.settle();
}

void App::bringBack() {
    if (!file_ || frames_.empty()) return;
    auto lost = aside_.take([this, which = whichFile()](const Unsaved& u) { return u.name == nameOf(path_) && u.place == folderOf(path_) && u.note == which; });
    for (auto& l : lost) {
        auto e = edits_.unsaved() ? std::nullopt : picture::readEdits(l.unsaved.text);
        if (!e || e->none()) { aside_.drop(l.aside); continue; }
        edits_.bringBack(std::move(*e));
        kept_ = std::move(l.aside);
        note("Changes that weren't saved the last time are back. Save them to keep them.");
    }
}

void App::step(int by) {
    if (names_.size() < 2 || at_ >= names_.size()) return;
    const size_t n = names_.size(), to = (at_ + n + static_cast<size_t>(by + static_cast<int>(n))) % n;
    leave([this, to] { openHere(to); });
}

void App::slideshow(bool on) {
    on = on && names_.size() > 1;
    // Changes are asked about once, before it goes on without them.
    if (on && edits_.unsaved()) return leave([this] { show(false); slideshow(true); });
    // The screen stays on meanwhile, as for a film.
    if (on != slides_ && bus_) bus_->Call("com.freebsdx.Idle", static_cast<uint32_t>(on ? IdleOpcode::Hold : IdleOpcode::Release), {}, nullptr);
    slides_ = on;
    next_slide_ = Clock::now() + std::chrono::seconds(4);
    slides_button_->setText(fbx::xkit::tr(on ? "Stop" : "Slideshow"));
    if (on) { panel(0); XApplication::wakeIn(4000); }
}

// ── The folder ──────────────────────────────────────────────────────────────────

void App::haveFolder(MediaFolder::Got got, bool asked) {
    if (got.cancelled) return;
    if (!got.fd) { if (asked && !got.error.empty()) note(got.error); return tell(); }
    folder_ = std::move(got.fd);
    folder_name_ = got.folder;
    if (asked && !path_.empty() && !path_.starts_with(folder_name_ + "/")) note(fbx::xkit::trf("{0} isn't in that folder", {nameOf(path_)}));
    lookAround();
}

// The others where the open one is, or, with nothing open, those of the folder itself.
void App::lookAround() {
    const std::string where = folderOf(path_);
    if (here_ && !where.empty() && where == here_name_) {
        if (const auto it = std::find(names_.begin(), names_.end(), nameOf(path_)); it != names_.end()) { at_ = static_cast<size_t>(it - names_.begin()); strip_->setCurrent(at_); }
        return tell();
    }
    here_ = nullptr;
    names_.clear();
    strip_->set({});
    if (folder_ && (path_.empty() || where == folder_name_ || where.starts_with(folder_name_ + "/"))) {
        const std::string below = path_.empty() || where == folder_name_ ? "." : where.substr(folder_name_.size() + 1);
        auto dir = std::make_shared<UniqueFd>(::openat(folder_.get(), below.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (*dir) listFolder(dir, below == "." ? folder_name_ : where);
    }
    tell();
}

void App::listFolder(picture::Loader::Fd dir, const std::string& folder) {
    const int copy = ::openat(dir->get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR* d = copy >= 0 ? ::fdopendir(copy) : nullptr;
    if (!d) { if (copy >= 0) ::close(copy); return; }
    names_.clear();
    while (const dirent* e = ::readdir(d)) {
        if (e->d_name[0] == '.' || !isPicture(e->d_name) || names_.size() >= 5000) continue;
        struct stat st{};
        if (::fstatat(dir->get(), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode)) names_.emplace_back(e->d_name);
    }
    ::closedir(d);
    std::sort(names_.begin(), names_.end(), nameBefore);
    here_ = std::move(dir);
    here_name_ = folder;
    const auto it = std::find(names_.begin(), names_.end(), nameOf(path_));
    at_ = it == names_.end() ? 0 : static_cast<size_t>(it - names_.begin());
    strip_->set(names_);
    strip_->setCurrent(at_);
    // The small ones nearest to this one first.
    std::vector<std::string> order;
    for (size_t i = 0; i < names_.size(); ++i) {
        if (at_ + i < names_.size()) order.push_back(names_[at_ + i]);
        if (i > 0 && i <= at_) order.push_back(names_[at_ - i]);
    }
    if (order.size() > 600) order.resize(600);
    loader_.small(here_, std::move(order), static_cast<uint32_t>(picture::Strip::kCell * std::max(1.0f, displayScale())), [this](const std::string& name, picture::Image i) {
        strip_->setImage(name, std::move(i));
        XApplication::requestFrame();
    });
    if (path_.empty() && !names_.empty()) openHere(0);
}

// ── Changing ────────────────────────────────────────────────────────────────────

void App::show(bool fresh) {
    XApplication::requestFrame();
    if (frames_.empty()) return view_->clear();
    if (!fresh && edits_.unsaved()) kept_.touch(), XApplication::wakeIn(1100);
    const auto& now = edits_.now();
    const picture::Size size = picture::sizeAfter(whole_, now.steps);
    if (now.none()) view_->set(frames_[frame_], whole_, fresh);
    else {
        // Worked out on a copy as large as a screen; the file gets the whole.
        if (!small_) {
            const auto& f = *frames_[frame_];
            const double k = std::min(1.0, 2048.0 / std::max(f.w, f.h));
            small_ = k < 1 ? std::make_shared<picture::Image>(picture::resized(f, static_cast<uint32_t>(std::max(1.0, f.w * k)), static_cast<uint32_t>(std::max(1.0, f.h * k)))) : frames_[frame_];
        }
        if (!made_ || made_for_ != now.steps) {
            // (Only what's new: a drawing can have many.)
            const bool more = made_ && now.steps.size() > made_for_.size() && std::equal(made_for_.begin(), made_for_.end(), now.steps.begin());
            const size_t had = more ? made_for_.size() : 0;
            made_ = now.steps.empty() ? small_ : std::make_shared<picture::Image>(picture::apply(more ? *made_ : *small_, picture::sizeAfter(whole_, {now.steps.begin(), now.steps.begin() + static_cast<std::ptrdiff_t>(had)}), {now.steps.begin() + static_cast<std::ptrdiff_t>(had), now.steps.end()}));
            made_for_ = now.steps;
        }
        auto out = std::make_shared<picture::Image>(*made_);
        picture::apply(*out, now.look);
        view_->set(out, size, fresh);
    }
    const picture::Look& l = now.look;
    const float to[] = {l.brightness, l.contrast, l.colour, l.warmth};
    for (size_t i = 0; i < 4; ++i) sliders_[i]->setValue(to[i]);
    tell();
}

void App::add(picture::Step s) {
    if (frames_.empty() || loading_ || view_->cropping()) return;
    slideshow(false);
    edits_.add(s);
    show(false);
}

void App::look(int which, float to) {
    if (frames_.empty() || loading_) return;
    slideshow(false);
    if (std::abs(to) < 0.04f) to = 0;               // (its middle is easy to find again)
    picture::Look l = edits_.now().look;
    (which == 0 ? l.brightness : which == 1 ? l.contrast : which == 2 ? l.colour : l.warmth) = to;
    const auto now = Clock::now();
    edits_.look(l, which == sliding_ && now - slid_ < std::chrono::seconds(1));
    sliding_ = which;
    slid_ = now;
    show(false);
}

void App::crop(bool on) {
    if (on == view_->cropping() || (on && (frames_.empty() || loading_))) return;
    if (on) tool(-1);
    if (on) XApplication::requestFocus(nullptr);    // (from Crop…, which goes: Enter crops, unless Tab goes to Cancel)
    view_->crop(on);
    fillPanel();
    tell();
    XApplication::requestFrame();
}

void App::applyCrop() {
    const auto f = view_->frame();
    crop(false);
    if (f.w < 0.9999 || f.h < 0.9999) add({Kind::Crop, f.x, f.y, f.w, f.h});
}

// ── Marking it ──

void App::tool(int which) {
    tool_ = which;
    if (which < 0 || frames_.empty()) view_->mark(std::nullopt);
    else {
        picture::Step s{kTools[which].kind};
        s.colour = kInks[colour_];
        s.thick = kWidths[width_];
        view_->mark(s);
    }
    if (panel_shown_ == 3) fillPanel();
    XApplication::requestFrame();
}

void App::marked(const picture::Step& s) {
    if (s.kind == Kind::Text) return askWords(s);
    if (s.kind == Kind::Blur && (s.w <= 0 || s.h <= 0)) return;
    add(s);
}

void App::askWords(picture::Step s) {
    auto id = std::make_shared<uint64_t>(0);
    auto field = std::make_shared<TextInputWidget>("");
    field->setPlaceholder(fbx::xkit::tr("Words"));
    field->setFixedSize(320, 36);
    field->setPadding(8);
    field->setBorderRadius(radius::control);
    field->setBackgroundColor(ThemeRole::Background);
    field->setAccessibilityLabel(fbx::xkit::tr("The words to put there"));
    const std::weak_ptr<TextInputWidget> in = field;
    const auto go = [this, id, in, at = s] {
        picture::Step s = at;
        const auto f = in.lock();
        const std::string say = f ? f->text() : "";
        OverlayManager::instance().dismiss(*id);
        if (say.empty() || frames_.empty()) return;
        const picture::Size now = picture::sizeAfter(whole_, edits_.now().steps);
        auto made = std::make_shared<picture::Image>(picture::words(say, std::max(8.0, kLetters[width_] * std::max(now.w, now.h)), s.colour));
        if (made->empty()) return note("Those can't be drawn");
        s.y -= static_cast<double>(made->h) / now.h / 2;          // (their middle is where it was pressed)
        s.points.clear();
        s.text = std::move(made);
        add(s);
    };
    field->setOnSubmit([go](const std::string&) { go(); });
    auto no = std::make_shared<ButtonWidget>(fbx::xkit::tr("Cancel"), [id] { OverlayManager::instance().dismiss(*id); });
    auto yes = std::make_shared<ButtonWidget>(fbx::xkit::tr("Add"), go);
    no->setPadding(9);
    yes->setPadding(9);
    auto buttons = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{std::make_shared<Spacer>(0, 0, true), no, yes});
    buttons->setGap(8);
    auto column = std::make_shared<FlexColumn>(std::vector<std::shared_ptr<Widget>>{field, buttons});
    column->setFixedSize(352, 0);
    column->setGap(12);
    column->setPadding(16);
    column->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
    column->setBackgroundColor(ThemeRole::SurfaceRaised);
    column->setRaised(true);
    column->setBorderRadius(radius::card);
    OverlaySpec o;
    o.content = column;
    o.centered = true;
    o.modal = true;
    o.escapes = true;
    *id = OverlayManager::instance().show(std::move(o));
    XApplication::post([in] { if (const auto f = in.lock()) (void)XApplication::focusWidget(f); });
}

// The picture as it is now, to paste elsewhere.
void App::copy() {
    if (!bus_ || frames_.empty() || writing_ || view_->cropping()) return;
    const auto have = [this](const std::string& png, const std::string& error) {
        if (png.empty()) return note(fbx::xkit::trf("Couldn't copy it: {0}", {fbx::xkit::tr(error)}));
        Clipboard::setPicture(*bus_, png);
        note("Copied");
    };
    if (file_ && !lower(path_).ends_with(".svg") && frames_.size() == 1)
        return loader_.save(file_, nameOf(path_), edits_.now(), picture::Format::Png, have);
    picture::Image i = picture::apply(*frames_[frame_], whole_, edits_.now().steps);
    picture::apply(i, edits_.now().look);
    std::string error;
    const std::string png = picture::encoded(i, picture::Format::Png, error);
    have(png, error);
}

void App::paste() {
    if (!bus_) return;
    Clipboard::getPicture(*bus_, [this](UniqueFd png) {
        if (!png) return note("There's no picture to paste");
        auto fd = std::make_shared<UniqueFd>(std::move(png));
        leave([this, fd] {
            slideshow(false);
            fd_ = nullptr;                          // (it's in no file yet)
            load(fd, "Pasted.png");
            lookAround();
        });
    });
}

void App::askSize() {
    if (frames_.empty() || loading_) return;
    const picture::Size now = picture::sizeAfter(whole_, edits_.now().steps);
    auto id = std::make_shared<uint64_t>(0);
    auto keep = std::make_shared<bool>(true);
    const auto field = [](uint32_t v, const char* name) {
        auto f = std::make_shared<TextInputWidget>(std::to_string(v));
        f->setFixedSize(110, 36);
        f->setPadding(8);
        f->setBorderRadius(radius::control);
        f->setBackgroundColor(ThemeRole::Background);
        f->setAccessibilityLabel(fbx::xkit::tr(name));
        return f;
    };
    auto w = field(now.w, "Width"), h = field(now.h, "Height");
    const std::weak_ptr<TextInputWidget> ww = w, wh = h;
    const auto other = [keep](const std::weak_ptr<TextInputWidget>& to, uint32_t mine, uint32_t its) {
        return [keep, to, mine, its](const std::string& s) {
            const auto t = to.lock();
            if (const double v = std::atof(s.c_str()); t && *keep && v >= 1) t->setText(std::to_string(std::max(1L, std::lround(v * its / mine))));
        };
    };
    w->setOnChanged(other(wh, now.w, now.h));
    h->setOnChanged(other(ww, now.h, now.w));
    const auto go = [this, id, ww, wh, now] {
        const auto a = ww.lock(), b = wh.lock();
        const long x = a ? std::atol(a->text().c_str()) : 0, y = b ? std::atol(b->text().c_str()) : 0;
        if (x < 1 || y < 1 || x > 20000 || y > 20000 || x * y > 200'000'000) return note("Each side from 1 to 20000 pixels");
        OverlayManager::instance().dismiss(*id);
        if (static_cast<uint32_t>(x) != now.w || static_cast<uint32_t>(y) != now.h) add({Kind::Resize, 0, 0, 1, 1, static_cast<uint32_t>(x), static_cast<uint32_t>(y)});
    };
    w->setOnSubmit([go](const std::string&) { go(); });
    h->setOnSubmit([go](const std::string&) { go(); });
    const auto text = [](const std::string& s, float size, ThemeRole c) { auto t = std::make_shared<TextWidget>(fbx::xkit::tr(s), size); t->setColor(c); return t; };
    auto sizes = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{w, text("×", textSize(TextRole::Subtitle), kDim), h, text("pixels", textSize(TextRole::Body), kDim)});
    sizes->setGap(10);
    sizes->setCrossAxisAlignment(CrossAxisAlignment::Center);
    auto keeps = std::make_shared<SwitchWidget>(true, [keep](bool on) { *keep = on; });
    keeps->setAccessibilityLabel(fbx::xkit::tr("Keep its shape"));
    auto shape = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{keeps, text("Keep its shape", textSize(TextRole::Body), kBright)});
    shape->setGap(10);
    shape->setCrossAxisAlignment(CrossAxisAlignment::Center);
    auto no = std::make_shared<ButtonWidget>(fbx::xkit::tr("Cancel"), [id] { OverlayManager::instance().dismiss(*id); });
    auto yes = std::make_shared<ButtonWidget>(fbx::xkit::tr("Resize"), go);
    no->setPadding(9);
    yes->setPadding(9);
    auto buttons = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{std::make_shared<Spacer>(0, 0, true), no, yes});
    buttons->setGap(8);
    auto column = std::make_shared<FlexColumn>(std::vector<std::shared_ptr<Widget>>{text("Resize", textSize(TextRole::Subtitle), kBright), sizes, shape, buttons});
    column->setFixedSize(380, 0);
    column->setGap(14);
    column->setPadding(18);
    column->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
    column->setBackgroundColor(ThemeRole::SurfaceRaised);
    column->setRaised(true);
    column->setBorderRadius(radius::card);
    OverlaySpec o;
    o.content = column;
    o.centered = true;
    o.modal = true;
    o.escapes = true;
    *id = OverlayManager::instance().show(std::move(o));
}

// ── Saving ──────────────────────────────────────────────────────────────────────

void App::saveCopy(std::function<void()> then) {
    if (!bus_ || !file_ || frames_.empty() || loading_ || writing_ || view_->cropping()) return;
    // The same kind of file, if one can be made; its name, and that it's another.
    const std::string name = nameOf(path_);
    const size_t dot = name.rfind('.');
    const picture::Format own = picture::formatOf(name);
    const std::string suggested = name.substr(0, dot) + " edited" + (own == picture::Format::None ? ".png" : name.substr(dot));
    std::string start = folderOf(path_).starts_with('/') ? folderOf(path_) + "//" + suggested : suggested;
    if (start.size() >= sizeof(FileChooserRequest::initial_path_)) start = suggested;
    XFileDialog::pickToSave(*bus_, fbx::xkit::tr("Save a Copy"), start, [this, own, then](XFileDialog::Picked p) {
        if (p.cancelled) return;
        if (!p.fd) return note(fbx::xkit::trf("Couldn't save there: {0}", {p.error}));
        picture::Format as = picture::formatOf(p.path);
        if (as == picture::Format::None) {
            as = own == picture::Format::None ? picture::Format::Png : own;
            note(fbx::xkit::trf("Names end in .jpg, .png or .webp: saved as {0}", {as == picture::Format::Jpeg ? "JPEG" : as == picture::Format::Png ? "PNG" : "WebP"}));
        }
        write(std::move(p.fd), p.path, as, p.path == path_, then);
    });
}

void App::replace() {
    if (!fd_ || !*fd_ || !file_ || writing_ || view_->cropping() || edits_.now().none()) return;
    const picture::Format as = picture::formatOf(path_);
    if (as == picture::Format::None) return;
    // Another program put a new file in its place, or it was deleted: `fd_` is the old one,
    // which nobody can open any more, and what's written there would be lost.
    const auto gone = [this] {
        struct stat st{};
        if (::fstat(fd_->get(), &st) != 0 || st.st_nlink != 0) return false;
        Dialog::show(fbx::xkit::trf("{0} was replaced or deleted", {nameOf(path_)}), "The picture you opened isn't there any more. Save a Copy keeps your changes.", {
            {"Cancel", nullptr},
            {"Save a Copy…", [this] { saveCopy(); }, true},
        });
        return true;
    };
    if (gone()) return;
    Dialog::show(fbx::xkit::trf("Replace {0}?", {nameOf(path_)}), "The picture as it was can't be got back. Save a Copy keeps both.", {
        {"Cancel", nullptr},
        {"Replace", [this, as, gone] {
            if (gone()) return;
            UniqueFd mine(::fcntl(fd_->get(), F_DUPFD_CLOEXEC, 0));
            if (!mine) return note("Couldn't replace it");
            write(std::move(mine), path_, as, true, nullptr);
        }, true},
    });
}

static bool putAll(int fd, const std::string& bytes) {
    for (size_t at = 0; at < bytes.size();) {
        const ssize_t n = ::pwrite(fd, bytes.data() + at, bytes.size() - at, static_cast<off_t>(at));
        if (n <= 0) { if (n < 0 && errno == EINTR) continue; return false; }
        at += static_cast<size_t>(n);
    }
    return ::ftruncate(fd, static_cast<off_t>(bytes.size())) == 0 && ::fsync(fd) == 0;
}

void App::write(UniqueFd fd, const std::string& path, picture::Format as, bool same_file, std::function<void()> then) {
    writing_ = true;
    tell();
    auto to = std::make_shared<UniqueFd>(std::move(fd));
    // (Drawn here, or one of several: there's no one picture in the file to read again.)
    if (lower(path_).ends_with(".svg") || frames_.size() > 1) {
        picture::Image i = picture::apply(*frames_[frame_], whole_, edits_.now().steps);
        picture::apply(i, edits_.now().look);
        std::string error;
        const std::string bytes = picture::encoded(i, as, error);
        writing_ = false;
        if (bytes.empty() || !putAll(to->get(), bytes)) note(fbx::xkit::trf("Couldn't save it: {0}", {error.empty() ? std::string(std::strerror(errno)) : fbx::xkit::tr(error)}));
        else { edits_.saved(); note(fbx::xkit::trf("Saved as {0}", {nameOf(path)})); if (then) then(); }
        return tell();
    }
    loader_.save(file_, nameOf(path_), edits_.now(), as, [this, to, path, same_file, then, was = file_](std::string bytes, std::string error) {
        writing_ = false;
        if (bytes.empty()) { note(fbx::xkit::trf("Couldn't save it: {0}", {fbx::xkit::tr(error)})); return tell(); }
        if (!putAll(to->get(), bytes)) {
            const std::string why = std::strerror(errno);
            // (The disk is full, say: what was in the file goes back.)
            const bool back = same_file && putAll(to->get(), *was);
            note(fbx::xkit::trf(back ? "Couldn't save it: {0}. The picture is as it was." : "Couldn't save it: {0}", {why}));
            return tell();
        }
        edits_.saved();
        note(same_file ? fbx::xkit::tr("Saved") : fbx::xkit::trf("Saved as {0}", {nameOf(path)}));
        if (then) return then();
        if (same_file && path == path_) {           // the file is another one now: from here on that's the original
            auto fresh = std::make_shared<UniqueFd>(::fcntl(to->get(), F_DUPFD_CLOEXEC, 0));
            fd_ = to;
            if (*fresh) load(fresh, path);
        }
        if (here_ && folderOf(path) == here_name_) {
            const auto dir = here_;
            const std::string folder = here_name_;
            listFolder(dir, folder);
        }
        tell();
    });
}

// ── The window's parts ──────────────────────────────────────────────────────────

void App::print() {
    if (!view_->image() || view_->cropping()) return;
    const auto shown = view_->image();              // (the next picture may be up by the time it's printed)
    Print::document(nameOf(path_), {.pages = 1}, [shown, name = nameOf(path_)](const Print::Job& job, std::string& error) {
        return picturePdf(name, shown->rgba.data(), shown->w, shown->h, job.paper, error);
    });
}

void App::panel(int which) {
    if (view_->cropping()) crop(false);
    if (which > 1) slideshow(false);                // (the one to change stays)
    panel_shown_ = which;
    tool(which == 3 ? std::max(0, tool_) : -1);
    fillPanel();
    tell();
    XApplication::requestFrame();
}

void App::fillPanel() {
    const bool full = XApplication::isFullscreen();
    const bool shown = panel_shown_ != 0 && !full;
    if (shown != (body_->children().size() == 2)) {
        body_->clearChildren();
        body_->addChild(view_);
        if (shown) body_->addChild(side_scroll_);
    }
    side_->clearChildren();
    if (!shown) return;
    const auto text = [](const std::string& s, float size, ThemeRole c) { auto t = std::make_shared<TextWidget>(fbx::xkit::tr(s), size); t->setColor(c); return t; };
    if (panel_shown_ == 1) {
        side_->addChild(text("About This Picture", textSize(TextRole::Subtitle), kBright));
        const auto line = [&](const char* what, const std::string& is) {
            if (is.empty()) return;
            auto c = std::make_shared<FlexColumn>(std::vector<std::shared_ptr<Widget>>{text(what, textSize(TextRole::Caption), kDim), text(is, textSize(TextRole::Body), kBright)});
            c->setGap(2);
            side_->addChild(c);
        };
        if (path_.empty()) return;
        const picture::Details d = file_ ? picture::detailsOf(*file_) : picture::Details{};
        line("Name", nameOf(path_));
        if (whole_.w) line("Size", fbx::xkit::trf("{0} × {1} pixels", {std::to_string(whole_.w), std::to_string(whole_.h)}));
        if (file_) line("File", sizeText(file_->size()));
        if (frames_.size() > 1) line("Pictures", fbx::xkit::trf("{0}, moving", {std::to_string(frames_.size())}));
        line("Taken", d.taken);
        line("Camera", d.model.starts_with(d.make) || d.model.empty() ? (d.model.empty() ? d.make : d.model) : d.make + " " + d.model);
        line("Exposure", d.exposure);
        line("Aperture", d.aperture);
        line("ISO", d.iso);
        line("Lens", d.length);
        return;
    }
    const auto button = [](const char* label, const char* name, std::function<void()> press) {
        auto b = std::make_shared<ButtonWidget>(fbx::xkit::tr(label), std::move(press));
        b->setPadding(9);
        if (name) b->setAccessibilityLabel(fbx::xkit::tr(name));
        return b;
    };
    const auto row = [](std::vector<std::shared_ptr<Widget>> w) { for (const auto& b : w) b->setFlexGrow(1); auto r = std::make_shared<FlexRow>(std::move(w)); r->setGap(8); return r; };
    if (view_->cropping()) {
        side_->addChild(text("Crop", textSize(TextRole::Subtitle), kBright));
        side_->addChild(text("Drag the frame's sides or corners.", textSize(TextRole::Body), kDim));
        side_->addChild(ratio_);
        side_->addChild(row({button("Cancel", nullptr, [this] { crop(false); }), button("Crop", "Crop to the frame", [this] { applyCrop(); })}));
        return;
    }
    if (panel_shown_ == 3) {
        side_->addChild(text("Mark Up", textSize(TextRole::Subtitle), kBright));
        std::vector<std::shared_ptr<Widget>> first, second;
        for (int i = 0; i < 5; ++i) {
            auto b = button(kTools[i].name, nullptr, [this, i] { tool(i); });
            if (i == tool_) b->setBackgroundColor(ThemeRole::AccentFill);
            (i < 3 ? first : second).push_back(b);
        }
        second.push_back(button("Crop…", nullptr, [this] { panel(2); crop(true); }));
        side_->addChild(row(first));
        side_->addChild(row(second));
        side_->addChild(text(tool_ < 0 ? "" : kTools[tool_].how, textSize(TextRole::Body), kDim));
        if (tool_ >= 0 && kTools[tool_].kind != Kind::Blur) {
            auto inks = std::make_shared<FlexRow>();
            inks->setGap(6);
            inks->setKeepColors(true);
            for (size_t i = 0; i < std::size(kInks); ++i) {
                const uint32_t c = kInks[i];
                auto dot = std::make_shared<ContainerWidget>(20.0f, 20.0f);
                dot->setBorderRadius(radius::pill(20.0f));
                dot->setBackgroundColor(Color{static_cast<float>(c >> 16) / 255, static_cast<float>(c >> 8 & 255) / 255, static_cast<float>(c & 255) / 255, 1});
                auto b = std::make_shared<ButtonWidget>(dot, [this, i] { colour_ = i; tool(tool_); });
                b->setFixedSize(28, 28);
                b->setPadding(4);
                b->setBorderRadius(radius::pill(28.0f));
                if (i == colour_) b->setBackgroundColor(ThemeRole::Text);   // (a ring round the one chosen)
                else b->setBackgroundColor(kTransparent);
                b->setAccessibilityLabel(i == colour_ ? fbx::xkit::trf("{0}, chosen", {fbx::xkit::tr(kInkNames[i])}) : fbx::xkit::tr(kInkNames[i]));
                inks->addChild(b);
            }
            side_->addChild(inks);
            side_->addChild(std::make_shared<SegmentedControlWidget>(kTools[tool_].kind == Kind::Text ? std::vector<std::string>{fbx::xkit::tr("Small"), fbx::xkit::tr("Medium"), fbx::xkit::tr("Large")} : std::vector<std::string>{fbx::xkit::tr("Thin"), fbx::xkit::tr("Medium"), fbx::xkit::tr("Thick")},
                                                                     width_, [this](int i) { width_ = std::clamp(i, 0, 2); tool(tool_); }, 76.0f));
        }
        side_->addChild(row({undo_, redo_}));
        side_->addChild(std::make_shared<DividerWidget>());
        side_->addChild(row({button("Copy", "Copy the picture", [this] { copy(); }), button("Save a Copy…", nullptr, [this] { saveCopy(); })}));
        side_->addChild(text("The picture itself stays as it is.", textSize(TextRole::Body), kDim));
        return;
    }
    side_->addChild(text("Edit", textSize(TextRole::Subtitle), kBright));
    side_->addChild(row({button(ICON_ROTATE_LEFT, "Turn to the left", [this] { add({Kind::TurnLeft}); }), button(ICON_ROTATE_RIGHT, "Turn to the right", [this] { add({Kind::TurnRight}); })}));
    side_->addChild(row({button((fbx::xkit::tr("Flip") + " " ICON_FLIP_ACROSS).c_str(), "Flip left and right", [this] { add({Kind::FlipAcross}); }), button((fbx::xkit::tr("Flip") + " " ICON_FLIP_OVER).c_str(), "Flip upside down", [this] { add({Kind::FlipDown}); })}));
    side_->addChild(row({button("Crop…", nullptr, [this] { crop(true); }), button("Resize…", nullptr, [this] { askSize(); })}));
    static constexpr const char* kNames[] = {"Brightness", "Contrast", "Colour", "Warmth"};
    for (size_t i = 0; i < 4; ++i) {
        auto c = std::make_shared<FlexColumn>(std::vector<std::shared_ptr<Widget>>{text(kNames[i], textSize(TextRole::Body), kDim), sliders_[i]});
        c->setGap(4);
        c->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
        side_->addChild(c);
    }
    side_->addChild(row({undo_, redo_}));
    side_->addChild(button("Start Over", nullptr, [this] { edits_.startOver(); show(false); }));
    side_->addChild(std::make_shared<DividerWidget>());
    side_->addChild(button("Save a Copy…", nullptr, [this] { saveCopy(); }));
    side_->addChild(replace_);
    if (frames_.size() > 1) side_->addChild(text("Edits are of the picture shown;\nthe copy doesn't move.", textSize(TextRole::Body), kDim));
}

// The name, with its middle left out where it would push what's after it out of the window.
void App::fillTitle() {
    int w = 0, h = 0;
    XApplication::windowSize(w, h);
    const auto whole = [this](const std::string& name) { return edits_.unsaved() ? fbx::xkit::trf("{0} — edited", {name}) : name; };
    std::string shown = path_.empty() ? fbx::xkit::tr("No picture") : whole(nameOf(path_));
    title_->setAccessibilityLabel(shown);
    // (What else is in the bar, when the name is: the buttons on both sides, and the count.)
    const float room = std::max(80.0f, static_cast<float>(w) - 860.0f * textScale());
    const auto fits = [&](const std::string& s) { return fbx::xrender::FontManager::measureText(s, textSize(TextRole::Body) * textScale()) <= room; };
    if (!path_.empty() && !fits(shown)) {
        const std::string name = nameOf(path_);
        std::vector<size_t> at;                     // where its letters start
        for (size_t i = 0; i <= name.size(); ++i) if (i == name.size() || (static_cast<unsigned char>(name[i]) & 0xC0) != 0x80) at.push_back(i);
        const size_t letters = at.size() - 1;
        for (size_t keep = letters - 1;; --keep) {
            const size_t tail = std::min<size_t>(10, keep / 2);
            shown = whole(name.substr(0, at[keep - tail]) + "…" + name.substr(at[letters - tail]));
            if (keep <= 4 || fits(shown)) break;
        }
    }
    title_->setText(shown);
}

void App::tell() {
    const bool any = !frames_.empty();
    const size_t n = names_.size();
    fillTitle();
    count_->setText(n > 0 && at_ < n && names_[at_] == nameOf(path_) ? std::format("{} / {}", at_ + 1, n) : "");
    percent_->setText(any ? std::format("{}%", view_->percent()) : "—");
    prev_->setDisabled(n < 2);
    next_->setDisabled(n < 2);
    slides_button_->setDisabled(n < 2);
    undo_->setDisabled(!edits_.canUndo());
    redo_->setDisabled(!edits_.canRedo());
    replace_->setDisabled(!fd_ || edits_.now().none() || picture::formatOf(path_) == picture::Format::None || writing_ || frames_.size() > 1);
    middle_->setText(any || loading_ ? "" : path_.empty() ? fbx::xkit::tr("Open a picture, or drop one here") : fbx::xkit::trf("Can't show {0}: {1}", {nameOf(path_), fbx::xkit::tr(error_)}));
    middle_->setColor(path_.empty() ? kOnPicture : kWrongOnPicture);
    // Nothing is known of the folder the open one is in: say how it could be.
    middle_box_->setVisibility(!any && !loading_);
    folder_button_->setText(fbx::xkit::tr(folder_ ? "Change Folder…" : "See the Folder…"));
    XApplication::requestFrame();
}

bool App::key(const InputMessage& m) {
    if (m.type_ != InputEventType::KeyPress || m.value_b_ == 0 || !OverlayManager::instance().empty() || (m.modifiers_ & (4u | 8u))) return false;
    if (Print::isShortcut(static_cast<int>(m.type_), m.value_a_, m.value_b_, static_cast<int>(m.modifiers_))) { print(); return true; }
    std::string role;
    if (const auto f = XApplication::getFocusedElement()) role = f->getSemanticTree().role;
    const bool shift = m.modifiers_ & 1u;
    const int k = m.value_a_;
    if (m.modifiers_ & 2u) {
        switch (k) {
        case 24: openPicked(""); return true;                                  // O
        case 46: copy(); return true;                                          // C, V
        case 47: paste(); return true;
        case 31: if (edits_.now().none()) return true; if (shift || replace_->isDisabled()) saveCopy(); else replace(); return true;   // S
        case 44: if (shift) redo(); else undo(); return true;                  // Z
        case 21: redo(); return true;                                          // Y
        default: return false;
        }
    }
    if (view_->cropping()) {
        if (k == 28 && role != "Button") { applyCrop(); return true; }         // Enter (on Cancel, it's Cancel's)
        if (k == 1) { crop(false); return true; }                              // Esc
        return false;
    }
    switch (k) {
    case 106: if (role == "Slider") return false; slideshow(false); step(1); return true;     // Right
    case 105: if (role == "Slider") return false; slideshow(false); step(-1); return true;    // Left
    case 109: slideshow(false); step(1); return true;                          // Page Down, Page Up
    case 104: slideshow(false); step(-1); return true;
    case 57: if (role == "Button" || role == "Switch") return false; slideshow(!slides_); return true;   // Space
    case 13: case 78: view_->zoom(1.25f); XApplication::requestFrame(); return true;
    case 12: case 74: view_->zoom(0.8f); XApplication::requestFrame(); return true;
    case 11: view_->fit(); tell(); return true;                                // 0, 1
    case 2: view_->actual(); tell(); return true;
    case 19: add({shift ? Kind::TurnLeft : Kind::TurnRight}); return true;     // R
    case 18: panel(panel_shown_ == 2 ? 0 : 2); return true;                    // E
    case 23: panel(panel_shown_ == 1 ? 0 : 1); return true;                    // I
    case 50: panel(panel_shown_ == 3 ? 0 : 3); return true;                    // M
    case 46: if (panel_shown_ != 2) panel(2); crop(true); return true;         // C
    case 33: case 87: XApplication::setFullscreen(!XApplication::isFullscreen()); return true;   // F, F11
    case 1:
        if (slides_) { slideshow(false); return true; }
        if (panel_shown_ == 3) { panel(0); return true; }
        if (XApplication::isFullscreen()) { XApplication::setFullscreen(false); return true; }
        return false;
    default: return false;
    }
}

void App::frame() {
    keepAside(false);
    const auto now = Clock::now();
    const auto wake = [&](Clock::time_point at) { XApplication::wakeIn(std::max(1.0, std::chrono::duration<double, std::milli>(at - now).count())); };
    // A moving one goes on, unless it's being changed.
    if (frames_.size() > 1 && edits_.now().none() && !view_->cropping()) {
        if (now >= next_frame_) {
            frame_ = (frame_ + 1) % frames_.size();
            small_ = made_ = nullptr;
            view_->set(frames_[frame_], whole_, false);
            next_frame_ = now + std::chrono::milliseconds(times_[frame_]);
            XApplication::requestFrame();
        }
        wake(next_frame_);
    }
    if (slides_ && !loading_) {
        if (now >= next_slide_) {
            next_slide_ = now + std::chrono::seconds(4);
            if (edits_.unsaved()) slideshow(false);     // (asked by step(): not again every four seconds)
            step(1);
        }
        if (slides_) wake(next_slide_);
    }
    note_box_->setVisibility(!note_->text().empty() && now < note_until_);

    // In full screen there's the picture; the bars come with the pointer.
    int w = 0, h = 0;
    XApplication::windowSize(w, h);
    const auto width = static_cast<float>(w), height = static_cast<float>(h);
    const bool full = XApplication::isFullscreen();
    float x = 0, y = 0;
    XApplication::cursorPosition(x, y);
    if (x != mouse_x_ || y != mouse_y_) { mouse_x_ = x; mouse_y_ = y; moved_ = now; if (full) XApplication::wakeIn(2600); }
    const bool bars = !full || (now - moved_ < std::chrono::milliseconds(2500) && !slides_);
    const bool strip = strip_on_ && strip_->count() > 1 && bars && !view_->cropping();
    bar_->setVisibility(bars);
    strip_->setVisibility(strip);
    bar_->setFixedSize(width, kBarH);
    body_->setFixedSize(width, std::max(60.0f, height - (full ? 0 : kBarH)));
    body_->setMargin(full ? 0 : kBarH, 0, 0, 0);
    view_->clear_bottom = strip && !full ? picture::Strip::kHeight : 0;
    strip_->setFixedSize(width - (body_->children().size() == 2 ? kPanelW : 0), picture::Strip::kHeight);
    side_->setFixedSize(kPanelW, 0);
    middle_box_->setFixedSize(width - (body_->children().size() == 2 ? kPanelW : 0), height);
    note_box_->setMargin(full ? 24 : kBarH + 16, body_->children().size() == 2 ? kPanelW + 20 : 24, 0, 0);
    full_->setText(fbx::xkit::tr(full ? "Leave" : "Full Screen"));
    edit_->setText(fbx::xkit::tr(panel_shown_ == 2 ? "Done" : "Edit"));
    mark_->setText(fbx::xkit::tr(panel_shown_ == 3 ? "Done" : "Mark Up"));
    if (width != titled_for_) { titled_for_ = width; fillTitle(); }
    if (const bool room = w >= 1080; room == title_box_->children().empty()) {
        if (room) { title_box_->addChild(title_); title_box_->addChild(count_); } else title_box_->clearChildren();
    }
    if (const bool room = w >= 820; room == more_box_->children().empty()) {       // (Ctrl+P and Space still do it)
        if (room) { more_box_->addChild(slides_button_); more_box_->addChild(info_); } else more_box_->clearChildren();
    }
}

std::shared_ptr<Widget> App::build() {
    const auto text = [](const std::string& s, float size, ThemeRole c) { auto t = std::make_shared<TextWidget>(fbx::xkit::tr(s), size); t->setColor(c); return t; };
    const auto button = [](const char* label, const char* name, std::function<void()> press) {
        auto b = std::make_shared<ButtonWidget>(fbx::xkit::tr(label), std::move(press));
        b->setPadding(8);
        if (name) b->setAccessibilityLabel(fbx::xkit::tr(name));   // (its symbol says nothing to a screen reader)
        return b;
    };
    view_ = std::make_shared<picture::View>();
    view_->setFlexGrow(1);
    view_->on_zoom = [this] { tell(); };
    view_->on_twice = [this] { if (view_->fitted()) view_->actual(); else view_->fit(); tell(); };
    view_->on_mark = [this](const picture::Step& s) { XApplication::post([this, s] { marked(s); }); };
    view_->on_swipe = [this](int by) { slideshow(false); step(by); };
    strip_ = std::make_shared<picture::Strip>();
    strip_->setStackAnchor(StackAnchor::BottomLeft);
    strip_->on_pressed = [this](size_t i) { slideshow(false); if (i != at_ || frames_.empty()) leave([this, i] { openHere(i); }); };

    title_ = text("No picture", textSize(TextRole::Body), kBright);
    count_ = text("", textSize(TextRole::Body), kDim);
    title_box_ = std::make_shared<FlexRow>();
    title_box_->setGap(10);
    title_box_->setCrossAxisAlignment(CrossAxisAlignment::Center);
    prev_ = button(ICON_CHEVRON_LEFT, "The picture before this one", [this] { slideshow(false); step(-1); });
    next_ = button(ICON_PLAY, "The next picture", [this] { slideshow(false); step(1); });
    percent_ = button("—", "Size. Press for all of it, or a pixel for a pixel", [this] { if (view_->fitted()) view_->actual(); else view_->fit(); tell(); });
    slides_button_ = button("Slideshow", nullptr, [this] { slideshow(!slides_); });
    info_ = button("Info", nullptr, [this] { panel(panel_shown_ == 1 ? 0 : 1); });
    edit_ = button("Edit", nullptr, [this] { panel(panel_shown_ == 2 ? 0 : 2); });
    mark_ = button("Mark Up", "Draw on the picture", [this] { panel(panel_shown_ == 3 ? 0 : 3); });
    full_ = button("Full Screen", nullptr, [] { XApplication::setFullscreen(!XApplication::isFullscreen()); });
    folder_button_ = button("See the Folder…", "Choose the folder your pictures are in, to go through it", [this] {
        if (bus_) MediaFolder::choose(*bus_, [this](MediaFolder::Got g) { haveFolder(std::move(g), true); });
    });
    more_box_ = std::make_shared<FlexRow>();
    more_box_->setGap(6);
    bar_ = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{
        button("Open…", nullptr, [this] { openPicked(""); }), folder_button_, button("Print", nullptr, [this] { print(); }), prev_, next_,
        button("−", "Smaller", [this] { view_->zoom(0.8f); XApplication::requestFrame(); }), percent_, button("+", "Larger", [this] { view_->zoom(1.25f); XApplication::requestFrame(); }),
        title_box_, std::make_shared<Spacer>(0, 0, true), more_box_, mark_, edit_, full_});
    bar_->setGap(6);
    bar_->setPadding(6);
    bar_->setCrossAxisAlignment(CrossAxisAlignment::Center);
    bar_->setBackgroundColor(kBar);

    static constexpr const char* kNames[] = {"Brightness", "Contrast", "Colour", "Warmth"};
    for (int i = 0; i < 4; ++i) {
        sliders_[i] = std::make_shared<SliderWidget>(0.0f, -1.0f, 1.0f);
        sliders_[i]->setFixedSize(0, 22);
        sliders_[i]->setAccessibilityLabel(fbx::xkit::tr(kNames[i]));
        sliders_[i]->setOnChanged([this, i](float v) { look(i, v); });
    }
    undo_ = button("Undo", nullptr, [this] { undo(); });
    redo_ = button("Redo", nullptr, [this] { redo(); });
    replace_ = button("Replace Original…", nullptr, [this] { replace(); });
    for (const auto& b : {undo_, redo_, replace_}) b->setPadding(9);
    static constexpr double kRatios[] = {0, 1, 4.0 / 3, 3.0 / 2, 16.0 / 9};
    ratio_ = std::make_shared<SegmentedControlWidget>(std::vector<std::string>{fbx::xkit::tr("Any"), "1:1", "4:3", "3:2", "16:9"}, 0, [this](int i) {
        double r = kRatios[std::clamp(i, 0, 4)];
        const picture::Size s = picture::sizeAfter(whole_, edits_.now().steps);
        if (r > 0 && s.h > s.w) r = 1 / r;          // (an upright picture gets an upright frame)
        view_->setRatio(r);
        XApplication::requestFrame();
    }, 46.0f);

    side_ = std::make_shared<FlexColumn>();
    side_->setGap(12);
    side_->setPadding(14);
    side_->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
    side_scroll_ = std::make_shared<ScrollViewWidget>(side_);
    side_scroll_->setFixedSize(kPanelW, 0);
    side_scroll_->setBackgroundColor(kPanel);
    body_ = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{view_});
    body_->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
    body_->setBackgroundColor(fbx::xkit::media::stage);

    middle_ = std::make_shared<TextWidget>(fbx::xkit::tr("Open a picture, or drop one here"), textSize(TextRole::Subtitle));
    middle_->setColor(kOnPicture);
    middle_box_ = std::make_shared<FlexColumn>(std::vector<std::shared_ptr<Widget>>{middle_});
    middle_box_->setMainAxisAlignment(MainAxisAlignment::Center);
    middle_box_->setCrossAxisAlignment(CrossAxisAlignment::Center);
    note_ = std::make_shared<TextWidget>("", textSize(TextRole::Body));
    note_->setColor(fbx::xkit::media::onMedia);
    note_box_ = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{note_});
    note_box_->setPadding(10);
    note_box_->setBorderRadius(radius::control);
    note_box_->setBackgroundColor(fbx::xkit::media::scrim);
    note_box_->setKeepColors(true);
    note_box_->setVisibility(false);
    note_box_->setStackAnchor(StackAnchor::TopRight);

    XApplication::setOnShortcut([this](const InputMessage& m) { return key(m); });
    XApplication::setOnFrame([this] {
        open_now_.say({path_});
        frame();
    });
    XApplication::setOnCloseRequest([this] { leave([] { AppSettings::flush(); XApplication::closeWindow(); }); });
    return std::make_shared<StackWidget>(std::vector<std::shared_ptr<Widget>>{body_, middle_box_, strip_, note_box_, bar_});
}

void App::start(XBusClient& bus, const std::string& first, bool to_mark) {
    bus_ = &bus;
    XApplication::setTitle(fbx::xkit::tr("Image Viewer"));
    (void)aside_.open("com.freebsdx.imageviewer");
    XApplication::setOnEnding([this] { keepAside(true); });
    if (first.empty()) {
        std::string which;                          // (looked at, and left there)
        (void)aside_.take([&](const Unsaved& u) { which = u.name; return false; });
        if (!which.empty()) note(fbx::xkit::trf("Changes to {0} weren't saved. Open it to get them back.", {which}));
    }
    XApplication::setOnFullscreen([this](bool) { moved_ = Clock::now(); fillPanel(); XApplication::wakeIn(2600); });
    bus.OnBroadcast([this](const XBusMessage& m) {
        if (!MediaFolder::isRevoked(m)) return;
        // What's open stays, being open; its neighbours go.
        folder_ = UniqueFd{};
        folder_name_.clear();
        here_ = nullptr;
        here_name_.clear();
        names_.clear();
        strip_->set({});
        slideshow(false);
        loader_.small(nullptr, {}, 0, nullptr);
        note("The folder was taken back in Settings");
        tell();
    });
    // A file dragged out of Files comes open. From elsewhere it's a path this sandbox can't
    // open: ask through the picker, starting in its folder.
    XApplication::setOnDrop("text/uri-list", [this](float, float, const std::string& data) {
        const std::string path = uriToPath(data);
        auto fd = std::make_shared<UniqueFd>(XApplication::takeDroppedFile());
        if (path.empty() || !isPicture(path)) return;
        if (!*fd) return openPicked(folderOf(path));
        leave([this, fd, path] { openFd(std::move(*fd), path); });
    });
    // The file it was started with, and the rest of its folder. (This runs before the
    // sandbox starts, the one time a path can be opened.)
    if (!first.empty()) {
        const std::string dir = folderOf(first).empty() ? "." : folderOf(first);
        UniqueFd fd(::open(first.c_str(), O_RDWR | O_CLOEXEC));
        const bool mine = static_cast<bool>(fd);
        if (!fd) fd = UniqueFd(::open(first.c_str(), O_RDONLY | O_CLOEXEC));
        if (!fd) { note(fbx::xkit::trf("Couldn't open {0}", {nameOf(first)})); tell(); return; }
        auto all = std::make_shared<UniqueFd>(::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (*all) {
            cap_rights_t rights;
            cap_rights_init(&rights, CAP_LOOKUP, CAP_READ, CAP_SEEK, CAP_FSTAT, CAP_FSTATAT, CAP_FCNTL);
            (void)cap_rights_limit(all->get(), &rights);
        }
        const std::string path = dir == "." ? "./" + nameOf(first) : first;
        auto opened = std::make_shared<UniqueFd>(std::move(fd));
        load(opened, path);
        if (mine) fd_ = opened;
        if (*all) listFolder(all, dir);
        if (to_mark) panel(3);
    }
    MediaFolder::open(bus, [this, alone = first.empty()](MediaFolder::Got g) {
        folder_ = std::move(g.fd);
        folder_name_ = folder_ ? g.folder : "";
        if (!here_ && (alone || !path_.empty())) lookAround();
        tell();
    });
    tell();
}

}  // namespace

int main(int argc, char** argv) {
    std::string first;
    // xshell opens files with "--open <path>"; a bare path works too.
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--open") { if (i + 1 < argc) first = argv[i + 1]; break; }
        if (!a.empty() && a[0] != '-') { first = a; break; }
    }
    // (From a picture of the screen: to draw on it at once.)
    constexpr std::string_view kToMark = "markup:";
    const bool to_mark = first.starts_with(kToMark);
    if (to_mark) first.erase(0, kToMark.size());
    static App app;
    auto root = app.build();
    return XApplication::Run(root, "/tmp/freebsdx.sock", /*sandboxed=*/false, /*is_shell=*/false, [first, to_mark](XBusClient& bus) { app.start(bus, first, to_mark); });
}
