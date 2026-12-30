#pragma once
#include "reborn.hpp"

namespace tube::browse {
inline uint32_t mix(uint32_t a, uint32_t b, int weight) {
    unsigned result = 0;
    for (int shift : {0, 8, 16}) {
        unsigned first = (a >> shift) & 255, last = (b >> shift) & 255;
        result |= ((first * (255 - weight) + last * weight + 127) / 255) << shift;
    }
    return result;
}

inline void icon(y2_program *p, int index, int x, int y, uint32_t ink) {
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
    }
    auto pixels = y2_pixels(p);
    for (int j = 0; j < 28; ++j) for (int k = 0; k < 28; ++k) {
        int n = 0;
        for (int a = 0; a < 3; ++a) for (int b = 0; b < 3; ++b) n += mask[3*j+a][3*k+b];
        auto &pixel = pixels[(y + j - 14) * y2_width(p) + x + k - 14];
        if (n) pixel = mix(pixel, ink, n * 255 / 9);
    }
}

}
