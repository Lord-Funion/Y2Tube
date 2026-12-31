#pragma once

#include "library.hpp"
#include <chrono>
#include <memory>

namespace tube::card {
constexpr uint64_t chunk = 8ULL << 20;
constexpr uint64_t segment = 2ULL << 30;
static_assert(segment % chunk == 0 && sizeof(off_t) >= 8);

fs::path root();
fs::path folder();
fs::path resolve(const Json &meta);
uint64_t size(const fs::path &movie);
void erase(const fs::path &movie);
void require_mounted();

class Window {
    std::chrono::steady_clock::time_point refresh{};
public:
    bool renew();
};

class Download {
    Window window;
    fs::path path;
    uint64_t stride;
    bool on_card;
    bool created = false;
    std::unique_ptr<FILE, int (*)(FILE *)> output{nullptr, fclose};
    void finish();
public:
    Download(const fs::path &internal, uint64_t bytes);
    ~Download();
    bool renew() { return !on_card || window.renew(); }
    FILE *open_at(uint64_t offset);
    void save(Shelf &, const Saved &);
};
}
