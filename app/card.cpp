#include "card.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

namespace tube::card {
fs::path root() {
#ifdef Y2TUBE_TEST_SERVER
    const char *base = std::getenv("Y2_SIM_FILES");
    if (!base || !fs::exists(fs::path(base) / "sd")) return {};
    return fs::path(base) / "sd";
#else
    return "/media/sd";
#endif
}

static bool real_dir(const fs::path &p) {
    struct stat st{};
    return lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void require_mounted() {
    const auto sd = root();
    if (sd.empty()) return;
    if (!real_dir(sd)) throw std::runtime_error("Insert your SD card");
#ifndef Y2TUBE_TEST_SERVER
    struct stat st{}, parent{};
    if (stat(sd.c_str(), &st) || stat("/media", &parent) || st.st_dev == parent.st_dev)
        throw std::runtime_error("Insert your SD card and wait for it to mount");
#endif
}

fs::path folder() {
    require_mounted();
    auto dir = root() / "Y2Tube";
    if (root().empty() || !real_dir(dir))
        throw std::runtime_error("Check the Y2Tube folder on your SD card");
    return dir;
}

fs::path resolve(const Json &meta) {
    // Only the private index names a card file. Never accept a path from removable media.
    const auto name = meta.at("card").get<std::string>();
    if (name.size() < 32 || name.find_first_not_of("0123456789abcdef") != 32 ||
        (name.substr(32) != ".mp4" && name.substr(32) != ".parts"))
        throw std::runtime_error("Invalid SD record");
    return folder() / name;
}

static uint64_t regular(const fs::path &file) {
    struct stat st{};
    if (lstat(file.c_str(), &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_size <= 0)
        throw std::runtime_error("Video missing. Check your SD card");
    return static_cast<uint64_t>(st.st_size);
}

uint64_t size(const fs::path &movie) {
    if (movie.extension() != ".parts" && movie.extension() != ".pieces")
        return regular(movie);
    if (!real_dir(movie)) throw std::runtime_error("Missing video segments");
    uint64_t total = 0;
    size_t count = 0;
    for (const auto &entry : fs::directory_iterator(movie)) {
        (void)entry;
        if (++count > 16) throw std::runtime_error("Invalid video segments");
    }
    for (size_t i = 0; i < count; ++i) {
        const uint64_t n = regular(movie / std::to_string(i));
        if (n > segment || (i + 1 < count && n != regular(movie / "0")))
            throw std::runtime_error("Incomplete video segments");
        total += n;
    }
    return total;
}

// The platform's default foreground media write window lasts 60 seconds.
// Renew while writing only. Let it expire so we never release another writer's window.
bool Window::renew() {
#ifdef Y2TUBE_TEST_SERVER
    return true;
#else
    auto now = std::chrono::steady_clock::now();
    if (now < refresh) return true;
    const auto child = fork();
    if (child < 0) return false;
    if (child == 0) {
        execl("/usr/sbin/y2-platform", "y2-platform", "media", "write", "--seconds", "60",
              static_cast<char *>(nullptr));
        _exit(127);
    }
    int status = 0;
    pid_t result;
    do { result = waitpid(child, &status, 0); } while (result < 0 && errno == EINTR);
    if (result != child || !WIFEXITED(status) || WEXITSTATUS(status)) return false;
    refresh = now + std::chrono::seconds(20);
    return true;
#endif
}

static void discard(const fs::path &file) {
    if (file.extension() == ".parts" || file.extension() == ".pieces") {
        if (!real_dir(file)) throw std::runtime_error("Check your SD card");
        for (int i = 0; i < 16; ++i) fs::remove(file / std::to_string(i));
    }
    fs::remove(file);
}

void erase(const fs::path &movie) {
    Window w;
    if (!w.renew() || movie.parent_path() != folder())
        throw std::runtime_error("Cannot delete from this SD card");
    discard(movie);
}

static std::string unique_name() {
    unsigned char bytes[16];
    std::ifstream entropy("/dev/urandom", std::ios::binary);
    if (!entropy.read(reinterpret_cast<char *>(bytes), sizeof bytes))
        throw std::runtime_error("Could not create a storage ID");
    std::string result;
    for (auto b : bytes) {
        result += "0123456789abcdef"[b >> 4];
        result += "0123456789abcdef"[b & 15];
    }
    return result;
}

Download::Download(const fs::path &internal, uint64_t bytes)
    : path(internal), stride(file_limit), on_card(!root().empty()) {
    if (!on_card) return;
    require_mounted();
    if (!renew()) throw std::runtime_error("SD card is read-only. Check the card in Reborn");
    auto dir = root() / "Y2Tube";
    if (mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST)
        throw std::runtime_error("Cannot create Y2Tube on this SD card");
    dir = folder();
    struct statfs info{};
    if (statfs(dir.c_str(), &info)) throw std::runtime_error("Cannot check SD format");
    if (info.f_type == 0x4d44 && bytes > 0xffffffffULL) stride = segment; // FAT32
#ifdef Y2TUBE_TEST_SERVER
    if (std::getenv("Y2_TEST_SPLIT") && bytes > chunk) stride = chunk;
#endif
    const bool split = stride < bytes;
    path = dir / (unique_name() + (split ? ".pieces" : ".part"));
    if (split) {
        if (!fs::create_directory(path)) throw std::runtime_error("Cannot stage SD video");
        created = true;
    }
}

Download::~Download() {
    output.reset();
    if (created) {
        try {
            if (!on_card || (path.parent_path() == folder() && renew())) discard(path);
        } catch (...) { /* A removed card cannot be cleaned up. */ }
    }
}

void Download::finish() {
    if (!output) return;
    if (fflush(output.get()) || fsync(fileno(output.get())) || fclose(output.release()))
        throw std::runtime_error("Could not finish saving. Check free space on the SD card");
}

FILE *Download::open_at(uint64_t offset) {
    if (!renew()) throw std::runtime_error("SD card is no longer writable");
    if (offset % stride == 0 && output) finish();
    if (!output) {
        const auto file = stride == file_limit ? path : path / std::to_string(offset / stride);
        if (on_card && (path.parent_path() != folder() || (stride != file_limit && !real_dir(path))))
            throw std::runtime_error("SD card changed");
        int fd = open(file.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0) throw std::runtime_error("Cannot write video. Check your SD card");
        created = true;
        output.reset(fdopen(fd, "w+b"));
        if (!output) { close(fd); throw std::runtime_error("Cannot open video"); }
    }
    return output.get();
}

void Download::save(Shelf &shelf, const Saved &video) {
    finish();
    if (!renew() || (on_card && path.parent_path() != folder()) || size(path) != video.bytes)
        throw std::runtime_error("The transfer was incomplete. Check your SD card");
    std::ifstream check(stride == file_limit ? path : path / "0", std::ios::binary);
    char header[8];
    if (!check.read(header, sizeof header) || std::memcmp(header + 4, "ftyp", 4))
        throw std::runtime_error("The transfer did not contain a usable MP4");
    check.close();
    shelf.commit(video, path);
    created = false;
}
}
