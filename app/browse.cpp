#include "browse.hpp"
#include <cmath>
#include <cstdio>

namespace tube {
Artwork::~Artwork() {
    {
        std::lock_guard<std::mutex> guard(lock);
        stopping = true;
    }
    wake.notify_one();
    if (worker.joinable()) worker.join();
}

void Artwork::show(std::vector<std::string> ids) {
    std::lock_guard<std::mutex> guard(lock);
    if (!ids.empty() && !worker.joinable()) {
        try { worker = std::thread(&Artwork::run, this); }
        catch (const std::system_error &) { return; } // Text-only mode on a busy device.
    }
    visible = std::move(ids);
    wake.notify_one();
}

void Artwork::run() {
    std::unique_lock<std::mutex> guard(lock);
    while (!stopping) {
        std::string id;
        for (const auto &candidate : visible) {
            if (!find(candidate)) { id = candidate; break; }
        }
        if (id.empty()) { wake.wait(guard); continue; }
        guard.unlock();
        Picture picture;
        bool abandoned = false;
        try {
            Link link{id, "", "", "/vi/" + id + "/mqdefault.jpg"};
            picture = preview(youtube_thumbnail(link, [&](uint64_t, uint64_t) {
                std::lock_guard<std::mutex> read(lock);
                abandoned = stopping || std::find(visible.begin(), visible.end(), id) == visible.end();
                return !abandoned;
            }));
        } catch (const std::exception &) { /* An unavailable image keeps its placeholder. */ }
        guard.lock();
        if (!abandoned && !stopping) {
            cache.emplace_front(id, std::make_shared<Picture>(std::move(picture)));
            if (cache.size() > 12) cache.pop_back();
            dirty = true;
        }
    }
}

namespace browse {
using reborn::colors;
using reborn::center;
using reborn::rounded;

std::string number(int n) {
    auto value = std::to_string(n);
    for (int i = static_cast<int>(value.size()) - 3; i > 0; i -= 3) value.insert(i, ",");
    return value;
}

static std::string label(int count) {
    return number(count) + (count == 1 ? " video" : " videos");
}

static std::string duration(int seconds) {
    char value[20];
    if (seconds >= 3600)
        std::snprintf(value, sizeof(value), "%d:%02d:%02d", seconds / 3600, seconds / 60 % 60, seconds % 60);
    else std::snprintf(value, sizeof(value), "%d:%02d", seconds / 60, seconds % 60);
    return value;
}

static void text(y2_program *p, int x, int cy, const std::string &s, int width,
                 uint32_t color, y2_size size = Y2_SMALL) {
    std::string display = s;
    if (y2_text_width(s.c_str(), size) > width)
        display = s.substr(0, y2_text_fit(s.c_str(), width - y2_text_width("…", size), size)) + "…";
    y2_text_sized(p, x, cy - y2_line_height(size) / 2, display.c_str(), color, size);
}

static uint32_t mix(uint32_t a, uint32_t b, int weight) {
    unsigned result = 0;
    for (int shift : {0, 8, 16}) {
        unsigned first = (a >> shift) & 255, last = (b >> shift) & 255;
        result |= ((first * (255 - weight) + last * weight + 127) / 255) << shift;
    }
    return result;
}

void icon(y2_program *p, int index, int x, int y, uint32_t ink) {
    // Draw these small outlines at 3x, then average coverage for the 480-pixel screen.
    bool mask[84][84]{};
    auto stroke = [&](int x1, int y1, int x2, int y2) {
        const int steps = 3 * std::max({1, std::abs(x2 - x1), std::abs(y2 - y1)});
        for (int i = 0; i <= steps; ++i) {
            const int a = 42 + 3 * x1 + i * 3 * (x2 - x1) / steps;
            const int b = 42 + 3 * y1 + i * 3 * (y2 - y1) / steps;
            for (int j = -3; j <= 3; ++j) for (int k = -3; k <= 3; ++k)
                if (j * j + k * k <= 9) mask[b + j][a + k] = true;
        }
    };
    auto circle = [&](int cx, int cy, int radius) {
        for (int j = 0; j < 84; ++j) for (int k = 0; k < 84; ++k) {
            int dx = k - 42 - cx * 3, dy = j - 42 - cy * 3, d = dx * dx + dy * dy;
            if (d <= 9 * (radius + 1) * (radius + 1) && d >= 9 * (radius - 1) * (radius - 1))
                mask[j][k] = true;
        }
    };
    switch (index) {
    case 0:
        circle(-2, -4, 4);
        stroke(-10, 8, -10, 6); stroke(-10, 6, -6, 3); stroke(-6, 3, 2, 3);
        stroke(2, 3, 6, 6); stroke(6, 6, 6, 8);
        stroke(5, -8, 7, -6); stroke(7, -6, 7, -2); stroke(7, -2, 5, 0);
        stroke(8, 3, 11, 6); stroke(11, 6, 11, 8); break;
    case 1: circle(-2, -2, 7); stroke(3, 3, 10, 10); break;
    case 2:
        stroke(-9, -8, 9, -8); stroke(9, -8, 9, 8);
        stroke(9, 8, -9, 8); stroke(-9, 8, -9, -8);
        stroke(-2, -3, 3, 0); stroke(3, 0, -2, 3); stroke(-2, 3, -2, -3); break;
    case 3:
        stroke(0, -10, 0, 4); stroke(-5, -1, 0, 4); stroke(0, 4, 5, -1);
        stroke(-9, 5, -9, 9); stroke(-9, 9, 9, 9); stroke(9, 9, 9, 5); break;
    case 4:
        stroke(-4, 4, 4, -4);
        for (int s : {-1, 1}) {
            stroke(s, -5*s, 5*s, -9*s); stroke(5*s, -9*s, 8*s, -9*s);
            stroke(8*s, -9*s, 10*s, -7*s); stroke(10*s, -7*s, 10*s, -4*s);
            stroke(10*s, -4*s, 6*s, 0);
        }
        break;
    case 5:
        for (int s : {-1, 1}) {
            int h = 5 * s, a = -4 * s;
            stroke(-10, h, a - 3, h); stroke(a + 3, h, 10, h); circle(a, h, 3);
        }
        break;
    case 6:
        for (int row : {-10, 1}) {
            stroke(-10, row, 10, row); stroke(10, row, 10, row+8);
            stroke(10, row+8, -10, row+8); stroke(-10, row+8, -10, row);
            stroke(-6, row+4, -5, row+4);
        }
        break;
    }
    auto pixels = y2_pixels(p);
    for (int j = 0; j < 28; ++j) for (int k = 0; k < 28; ++k) {
        int n = 0;
        for (int a = 0; a < 3; ++a) for (int b = 0; b < 3; ++b) n += mask[3*j+a][3*k+b];
        auto &pixel = pixels[(y + j - 14) * y2_width(p) + x + k - 14];
        if (n) pixel = mix(pixel, ink, n * 255 / 9);
    }
}

// Draw a compact monogram locally, including a one-pixel antialiased boundary.
// A stable color and initials let a creator remain recognizable without network artwork.
static void avatar(y2_program *p, const Channel &channel, int x, int y, uint32_t bg) {
    constexpr uint32_t palette[][2] = {{0xB4A4FF, 0x9583F9}, {0x61E4D0, 0x39B8C6},
        {0xFFD693, 0xFFA459}, {0xFFADBD, 0xF67B9B}, {0x9ACEFF, 0x709EF9}, {0xC5E888, 0x7ACDA4}};
    unsigned hash = 0;
    for (unsigned char c : channel.id) hash = hash * 31u + c;
    const auto &tint = palette[hash % 6];
    std::string initials;
    bool start = true;
    for (unsigned char c : channel.name) {
        if (c >= 'A' && c <= 'Z') initials += char(c);
        else if (start && c >= 'a' && c <= 'z') initials += char(c - 'a' + 'A');
        else if (start && c >= '0' && c <= '9') initials += char(c);
        start = c == ' ' || c == '-' || c == '_';
        if (initials.size() == 3) break;
    }
    auto pixels = y2_pixels(p);
    constexpr int radius = 29;
    for (int v = -radius; v < radius; ++v) for (int u = -radius; u < radius; ++u) {
        const auto dist = std::sqrt((u + .5f) * (u + .5f) + (v + .5f) * (v + .5f));
        if (dist > radius + .5f) continue;
        auto fill = mix(tint[0], tint[1], 128 + 2 * (v + u));
        auto coverage = std::clamp(int((radius + .5f - dist) * 255), 0, 255);
        pixels[(y + v) * y2_width(p) + x + u] = mix(bg, fill, coverage);
    }
    if (initials.empty()) initials = std::to_string(hash % 100);
    center(p, x, y, initials, 0x101521, initials.size() > 2 ? Y2_SMALL : Y2_NORMAL);
}

static void heading(y2_program *p, const std::string &title, const std::string &right) {
    y2_fill(p, 0, 0, 480, 360, colors.background);
    int edge = 460 - y2_text_width(right.c_str(), Y2_SMALL);
    text(p, 20, 25, title, edge - 30, colors.text, Y2_NORMAL);
    text(p, edge, 25, right, 450, colors.muted);
}

static void footer(y2_program *p, const std::string &left, const std::string &right) {
    y2_fill(p, 20, 321, 440, 1, colors.focus);
    text(p, 20, 340, left, 227, colors.muted);
    text(p, 460 - y2_text_width(right.c_str(), Y2_SMALL), 340, right, 213, colors.muted);
}

void directory(y2_program *p, const std::vector<Channel> &channels, int first, int cursor) {
    int total = 0;
    for (const auto &channel : channels) total += channel.count;
    heading(p, "Channels", label(total));
    const int count = static_cast<int>(channels.size());
    for (int i = first; i < std::min(first + 3, count); ++i) {
        int cy = 95 + 88 * (i - first);
        const bool on = cursor == i;
        const auto &channel = channels[i];
        if (on) rounded(p, 10, cy - 41, 458, 82, 16, colors.focus);
        avatar(p, channel, 58, cy, on ? colors.focus : colors.background);
        text(p, 104, cy - 12, channel.name, 322, colors.text, Y2_NORMAL);
        text(p, 105, cy + 15, label(channel.count), 320, colors.muted);
        for (int j = -7; j <= 7; ++j)
            y2_fill(p, 448 - std::abs(j), cy + j, 3, 1, on ? colors.accent : colors.muted);
    }
    if (count > 3) {
        int length = std::max(12, 264 * 3 / count);
        y2_fill(p, 474, 51 + (264 - length) * first / (count - 3), 3, length, colors.muted);
    }
    footer(p, "Select   Browse videos", "Play   Latest video");
    y2_present(p);
}

static void tile(y2_program *p, const Picture *picture, int x, int y, int seconds) {
    constexpr int w = 96, h = 54;
    rounded(p, x, y, w, h, 7, colors.subtle);
    if (picture && !picture->pixels.empty()) {
        auto dst = y2_pixels(p);
        for (int i = 0; i < h; ++i) {
            int inset = std::max(0, 5 - 2 * std::min(i, h - i - 1));
            for (int j = inset; j < w - inset; ++j) {
                int sx = j * picture->width / w, sy = i * picture->height / h;
                dst[(y + i) * y2_width(p) + x + j] = picture->pixels[sy * picture->width + sx];
            }
        }
    } else {
        for (int i = 0; i < 12; ++i) y2_fill(p, x + 42 + i, y + 11 + i / 2, 1, 14 - i, colors.muted);
    }
    auto time = duration(seconds);
    int width = y2_text_width(time.c_str(), Y2_SMALL) + 10;
    rounded(p, x + w - width - 3, y + h - 24, width, 21, 5, 0x0D0F13);
    center(p, x + w - width / 2 - 3, y + h - 14, time, 0xFFFFFF, Y2_SMALL);
}

void videos(y2_program *p, const Channel &channel, const Uploads &page, int first, int cursor,
            const std::vector<std::string> &saved, Artwork &art) {
    heading(p, channel.name, number(cursor + 1) + " / " + number(page.total));
    for (int i = first; i < std::min(first + 4, page.offset + static_cast<int>(page.items.size())); ++i) {
        const auto &v = page.items.at(i - page.offset);
        int y = 49 + 67 * (i - first);
        if (i == cursor) rounded(p, 9, y + 1, 461, 65, 12, colors.focus);
        bool offline = std::find(saved.begin(), saved.end(), v.id) != saved.end();
        tile(p, art.get(v.id).get(), 18, y + 6, v.duration);
        if (offline) {
            rounded(p, 21, y + 9, 61, 21, 5, 0x10382B);
            center(p, 52, y + 19, "Saved", 0x95F5C4, Y2_SMALL);
        }
        size_t fit = y2_text_fit(v.title.c_str(), 326, Y2_SMALL);
        bool wraps = fit < v.title.size();
        text(p, 128, y + (wraps ? 22 : 33), v.title.substr(0, fit), 326, colors.text);
        if (wraps) {
            if (v.title[fit] == ' ') ++fit;
            text(p, 128, y + 44, v.title.substr(fit), 326, colors.text);
        }
    }
    footer(p, "Select   Video details", page.total > 24 ? "Prev / Next   Jump 24" : "Back   Channels");
    y2_present(p);
}
}
}
