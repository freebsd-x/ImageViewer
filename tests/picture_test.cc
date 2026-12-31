// Image Viewer's edits, and the files made of them: read back, with what's kept of the
// photo's own details.

#include "../src/details.h"
#include "../src/edit.h"
#include "../src/kept_edits.h"
#include "../src/save.h"
#include "../src/words.h"

#include "xkit/media_file.h"
#include "xrender/font_manager.h"

#include <array>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/mman.h>
#include <unistd.h>

using namespace picture;
using Kind = Step::Kind;

// Every pixel tells where it was.
static Image numbered(uint32_t w, uint32_t h) {
    Image i{std::vector<uint8_t>(static_cast<size_t>(w) * h * 4, 255), w, h};
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) { i.rgba[(y * w + x) * 4] = static_cast<uint8_t>(x); i.rgba[(y * w + x) * 4 + 1] = static_cast<uint8_t>(y); }
    return i;
}
static std::pair<int, int> at(const Image& i, uint32_t x, uint32_t y) { return {i.rgba[(y * i.w + x) * 4], i.rgba[(y * i.w + x) * 4 + 1]}; }
static Image plain(uint32_t w, uint32_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    Image i{{}, w, h};
    for (uint32_t k = 0; k < w * h; ++k) i.rgba.insert(i.rgba.end(), {r, g, b, a});
    return i;
}

TEST(Edit, TurnsAndFlips) {
    const Image i = numbered(5, 3);
    const Image r = apply(i, {5, 3}, {{Kind::TurnRight}});
    EXPECT_EQ(r.w, 3u);
    EXPECT_EQ(r.h, 5u);
    EXPECT_EQ(at(r, 2, 0), std::pair(0, 0));     // what was at the top left is at the top right
    EXPECT_EQ(at(apply(i, {5, 3}, {{Kind::TurnLeft}}), 0, 4), std::pair(0, 0));
    EXPECT_EQ(at(apply(i, {5, 3}, {{Kind::FlipAcross}}), 4, 0), std::pair(0, 0));
    EXPECT_EQ(at(apply(i, {5, 3}, {{Kind::FlipDown}}), 0, 2), std::pair(0, 0));
    EXPECT_EQ(apply(i, {5, 3}, {{Kind::TurnRight}, {Kind::TurnLeft}}).rgba, i.rgba);
    EXPECT_EQ(apply(i, {5, 3}, {{Kind::FlipAcross}, {Kind::FlipAcross}}).rgba, i.rgba);
    EXPECT_EQ(sizeAfter({5, 3}, {{Kind::TurnRight}}), (Size{3, 5}));
}

TEST(Edit, CropsInsideWhateverIsAsked) {
    const Image i = numbered(100, 50);
    const Image c = apply(i, {100, 50}, {{Kind::Crop, 0.25, 0.2, 0.5, 0.4}});
    EXPECT_EQ(c.w, 50u);
    EXPECT_EQ(c.h, 20u);
    EXPECT_EQ(at(c, 0, 0), std::pair(25, 10));
    const Image odd = apply(i, {100, 50}, {{Kind::Crop, 0.999, 2, 5, -3}});
    EXPECT_EQ(odd.w, 1u);
    EXPECT_EQ(odd.h, 1u);
}

// A small copy for the window looks as the whole will.
TEST(Edit, ACopyKeepsTheShape) {
    const std::vector<Step> steps = {{Kind::Crop, 0, 0, 0.5, 1}, {Kind::TurnRight}, {Kind::Resize, 0, 0, 1, 1, 2000, 500}};
    EXPECT_EQ(sizeAfter({4000, 2000}, steps), (Size{2000, 500}));
    const Image whole = apply(numbered(400, 200), {400, 200}, {{Kind::Resize, 0, 0, 1, 1, 100, 100}});
    EXPECT_EQ(whole.w, 100u);
    EXPECT_EQ(whole.h, 100u);
    const Image copy = apply(numbered(400, 200), {4000, 2000}, steps);
    EXPECT_EQ(copy.w, 800u);       // (as sharp as the copy is)
    EXPECT_EQ(copy.h, 200u);
}

