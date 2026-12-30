#include "media.hpp"
#include "ui.hpp"
#include <memory>

namespace {
using namespace tube;
using media::Service;

struct Options {
    int quality = 360;
    bool cleanup = true;
    bool light = false;
};

struct Task { Video video; media::File remote; };

const char *mark(Service service) {
    return service == Service::plex ? "assets/plex.bgra" : "assets/jellyfin.bgra";
}

class App final : public VideoApp<Task, Options> {
public:
    App(y2_program *program, const char *home) : VideoApp(program, home) {
        size_t n = 0;
        std::unique_ptr<char, decltype(&free)> raw(y2_load(p, "settings.json", &n), free);
        if (!raw) return;
        try {
            if (n > 4096) throw std::runtime_error("Invalid settings");
            auto j = Json::parse(raw.get(), raw.get() + n);
            Options opts{j.at("quality").get<int>(), j.at("delete_after_playback").get<bool>(),
                         j.at("light_theme").get<bool>()};
            if (!valid_height(opts.quality)) throw std::runtime_error("Invalid resolution");
            settings = opts;
            reborn::theme(settings.light);
        } catch (const std::exception &) {
            message("Settings", "Could not load preferences. Using defaults for this session.");
        }
    }

private:
    void open(int index) override {
        switch (index) {
        case 0: server(Service::plex); break;
        case 1: server(Service::jellyfin); break;
        case 2: library(); break;
        case 3: downloads(); break;
        case 4: preferences(); break;
        }
    }

    void fetch(const Task &task, const Status &report) override {
        media::download(p, task.video, task.remote, shelf, report);
    }

    std::string caption(Service service) {
        try {
            auto account = media::load(p, service);
            if (!account.token.empty()) return account.label;
            return service == Service::plex ? "Link with a code" : "Sign in with Quick Connect";
        } catch (const std::exception &) {
            return "Sign in again";
        }
    }

    int home(int selected) override {
        const auto saved = shelf.items();
        uint64_t bytes = 0;
        for (const auto &item : saved) bytes += item.bytes;
        const auto budget = size_label(bytes) + " / 512 MiB";
        const Service services[] = {Service::plex, Service::jellyfin};
        const std::string captions[] = {caption(services[0]), caption(services[1])};
        const char *labels[] = {"Saved videos", "Download queue", "Settings"};
        const std::string notes[] = {std::to_string(saved.size()), std::to_string(queue.size()), ""};
        for (bool draw = true; !ending;) {
            if (draw && y2_lit(p)) {
                box(0, 0, 480, 360, night);
                badge(p, "assets/reelay.bgra", 19, 8, true);
                line(57, (44 - y2_line_height(Y2_NORMAL)) / 2, APP_NAME, ink);
                line(458 - y2_text_width(budget.c_str(), Y2_SMALL),
                     (44 - y2_line_height(Y2_SMALL)) / 2, budget, dim, Y2_SMALL);
                for (int i = 0; i < 2; ++i) {
                    const int y = 46 + 80 * i;
                    rounded(p, 10, y, 460, 76, 15, i == selected ? active : card);
                    badge(p, mark(services[i]), 21, y + 8);
                    line(98, y + 24 - y2_line_height(Y2_NORMAL) / 2, media::name(services[i]), ink);
                    line(99, y + 53 - y2_line_height(Y2_SMALL) / 2, clip(captions[i], 318, Y2_SMALL), dim, Y2_SMALL);
                    line(439, y + 38 - y2_line_height(Y2_NORMAL) / 2, "›", i == selected ? accent : dim);
                }
                for (int i = 0; i < 3; ++i) {
                    const int cy = 231 + i * 50;
                    const bool on = selected == i + 2;
                    if (on) rounded(p, 10, cy - 23, 460, 46, 13, active);
                    browse::icon(p, i == 2 ? 5 : i + 2, 40, cy, on ? accent : dim);
                    line(69, cy - y2_line_height(Y2_NORMAL) / 2, labels[i], ink);
                    line(450 - y2_text_width(notes[i].c_str(), Y2_SMALL),
                         cy - y2_line_height(Y2_SMALL) / 2, notes[i], dim, Y2_SMALL);
                }
                y2_present(p);
            }
            auto e = y2_wait(p, -1);
            draw = e.kind == Y2_REDRAW;
            if (e.kind == Y2_END) ending = true;
            if (e.kind == Y2_RELEASED && e.button == Y2_BACK) break;
            if (e.kind != Y2_PRESSED) continue;
            if (e.button == Y2_SELECT) return selected;
            if (e.button == Y2_WHEEL_ON && selected < 4) { ++selected; draw = true; }
            if (e.button == Y2_WHEEL_BACK && selected > 0) { --selected; draw = true; }
        }
        return -1;
    }

