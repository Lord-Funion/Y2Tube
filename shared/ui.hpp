#pragma once
#include "brand.hpp"
#include "icons.hpp"
#include "library.hpp"
#include "player.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string_view>

namespace tube {
using Clock = std::chrono::steady_clock;

using reborn::rounded;
inline const auto &ink = reborn::colors.text, &dim = reborn::colors.muted, &accent = reborn::colors.accent;
inline const auto &night = reborn::colors.background, &card = reborn::colors.subtle, &active = reborn::colors.focus;
constexpr size_t queue_limit = 8;

inline std::string clip(const std::string &text, int width, y2_size size) {
    if (y2_text_width(text.c_str(), size) <= width) return text;
    return text.substr(0, y2_text_fit(text.c_str(), width - y2_text_width("…", size), size)) + "…";
}

// Dimensions and pixel order match tools/icons.cjs and y2_image.
inline void badge(y2_program *p, const char *path, int x, int y, bool small = false) {
    static std::map<std::string, std::vector<uint32_t>> marks;
    auto &pixels = marks[path];
    if (pixels.empty()) {
        std::ifstream input(path, std::ios::binary);
        pixels.resize(28 * 28 + 60 * 60);
        if (!input.read(reinterpret_cast<char *>(pixels.data()), pixels.size() * 4)) {
            pixels.clear();
            return;
        }
    }
    const int size = small ? 28 : 60;
    y2_image(p, x, y, size, size, pixels.data() + (small ? 0 : 28 * 28));
}

// Task belongs to the individual app. A queue cannot dispatch to the other app.
template<class Task, class Options>
class VideoApp {
protected:
    y2_program *p;
    Options settings;
    Shelf shelf;
    std::vector<Task> queue;
    bool ending = false, cancelled = false;
    std::string status_label;
    int part = -1;
    Clock::time_point next_paint;

    VideoApp(y2_program *program, const char *home) : p(program), shelf(home) {}
    virtual int home(int selected) = 0;
    virtual void open(int index) = 0;
    virtual void fetch(const Task &, const Status &) = 0;

public:
    void run() {
        int selected = 0;
        while (!ending) {
            selected = home(selected);
            if (selected < 0) return;
            try {
                open(selected);
            } catch (const Json::exception &) {
                if (!ending && !cancelled) message(APP_NAME, "The service returned an invalid response.");
            } catch (const std::exception &error) {
                if (!ending && !cancelled) message(APP_NAME, error.what());
            }
            cancelled = false;
        }
    }

protected:
    int menu(const char *title, const std::vector<y2_item> &items, int start = 0,
             const std::string &note = "", bool main_menu = false) {
        const int count = static_cast<int>(items.size());
        if (!count) return -1;
        int selected = std::clamp(start, 0, count - 1), first = 0;
        constexpr int shown = 6, step = 53;
        for (bool draw = true; !ending;) {
            if (draw && y2_lit(p)) {
                first = std::clamp(first, std::max(0, selected - shown + 1), selected);
                box(0, 0, 480, 360, night);
                const std::string right = count > shown
                    ? std::to_string(selected + 1) + " / " + std::to_string(count) : note;
                int edge = 464 - y2_text_width(right.c_str(), Y2_SMALL);
                if (main_menu) badge(p, "assets/" APP_ID ".bgra", 16, 5, true);
                const int left_title = main_menu ? 53 : 16;
                line(left_title, (38 - y2_line_height(Y2_NORMAL)) / 2, clip(title, edge - left_title - 12, Y2_NORMAL), ink);
                line(edge, (38 - y2_line_height(Y2_SMALL)) / 2, right, dim, Y2_SMALL);
                for (int i = first; i < std::min(count, first + shown); ++i) {
                    const auto &item = items[i];
                    int y = 38 + step * (i - first), limit = 450;
                    if (i == selected) rounded(p, 9, y + 2, 460, step - 4, 13, active);
                    if (item.note && *item.note) {
                        auto detail = clip(item.note, 178, Y2_SMALL);
                        int x = limit - y2_text_width(detail.c_str(), Y2_SMALL);
                        line(x, y + (step - y2_line_height(Y2_SMALL)) / 2, detail, dim, Y2_SMALL);
                        limit = x - 12;
                    }
                    if (main_menu) browse::icon(p, i, 36, y + 26, i == selected ? accent : dim);
                    const int left = main_menu ? 62 : 24;
                    line(left, y + (step - y2_line_height(Y2_NORMAL)) / 2,
                         clip(item.label, limit - left, Y2_NORMAL), ink);
                }
                if (count > shown) {
                    int h = std::max(12, step * shown * shown / count);
                    box(474, 38 + first * (step * shown - h) / (count - shown), 3, h, dim);
                }
                y2_present(p);
            }
            const auto e = y2_wait(p, -1);
            draw = e.kind == Y2_REDRAW;
            if (e.kind == Y2_END) ending = true;
            if (e.kind == Y2_RELEASED && e.button == Y2_BACK) return -1;
            if (e.kind != Y2_PRESSED) continue;
            if (e.button == Y2_SELECT) return selected;
            if (e.button == Y2_WHEEL_ON && selected + 1 < count) { ++selected; draw = true; }
            if (e.button == Y2_WHEEL_BACK && selected > 0) { --selected; draw = true; }
        }
        return -1;
    }