TEST(Edit, ResizesWithoutNewColours) {
    const Image i = resized(plain(40, 30, 10, 200, 30), 13, 7);
    for (size_t k = 0; k < i.rgba.size(); k += 4) ASSERT_TRUE(i.rgba[k] == 10 && i.rgba[k + 1] == 200 && i.rgba[k + 2] == 30 && i.rgba[k + 3] == 255);
    // Beside something clear, the colour stays what it was.
    Image half = plain(2, 1, 255, 0, 0);
    half.rgba[4] = half.rgba[5] = half.rgba[6] = half.rgba[7] = 0;
    const Image one = resized(half, 1, 1);
    EXPECT_EQ(one.rgba[0], 255);
    EXPECT_NEAR(one.rgba[3], 128, 1);
    EXPECT_EQ(resized(numbered(5, 3), 5, 3).rgba, numbered(5, 3).rgba);
}

TEST(Edit, LooksDifferent) {
    const auto with = [](Look l) { Image i = plain(1, 1, 100, 120, 140); apply(i, l); return i.rgba; };
    EXPECT_EQ(with({}), plain(1, 1, 100, 120, 140).rgba);
    EXPECT_GT(with({.brightness = 0.5f})[0], 110);
    EXPECT_LT(with({.brightness = -0.5f})[0], 90);
    EXPECT_LT(with({.contrast = 0.5f})[0], 100);
    EXPECT_GT(with({.warmth = 1})[0], 100);
    EXPECT_LT(with({.warmth = 1})[2], 140);
    const auto grey = with({.colour = -1});
    EXPECT_EQ(grey[0], grey[1]);
    EXPECT_EQ(grey[1], grey[2]);
    EXPECT_EQ(grey[3], 255);
}

TEST(Edit, BackAndForward) {
    History h;
    EXPECT_FALSE(h.canUndo());
    EXPECT_FALSE(h.unsaved());
    h.add({Kind::TurnRight});
    h.look({.brightness = 0.1f}, false);
    h.look({.brightness = 0.2f}, true);           // the same slider, going on
    EXPECT_TRUE(h.unsaved());
    h.undo();
    EXPECT_EQ(h.now().steps.size(), 1u);
    EXPECT_EQ(h.now().look, Look{});
    h.undo();
    EXPECT_FALSE(h.unsaved());
    h.redo();
    h.redo();
    EXPECT_FLOAT_EQ(h.now().look.brightness, 0.2f);
    h.saved();
    EXPECT_FALSE(h.unsaved());
    h.look({.brightness = 0.3f}, true);           // (a saved one isn't written over)
    EXPECT_TRUE(h.unsaved());
    h.undo();
    EXPECT_FALSE(h.unsaved());
    h.undo();
    h.add({Kind::FlipDown});                      // another way: what was saved is gone
    EXPECT_FALSE(h.canRedo());
    EXPECT_TRUE(h.unsaved());
    h.startOver();
    EXPECT_TRUE(h.now().none());
    EXPECT_TRUE(h.canUndo());
}

static Image readBack(const std::string& bytes, const char* name) {
    const int fd = ::memfd_create("picture", MFD_CLOEXEC);
    EXPECT_EQ(::write(fd, bytes.data(), bytes.size()), static_cast<ssize_t>(bytes.size()));
    Image i;
    std::string error;
    EXPECT_TRUE(fbx::xkit::decodeImageFd(fd, name, i.rgba, i.w, i.h, error)) << name << ": " << error;
    ::close(fd);
    return i;
}

