#pragma once

#include "client.hpp"
#include "player.hpp"
#include "reborn.hpp"
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

namespace tube {
// A single HTTPS request at a time. Only public video IDs go to the thumbnail host.
// The UI thread owns the display and never waits for a JPEG to scroll a row.
class Artwork {
    using Image = std::shared_ptr<const Picture>;
    std::mutex lock;
    std::condition_variable wake;
    std::deque<std::pair<std::string, Image>> cache;
    std::vector<std::string> visible;
    bool stopping = false, dirty = false;
    std::thread worker;

    Image find(const std::string &id) const {
        for (const auto &item : cache) if (item.first == id) return item.second;
        return {};
    }
    void run();
public:
    ~Artwork();
    void show(std::vector<std::string> ids);
    Image get(const std::string &id) {
        std::lock_guard<std::mutex> guard(lock);
        return find(id);
    }
    bool changed() {
        std::lock_guard<std::mutex> guard(lock);
        bool update = dirty;
        dirty = false;
        return update;
    }
};

namespace browse {
void icon(y2_program *, int index, int x, int y, uint32_t ink);
std::string number(int n);
void directory(y2_program *, const std::vector<Channel> &, int first, int cursor);
void videos(y2_program *, const Channel &, const Uploads &, int first, int cursor,
            const std::vector<std::string> &saved, Artwork &);
}
}
