#pragma once
// Adapted from Reborn's theme and keyboard (MIT, see docs/THIRD-PARTY.txt).
#include "y2ui.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace reborn {
struct Palette {
    uint32_t background, text, muted, accent, subtle, focus, selected, on_selected, done;
};
inline constexpr Palette dark{0x06070A, 0xF6F6F8, 0xB4B8C2, 0x6EA0FF, 0x16171A,
                              0x292A2D, 0xF2F3F5, 0x06070A, 0x354F7D};
inline constexpr Palette light{0xF3F4F6, 0x15171C, 0x50555F, 0x2563D9, 0xE4E5E7,
                               0xD1D2D3, 0x15171C, 0xF3F4F6, 0x2563D9};
inline Palette colors = dark;
inline void theme(bool use_light) {
    colors = use_light ? light : dark;
    y2_style = {colors.background, colors.text, colors.muted, colors.focus, colors.text};
}

inline void rounded(y2_program *p, int x, int y, int w, int h, int r, uint32_t fill) {
    y2_fill(p, x, y + r, w, h - 2 * r, fill);
    int cut = r;
    for (int i = 0; i < r; ++i) {
        while (cut && (r - cut + 1) * (r - cut + 1) + (r - i - 1) * (r - i - 1) <= r * r) --cut;
        y2_fill(p, x + cut, y + i, w - 2 * cut, 1, fill);
        y2_fill(p, x + cut, y + h - 1 - i, w - 2 * cut, 1, fill);
    }
}

inline void center(y2_program *p, int x, int y, const std::string &s, uint32_t color, y2_size size) {
    y2_text_sized(p, x - y2_text_width(s.c_str(), size) / 2, y - y2_line_height(size) / 2,
                  s.c_str(), color, size);
}

class Keyboard {
    enum Action { Type, Shift, Digits, Symbols, Accents, Letters, Erase, Space, Cancel, Done };
    struct Key {
        std::string label;
        Action action;
        int width, x = 0;
        int middle() const { return x + width / 2; }
    };
    using Row = std::vector<Key>;
    Row keys[4];
    Action layer = Letters;
    int row = 0, col = 0, aim = -1, shift = 0;
    std::string value;
    bool full = false;

    void layout(bool search) {
        static const char *const chars[][3] = {
            {"1234567890", "-/:;()$&@\"", ".,?!'_%"},
            {"[]{}#^*+=`", "\\|~<>.,?!'", "_-/:;\"@"},
            {"äöüßéèêàâá", "íìîóòôúùû", "çñøåæëï"},
            {"qwertyuiop", "asdfghjkl", "zxcvbnm"},
            {"ÄÖÜẞÉÈÊÀÂÁ", "ÍÌÎÓÒÔÚÙÛ", "ÇÑØÅÆËÏ"},
            {"QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM"}
        };
        const bool alpha = layer == Letters || layer == Accents;
        for (auto &line : keys) line.clear();
        keys[2].push_back(alpha ? Key{shift == 2 ? "Lock" : "Shift", Shift, 69} :
                          layer == Digits ? Key{"#+=", Symbols, 69} : Key{"123", Digits, 69});
        for (int i = 0; i < 3; ++i) {
            const std::string line = chars[layer - Digits + (shift && alpha ? 2 : 0)][i];
            for (size_t j = 0; j < line.size();) {
                size_t start = j++;
                while (j < line.size() && (line[j] & 0xC0) == 0x80) ++j;
                keys[i].push_back({line.substr(start, j - start), Type, 46});
            }
        }
        keys[2].push_back({"Del", Erase, 69});
        keys[3] = {alpha ? Key{"123", Digits, 69} : Key{"abc", Letters, 69},
                   layer == Accents ? Key{"abc", Letters, 46} : Key{"àé", Accents, 46},
                   {"space", Space, 161}, {"Cancel", Cancel, 69}, {search ? "Search" : "Done", Done, 115}};
        for (auto &line : keys) {
            int width = 0;
            for (const auto &k : line) width += k.width;
            int x = (480 - width) / 2;
            for (auto &k : line) { k.x = x; x += k.width; }
        }
    }

    void nearest(int x) {
        col = 0;
        for (int i = 1; i < static_cast<int>(keys[row].size()); ++i)
            if (std::abs(keys[row][i].middle() - x) <= std::abs(keys[row][col].middle() - x)) col = i;
    }

