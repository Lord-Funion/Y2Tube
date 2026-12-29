#pragma once

#include "y2program.h"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace tube {
using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr uint64_t file_limit = 64u << 20;
constexpr uint64_t shelf_limit = 256u << 20;

struct Settings {
    std::string api = "https://api.lordfunion.dev/y2tube";
    std::string token;
    int quality = 360;
    bool cleanup = true;
};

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

bool valid_server(const std::string &);
bool valid_token(const std::string &);
std::string video_id(const std::string &);
Settings load_settings(y2_program *);
void save_settings(y2_program *, const Settings &);
Settings read_pairing(y2_program *, const char *path, const Settings &current);

class Shelf {
    fs::path directory;
public:
    explicit Shelf(const fs::path &home);
    fs::path film(const std::string &id) const;
    std::vector<Saved> items() const;
    uint64_t used() const;
    bool has(const std::string &id) const;
    void remove(const std::string &id);
    void commit(const Saved &, const fs::path &partial);
    fs::path staging() const;
};

using Progress = std::function<bool(uint64_t done, uint64_t total)>;
using Status = std::function<bool(const char *label, int percent, int wait_ms)>;

class Client {
    const Settings &settings;
public:
    explicit Client(const Settings &config) : settings(config) {}
    std::vector<Video> search(const std::string &query, const Progress &) const;
    Video info(const std::string &id, const Progress &) const;
    std::string thumbnail(const std::string &id, const Progress &) const;
    void download(const Video &, int height, Shelf &, const Status &, const bool &ending) const;
private:
    Json json(const std::string &path, const char *method, const std::string &body,
              const Progress &) const;
};

int quality_for(const Video &video, int preferred);
std::string size_label(uint64_t);
}