TEST(Save, EachKindReadsBack) {
    const Image i = plain(33, 21, 200, 40, 90);
    for (const char* name : {"a.jpg", "b.PNG", "c.webp"}) {
        std::string error;
        const std::string file = encoded(i, formatOf(name), error);
        ASSERT_FALSE(file.empty()) << error;
        const Image back = readBack(file, name);
        ASSERT_EQ(back.w, 33u);
        ASSERT_EQ(back.h, 21u);
        for (size_t c = 0; c < 3; ++c) EXPECT_NEAR(back.rgba[(10 * 33 + 10) * 4 + c], i.rgba[c], 4) << name;
    }
    std::string error;
    const Image clear = plain(8, 8, 255, 0, 0, 0);
    EXPECT_EQ(readBack(encoded(clear, Format::Png, error), "x.png").rgba[3], 0);
    EXPECT_GT(readBack(encoded(clear, Format::Jpeg, error), "x.jpg").rgba[1], 250);    // white
    EXPECT_TRUE(encoded({}, Format::Png, error).empty());
    EXPECT_EQ(formatOf("photo.gif"), Format::None);
    EXPECT_EQ(formatOf("jpg"), Format::None);
}

static std::string le(uint32_t v, int n) { std::string s; while (n--) { s += static_cast<char>(v); v >>= 8; } return s; }
static std::string entry(uint32_t tag, uint32_t type, uint32_t count, uint32_t value) { return le(tag, 2) + le(type, 2) + le(count, 4) + le(value, 4); }

// A photo taken on its side by a made-up camera, with a small picture inside.
static std::string photo() {
    std::string t = "II*" + std::string(1, '\0') + le(8, 4);
    t += le(4, 2) + entry(0x010F, 2, 8, 100) + entry(0x0110, 2, 3, 'X' | '1' << 8) + entry(0x0112, 3, 1, 6) + entry(0x8769, 4, 1, 120) + le(62, 4);
    t += le(1, 2) + entry(0x0112, 3, 1, 6);                               // at 62: the small picture's table
    t.resize(100, '\0');
    t += std::string("Seaside\0", 8);
    t.resize(120, '\0');
    t += le(5, 2) + entry(0x9003, 2, 20, 190) + entry(0x829A, 5, 1, 210) + entry(0x829D, 5, 1, 218) + entry(0x8827, 3, 1, 400) + entry(0x920A, 5, 1, 226) + le(0, 4);
    t.resize(190, '\0');
    t += std::string("2026:07:01 09:30:00\0", 20) + le(1, 4) + le(250, 4) + le(18, 4) + le(10, 4) + le(0, 4) + le(0, 4);
    const std::string exif = std::string("Exif\0\0", 6) + t;
    std::string error;
    return withKept(encoded(plain(40, 20, 10, 200, 10), Format::Jpeg, error), exif, "");
}

TEST(Details, OfAPhoto) {
    const Details d = detailsOf(photo());
    EXPECT_EQ(d.w, 40u);
    EXPECT_EQ(d.h, 20u);
    EXPECT_EQ(d.make, "Seaside");
    EXPECT_EQ(d.model, "X1");
    EXPECT_EQ(d.taken, "2026-07-01 09:30:00");
    EXPECT_EQ(d.exposure, "1/250 s");
    EXPECT_EQ(d.aperture, "f/1.8");
    EXPECT_EQ(d.iso, "400");
    EXPECT_EQ(d.length, "");                                               // (nothing over nothing)
}

// It's shown upright; what's saved of it is, and doesn't turn a second time.
TEST(Details, AreKeptAndNotTurnedTwice) {
    const std::string file = photo();
    const Image shown = readBack(file, "p.jpg");
    EXPECT_EQ(shown.w, 20u);
    std::string error;
    for (const char* name : {"q.jpg", "q.png"}) {
        const std::string saved = withKept(encoded(shown, formatOf(name), error), exifToKeep(file), "");
        EXPECT_EQ(detailsOf(saved).make, "Seaside") << name;
        EXPECT_EQ(detailsOf(saved).taken, "2026-07-01 09:30:00") << name;
        EXPECT_EQ(readBack(saved, name).w, 20u) << name;
    }
    // The table after the first, the small picture's, isn't there any more.
    const std::string kept = exifToKeep(file);
    EXPECT_EQ(kept.substr(6 + 10 + 48, 4), std::string(4, '\0'));
}

