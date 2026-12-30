#include "media.hpp"
#include "brand.hpp"
#include "player.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <stdexcept>
#include <string_view>
#include <unistd.h>

namespace tube::media {
Response send(const std::string &url, const std::vector<std::string> &headers,
                            const char *method, const std::string &body, const Progress &progress,
                            size_t limit, FILE *file, bool allow_lan) {
    Transfer t{limit, 0, file, {}, progress};
    const long result = transmit(url, headers, method, body, t, file ? 1800L : 16L, allow_lan);
    return {result, std::move(t.body), t.size};
}

namespace {
using std::string;
using Strings = std::vector<string>;
using Error = std::runtime_error;
constexpr int page_size = 24;
constexpr size_t response_limit = 2u << 20;

bool alnum(char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool id_ok(const string &s) {
    return !s.empty() && s.size() <= 64 && std::all_of(s.begin(), s.end(), [](char c) {
        return alnum(c) || c == '-' || c == '_';
    });
}

bool decimal(const string &s) {
    return !s.empty() && s.size() <= 20 && s.find_first_not_of("0123456789") == string::npos;
}

bool safe_token(const string &s) {
    return !s.empty() && s.size() <= 8192 && std::all_of(s.begin(), s.end(), [](char c) {
        return alnum(c) || (std::strchr("-._~+/=", c) != nullptr && c != 0);
    });
}

string text(const Json &j, const char *field, size_t limit = 700) {
    auto it = j.find(field);
    if (it == j.end() || !it->is_string()) return {};
    string s = *it;
    if (s.size() > limit) {
        while (limit && (s[limit] & 0xc0) == 0x80) --limit;
        s.resize(limit);
    }
    for (char &c : s) if (static_cast<unsigned char>(c) < 32 || c == 127) c = ' ';
    return s;
}

string id(const Json &j, const char *field) {
    const auto &v = j.at(field);
    auto s = v.is_number_unsigned() ? v.dump() : v.get<string>();
    if (!id_ok(s)) throw Error("Invalid library identifier.");
    return s;
}

string random_id() {
    std::random_device random;
    string s;
    for (int i = 0; i < 32; ++i) s += "0123456789abcdef"[random() & 15];
    return s;
}

string read(y2_program *p, const char *key) {
    size_t n = 0;
    std::unique_ptr<char, decltype(&free)> raw(y2_load(p, key, &n), free);
    if (n > 16384) throw Error("Invalid saved account.");
    return raw ? string(raw.get(), n) : "";
}

void write(y2_program *p, const char *key, const string &s) {
    if (s.size() > 16384 || y2_save(p, key, s.data(), s.size()))
        throw Error("Could not save account settings.");
}

const char *filename(Service service) {
    return service == Service::plex ? "plex-account.json" : "jellyfin-account.json";
}

string cloud(bool resources = false) {
#if defined(Y2TUBE_TEST_SERVER) && !defined(__arm__)
    if (auto url = std::getenv("Y2TUBE_TEST_SERVER"); url && std::string_view(url).find("https://127.0.0.1:") == 0)
        return string(url) + (resources ? "/clients" : "/plex");
#endif
    return resources ? "https://clients.plex.tv" : "https://plex.tv";
}

bool plain(const string &url) { return url.compare(0, 7, "http://") == 0; }

void validate(const Account &a) {
    if (!valid_base(a.base) || !id_ok(a.device) || (a.service == Service::plex && plain(a.base)) ||
        (!a.token.empty() && !safe_token(a.token))) throw Error("Invalid media server or session.");
}

Strings headers(const Account &a, const char *accept) {
    validate(a);
    Strings h{string("Accept: ") + accept};
    if (a.service == Service::plex) {
        h.insert(h.end(), {"X-Plex-Product: " APP_NAME, "X-Plex-Version: " APP_VERSION, "X-Plex-Platform: Linux",
                           "X-Plex-Device: Innioasis Y2", "X-Plex-Client-Identifier: " + a.device});
        if (!a.token.empty()) h.push_back("X-Plex-Token: " + a.token);
    } else {
        string auth = "Authorization: MediaBrowser Client=\"" APP_NAME "\", Device=\"Innioasis Y2\", DeviceId=\""
                    + a.device + "\", Version=\"" APP_VERSION "\"";
        if (!a.token.empty()) auth += ", Token=\"" + a.token + "\"";
        h.push_back(auth);
    }
    return h;
}

void check(long code) {
    if (code == 200) return;
    if (code == 401) throw Error("Session expired. Choose Change server or account to sign in again.");
    if (code == 403) throw Error("The server has not allowed this action for your account.");
    if (code == 404) throw Error("Item or service unavailable. Check the server and sign-in code.");
    if (code == 429) throw Error("Too many requests. Wait a minute and try again.");
    if (code >= 300 && code < 400) throw Error("Server redirected. Use its final address.");
    throw Error("The media server could not complete the request.");
}

Json api(const Account &a, const string &path, const Progress &progress,
         const char *method = "GET", const string &body = "") {
    auto r = send(a.base + path, headers(a, "application/json"), method, body, progress,
                  response_limit, nullptr, plain(a.base));
    // Plex returns 201 when it creates a PIN. Polling and resource discovery
    // still require 200. Never print the request URL, PIN or response body.
    const bool plex = a.service == Service::plex;
    const bool create = plex && path == "/api/v2/pins" && std::strcmp(method, "POST") == 0;
    const bool poll = plex && path.rfind("/api/v2/pins/", 0) == 0;
    const bool resources = plex && path.rfind("/api/v2/resources?", 0) == 0;
    if (create || poll || resources) {
        const char *stage = create ? "Plex code request" : poll ? "Plex approval check" : "Plex server list";
        if (r.code != 200 && !(create && r.code == 201)) {
            const char *next = r.code == 429 ? "Wait a minute and try again." :
                               poll && r.code == 404 ? "Request a new code." :
                               r.code >= 500 ? "Plex is unavailable. Try again later." :
                               "Try signing in again.";
            throw Error(string(stage) + " failed (HTTP " + std::to_string(r.code) + "). " + next);
        }
        auto result = Json::parse(r.body, nullptr, false);
        if (resources ? !result.is_array() : !result.is_object())
            throw Error(string(stage) + " returned an invalid response. Try signing in again.");
        return result;
    }
    check(r.code);
    return Json::parse(r.body);
}

string clean_base(string url) {
    while (!url.empty() && url.back() == '/') url.pop_back();
    return url;
}

void verify(const Account &a) {
    validate(a);
    if (!safe_token(a.token) || !id_ok(a.server) || !id_ok(a.user) || a.label.empty() || a.label.size() > 180)
        throw Error("Incomplete server account. Sign in again.");
}
}

const char *name(Service s) { return s == Service::plex ? "Plex" : "Jellyfin"; }

bool valid_base(const string &url) {
    // No credentials, ambiguous numeric hosts, query strings or escaped path separators.
    if (url.size() > 320 || (!plain(url) && url.compare(0, 8, "https://") != 0)) return false;
    const size_t pos = plain(url) ? 7 : 8;
    const auto slash = url.find('/', pos);
    const string host = url.substr(pos, slash - pos);
    if (!valid_authority(host)) return false;
    if (plain(url)) {
        in_addr addr{};
        if (inet_pton(AF_INET, host.substr(0, host.find(':')).c_str(), &addr) != 1) return false;
        const auto ip = ntohl(addr.s_addr);
        if (ip >> 24 != 10 && ip >> 20 != 0xac1 && ip >> 16 != 0xc0a8) return false;
    }
    if (slash != string::npos) {
        for (size_t start = slash + 1; ; ) {
            const auto end = url.find('/', start);
            const string segment = url.substr(start, end - start);
            if (segment.empty() || segment == "." || segment == ".." ||
                !std::all_of(segment.begin(), segment.end(), [](char c) {
                    return alnum(c) || c == '-' || c == '_' || c == '.' || c == '~';
                })) return false;
            if (end == string::npos) break;
            start = end + 1;
        }
    }
    return true;
}

string jelly_address(y2_program *p) {
    int fd = y2_open_file(p, "internal/Reelay-jellyfin.txt");
    if (fd < 0) fd = y2_open_file(p, "internal/Y2Tube-jellyfin.txt"); // 1.5 address file
    if (fd < 0) return "https://";
    char bytes[336];
    auto n = ::read(fd, bytes, sizeof(bytes));
    close(fd);
    if (n < 1 || n == static_cast<ssize_t>(sizeof(bytes))) throw Error("Check your Jellyfin address file.");
    string s(bytes, n);
    if (s.compare(0, 3, "\xef\xbb\xbf") == 0) s.erase(0, 3);
    s.erase(s.find_last_not_of("\r\n\t ") + 1);
    s = clean_base(s);
    if (!valid_base(s)) throw Error("The Jellyfin file should contain only a server address.");
    return s;
}

Account load(y2_program *p, Service service) {
    auto raw = read(p, filename(service));
    if (raw.empty()) return {service, {}, {}, {}, {}, {}, {}};
    const auto j = Json::parse(raw);
    Account a{service, j.at("base"), j.at("device"), j.at("token"), j.at("user"),
              j.at("server"), text(j, "label", 180)};
    verify(a);
    return a;
}

void forget(y2_program *p, Service service) {
    write(p, filename(service), "");
}

void save(y2_program *p, const Account &a) {
    verify(a);
    write(p, filename(a.service), Json{{"base", a.base}, {"device", a.device}, {"token", a.token},
              {"user", a.user}, {"server", a.server}, {"label", a.label}}.dump());
}

Login begin(y2_program *p, Service s, string base, const Progress &progress) {
    const bool plex = s == Service::plex;
    auto key = plex ? "plex-device" : "jellyfin-device";
    auto device = read(p, key);
    if (!id_ok(device)) { device = random_id(); write(p, key, device); }
    Account a{s, plex ? cloud() : clean_base(base), device, {}, {}, {}, {}};
    auto j = api(a, plex ? "/api/v2/pins" : "/QuickConnect/Initiate", progress, "POST");
    auto code = id(j, plex ? "code" : "Code");
    auto secret = plex ? id(j, "id") : id(j, "Secret");
    if (code.size() < 4 || code.size() > 10 || (plex && !decimal(secret)))
        throw Error("Invalid sign-in code.");
    return {a, code, secret};
}

std::vector<Server> finish(const Login &login, const Progress &progress) {
    auto a = login.pending;
    if (a.service == Service::jellyfin) {
        auto state = api(a, "/QuickConnect/Connect?secret=" + login.secret, progress);
        if (!state.at("Authenticated").get<bool>()) return {};
        const auto session = api(a, "/Users/AuthenticateWithQuickConnect", progress,
                                 "POST", Json{{"Secret", login.secret}}.dump());
        a.token = session.at("AccessToken").get<string>();
        a.user = id(session.at("User"), "Id");
        a.label = text(session.at("User"), "Name", 150);
        a.server = id(session, "ServerId");
        verify(a);
        return {{a, {a.base}}};
    }
    const auto state = api(a, "/api/v2/pins/" + login.secret, progress);
    if (!state.contains("authToken") || state.at("authToken").is_null()) return {};
    a.token = state.at("authToken").get<string>();
    if (!safe_token(a.token)) throw Error("Invalid Plex session.");
    a.base = cloud(true);
    auto resources = api(a, "/api/v2/resources?includeHttps=1&includeRelay=1&includeIPv6=0", progress);
    std::vector<Server> out;
    for (const auto &resource : resources) {
        if (out.size() >= 60) break;
        if (text(resource, "provides").find("server") == string::npos ||
            !resource.contains("connections") || !resource["connections"].is_array()) continue;
        auto token = resource.value("accessToken", Json(nullptr));
        if (!token.is_string() || !safe_token(token.get<string>())) continue;
        auto machine = text(resource, "clientIdentifier", 180);
        auto label = text(resource, "name", 150);
        if (!id_ok(machine) || label.empty()) continue;
        Server server{{Service::plex, {}, a.device, token.get<string>(), machine, machine, label}, {}};
        // Prefer local links, then remote connections, and use Plex relay last.
        for (int priority : {0, 1, 2}) {
            for (const auto &c : resource["connections"]) {
                int rank = c.value("relay", false) ? 2 : c.value("local", false) ? 0 : 1;
                if (rank != priority) continue;
                auto uri = clean_base(text(c, "uri", 512));
                if (!plain(uri) && valid_base(uri) && server.urls.size() < 8)
                    server.urls.push_back(uri);
            }
        }
        if (!server.urls.empty()) out.push_back(std::move(server));
    }
    if (out.empty()) throw Error("No secure Plex server found. Check server access and HTTPS.");
    return out;
}

Account connect(const Server &server, const Progress &progress) {
    auto a = server.account;
    if (a.service == Service::jellyfin) return a;
    for (const auto &base : server.urls) {
        if (!progress(0, 0)) throw Error("Cancelled");
        try {
            a.base = base;
            verify(a);
            auto probe = a;
            probe.token.clear();
            const auto identity = api(probe, "/identity", progress);
            if (identity.at("MediaContainer").at("machineIdentifier") != a.server) continue;
            api(a, "/library/sections", progress).at("MediaContainer");
            return a;
        } catch (const std::exception &) { /* Try the next secure endpoint for this server. */ }
    }
    throw Error("Could not reach this Plex server securely. Check Wi-Fi and try again.");
}

namespace {
string label(const Json &record, bool plex) {
    auto title = text(record, plex ? "title" : "Name", 510);
    if (title.empty()) return {};
    if (text(record, plex ? "type" : "Type") == (plex ? "episode" : "Episode")) {
        auto show = text(record, plex ? "grandparentTitle" : "SeriesName", 130);
        auto season = plex ? "parentIndex" : "ParentIndexNumber";
        auto number = plex ? "index" : "IndexNumber";
        if (record.contains(season) && record[season].is_number_unsigned() &&
            record.contains(number) && record[number].is_number_unsigned())
            title = "S" + record[season].dump() + " E" + record[number].dump() + "   " + title;
        if (!show.empty()) title = show + "  /  " + title;
    }
    return title;
}

int seconds(const Json &item, bool plex) {
    auto pos = item.find(plex ? "duration" : "RunTimeTicks");
    if (pos == item.end() || !pos->is_number_unsigned()) return 0;
    uint64_t duration = pos->get<uint64_t>() / (plex ? 1000 : 10000000);
    return static_cast<int>(std::min<uint64_t>(duration, 21601));
}

bool jelly_video(const string &type) {
    return type == "Movie" || type == "Episode" || type == "Video" || type == "Trailer";
}

string part_url(const Json &part) {
    auto key = part.at("key").get<string>();
    const string base = "/library/parts/";
    if (key.compare(0, base.size(), base)) return {};
    const auto slash = key.find('/', base.size());
    if (slash == string::npos || !decimal(key.substr(base.size(), slash - base.size()))) return {};
    const auto end = key.find('/', slash + 1);
    if (end == string::npos || !decimal(key.substr(slash + 1, end - slash - 1))) return {};
    const auto file = key.substr(end + 1);
    if (file.empty() || file.size() > 180 || file[0] == '.' ||
        !std::all_of(file.begin(), file.end(), [](char c) { return alnum(c) || c == '-' || c == '_' || c == '.'; }))
        return {};
    return key + "?download=1";
}

bool fits(int width, int height) {
    return width > 0 && height > 0 && width <= 854 && height <= 480;
}

int cap(int height) { return height <= 240 ? 240 : height <= 360 ? 360 : 480; }

int jelly_height(const Json &src) {
    if (text(src, "Container") != "mp4" || !src.contains("MediaStreams")) return 0;
    int height = 0;
    bool sound = false;
    for (const auto &stream : src.at("MediaStreams")) {
        auto kind = text(stream, "Type"), codec = text(stream, "Codec");
        if (kind == "Audio" && codec == "aac" && stream.value("Channels", 2) <= 2) sound = true;
        if (kind == "Video" && codec == "h264" && fits(stream.value("Width", 0), stream.value("Height", 0)))
            height = stream.at("Height").get<int>();
    }
    return sound ? height : 0;
}
}

Listing browse(const Account &a, const string &parent, int start, const Progress &progress) {
    verify(a);
    const bool plex = a.service == Service::plex;
    const bool root = parent.empty();
    if (start < 0 || start > 1000000 || (!root && (plex ?
            (parent.size() < 2 || (parent[0] != 's' && parent[0] != 'i') || !decimal(parent.substr(1))) :
            !id_ok(parent)))) throw Error("Invalid library page.");
    string path;
    if (!plex) {
        path = root ? "/UserViews?userId=" + a.user :
            "/Items?userId=" + a.user + "&parentId=" + parent + "&recursive=false&startIndex=" +
            std::to_string(start) + "&limit=24&enableImages=false&enableUserData=false"
            "&includeItemTypes=Folder,Series,Season,Movie,Episode,Video,BoxSet,Trailer,CollectionFolder";
    } else {
        if (root) path = "/library/sections";
        else {
            path = parent[0] == 's' ? "/library/sections/" + parent.substr(1) + "/all"
                                    : "/library/metadata/" + parent.substr(1) + "/children";
            path += "?X-Plex-Container-Start=" + std::to_string(start) + "&X-Plex-Container-Size=24";
        }
    }
    auto result = api(a, path, progress);
    const auto &container = plex ? result.at("MediaContainer") : result;
    const auto key = plex ? (root ? "Directory" : "Metadata") : "Items";
    const auto rows = container.find(key);
    if (rows == container.end() && plex && container.value("size", -1) == 0) return {};
    if (rows == container.end() || !rows->is_array() || rows->size() > 1000) throw Error("Invalid library page.");
    const int count = static_cast<int>(rows->size());
    const int total = container.value(plex ? "totalSize" : "TotalRecordCount", start + count);
    Listing listing;
    listing.more = !root && count > 0 && start + count < total;
    for (const auto &row : *rows) {
        auto type = text(row, plex ? "type" : "Type");
        auto title = label(row, plex);
        if (title.empty()) continue;
        bool folder = root;
        string entry;
        if (plex) {
            if (root && type != "movie" && type != "show") continue;
            folder = root || type == "show" || type == "season" || type == "collection";
            if (!folder && type != "movie" && type != "episode" && type != "clip") continue;
            auto key_id = id(row, root ? "key" : "ratingKey");
            if (!decimal(key_id)) continue;
            entry = (root ? "s" : "i") + key_id;
        } else {
            const auto category = text(row, "CollectionType");
            if (root && (category == "music" || category == "books" || category == "photos" ||
                         category == "livetv" || category == "playlists" || category == "musicvideos")) continue;
            folder = root || row.value("IsFolder", false) || type == "Series" || type == "Season" ||
                     type == "Folder" || type == "BoxSet";
            if (!folder && !jelly_video(type)) continue;
            entry = id(row, "Id");
        }
        const int duration = seconds(row, plex);
        auto note = folder ? (root ? "Library" : "Browse") : duration ?
            std::to_string((duration + 59) / 60) + " min" : "Video";
        listing.entries.push_back({entry, title, note, folder});
    }
    return listing;
}

Movie movie(const Account &a, const Item &item, int preference, const Progress &progress) {
    verify(a);
    const bool plex = a.service == Service::plex;
    const auto key = plex ? item.id.substr(1) : item.id;
    if (item.folder || !(plex ? decimal(key) : id_ok(key))) throw Error("Invalid video.");
    const auto result = api(a, plex ? "/library/metadata/" + key : "/Items/" + key + "?userId=" + a.user, progress);
    const auto &record = plex ? result.at("MediaContainer").at("Metadata").at(0) : result;
    if (id(record, plex ? "ratingKey" : "Id") != key) throw Error("Unexpected video.");
    auto title = label(record, plex);
    int duration = seconds(record, plex);
    if (title.empty() || duration < 1 || duration > 21600) throw Error("Choose a video up to six hours long.");
    File file{a.service, a.server, {}, 0};
    int chosen = 0;
    string art;
    if (plex) {
        auto type = text(record, "type");
        if (type != "movie" && type != "episode" && type != "clip") throw Error("Choose a video.");
        if (record.contains("thumb")) art = "/library/metadata/" + key + "/thumb?width=192&height=108";
        for (const auto &m : record.at("Media")) {
            if (text(m, "container") != "mp4" || text(m, "videoCodec") != "h264" ||
                text(m, "audioCodec") != "aac" || m.value("audioChannels", 2) > 2 ||
                !m.contains("Part") || m["Part"].size() != 1) continue;
            const int h = m.value("height", 0);
            if (!fits(m.value("width", 0), h)) continue;
            const auto &part = m.at("Part").at(0);
            const auto size = part.value("size", uint64_t(0));
            auto path = part_url(part);
            if (path.empty() || !size || size > file_limit) continue;
            if (!chosen || (h <= preference && (chosen > preference || h > chosen)) ||
                (chosen > preference && h < chosen)) {
                chosen = h;
                file.size = size;
                file.path = path;
            }
        }
        if (!chosen) throw Error("In Plex, add an H.264/AAC stereo MP4 version up to 854 x 480 and 256 MiB.");
    } else {
        if (!jelly_video(text(record, "Type"))) throw Error("Choose a video.");
        auto user = api(a, "/Users/Me", progress);
        if (id(user, "Id") != a.user || !user.at("Policy").value("EnableContentDownloading", false) ||
            (record.contains("CanDownload") && record["CanDownload"] == false))
            throw Error("This Jellyfin account cannot download this video.");
        art = "/Items/" + key + "/Images/Primary?maxWidth=192&maxHeight=108&format=Jpg";
        const auto &src = record.at("MediaSources").at(0);
        const auto size = src.value("Size", uint64_t(0));
        const int h = jelly_height(src);
        if (h && size && h <= preference && size <= file_limit) {
            chosen = h;
            file.size = size;
            file.path = "/Items/" + key + "/Download";
        } else {
            if (!user.at("Policy").value("EnableVideoPlaybackTranscoding", false) ||
                !user.at("Policy").value("EnableAudioPlaybackTranscoding", false) ||
                !user.at("Policy").value("EnableMediaPlayback", false))
                throw Error("Jellyfin conversion is disabled. Choose a compatible MP4 or raise the resolution.");
            int budget = static_cast<int>(file_limit * 7 / duration) - 96000;
            if (budget < 130000) throw Error("Video too long to convert within 256 MiB.");
            chosen = std::min(preference, budget < 340000 ? 240 : budget < 600000 ? 360 : 480);
            file.path = "/Videos/" + key + "/stream.mp4?static=false&mediaSourceId=" + id(src, "Id") +
                "&deviceId=" + a.device + "&videoCodec=h264&audioCodec=aac&audioChannels=2&maxAudioChannels=2"
                "&allowVideoStreamCopy=false&allowAudioStreamCopy=false&enableAutoStreamCopy=false"
                "&maxVideoBitDepth=8&maxFramerate=30&audioBitRate=96000&maxHeight=" + std::to_string(chosen) +
                "&maxWidth=" + std::to_string(chosen == 480 ? 854 : chosen == 360 ? 640 : 426) +
                "&videoBitRate=" + std::to_string(std::min(budget, chosen == 480 ? 1000000 : chosen == 360 ? 700000 : 390000));
        }
    }
    const auto local = string(plex ? "px-" : "jf-") + std::to_string(a.server.size()) + "-" + a.server + "-" + key;
    return {{local, title, string(name(a.service)) + "  /  " + a.label, duration, false, {cap(chosen)}}, file, art};
}

string thumbnail(const Account &a, const Movie &m, const Progress &progress) {
    if (m.art.empty() || a.server != m.file.server || a.service != m.file.service) return {};
    auto r = send(a.base + m.art, headers(a, "image/jpeg"), "GET", "", progress, 256u << 10, nullptr, plain(a.base));
    return r.code == 200 ? r.body : "";
}

void download(y2_program *p, const Video &v, const File &file, Shelf &shelf, const Status &status) {
    auto a = load(p, file.service);
    if (a.server != file.server || a.token.empty()) throw Error("Sign back into the original server first.");
    if (shelf.has(v.id)) throw Error("This video is already saved.");
    const auto room = shelf.room();
    if (file.size > room) throw Error("Free space in Saved videos first.");
    auto path = shelf.staging();
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ec; fs::remove(path, ec); }
    } cleanup{path};
    std::unique_ptr<FILE, int (*)(FILE *)> output(fopen(path.c_str(), "wb"), fclose);
    if (!output) throw Error("Cannot open temporary file.");
    auto update = [&](uint64_t done, uint64_t total) {
        if (!total) total = file.size;
        return status(file.size ? "Saving video" : "Converting and saving", total ?
                      static_cast<int>(std::min<uint64_t>(100, done * 100 / total)) : -1, 0);
    };
    auto r = send(a.base + file.path, headers(a, "*/*"), "GET", "", update, file.size ? file.size : room,
                  output.get(), plain(a.base));
    check(r.code);
    if (!r.size || (file.size && r.size != file.size) || fflush(output.get()) || fsync(fileno(output.get())))
        throw Error("Incomplete video. Try again.");
    output.reset();
    if (!status("Checking video", -1, 0)) throw Error("Cancelled");
    const int height = inspect_mp4(path, v.duration, [&] { return status("Checking video", -1, 0); });
    shelf.commit({v, r.size, height}, path);
}
}
