#pragma once

#include "y2program.h"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace tube {
struct Picture {
    int width = 0, height = 0;
    std::vector<uint32_t> pixels;
};
Picture preview(const std::string &jpeg);
int inspect_mp4(const std::filesystem::path &, int seconds, const std::function<bool()> &keep_going);
enum class Playback { complete, muted, stopped, end };
struct Playhead {
    int64_t start_ms;
    std::function<void(int64_t)> checkpoint;
    int64_t position = -1; // Never replace a marker if opening or seeking was cancelled.
};
Playback play(y2_program *, const std::filesystem::path &, const std::string &title, int duration, Playhead &);
}