TEST(Details, ColoursGoAlong) {
    std::string icc(70000, 'c');
    const uint32_t n = static_cast<uint32_t>(icc.size());
    for (int i = 0; i < 4; ++i) icc[static_cast<size_t>(i)] = static_cast<char>(n >> (24 - 8 * i));
    icc.replace(36, 4, "acsp");
    std::string error;
    const Image i = plain(9, 9, 1, 2, 3);
    const std::string jpeg = withKept(encoded(i, Format::Jpeg, error), "", icc);
    EXPECT_EQ(coloursOf(jpeg), icc);                                       // (in two parts)
    const std::string png = withKept(encoded(i, Format::Png, error), "", coloursOf(jpeg));
    EXPECT_EQ(coloursOf(png), icc);
    EXPECT_EQ(readBack(png, "a.png").w, 9u);
    EXPECT_EQ(readBack(jpeg, "a.jpg").w, 9u);
    EXPECT_TRUE(coloursOf("junk").empty());
}

// Files cut short or with wrong numbers in them: nothing bad, whatever comes out.
TEST(Details, DamagedFiles) {
    const std::string file = photo();
    for (size_t n = 0; n < 400; ++n) { (void)detailsOf(file.substr(0, n)); (void)exifToKeep(file.substr(0, n)); }
    for (size_t k = 2; k < 280; ++k)
        for (const char c : {'\0', '\xFF', '\x7F'}) {
            std::string bad = file;
            bad[k] = c;
            (void)detailsOf(bad);
            (void)coloursOf(bad);
            (void)exifToKeep(bad);
        }
    std::string error;
    const std::string png = encoded(plain(9, 9, 1, 2, 3), Format::Png, error);
    for (size_t k = 8; k < 60; ++k) { std::string bad = png; bad[k] = '\xFF'; (void)detailsOf(bad); }
}

TEST(Moving, AllItsPictures) {
    // Two pictures, red and blue, a fifth and half a second.
    const unsigned char gif[] = {'G','I','F','8','9','a',2,0,2,0,0x80,0,0, 255,0,0, 0,0,255, 0x21,0xF9,4,0,20,0,0,0, 0x2C,0,0,0,0,2,0,2,0,0, 2,2,0x84,0x51,0,
                                 0x21,0xF9,4,0,50,0,0,0, 0x2C,0,0,0,0,2,0,2,0,0, 2,2,0x8C,0x53,0, 0x3B};
    const int fd = ::memfd_create("picture", MFD_CLOEXEC);
    ASSERT_EQ(::write(fd, gif, sizeof(gif)), static_cast<ssize_t>(sizeof(gif)));
    std::vector<fbx::xkit::ImageFrame> frames;
    uint32_t w = 0, h = 0, whole = 0;
    std::string error;
    ASSERT_TRUE(fbx::xkit::decodeMovingImageFd(fd, "a.gif", frames, w, h, error, 2048, 1 << 20, &whole)) << error;
    ASSERT_EQ(frames.size(), 2u);
    EXPECT_EQ(frames[0].ms, 200);
    EXPECT_EQ(frames[1].ms, 500);
    EXPECT_EQ(frames[0].rgba[0], 255);
    EXPECT_EQ(frames[1].rgba[2], 255);
    EXPECT_EQ(w, 2u);
    EXPECT_EQ(whole, 2u);
    ASSERT_TRUE(fbx::xkit::decodeMovingImageFd(fd, "a.gif", frames, w, h, error, 2048, 17));   // room for one
    EXPECT_EQ(frames.size(), 1u);
    ::close(fd);
}

