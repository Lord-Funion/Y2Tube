#include "client.hpp"
#include "browse.hpp"
#include "player.hpp"
#include "media.hpp"
#include "reborn.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tube;
using Clock = std::chrono::steady_clock;

using reborn::rounded;
const auto &ink = reborn::colors.text, &dim = reborn::colors.muted, &accent = reborn::colors.accent;
const auto &night = reborn::colors.background, &card = reborn::colors.subtle, &active = reborn::colors.focus;
constexpr size_t queue_limit = 8;

std::string clip(const std::string &text, int width, y2_size size) {
    if (y2_text_width(text.c_str(), size) <= width) return text;
    return text.substr(0, y2_text_fit(text.c_str(), width - y2_text_width("…", size), size)) + "…";
}

struct Task { Video video; int height; media::File remote{}; };

// Dimensions and pixel order match tools/icons.cjs and y2_image.
void badge(y2_program *p, int which, int x, int y, bool small = false) {
    static std::vector<uint32_t> marks[3];
    auto &pixels = marks[which];
    if (pixels.empty()) {
        const char *paths[] = {"assets/y2tube.bgra", "assets/jellyfin.bgra", "assets/plex.bgra"};
        std::ifstream input(paths[which], std::ios::binary);
        pixels.resize(28 * 28 + 60 * 60);
        if (!input.read(reinterpret_cast<char *>(pixels.data()), pixels.size() * 4)) {
            pixels.clear();
            return;
        }
    }
    const int size = small ? 28 : 60;
    y2_image(p, x, y, size, size, pixels.data() + (small ? 0 : 28 * 28));
}

class App {
    y2_program *p;
    Settings settings;
    std::string key;
    Shelf shelf;
    Artwork artwork;
    std::string last_channel;
    std::map<std::string, int> positions;
    std::vector<Task> queue;
    bool ending = false, cancelled = false;
    std::string status_label;
    int part = -1;
    Clock::time_point next_paint;

public:
    App(y2_program *program, const char *home) : p(program), key(search_key(p)), shelf(home) {
        try { settings = load_settings(p); reborn::theme(settings.light); }
        catch (const std::exception &) {
            message("Settings", "Saved settings could not be read. Pair Y2Tube again in Settings.");
        }
    }