    void message(const char *title, const char *text) {
        if (!ending && y2_message(p, title, text) == Y2_MUST_END) ending = true;
    }

    bool confirm(const char *title, const char *text, const char *yes) {
        const int ans = y2_confirm(p, title, text, yes);
        if (ans == Y2_MUST_END) ending = true;
        return ans == 1;
    }

    bool enter(const char *title, char *buffer, size_t size) {
        int ans = reborn::Keyboard().run(p, title, buffer, size);
        if (ans == Y2_MUST_END) ending = true;
        return ans == 0 && *buffer;
    }

    void box(int x, int y, int w, int h, uint32_t color) {
        y2_fill(p, x, y, w, h, color);
    }

    void line(int x, int y, const std::string &text, uint32_t color, y2_size size = Y2_NORMAL) {
        y2_text_sized(p, x, y, text.c_str(), color, size);
    }

    void header() {
        box(0, 0, 480, 360, night);
        line(16, 8, APP_NAME, ink);
    }

    void paint_status() {
        if (!y2_lit(p)) return;
        header();
        rounded(p, 20, 106, 440, 132, 16, card);
        const auto split = status_label.find('\n');
        line(39, 128, status_label.substr(0, split), ink);
        if (split != std::string::npos)
            line(39, 176, status_label.substr(split + 1), dim, Y2_SMALL);
        if (part >= 0) {
            box(39, 189, 402, 7, active);
            box(39, 189, 402 * std::min(100, part) / 100, 7, accent);
            line(39, 203, std::to_string(part) + "%", dim, Y2_SMALL);
        }
        line(24, 307, "Back to cancel", dim, Y2_SMALL);
        y2_present(p);
    }

    bool status(const char *label, int percent, int wait_ms) {
        auto now = Clock::now();
        if (status_label != label || (part != percent && now >= next_paint)) {
            status_label = label;
            part = percent;
            next_paint = now + std::chrono::milliseconds(100);
            if (!ending && !cancelled) paint_status();
        }
        const auto until = now + std::chrono::milliseconds(wait_ms);
        do {
            const auto time = std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count();
            const auto e = y2_wait(p, static_cast<int>(std::max<int64_t>(0, time)));
            if (e.kind == Y2_END) ending = true;
            if (e.kind == Y2_RELEASED && e.button == Y2_BACK) cancelled = true;
            if (e.kind == Y2_REDRAW && !ending && !cancelled) paint_status();
            if (e.kind == Y2_NOTHING) break;
        } while (Clock::now() < until && !ending && !cancelled);
        return !ending && !cancelled;
    }