// ── Marks ──

static std::array<int, 3> rgb(const Image& i, uint32_t x, uint32_t y) { const uint8_t* p = &i.rgba[(y * i.w + x) * 4]; return {p[0], p[1], p[2]}; }
static Step line(Kind k, std::vector<Step::Point> p, uint32_t colour = 0xFF0000) { Step s{k}; s.points = std::move(p); s.colour = colour; s.thick = 0.02; return s; }
constexpr std::array<int, 3> kRed{255, 0, 0}, kGrey{90, 90, 90};

TEST(Marks, AreWhereTheyWereDrawn) {
    const Image i = plain(400, 200, 90, 90, 90);
    const Image box = apply(i, {400, 200}, {line(Kind::Box, {{0.25, 0.25}, {0.75, 0.75}})});
    EXPECT_EQ(rgb(box, 100, 100), kRed);          // its left side, 8 pixels wide
    EXPECT_EQ(rgb(box, 103, 100), kRed);
    EXPECT_EQ(rgb(box, 110, 100), kGrey);
    EXPECT_EQ(rgb(box, 200, 100), kGrey);         // nothing inside
    const Image arrow = apply(i, {400, 200}, {line(Kind::Arrow, {{0.1, 0.5}, {0.9, 0.5}})});
    EXPECT_EQ(rgb(arrow, 60, 100), kRed);
    EXPECT_EQ(rgb(arrow, 60, 115), kGrey);
    EXPECT_EQ(rgb(arrow, 335, 114), kRed);        // its head
    const Image dot = apply(i, {400, 200}, {line(Kind::Pen, {{0.5, 0.5}})});
    EXPECT_EQ(rgb(dot, 200, 100), kRed);
    EXPECT_EQ(rgb(dot, 207, 100), kGrey);
    // Off its edge, or nothing at all, is no trouble.
    (void)apply(i, {400, 200}, {line(Kind::Pen, {{-3, -3}, {9, 9}}), line(Kind::Arrow, {{0.5, 0.5}, {0.5, 0.5}}), line(Kind::Pen, {}), {Kind::Text}, {Kind::Blur, 1, 1, 0, 0}});
}

// The small one in the window and the whole one saved show the same.
TEST(Marks, ASmallCopyHasThemToo) {
    const Image whole = plain(4000, 2000, 90, 90, 90), small = plain(400, 200, 90, 90, 90);
    const std::vector<Step> s{line(Kind::Box, {{0.25, 0.25}, {0.75, 0.75}}), {Kind::Crop, 0, 0, 0.5, 1}, line(Kind::Pen, {{0.1, 0.1}, {0.1, 0.9}}, 0x00FF00)};
    const Image a = apply(whole, {4000, 2000}, s), b = apply(small, {4000, 2000}, s);
    for (const auto [x, y] : {std::pair(20u, 100u), {100u, 100u}, {150u, 100u}, {150u, 50u}}) EXPECT_EQ(rgb(a, x * 10, y * 10), rgb(b, x, y)) << x << ',' << y;
}

TEST(Marks, BlurLeavesNothingToRead) {
    Image i = plain(900, 300, 255, 255, 255);
    for (uint32_t y = 0; y < 300; ++y) for (uint32_t x = 0; x < 900; x += 2) for (int c = 0; c < 3; ++c) i.rgba[(y * 900 + x) * 4 + static_cast<size_t>(c)] = 0;   // fine stripes
    const Image b = apply(i, {900, 300}, {{Kind::Blur, 0.25, 0.25, 0.5, 0.5}});
    for (uint32_t x = 260; x < 640; ++x) {
        EXPECT_GT(rgb(b, x, 150)[0], 80);
        EXPECT_LT(rgb(b, x, 150)[0], 175);
    }
    EXPECT_EQ(rgb(b, 100, 150)[0], 0);           // beside it, as before
}