    void run() {
        int selected = 0;
        while (!ending) {
            selected = home(selected);
            try {
                switch (selected) {
                case 0: channels(); break;
                case 1: find_videos(); break;
                case 2: library(); break;
                case 3: downloads(); break;
                case 4: servers(); break;
                case 5: preferences(); break;
                default: return;
                }
            } catch (const Json::exception &) {
                if (!ending && !cancelled) message("Y2Tube", "The service returned an invalid response.");
            } catch (const std::exception &error) {
                if (!ending && !cancelled) message("Y2Tube", error.what());
            }
            cancelled = false;
        }
    }

private:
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
                if (main_menu) badge(p, 0, 16, 5, true);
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
                    if (main_menu) browse::icon(p, i == 4 ? 6 : i, 36, y + 26, i == selected ? accent : dim);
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
        line(16, 8, "Y2Tube", ink);
    }

    int home(int selected) {
        const auto saved = shelf.items();
        uint64_t bytes = 0;
        for (const auto &item : saved) bytes += item.bytes;
        const std::string budget = size_label(bytes) + " / 512 MiB";
        const auto count = std::to_string(saved.size()), waiting = std::to_string(queue.size());
        return menu("Y2Tube", {
            {"Channels", nullptr}, {"Search", "YouTube / Catalog"}, {"Saved videos", count.c_str()},
            {"Download queue", waiting.c_str()}, {"Media servers", "Jellyfin / Plex"},
            {"Settings", valid_token(settings.token) ? "" : "Pair device"}
        }, selected, budget, true);
    }

    void paint_status() {
        if (!y2_lit(p)) return;
        header();
        rounded(p, 20, 106, 440, 132, 16, card);
        line(39, 128, status_label, ink);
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

    int choose_service(int selected) {
        const auto jelly = media::load(p, media::Service::jellyfin);
        const auto plex = media::load(p, media::Service::plex);
        const char *titles[] = {"Y2Tube", "Jellyfin", "Plex"};
        const std::string captions[] = {"Search, links and catalog",
            jelly.token.empty() ? "Sign in with Quick Connect" : jelly.label,
            plex.token.empty() ? "Link your Plex account" : plex.label};
        for (bool draw = true; !ending;) {
            if (draw && y2_lit(p)) {
                box(0, 0, 480, 360, night);
                line(19, 10, "Media servers", ink);
                for (int i = 0; i < 3; ++i) {
                    const int y = 50 + 88 * i;
                    if (i == selected) rounded(p, 10, y, 460, 83, 15, active);
                    badge(p, i, 24, y + 11);
                    line(103, y + 11, titles[i], ink);
                    line(104, y + 45, clip(captions[i], 322, Y2_SMALL), dim, Y2_SMALL);
                    line(440, y + 23, "›", i == selected ? accent : dim);
                }
                box(20, 321, 440, 1, active);
                line(20, 328, "Select   Open", dim, Y2_SMALL);
                line(363, 328, "Back   Exit", dim, Y2_SMALL);
                y2_present(p);
            }
            auto e = y2_wait(p, -1);
            draw = e.kind == Y2_REDRAW;
            if (e.kind == Y2_END) ending = true;
            if (e.kind == Y2_RELEASED && e.button == Y2_BACK) break;
            if (e.kind != Y2_PRESSED) continue;
            if (e.button == Y2_SELECT) return selected;
            if (e.button == Y2_WHEEL_ON && selected < 2) { ++selected; draw = true; }
            if (e.button == Y2_WHEEL_BACK && selected > 0) { --selected; draw = true; }
        }
        return -1;
    }

    void server_library(const media::Account &a) {
        struct Level { std::string id, title; int offset, cursor; };
        std::vector<Level> stack{{"", media::name(a.service), 0, 0}};
        while (!ending && !cancelled && !stack.empty()) {
            auto &level = stack.back();
            auto items = media::browse(a, level.id, level.offset, [&](uint64_t, uint64_t) {
                return status("Loading library", -1, 0);
            });
            std::vector<y2_item> rows;
            for (const auto &item : items.entries) rows.push_back({item.title.c_str(), item.note.c_str()});
            if (items.more) rows.push_back({"More results", "Next page"});
            if (level.offset) rows.push_back({"Previous page", nullptr});
            if (rows.empty()) {
                message("Media servers", "No videos in this folder.");
                stack.pop_back();
                continue;
            }
            while (!ending && !cancelled) {
                int selected = menu(level.title.c_str(), rows, level.cursor, media::name(a.service));
                if (selected < 0) { stack.pop_back(); break; }
                level.cursor = selected;
                if (selected >= static_cast<int>(items.entries.size())) {
                    level.offset += (items.more && selected == static_cast<int>(items.entries.size())) ? 24 : -24;
                    level.cursor = 0;
                    break;
                }
                const auto &item = items.entries[selected];
                if (item.folder) {
                    if (stack.size() >= 16) throw std::runtime_error("Too many nested folders.");
                    stack.push_back({item.id, item.title, 0, 0});
                    break;
                }
                try {
                    const Progress check = [&](uint64_t, uint64_t) { return status("Opening video", -1, 0); };
                    auto m = media::movie(a, item, settings.quality, check);
                    Picture thumb;
                    try { thumb = preview(media::thumbnail(a, m, check)); }
                    catch (const std::exception &) { /* Artwork is optional. */ }
                    if (!ending && !cancelled) details(m.video, true, &thumb, &m.file);
                } catch (const Json::exception &) {
                    if (!cancelled) message(media::name(a.service), "Missing or invalid video information.");
                } catch (const std::exception &e) {
                    if (!cancelled) message(media::name(a.service), e.what());
                }
                cancelled = false;
            }
        }
    }

    std::vector<media::Server> await_code(const media::Login &login) {
        const bool plex = login.pending.service == media::Service::plex;
        auto deadline = Clock::now() + std::chrono::minutes(plex ? 14 : 4);
        auto poll = Clock::now() + std::chrono::seconds(4);
        for (bool draw = true; !ending && !cancelled;) {
            if (draw && y2_lit(p)) {
                box(0, 0, 480, 360, night);
                badge(p, plex ? 2 : 1, 210, 22);
                reborn::center(p, 240, 111, plex ? "Link Plex" : "Jellyfin Quick Connect", ink, Y2_NORMAL);
                reborn::center(p, 240, 150, plex ? "On your phone, open plex.tv/link" :
                    "In Jellyfin, open Profile → Quick Connect", dim, Y2_SMALL);
                rounded(p, 72, 180, 336, 68, 14, active);
                std::string spaced;
                for (char c : login.code) { if (!spaced.empty()) spaced += "  "; spaced += c; }
                reborn::center(p, 240, 214, spaced, ink, Y2_NORMAL);
                reborn::center(p, 240, 276, "Waiting for approval", accent, Y2_SMALL);
                box(20, 319, 440, 1, active);
                line(20, 327, "Select   Check now", dim, Y2_SMALL);
                line(336, 327, "Back   Cancel", dim, Y2_SMALL);
                y2_present(p);
            }
            auto e = y2_wait(p, 200);
            draw = e.kind == Y2_REDRAW;
            if (e.kind == Y2_END) { ending = true; break; }
            if (e.kind == Y2_RELEASED && e.button == Y2_BACK) break;
            if (Clock::now() >= deadline) throw std::runtime_error("Code expired. Please sign in again.");
            if (Clock::now() < poll && !(e.kind == Y2_PRESSED && e.button == Y2_SELECT)) continue;
            auto choices = media::finish(login, [&](uint64_t, uint64_t) {
                auto event = y2_wait(p, 0);
                if (event.kind == Y2_END) ending = true;
                if (event.kind == Y2_RELEASED && event.button == Y2_BACK) cancelled = true;
                if (event.kind == Y2_REDRAW) draw = true;
                return !ending && !cancelled;
            });
            if (!choices.empty()) return choices;
            poll = Clock::now() + std::chrono::seconds(4);
        }
        return {};
    }

    void clear_queue(media::Service service) {
        queue.erase(std::remove_if(queue.begin(), queue.end(), [&](const Task &q) {
            return !q.remote.path.empty() && q.remote.service == service;
        }), queue.end());
    }

    void sign_in(media::Service service, const media::Account &previous) {
        char address[321] = {};
        if (service == media::Service::jellyfin) {
            const auto base = previous.base.empty() ? media::jelly_address(p) : previous.base;
            std::snprintf(address, sizeof(address), "%s", base.c_str());
            if (!enter("Jellyfin server URL", address, sizeof(address))) return;
            std::string url = address;
            while (!url.empty() && url.back() == '/') url.pop_back();
            if (!media::valid_base(url)) throw std::runtime_error("Use HTTPS or a private LAN IP with a port.");
            if (url.compare(0, 7, "http://") == 0 &&
                !confirm("Unencrypted connection", "HTTP exposes your Jellyfin login token and videos to this network. Use only on a trusted home network.", "Use HTTP")) return;
        }
        const Progress check = [&](uint64_t, uint64_t) { return status("Connecting to server", -1, 0); };
        auto login = media::begin(p, service, address, check);
        auto choices = await_code(login);
        if (choices.empty() || ending || cancelled) return;
        int index = 0;
        if (service == media::Service::plex) {
            std::vector<y2_item> rows;
            for (auto &server : choices) rows.push_back({server.account.label.c_str(), "HTTPS"});
            index = menu("Choose Plex server", rows);
            if (index < 0) return;
        }
        status_label.clear();
        auto account = media::connect(choices.at(index), check);
        if (ending || cancelled) return;
        media::save(p, account);
        clear_queue(service);
    }

    void servers() {
        int index = 1;
        while (!ending) {
            index = choose_service(index);
            if (index < 0) return;
            if (!index) { find_videos(); continue; }
            auto service = index == 1 ? media::Service::jellyfin : media::Service::plex;
            while (!ending) {
                auto current = media::load(p, service);
                if (current.token.empty()) {
                    sign_in(service, current);
                    if (ending || cancelled || media::load(p, service).token.empty()) break;
                    continue;
                }
                auto action = menu(media::name(service), {{"Browse libraries", current.label.c_str()},
                    {"Change server or account", nullptr}, {"Forget account", nullptr}});
                if (action < 0) break;
                if (action == 0) server_library(current);
                if (action == 1) sign_in(service, current);
                if (action == 2 && confirm("Forget account", "Remove this login and its queued items from the Y2? Saved videos will stay.", "Forget")) {
                    media::forget(p, service);
                    clear_queue(service);
                    break;
                }
                cancelled = false;
            }
            cancelled = false;
        }
    }

    void key_settings() {
        const auto action = menu("YouTube search key", {
            {"Import from Internal Storage", nullptr}, {"Forget search key", nullptr}
        });
        if (action == 0) {
            key = import_key(p);
            message("Key imported", "Delete Y2Tube-search-key.txt from Internal Storage. Search terms and this key go directly to Google.");
        } else if (action == 1 && confirm("Forget key", "Remove the key from this app?", "Forget")) {
            store_key(p, "");
            key.clear();
        }
    }

    void find_videos() {
        const auto action = menu("Search", {
            {"Search YouTube", nullptr}, {"Search catalog", "Offline downloads"},
            {"Saved links", "YouTube"}, {"Open catalog link", "ID or URL"}
        });
        if (action < 0) return;
        if (action == 3) { search(true); return; }
        if (action == 1) { search(false); return; }
        if (key.empty()) key_settings();
        if (ending || key.empty()) return;
        const bool bookmarks = action == 2;
        char query[121] = "";
        if (!bookmarks && !enter("Search YouTube", query, sizeof(query))) return;
        std::string token;
        const Progress lookup = [&](uint64_t, uint64_t) {
            return status("Looking up YouTube videos", -1, 0);
        };
        auto ids = load_links(p);
        while (!ending) {
            status_label.clear();
            auto page = bookmarks ? youtube_links(key, ids, lookup) : youtube_search(key, query, token, lookup);
            if (ending || cancelled) return;
            if (page.links.empty()) {
                message("YouTube", bookmarks ? "No available saved links. Use Select on a search result to save one."
                                              : "No results for that search.");
                return;
            }
            std::vector<std::string> channels;
            for (const auto &hit : page.links) channels.push_back(clip(hit.channel, 148, Y2_SMALL));
            std::vector<y2_item> rows;
            for (size_t i = 0; i < page.links.size(); ++i)
                rows.push_back({page.links[i].title.c_str(), channels[i].c_str()});
            if (!page.next.empty()) rows.push_back({"More results", nullptr});
            if (!page.previous.empty()) rows.push_back({"Previous page", nullptr});
            int selected = 0;
            while (!ending) {
                selected = menu(bookmarks ? "YouTube saved links" : "YouTube results", rows, selected);
                if (selected < 0) return;
                const auto index = static_cast<size_t>(selected);
                if (index >= page.links.size()) {
                    token = index == page.links.size() && !page.next.empty() ? page.next : page.previous;
                    break;
                }
                if (link_details(page.links[index], ids) && bookmarks) break;
            }
        }
    }

    bool link_details(const Link &hit, std::vector<std::string> &ids) {
        Picture thumb;
        if (!hit.thumbnail.empty()) {
            try {
                thumb = preview(youtube_thumbnail(hit, [&](uint64_t, uint64_t) {
                    return status("Loading YouTube thumbnail", -1, 0);
                }));
            } catch (const std::exception &) { /* Titles and links still work without artwork. */ }
        }
        if (ending || cancelled) { cancelled = false; return false; }
        auto found = std::find(ids.begin(), ids.end(), hit.id);
        const bool saved = found != ids.end();
        const bool paired = valid_token(settings.token);
        bool ready = false, known = false, can_add = false;
        if (paired && !hit.channel_id.empty()) {
            try {
                // Load the directory without disclosing which search result was opened.
                auto grants = Client(settings).permissions([&](uint64_t, uint64_t) {
                    return status("Checking channel permissions", -1, 0);
                });
                ready = true;
                can_add = grants.can_add;
                known = std::any_of(grants.channels.begin(), grants.channels.end(),
                                    [&](const Grant &g) { return g.id == hit.channel_id; });
            } catch (const std::exception &) { /* Bookmarking still works when the catalog is offline. */ }
        }
        if (ending || cancelled) { cancelled = false; return false; }
        const bool enabled = known || can_add;
        bool permit = false;
        for (bool draw = true; !ending;) {
            if (draw && y2_lit(p)) {
                box(0, 0, 480, 360, night);
                line(20, 12, clip(hit.channel, 440, Y2_NORMAL), ink);
                line(21, 45, "youtu.be/" + hit.id, dim, Y2_SMALL);
                if (!thumb.pixels.empty()) y2_image(p, 20, 76, thumb.width, thumb.height, thumb.pixels.data());
                int x = thumb.pixels.empty() ? 20 : 227;
                auto text = hit.title;
                for (int row = 0; row < 4 && !text.empty(); ++row) {
                    auto fits = y2_text_fit(text.c_str(), 460 - x, Y2_SMALL);
                    line(x, 81 + row * 24, row == 3 ? clip(text, 460 - x, Y2_SMALL)
                                                    : text.substr(0, fits), ink, Y2_SMALL);
                    text.erase(0, fits);
                    if (!text.empty() && text.front() == ' ') text.erase(0, 1);
                }
                if (!permit) rounded(p, 12, 200, 456, 49, 13, active);
                browse::icon(p, 4, 40, 224, permit ? dim : accent);
                line(67, 224 - y2_line_height(Y2_NORMAL) / 2, saved ? "Remove saved link" : "Save link", ink);
                if (permit) rounded(p, 12, 254, 456, 69, 13, active);
                if (enabled) {
                    browse::icon(p, 3, 40, 288, permit ? accent : dim);
                    if (known) {
                        line(67, 262, "Open download", ink);
                        line(68, 294, "Channel already in your catalog", dim, Y2_SMALL);
                    } else {
                        line(67, 265, "I have permission to download", ink, Y2_SMALL);
                        line(67, 290, "from this channel", ink, Y2_SMALL);
                    }
                    line(20, 330, permit && !known ? "Adds this channel for offline playback" :
                         "Select to open   /   Back to return", dim, Y2_SMALL);
                } else {
                    line(21, 271, !paired ? "Pair your catalog in Settings." :
                         hit.channel_id.empty() ? "Channel ID unavailable." :
                         !ready ? "Channel permissions unavailable." :
                         "Channel additions are off for this pairing.", dim, Y2_SMALL);
                }
                y2_present(p);
            }
            auto e = y2_wait(p, -1);
            draw = e.kind == Y2_REDRAW;
            if (e.kind == Y2_END) ending = true;
            if (e.kind == Y2_RELEASED && e.button == Y2_BACK) return false;
            if (e.kind != Y2_PRESSED) continue;
            if (enabled && (e.button == Y2_WHEEL_ON || e.button == Y2_WHEEL_BACK)) {
                permit = e.button == Y2_WHEEL_ON;
                draw = true;
            }
            if (e.button != Y2_SELECT) continue;
            if (permit) {
                status_label.clear();
                auto video = Client(settings).from_search(hit, !known, [&](uint64_t, uint64_t) {
                    return status(known ? "Opening video" : "Checking video and channel", -1, 0);
                });
                if (!cancelled && !ending) {
                    last_channel = hit.channel_id;
                    details(video, true, &thumb);
                }
                cancelled = false;
                return false;
            }
            if (saved) ids.erase(found);
            else ids.push_back(hit.id);
            save_links(p, ids);
            message("YouTube", saved ? "Link removed." : "Added to Search > Saved links.");
            return true;
        }
        return false;
    }

    void manage_permissions() {
        if (!valid_token(settings.token)) {
            message("Channel permissions", "Pair Y2Tube in Settings first.");
            return;
        }
        const Progress check = [&](uint64_t, uint64_t) {
            return status("Loading permissions", -1, 0);
        };
        auto grants = Client(settings).permissions(check);
        std::vector<y2_item> rows;
        for (const auto &g : grants.channels)
            rows.push_back({g.name.c_str(), g.removable ? "Remove" : "Server"});
        if (rows.empty()) {
            message("Channel permissions", "Open a YouTube search result to add a channel you have permission to download from.");
            return;
        }
        int selected = menu("Channel permissions", rows);
        if (selected < 0) return;
        const auto &grant = grants.channels.at(selected);
        if (!grant.removable) {
            message("Channel permissions", "This channel is managed on your catalog server.");
            return;
        }
        auto prompt = "Stop new downloads from " + grant.name + "? Saved videos will stay on your player.";
        if (!confirm("Remove permission", prompt.c_str(), "Remove")) return;
        Client(settings).revoke(grant, [&](uint64_t, uint64_t) {
            return status("Removing permission", -1, 0);
        });
        positions.erase(grant.id);
        if (last_channel == grant.id) last_channel.clear();
        message("Channel permissions", "Permission removed for this pairing.");
    }

    void channels() {
        if (!valid_token(settings.token)) {
            message("Pair Y2Tube", "Import Y2Tube-settings.json in Settings to browse your channels.");
            return;
        }
        status_label.clear();
        auto creators = Client(settings).channels([&](uint64_t, uint64_t) {
            return status("Loading channels", -1, 0);
        });
        if (ending || cancelled) return;
        if (creators.empty()) {
            message("Channels", "No channels have videos in your catalog yet. Search still finds individual videos.");
            return;
        }
        int cursor = 0, first = 0, count = static_cast<int>(creators.size());
        for (int i = 0; i < count; ++i) if (creators[i].id == last_channel) cursor = i;
        for (bool draw = true; !ending;) {
            if (draw && y2_lit(p)) {
                first = std::clamp(first, std::max(0, cursor - 2), cursor);
                browse::directory(p, creators, first, cursor);
            }
            const auto e = y2_wait(p, -1);
            draw = e.kind == Y2_REDRAW;
            if (e.kind == Y2_END) ending = true;
            if (e.kind == Y2_RELEASED && e.button == Y2_BACK) return;
            if (e.kind != Y2_PRESSED) continue;
            if (e.button == Y2_WHEEL_ON || e.button == Y2_WHEEL_BACK) {
                cursor = std::clamp(cursor + (e.button == Y2_WHEEL_ON ? 1 : -1), 0, count - 1);
                draw = true;
            }
            last_channel = creators[cursor].id;
            if (e.button == Y2_SELECT || e.button == Y2_PLAY) {
                try { uploads(creators[cursor], e.button == Y2_PLAY); }
                catch (const std::exception &error) {
                    if (!ending && !cancelled) message("Channels", error.what());
                }
                artwork.show({});
                cancelled = false;
                draw = true;
            }
        }
    }

    void uploads(Channel &creator, bool latest) {
        int &position = positions[creator.id];
        int cursor = latest ? 0 : std::clamp(position, 0, creator.count - 1), first = cursor;
        Uploads page{-1, 0, {}};
        std::vector<std::string> saved;
        auto update_saved = [&] {
            saved.clear();
            for (const auto &item : shelf.items()) saved.push_back(item.video.id);
        };
        update_saved();
        bool draw = true, refresh = true;
        while (!ending) {
            if (page.offset != cursor / 24 * 24) {
                status_label.clear();
                page = Client(settings).uploads(creator, cursor / 24 * 24, [&](uint64_t, uint64_t) {
                    return status("Loading uploads", -1, 0);
                });
                if (cancelled || ending) return;
                creator.count = page.total;
                if (!page.total) { message("Channels", "No videos are available right now."); return; }
                cursor = std::min(cursor, page.total - 1);
                if (page.items.empty()) continue; // The last page shrank since the previous visit.
                refresh = true;
            }
            if (!latest) position = cursor;
            if (refresh) {
                const int last = page.offset + static_cast<int>(page.items.size()) - 1;
                first = std::clamp(first, std::max(page.offset, cursor - 3),
                                   std::min(cursor, std::max(page.offset, last - 3)));
                std::vector<std::string> ids{page.items[cursor - page.offset].id};
                for (int i = first; !latest && i <= std::min(first + 3, last); ++i)
                    if (i != cursor) ids.push_back(page.items[i - page.offset].id);
                artwork.show(std::move(ids));
                refresh = false;
                draw = true;
            }
            if (!latest && draw && y2_lit(p)) browse::videos(p, creator, page, first, cursor, saved, artwork);
            auto e = latest ? y2_event{Y2_PRESSED, Y2_SELECT} : y2_wait(p, 90);
            draw = artwork.changed() || e.kind == Y2_REDRAW;
            if (e.kind == Y2_END) ending = true;
            if (e.kind == Y2_RELEASED && e.button == Y2_BACK) return;
            if (e.kind != Y2_PRESSED) continue;
            if (e.button == Y2_SELECT) {
                const auto &video = page.items.at(cursor - page.offset);
                artwork.show({video.id});
                try { details(video, true); }
                catch (const std::exception &error) {
                    if (!ending && !cancelled) message("Video", error.what());
                }
                cancelled = false;
                if (latest || ending) return;
                update_saved();
                refresh = true;
                continue;
            }
            int delta = 0;
            if (e.button == Y2_WHEEL_ON) delta = 1;
            if (e.button == Y2_WHEEL_BACK) delta = -1;
            if (e.button == Y2_NEXT && page.total > 24) delta = 24;
            if (e.button == Y2_PREVIOUS && page.total > 24) delta = -24;
            if (e.button == Y2_PLAY) delta = -cursor;
            int target = std::clamp(cursor + delta, 0, page.total - 1);
            if (target != cursor) { cursor = target; refresh = true; }
        }
    }

    void search(bool exact) {
        if (!valid_token(settings.token)) {
            message("Pair Y2Tube", "Import Y2Tube-settings.json from Internal Storage or SD in Settings.");
            return;
        }
        char input[241] = "";
        if (!enter(exact ? "Video ID or link" : "Search catalog", input, sizeof(input))) return;
        Client client(settings);
        status_label.clear();
        const Progress progress = [&](uint64_t, uint64_t) { return status("Looking up videos", -1, 0); };
        if (exact) {
            auto id = video_id(input);
            if (id.empty()) { message("Invalid link", "Enter a YouTube URL or an 11-character video ID."); return; }
            auto video = client.info(id, progress);
            if (!ending && !cancelled) details(video);
            return;
        }
        int offset = 0;
        while (!ending) {
            bool more = false;
            auto videos = client.search(input, offset, more, progress);
            if (ending || cancelled) return;
            if (videos.empty()) { message("Search catalog", "No matches in this catalog."); return; }
            std::vector<y2_item> choices;
            for (const auto &video : videos) choices.push_back({video.title.c_str(), video.channel.c_str()});
            if (more) choices.push_back({"More results", nullptr});
            if (offset) choices.push_back({"Previous page", nullptr});
            int selected = 0;
            while (!ending) {
                selected = menu("Search results", choices, selected);
                if (selected < 0) return;
                auto index = static_cast<size_t>(selected);
                if (index >= videos.size()) {
                    offset += more && index == videos.size() ? 24 : -24;
                    break;
                }
                details(videos[index]);
            }
        }
    }

    void channel_details(const Video &v, const Picture &thumb, const char *duration, bool saved,
                         const media::File *remote) {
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
        else if (remote) badge(p, remote->service == media::Service::plex ? 2 : 1, 86, 138);
        line(235, 136, duration, ink, Y2_SMALL);
        line(235, 169, saved ? "Saved on this Y2" : !remote ? "256 MiB limit" :
             remote->size ? size_label(remote->size) : "Jellyfin conversion", dim, Y2_SMALL);
        rounded(p, 15, 239, 450, 51, 14, active);
        browse::icon(p, saved ? 2 : 3, 43, 264, accent);
        line(69, 264 - y2_line_height(Y2_NORMAL) / 2, saved ? "Play saved video" : "Download video", ink);
        box(20, 313, 440, 1, active);
        line(20, 324, saved ? "Select   Play" : "Select   Download", dim, Y2_SMALL);
        const char *hint = saved ? "Back   Videos" : "Next   Add to queue";
        line(460 - y2_text_width(hint, Y2_SMALL), 324, hint, dim, Y2_SMALL);
        y2_present(p);
    }

    void details(const Video &v, bool channel_view = false, const Picture *existing = nullptr,
                 const media::File *remote = nullptr) {
        Picture thumb = existing ? *existing : Picture{};
        if (v.thumbnail && !channel_view) {
            const Progress progress = [&](uint64_t, uint64_t) { return status("Loading video details", -1, 0); };
            try { thumb = preview(Client(settings).thumbnail(v.id, progress)); }
            catch (const std::exception &) { /* A missing thumbnail must not block downloads. */ }
        }
        if (ending || cancelled) { cancelled = false; return; }
        const int height = quality_for(v, settings.quality);
        const bool saved = shelf.has(v.id);
        const Task task{v, height, remote ? *remote : media::File{}};
        char duration[48];
        if (v.duration >= 3600)
            snprintf(duration, sizeof(duration), "%d:%02d:%02d  /  %dp max", v.duration / 3600,
                     v.duration / 60 % 60, v.duration % 60, height);
        else snprintf(duration, sizeof(duration), "%d:%02d  /  %dp max", v.duration / 60, v.duration % 60, height);
        bool waiting = channel_view && !existing;
        for (bool draw = true;;) {
            if (waiting) {
                if (auto image = artwork.get(v.id)) {
                    thumb = *image;
                    waiting = false;
                    draw = true;
                }
            }
            if (draw && y2_lit(p) && channel_view) {
                channel_details(v, thumb, duration, saved, remote);
            } else if (draw && y2_lit(p)) {
                header();
                const int left = thumb.pixels.empty() ? 22 : 225;
                if (!thumb.pixels.empty()) y2_image(p, 20, 79, thumb.width, thumb.height, thumb.pixels.data());
                auto top = clip(v.title, 454 - left, Y2_NORMAL);
                auto first_size = y2_text_fit(v.title.c_str(), 454 - left, Y2_NORMAL);
                if (v.title != top && first_size && first_size < v.title.size()) {
                    line(left, 82, v.title.substr(0, first_size), ink);
                    line(left, 112, clip(v.title.substr(first_size), 454 - left, Y2_NORMAL), ink);
                } else line(left, 98, top, ink);
                line(left, 145, clip(v.channel, 454 - left, Y2_SMALL), dim, Y2_SMALL);
                line(left, 169, duration, dim, Y2_SMALL);
                rounded(p, 20, 241, 440, 45, 13, active);
                line(35, 247, saved ? "Play saved video" : "Download video", ink);
                if (!saved) line(24, 306, "Select downloads now     Next adds to queue", dim, Y2_SMALL);
                y2_present(p);
            }
            const auto e = y2_wait(p, waiting ? 90 : -1);
            draw = e.kind == Y2_REDRAW;
            if (e.kind == Y2_END) { ending = true; return; }
            if (e.kind == Y2_RELEASED && e.button == Y2_BACK) return;
            if (e.kind != Y2_PRESSED) continue;
            if (e.button == Y2_SELECT) {
                if (saved) play_saved(v);
                else download(task);
                return;
            }
            if (!saved && e.button == Y2_NEXT) {
                if (std::any_of(queue.begin(), queue.end(), [&](const Task &q) { return q.video.id == v.id; }))
                    message("Download queue", "This video is already queued.");
                else if (queue.size() >= queue_limit) message("Download queue", "The queue is full.");
                else { queue.push_back(task); message("Download queue", "Added to the queue."); }
                return;
            }
        }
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
            if (task.remote.path.empty()) Client(settings).download(task.video, task.height, shelf, report, ending);
            else media::download(p, task.video, task.remote, shelf, report);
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

    void library() {
        while (!ending) {
            auto saved = shelf.items();
            if (saved.empty()) { message("Saved videos", "Your downloaded videos will appear here."); return; }
            std::vector<y2_item> rows;
            std::vector<std::string> sizes;
            for (const auto &item : saved) sizes.push_back(size_label(item.bytes));
            for (size_t i = 0; i < saved.size(); ++i) rows.push_back({saved[i].video.title.c_str(), sizes[i].c_str()});
            auto i = menu("Saved videos", rows);
            if (i < 0) return;
            const auto &v = saved.at(static_cast<size_t>(i)).video;
            int chosen = menu("Saved video", {{"Play video", nullptr}, {"Delete video", nullptr}});
            if (chosen == 0) play_saved(v);
            if (chosen == 1 && confirm("Delete video", v.title.c_str(), "Delete")) shelf.remove(v.id);
        }
    }

    void play_saved(const Video &v) {
        y2_working(p, "Opening video", -1);
        const auto result = play(p, shelf.film(v.id), v.title, v.duration);
        if (result == Playback::end) ending = true;
        if (result == Playback::complete && settings.cleanup) shelf.remove(v.id);
    }

    void preferences() {
        int selected = 0;
        while (!ending) {
            std::string quality = std::to_string(settings.quality) + "p";
            selected = menu("Y2Tube settings", {
                {"Pairing file from Internal Storage", nullptr}, {"Pairing file from SD card", nullptr},
                {"API server", nullptr}, {"Download resolution", quality.c_str()},
                {"Delete after playback", settings.cleanup ? "On" : "Off"},
                {"YouTube search key", key.empty() ? "Set up" : "Imported"},
                {"Theme", settings.light ? "Reborn Light" : "Reborn"},
                {"Channel permissions", nullptr}
            }, selected);
            if (selected < 0) return;
            if (selected == 5) { key_settings(); continue; }
            if (selected == 7) { manage_permissions(); continue; }
            auto revised = settings;
            if (selected < 2) {
                revised = read_pairing(p, selected == 0 ? "internal/Y2Tube-settings.json" : "sd/Y2Tube-settings.json", settings);
            } else if (selected == 2) {
                char server[273];
                snprintf(server, sizeof(server), "%s", settings.api.c_str());
                if (!enter("API server URL", server, sizeof(server))) continue;
                if (!valid_server(server)) {
                    message("Invalid API server", "Use an HTTPS address ending in /y2tube.");
                    continue;
                }
                if (settings.api != server) revised.token.clear();
                revised.api = server;
            } else if (selected == 3) {
                revised.quality = settings.quality == 240 ? 360 : settings.quality == 360 ? 480 : 240;
            } else if (selected == 6) revised.light = !settings.light;
            else revised.cleanup = !settings.cleanup;
            save_settings(p, revised);
            if (settings.api != revised.api || settings.token != revised.token) {
                queue.clear();
                positions.clear();
                last_channel.clear();
            }
            settings = std::move(revised);
            reborn::theme(settings.light);
            if (selected < 2) message("Y2Tube paired", "Pairing saved locally. You can remove the setup file from storage.");
        }
    }
};
}

int main() {
    reborn::theme(false);
    y2_program *program = y2_open();
    if (!program) return 1;
    const char *home = std::getenv("Y2_PROGRAM_DATA");
    if (!home || !*home) { y2_close(program); return 1; }
    try { App(program, home).run(); }
    catch (const std::exception &) { y2_message(program, "Y2Tube", "Could not open app storage."); }
    y2_close(program);
    return 0;
}