    void paint(y2_program *p, const char *title) const {
        const auto &c = colors;
        y2_fill(p, 0, 0, 480, 360, c.background);
        center(p, 240, 30, title, c.text, Y2_NORMAL);
        rounded(p, 16, 70, 448, 42, 12, c.focus);
        const char *tail = value.c_str();
        while (*tail && y2_text_width(tail, Y2_NORMAL) > 410) {
            do { ++tail; } while ((*tail & 0xC0) == 0x80);
        }
        const int end = y2_text(p, 30, 91 - y2_line_height(Y2_NORMAL) / 2, tail, c.text);
        y2_fill(p, end + 2, 80, 2, 22, full ? 0xE55544 : c.accent);
        auto draw = [&](const Key &key, int r, bool selected) {
            const int y = 124 + r * 54;
            const bool lit = key.action == Done || (key.action == Shift && shift);
            const bool letter = key.action == Type || key.action == Space;
            uint32_t fill = selected ? c.selected : lit ? c.done : letter ? c.focus : c.subtle;
            uint32_t fg = selected ? c.on_selected : lit ? 0xFFFFFF : letter ? c.text : c.muted;
            if (selected) rounded(p, key.x - 1, y - 4, key.width + 2, 54, 11, fill);
            else rounded(p, key.x + 2, y, key.width - 4, 48, 9, fill);
            center(p, key.middle(), y + 24 - int(selected), key.label, fg,
                   key.action == Type ? Y2_NORMAL : Y2_SMALL);
        };
        for (int r = 0; r < 4; ++r)
            for (const auto &key : keys[r]) if (&key != &keys[row][col]) draw(key, r, false);
        draw(keys[row][col], row, true);
        y2_present(p);
    }

public:
    int run(y2_program *p, const char *title, char *buffer, size_t capacity) {
        using Clock = std::chrono::steady_clock;
        value = buffer;
        const bool search = std::string(title).find("Search") != std::string::npos;
        layout(search);
        int held = 0;
        Clock::time_point since;
        auto done = [&] { std::snprintf(buffer, capacity, "%s", value.c_str()); return 0; };
        for (bool draw = true;;) {
            if (draw && y2_lit(p)) paint(p, title);
            const auto event = y2_wait(p, -1);
            draw = event.kind == Y2_REDRAW;
            if (event.kind == Y2_END) return Y2_MUST_END;
            if (draw) { held = 0; continue; }
            const int b = event.button;
            if (event.kind == Y2_PRESSED && (b == Y2_SELECT || b == Y2_BACK)) {
                held = b;
                since = Clock::now();
                continue;
            }
            if (event.kind == Y2_RELEASED && held && held == b) {
                held = 0;
                if (Clock::now() - since >= std::chrono::milliseconds(500))
                    return b == Y2_SELECT ? done() : int(Y2_WENT_BACK);
            } else if (event.kind != Y2_PRESSED) continue;
            draw = true;
            if (b == Y2_PLAY || b == Y2_BACK) {
                if (aim < 0) aim = keys[row][col].middle();
                row = (row + (b == Y2_PLAY ? 1 : 3)) % 4;
                nearest(aim);
                continue;
            }
            aim = -1;
            if (b == Y2_PREVIOUS || b == Y2_NEXT) {
                int n = static_cast<int>(keys[row].size());
                col = (col + (b == Y2_NEXT ? 1 : n - 1)) % n;
            } else if (b == Y2_SELECT) {
                auto key = keys[row][col];
                full = false;
                switch (key.action) {
                case Done: return done();
                case Cancel: return Y2_WENT_BACK;
                case Shift: shift = (shift + 1) % 3; break;
                case Erase:
                    if (!value.empty()) {
                        auto i = value.size() - 1;
                        while (i && (value[i] & 0xC0) == 0x80) --i;
                        value.erase(i);
                    }
                    break;
                case Space: case Type: {
                    const auto s = key.action == Space ? std::string(" ") : key.label;
                    if (value.size() + s.size() < capacity) value += s;
                    else full = true;
                    if (shift == 1) shift = 0;
                    break;
                }
                default:
                    layer = key.action;
                    if (layer == Symbols || layer == Digits) shift = 0;
                }
                layout(search);
                nearest(key.middle());
            }
        }
    }
};
}
