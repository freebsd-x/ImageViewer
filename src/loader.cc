#include "loader.h"

#include "details.h"

#include <algorithm>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <system_error>

namespace picture {

using fbx::xserver::UniqueFd;

static bool isSvg(const std::string& name) { return name.size() > 4 && (name.ends_with(".svg") || name.ends_with(".SVG")); }

Loader::~Loader() {
    { std::lock_guard lk(mutex_); stop_ = true; }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void Loader::start() {
    // (Where the system can't make a thread just now, the next picture asked for tries again.)
    if (!thread_.joinable()) try { thread_ = std::thread([this] { run(); }); } catch (const std::system_error&) {}
    wake_.notify_all();
}

void Loader::load(Fd fd, std::string name, std::function<void(Loaded)> done) {
    { std::lock_guard lk(mutex_); load_ = Load{std::move(fd), std::move(name), std::move(done), ++loads_}; }
    start();
}

void Loader::save(std::shared_ptr<const std::string> file, std::string name, Edits edits, Format as, std::function<void(std::string, std::string)> done) {
    { std::lock_guard lk(mutex_); saves_.push_back({std::move(file), std::move(name), std::move(edits), as, std::move(done)}); }
    start();
}

void Loader::small(Fd folder, std::vector<std::string> names, uint32_t size, std::function<void(const std::string&, Image)> each) {
    {
        std::lock_guard lk(mutex_);
        folder_ = std::move(folder);
        names_.assign(names.begin(), names.end());
        size_ = size;
        each_ = std::move(each);
        ++smalls_;
    }
    start();
}

static std::pair<std::string, std::string> made(const std::string& file, const std::string& name, const Edits& edits, Format as) {
    const UniqueFd fd(::memfd_create("picture", MFD_CLOEXEC));
    for (size_t at = 0; fd && at < file.size();) {
        const ssize_t n = ::write(fd.get(), file.data() + at, file.size() - at);
        if (n <= 0) return {"", "there isn't enough memory"};
        at += static_cast<size_t>(n);
    }
    Image i;
    std::string error;
    if (!fd || !fbx::xkit::decodeImageFd(fd.get(), name, i.rgba, i.w, i.h, error, 30000)) return {"", error.empty() ? "it couldn't be read again" : error};
    i = apply(i, {i.w, i.h}, edits.steps);
    apply(i, edits.look);
    std::string out = encoded(i, as, error);
    if (!out.empty()) out = withKept(std::move(out), exifToKeep(file), coloursOf(file));
    return {std::move(out), error};
}

void Loader::run() {
    for (;;) {
        std::optional<Load> load;
        std::optional<Save> save;
        Fd folder;
        std::string name;
        uint32_t size = 0;
        uint64_t mine = 0;
        std::function<void(const std::string&, Image)> each;
        {
            std::unique_lock lk(mutex_);
            wake_.wait(lk, [&] { return stop_ || load_ || !saves_.empty() || !names_.empty(); });
            if (stop_) return;
            if (load_) load = std::exchange(load_, std::nullopt);
            else if (!saves_.empty()) { save = std::move(saves_.front()); saves_.pop_front(); }
            else { folder = folder_; name = std::move(names_.front()); names_.pop_front(); size = size_; mine = smalls_; each = each_; }
        }
        if (load) {
            auto out = std::make_shared<Loaded>();
            auto bytes = std::make_shared<std::string>();
            if (!fbx::xkit::readAllFd(load->fd->get(), *bytes)) out->error = "the file couldn't be read";
            else if (!isSvg(load->name))
                (void)fbx::xkit::decodeMovingImageFd(load->fd->get(), load->name, out->frames, out->shown.w, out->shown.h, out->error, 4096, 384u << 20, &out->whole.w, &out->whole.h);
            out->file = std::move(bytes);
            post_([this, out, id = load->id, done = std::move(load->done)] {
                { std::lock_guard lk(mutex_); if (id != loads_) return; }
                done(std::move(*out));
            });
        } else if (save) {
            auto out = std::make_shared<std::pair<std::string, std::string>>(made(*save->file, save->name, save->edits, save->as));
            post_([out, done = std::move(save->done)] { done(std::move(out->first), std::move(out->second)); });
        } else {
            auto out = std::make_shared<Image>();
            std::string error;
            const UniqueFd fd(folder && folder->get() >= 0 && !isSvg(name) ? ::openat(folder->get(), name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW) : -1);
            if (fd && !fbx::xkit::decodeImageFd(fd.get(), name, out->rgba, out->w, out->h, error, size)) *out = {};
            post_([this, out, name, mine, each] {
                { std::lock_guard lk(mutex_); if (mine != smalls_) return; }
                each(name, std::move(*out));
            });
        }
    }
}

}  // namespace picture
