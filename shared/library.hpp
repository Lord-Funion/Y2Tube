#pragma once

#include "brand.hpp"
#include "y2program.h"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace tube {
using Json = nlohmann::json;
namespace fs = std::filesystem;
#ifdef Y2TUBE_SD
constexpr uint64_t file_limit = 10ULL << 30;
constexpr uint64_t shelf_limit = 100ULL << 30;
#else
constexpr uint64_t file_limit = 256u << 20;
constexpr uint64_t shelf_limit = 512u << 20;
#endif

struct Video {
    std::string id, title, channel;
    int duration = 0;
    bool thumbnail = false;
    std::vector<int> qualities;
};

struct Saved {
    Video video;
    uint64_t bytes;
    int height;
};

class Shelf {
    fs::path directory;
public:
    explicit Shelf(const fs::path &home);
    fs::path film(const std::string &id) const;
    std::vector<Saved> items() const;
    uint64_t used() const;
    uint64_t room() const;
    bool has(const std::string &id) const;
    int64_t resume_ms(const Video &) const;
    void remember(const Video &, int64_t position) const;
    void remove(const std::string &id);
    void commit(const Saved &, const fs::path &partial);
    fs::path staging() const;
};

using Progress = std::function<bool(uint64_t done, uint64_t total)>;
using Status = std::function<bool(const char *label, int percent, int wait_ms)>;

struct Transfer {
    size_t limit, size = 0;
    FILE *file;
    std::string body;
    const Progress &report;
    bool cancelled = false;
};

struct RemoveOnExit {
    fs::path path;
    ~RemoveOnExit() { std::error_code ec; fs::remove(path, ec); }
};

bool ascii_id(unsigned char);
bool bare_id(const std::string &);
bool valid_height(int);
bool valid_authority(std::string host);
std::string human_text(const Json &, const char *, size_t);
std::string bounded_read(const fs::path &, size_t);
Video parse_video(const Json &, bool local = false);
long transmit(const std::string &, const std::vector<std::string> &, const char *,
              const std::string &, Transfer &, long timeout, bool allow_lan);
int quality_for(const Video &video, int preferred);
std::string size_label(uint64_t);
}
