#include "reborn.hpp"
#include <array>
#include <cstring>

// Intercept the two SDK entry points at link time so the built-in SDK dialogs,
// the custom keyboard and both players all use the same physical buttons.
extern "C" y2_event __real_y2_wait(y2_program *, int);
extern "C" int __real_y2_present(y2_program *);
#ifdef Y2TUBE_TEST_SERVER
extern "C" void test_display_flip();
#endif

namespace {
struct Keys {
    int held = 0, level = 0;
    int64_t repeat = 0, stop = 0, hide = 0;

    void change(y2_program *p, int button, bool first) {
        level = y2_volume(p, button == Y2_VOLUME_UP ? 2 : -2);
        int64_t now = y2_ms();
        hide = now + 1050;
        if (first) stop = now + 5000; // A missing release must never leave the level climbing.
        held = level < 0 || (button == Y2_VOLUME_UP ? level >= 100 : level == 0) ? 0 : button;
        repeat = now + (first ? 430 : 135);
    }

    int timeout(int requested) const {
        if (!hide) return requested;
        int left = static_cast<int>(std::clamp<int64_t>((held ? repeat : hide) - y2_ms(), 0, 1100));
        return requested < 0 ? left : std::min(requested, left);
    }
};
Keys keys;

// Preserve the SDK's retained pixels. The overlay must leave no marks on a
// paused picture, and must not require rescaling a running video frame.
class Indicator {
    static constexpr int w = 216, h = 44, y = 12;
    int pitch, x;
    uint32_t *screen;
    static inline std::array<uint32_t, w * h> saved;
public:
    explicit Indicator(y2_program *p) : pitch(y2_width(p)), x((pitch - w) / 2), screen(y2_pixels(p)) {
        if (pitch < w || y2_height(p) < y + h) { screen = nullptr; return; }
        for (int i = 0; i < h; ++i)
            std::memcpy(saved.data() + i * w, screen + (y + i) * pitch + x, w * sizeof(uint32_t));
        reborn::rounded(p, x, y, w, h, 14, 0x20232D);
        if (keys.level < 0) {
            reborn::center(p, x + w/2, y + h/2, "Volume unavailable", 0xFFFFFF, Y2_SMALL);
            return;
        }
        reborn::center(p, x + 46, y + h/2, "Vol " + std::to_string(keys.level), 0xFFFFFF, Y2_SMALL);
        y2_fill(p, x + 93, y + 19, 108, 6, 0x505766);
        y2_fill(p, x + 93, y + 19, 108 * keys.level / 100, 6, 0x87B4FF);
    }

    ~Indicator() {
        if (screen) for (int i = 0; i < h; ++i)
            std::memcpy(screen + (y + i) * pitch + x, saved.data() + i * w, w * sizeof(uint32_t));
    }
};
}

extern "C" int __wrap_y2_present(y2_program *p) {
#ifdef Y2TUBE_TEST_SERVER
    test_display_flip();
#endif
    if (!keys.hide || !y2_lit(p)) return __real_y2_present(p);
    Indicator badge(p);
    return __real_y2_present(p);
}

extern "C" y2_event __wrap_y2_wait(y2_program *p, int ms) {
    const int timeout = keys.timeout(ms);
    y2_event e;
#ifdef Y2TUBE_TEST_SERVER
    // Headless simulator screenshots read the drawing surface inside y2_wait.
    if (keys.hide && y2_lit(p)) {
        Indicator badge(p);
        e = __real_y2_wait(p, timeout);
    } else
#endif
    e = __real_y2_wait(p, timeout);
    if (e.kind == Y2_END || e.kind == Y2_REDRAW || !y2_lit(p)) {
        keys = {};
        return e;
    }
    const int64_t now = y2_ms();
    if (e.kind == Y2_RELEASED && e.button == keys.held) keys.held = 0;
    if (e.kind == Y2_PRESSED && (e.button == Y2_VOLUME_UP || e.button == Y2_VOLUME_DOWN)) {
        if (keys.held != e.button) {
            keys.change(p, e.button, true);
            __wrap_y2_present(p);
        }
        return {Y2_NOTHING, 0};
    }
    if (e.kind == Y2_PRESSED || now >= keys.stop) keys.held = 0;
    if (keys.held && now >= keys.repeat) {
        keys.change(p, keys.held, false);
        __wrap_y2_present(p);
    } else if (keys.hide && now >= keys.hide) {
        keys.hide = 0;
        __real_y2_present(p);
    }
    return e;
}
