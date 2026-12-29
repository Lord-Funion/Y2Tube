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
constexpr uint64_t file_limit = 256u << 20;
constexpr uint64_t shelf_limit = 512u << 20;

struct Settings {
    std::string api = "https://api.lordfunion.dev/y2tube";
    std::string token;
    int quality = 360;
    bool cleanup = true;
    bool light = false;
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

// Public search results never carry a download capability or a catalog credential.
struct Link {
    std::string id, title, channel, thumbnail;
    std::string channel_id{};
};

struct Grant {
    std::string id, name;
    bool removable;
};

struct Permissions {
    bool can_add = false;
    std::vector<Grant> channels;
};

struct Page {
    std::vector<Link> links;
    std::string next, previous;
};

struct Channel {
    std::string id, name;
    int count;
    std::string alias; // Set only for operator-supplied shortcuts on 1.2 servers.
};

struct Uploads {
    int offset, total;
    std::vector<Video> items;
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

std::string search_key(y2_program *);
std::string import_key(y2_program *);
void store_key(y2_program *, const std::string &);
std::vector<std::string> load_links(y2_program *);
void save_links(y2_program *, const std::vector<std::string> &);
Page youtube_search(const std::string &key, const std::string &query,
                    const std::string &page, const Progress &);
Page youtube_links(const std::string &key, const std::vector<std::string> &ids, const Progress &);
std::string youtube_thumbnail(const Link &link, const Progress &);

class Client {
    const Settings &settings;
public:
    explicit Client(const Settings &config) : settings(config) {}
    Permissions permissions(const Progress &) const;
    Video from_search(const Link &, bool confirm_channel, const Progress &) const;
    void revoke(const Grant &, const Progress &) const;
    std::vector<Channel> channels(const Progress &) const;
    Uploads uploads(const Channel &, int offset, const Progress &) const;
    std::vector<Video> search(const std::string &query, int offset, bool &more, const Progress &) const;
    Video info(const std::string &id, const Progress &) const;
    std::string thumbnail(const std::string &id, const Progress &) const;
    void download(const Video &, int height, Shelf &, const Status &, const bool &ending) const;
private:
    std::vector<Channel> shortcuts(const Progress &) const;
    Json json(const std::string &path, const char *method, const std::string &body,
              const Progress &) const;
};

int quality_for(const Video &video, int preferred);
std::string size_label(uint64_t);
}