    void video_card(const Video &v, const Picture &thumb, const char *duration, bool saved,
                    const std::string &note, const char *fallback = nullptr) {
        box(0, 0, 480, 360, night);
        line(21, 11, clip(v.channel, 420, Y2_SMALL), accent, Y2_SMALL);
        auto title = v.title;
        const auto font = y2_text_width(title.c_str(), Y2_NORMAL) > 810 ? Y2_SMALL : Y2_NORMAL;
        int lines = font == Y2_NORMAL ? 2 : 3;
        for (int row = 0; row < lines && !title.empty(); ++row) {
            auto fits = y2_text_fit(title.c_str(), 440, font);
            line(20, 39 + y2_line_height(font) * row,
                 row + 1 == lines ? clip(title, 440, font) : title.substr(0, fits), ink, font);
            title.erase(0, fits);
            if (!title.empty() && title[0] == ' ') title.erase(0, 1);
        }
        rounded(p, 20, 114, 192, 108, 10, card);
        if (!thumb.pixels.empty()) y2_image(p, 116 - thumb.width / 2, 168 - thumb.height / 2,
                                            thumb.width, thumb.height, thumb.pixels.data());
        else if (fallback) badge(p, fallback, 86, 138);
        line(235, 136, duration, ink, Y2_SMALL);
        line(235, 169, saved ? "Saved on this Y2" : note, dim, Y2_SMALL);
        rounded(p, 15, 239, 450, 51, 14, active);
        browse::icon(p, saved ? 2 : 3, 43, 264, accent);
        line(69, 264 - y2_line_height(Y2_NORMAL) / 2, saved ? "Play saved video" : "Download video", ink);
        box(20, 313, 440, 1, active);
        line(20, 324, saved ? "Select   Play" : "Select   Download", dim, Y2_SMALL);
        const char *hint = saved ? "Back   Videos" : "Next   Add to queue";
        line(460 - y2_text_width(hint, Y2_SMALL), 324, hint, dim, Y2_SMALL);
        y2_present(p);
    }

    std::string duration_label(const Video &v, int height, const char *suffix = " max") {
        char duration[48];
        if (v.duration >= 3600)
            snprintf(duration, sizeof(duration), "%d:%02d:%02d  /  %dp%s", v.duration / 3600,
                     v.duration / 60 % 60, v.duration % 60, height, suffix);
        else snprintf(duration, sizeof(duration), "%d:%02d  /  %dp%s", v.duration / 60, v.duration % 60, height, suffix);
        return duration;
    }

    bool handle_video(const y2_event &e, const Task &task, bool saved) {
        const auto &v = task.video;
        if (e.kind == Y2_END) { ending = true; return true; }
        if (e.kind == Y2_RELEASED && e.button == Y2_BACK) return true;
        if (e.kind != Y2_PRESSED) return false;
        if (e.button == Y2_SELECT) {
            if (saved) play_saved(v);
            else download(task);
            return true;
        }
        if (!saved && e.button == Y2_NEXT) {
            if (std::any_of(queue.begin(), queue.end(), [&](const Task &q) { return q.video.id == v.id; }))
                message("Download queue", "This video is already queued.");
            else if (queue.size() >= queue_limit) message("Download queue", "The queue is full.");
            else { queue.push_back(task); message("Download queue", "Added to the queue."); }
            return true;
        }
        return false;
    }

    bool download(const Task &task, bool quiet = false) {
        status_label.clear();
        y2_keep_awake(p, true);
        try {
            const Status report = [&](const char *label, int percent, int wait) {
                if (cancelled && std::string_view(label) == "Closing server job") {
                    if (y2_wait(p, 0).kind == Y2_END) ending = true;
                    return !ending;
                }
                return status(label, percent, wait);
            };
            fetch(task, report);
        } catch (...) {
            y2_keep_awake(p, false);
            if (cancelled) { cancelled = false; return false; }
            throw;
        }
        y2_keep_awake(p, false);
        queue.erase(std::remove_if(queue.begin(), queue.end(), [&](const Task &q) {
            return q.video.id == task.video.id;
        }), queue.end());
        if (!ending && !quiet) message("Saved video", "Ready in Saved videos.");
        cancelled = false;
        return true;
    }

