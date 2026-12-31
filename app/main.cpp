#include "browse.hpp"
#include "ui.hpp"

namespace {
using namespace tube;

struct Task { Video video; int preferred; };

class App final : public VideoApp<Task, Settings> {
    std::string key;
    Artwork artwork;
    std::string last_channel;
    std::map<std::string, int> positions;

public:
    App(y2_program *program, const char *home) : VideoApp(program, home), key(search_key(p)) {
        try { settings = load_settings(p); reborn::theme(settings.light); }
        catch (const std::exception &) {
            message("Settings", "Saved settings could not be read. Pair Y2Tube again in Settings.");
        }
    }

private:
    void open(int index) override {
        switch (index) {
        case 0: channels(); break;
        case 1: find_videos(); break;
        case 2: library(); break;
        case 3: downloads(); break;
        case 4: search(true); break;
        case 5: preferences(); break;
        }
    }

    void fetch(const Task &task, const Status &report) override {
        Client(settings).download(task.video, task.preferred, shelf, report, ending);
    }

    int home(int selected) override {
        const auto saved = shelf.items();
        uint64_t bytes = 0;
        for (const auto &item : saved) bytes += item.bytes;
        const std::string budget = size_label(bytes) + " / 100 GiB";
        const auto count = std::to_string(saved.size()), waiting = std::to_string(queue.size());
        return menu("Y2Tube", {
            {"Channels", nullptr}, {"Search", "YouTube / Catalog"}, {"Saved videos", count.c_str()},
            {"Download queue", waiting.c_str()}, {"Open catalog link", "ID or URL"},
            {"Settings", valid_token(settings.token) ? "" : "Pair device"}
        }, selected, budget, true);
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

    void details(const Video &v, bool channel_view = false, const Picture *existing = nullptr) {
        Picture thumb = existing ? *existing : Picture{};
        if (v.thumbnail && !channel_view) {
            const Progress progress = [&](uint64_t, uint64_t) { return status("Loading video details", -1, 0); };
            try { thumb = preview(Client(settings).thumbnail(v.id, progress)); }
            catch (const std::exception &) { /* A missing thumbnail must not block downloads. */ }
        }
        if (ending || cancelled) { cancelled = false; return; }
        const bool saved = shelf.has(v.id);
        const Task task{v, settings.quality};
        const auto duration = duration_label(v, settings.quality, " target");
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
                video_card(v, thumb, duration.c_str(), saved, "SD card • 10 GiB");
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
            if (handle_video(e, task, saved)) return;
        }
    }

    void preferences() {
        int selected = 0;
        while (!ending) {
            std::string quality = std::to_string(settings.quality) + "p";
            selected = menu("Y2Tube settings", {
                {"Pairing file from Internal Storage", nullptr}, {"Pairing file from SD card", nullptr},
                {"API server", nullptr}, {"Preferred resolution", quality.c_str()},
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
                revised.quality = settings.quality == 240 ? 360 : settings.quality == 360 ? 480 :
                                  settings.quality == 480 ? 720 : settings.quality == 720 ? 1080 : 240;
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

int main() { return tube::launch<App>(); }