    void details(const media::Movie &m, const Picture &thumb) {
        const Task task{m.video, m.file};
        const bool saved = shelf.has(m.video.id);
        const auto duration = duration_label(m.video, quality_for(m.video, settings.quality));
        const auto note = m.file.size ? size_label(m.file.size) : "Jellyfin conversion";
        for (bool draw = true; !ending;) {
            if (draw && y2_lit(p))
                video_card(m.video, thumb, duration.c_str(), saved, note, mark(m.file.service));
            const auto e = y2_wait(p, -1);
            draw = e.kind == Y2_REDRAW;
            if (handle_video(e, task, saved)) return;
        }
    }

    void server_library(const media::Account &a) {
        struct Level { std::string id, title; int offset, cursor; };
        std::vector<Level> stack{{"", "Libraries", 0, 0}};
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
                message(media::name(a.service), "No videos in this folder.");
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
                    if (!ending && !cancelled) details(m, thumb);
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
                badge(p, mark(login.pending.service), 210, 22);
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
            return q.remote.service == service;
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

    void server(Service service) {
        while (!ending) {
            media::Account current{service, {}, {}, {}, {}, {}, {}};
            try { current = media::load(p, service); }
            catch (const std::exception &) {
                if (!confirm("Sign in again", "This saved login is unreadable. Clear it and reconnect?", "Clear login")) return;
                media::forget(p, service);
                clear_queue(service);
            }
            if (current.token.empty()) {
                sign_in(service, current);
                if (ending || cancelled || media::load(p, service).token.empty()) return;
                continue;
            }
            auto action = menu(media::name(service), {{"Browse libraries", current.label.c_str()},
                {"Change server or account", nullptr}, {"Forget account", nullptr}});
            if (action < 0) return;
            if (action == 0) server_library(current);
            if (action == 1) sign_in(service, current);
            if (action == 2 && confirm("Forget account", "Remove this login and its queued items from the Y2? Saved videos will stay.", "Forget")) {
                media::forget(p, service);
                clear_queue(service);
                return;
            }
            cancelled = false;
        }
    }

    void preferences() {
        int selected = 0;
        while (!ending) {
            const auto quality = std::to_string(settings.quality) + "p";
            selected = menu("Reelay settings", {
                {"Download resolution", quality.c_str()},
                {"Delete after playback", settings.cleanup ? "On" : "Off"},
                {"Theme", settings.light ? "Reborn Light" : "Reborn"}
            }, selected);
            if (selected < 0) return;
            auto next = settings;
            if (selected == 0) next.quality = settings.quality == 240 ? 360 : settings.quality == 360 ? 480 : 240;
            if (selected == 1) next.cleanup = !settings.cleanup;
            if (selected == 2) next.light = !settings.light;
            auto data = Json{{"quality", next.quality}, {"delete_after_playback", next.cleanup},
                             {"light_theme", next.light}}.dump();
            if (y2_save(p, "settings.json", data.data(), data.size()) != 0)
                throw std::runtime_error("Could not save settings");
            settings = next;
            reborn::theme(settings.light);
        }
    }
};
}

int main() { return tube::launch<App>(); }