    void downloads() {
        while (!ending) {
            if (queue.empty()) { message("Download queue", "Use Next on a video to queue it."); return; }
            std::vector<y2_item> rows{{"Download all", nullptr}};
            for (const auto &item : queue) rows.push_back({item.video.title.c_str(), "Queued"});
            auto i = menu("Download queue", rows);
            if (i < 0) return;
            if (i == 0) {
                while (!queue.empty() && !ending) {
                    const auto next = queue.front();
                    if (!download(next, true)) break;
                }
                if (queue.empty()) { message("Download queue", "Ready in Saved videos."); return; }
                continue;
            }
            --i;
            auto task = queue.at(static_cast<size_t>(i));
            auto op = menu("Queued video", {{"Download now", nullptr}, {"Remove from queue", nullptr}});
            if (op < 0) continue;
            if (op == 0) download(task);
            else queue.erase(queue.begin() + i);
            if (queue.empty()) return;
        }
    }

    static std::string timestamp(int64_t ms) {
        int sec = static_cast<int>(ms / 1000);
        char buf[24];
        if (sec >= 3600) snprintf(buf, sizeof(buf), "%d:%02d:%02d", sec / 3600, sec / 60 % 60, sec % 60);
        else snprintf(buf, sizeof(buf), "%d:%02d", sec / 60, sec % 60);
        return buf;
    }

    void library() {
        while (!ending) {
            auto saved = shelf.items();
            if (saved.empty()) { message("Saved videos", "Your downloaded videos will appear here."); return; }
            std::vector<y2_item> rows;
            std::vector<std::string> sizes;
            for (const auto &item : saved) {
                const auto ms = shelf.resume_ms(item.video);
                sizes.push_back(ms ? "Resume " + timestamp(ms) : size_label(item.bytes));
#ifdef Y2TUBE_SD
                if (!ms) sizes.back() = std::to_string(item.height) + "p / " + sizes.back();
#endif
            }
            for (size_t i = 0; i < saved.size(); ++i) rows.push_back({saved[i].video.title.c_str(), sizes[i].c_str()});
            auto i = menu("Saved videos", rows);
            if (i < 0) return;
            const auto &v = saved.at(static_cast<size_t>(i)).video;
            play_saved(v, true);
        }
    }

    void play_saved(const Video &v, bool library_menu = false) {
        int64_t start = shelf.resume_ms(v);
        if (library_menu || start) {
            auto time = timestamp(start);
            std::vector<y2_item> options;
            if (start) options = {{"Resume", time.c_str()}, {"Start over", nullptr}};
            else options.push_back({"Play video", nullptr});
            if (library_menu) options.push_back({"Delete video", nullptr});
            int choice = menu("Saved video", options);
            if (choice < 0) return;
            if (library_menu && choice == int(options.size()) - 1) {
                if (confirm("Delete video", v.title.c_str(), "Delete")) shelf.remove(v.id);
                return;
            }
            if (choice == 1) start = 0;
        }

        y2_working(p, start ? "Resuming video" : "Opening video", -1);
        bool failed = false;
        int64_t stored = -1;
        auto save = [&](int64_t ms) {
            if (ms < 0 || ms == stored) return;
            try {
                shelf.remember(v, ms);
                stored = ms;
                failed = false;
            } catch (const std::exception &) { failed = true; }
        };
        Playhead progress{start, save};
        Playback result;
        try {
            result = play(p, shelf.film(v.id), v.title, v.duration, progress);
        } catch (...) {
            save(progress.position);
            throw;
        }
        if (result == Playback::end) ending = true;
        if (result == Playback::complete && settings.cleanup) shelf.remove(v.id);
        else {
            save(result == Playback::complete || result == Playback::muted ? 0 : progress.position);
            if (failed && !ending) message("Playback position", "Could not save your position. Check free space.");
        }
    }

};
template<class App>
int launch() {
    reborn::theme(false);
    y2_program *program = y2_open();
    if (!program) return 1;
    const char *home = std::getenv("Y2_PROGRAM_DATA");
    if (!home || !*home) { y2_close(program); return 1; }
    try { App(program, home).run(); }
    catch (const std::exception &) { y2_message(program, APP_NAME, "Could not open app storage."); }
    y2_close(program);
    return 0;
}
}