TEST(Marks, Words) {
    fbx::xrender::FontManager::init();
    const Image w = words("Hello 안녕", 60, 0x2F6FED);
    ASSERT_FALSE(w.empty());
    EXPECT_GT(w.w, 200u);
    size_t seen = 0;
    for (size_t i = 3; i < w.rgba.size(); i += 4) seen += w.rgba[i] > 200;
    EXPECT_GT(seen, 1500u);
    EXPECT_LT(seen, w.rgba.size() / 8);
    EXPECT_TRUE(words("  ", 60, 0).empty());
    Step s{Kind::Text, 0.5, 0.5};
    s.text = std::make_shared<Image>(w);
    const Image a = apply(plain(800, 400, 255, 255, 255), {800, 400}, {s});
    EXPECT_EQ(rgb(a, 100, 100), (std::array<int, 3>{255, 255, 255}));
    EXPECT_NE(a.rgba, plain(800, 400, 255, 255, 255).rgba);
}

TEST(KeptEdits, ReadBackAsTheyWere) {
    Edits e;
    e.look = {0.25f, -0.5f, 0, 1};
    e.steps.push_back({Kind::TurnRight});
    e.steps.push_back({.kind = Kind::Crop, .x = 0.1, .y = 0.2, .w = 0.5, .h = 0.8});
    e.steps.push_back({.kind = Kind::Resize, .to_w = 640, .to_h = 480});
    e.steps.push_back({.kind = Kind::Pen, .points = {{0.1, 0.2}, {0.3, 0.4}, {0.5, 0.5}}, .colour = 0xff8800, .thick = 0.01});
    e.steps.push_back({.kind = Kind::Text, .x = 0.3, .y = 0.3, .text = std::make_shared<const Image>(numbered(7, 5))});
    const auto back = readEdits(written(e));
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(back->look, e.look);
    ASSERT_EQ(back->steps.size(), e.steps.size());
    for (size_t i = 0; i + 1 < e.steps.size(); ++i) EXPECT_EQ(back->steps[i], e.steps[i]) << i;
    ASSERT_TRUE(back->steps.back().text);
    EXPECT_EQ(back->steps.back().text->rgba, e.steps.back().text->rgba);
    EXPECT_EQ(back->steps.back().text->w, 7u);
    History h;
    h.bringBack(*back);
    EXPECT_TRUE(h.unsaved());
    EXPECT_TRUE(h.canUndo());
    h.undo();
    EXPECT_TRUE(h.now().none());
}

TEST(KeptEdits, CutShortOrWrongIsRefused) {
    Edits e;
    e.steps.push_back({.kind = Kind::Pen, .points = {{0.1, 0.2}, {0.3, 0.4}}});
    e.steps.push_back({.kind = Kind::Text, .text = std::make_shared<const Image>(numbered(4, 4))});
    const std::string whole = written(e);
    for (size_t n = 0; n < whole.size(); ++n) EXPECT_FALSE(readEdits(std::string_view(whole).substr(0, n)).has_value()) << n;
    EXPECT_FALSE(readEdits(whole + "x").has_value());
    // Each byte wrong in turn: refused or read, never past the end (the sanitizers would say).
    for (size_t n = 0; n < whole.size(); ++n) {
        std::string bad = whole;
        bad[n] = static_cast<char>(0xff);
        (void)readEdits(bad);
    }
    const auto refused = [](Step s) { Edits w; w.steps.push_back(std::move(s)); return !readEdits(written(w)).has_value(); };
    EXPECT_TRUE(refused({.kind = Kind::Crop, .x = 0.8, .w = 0.5}));
    EXPECT_TRUE(refused({.kind = Kind::Crop, .x = std::nan("")}));
    EXPECT_TRUE(refused({.kind = Kind::Resize}));
    EXPECT_TRUE(refused({.kind = Kind::Resize, .to_w = 4000000000u, .to_h = 1}));
    EXPECT_TRUE(refused({.kind = Kind::Text}));
}
