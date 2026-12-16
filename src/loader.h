#pragma once
// Pictures read and written on a thread of their own, so a large one doesn't stop the
// window. The picture to look at goes first, then one to save, then the small ones.

#include "edit.h"
#include "save.h"

#include "xkit/media_file.h"
#include "xserver/unique_fd.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace picture {

struct Loaded {
    std::vector<fbx::xkit::ImageFrame> frames;   // none: see `error`; an SVG's are left to the caller
    Size shown, whole;
    std::shared_ptr<const std::string> file;
    std::string error;
};

class Loader {
public:
    using Fd = std::shared_ptr<fbx::xserver::UniqueFd>;
    using Post = std::function<void(std::function<void()>)>;

    explicit Loader(Post post) : post_(std::move(post)) {}
    ~Loader();

    // `done` is for the last one asked for only.
    void load(Fd fd, std::string name, std::function<void(Loaded)> done);
    // The whole picture, with these edits, as a file.
    void save(std::shared_ptr<const std::string> file, std::string name, Edits edits, Format as, std::function<void(std::string bytes, std::string error)> done);
    // Small ones of files in `folder`, instead of those asked for before.
    void small(Fd folder, std::vector<std::string> names, uint32_t size, std::function<void(const std::string& name, Image)> each);

private:
    void start();
    void run();
    struct Load { Fd fd; std::string name; std::function<void(Loaded)> done; uint64_t id; };
    struct Save { std::shared_ptr<const std::string> file; std::string name; Edits edits; Format as; std::function<void(std::string, std::string)> done; };

    Post post_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    std::optional<Load> load_;
    uint64_t loads_ = 0, smalls_ = 0;
    std::deque<Save> saves_;
    Fd folder_;
    std::deque<std::string> names_;
    uint32_t size_ = 0;
    std::function<void(const std::string&, Image)> each_;
    std::thread thread_;
};

}  // namespace picture
