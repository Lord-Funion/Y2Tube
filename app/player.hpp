#pragma once

#include "y2program.h"
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace tube {
struct Picture {
    int width = 0, height = 0;
    std::vector<uint32_t> pixels;
};
Picture preview(const std::string &jpeg);
enum class Playback { complete, stopped, end };
Playback play(y2_program *, const std::filesystem::path &, const std::string &title, int duration);
}
