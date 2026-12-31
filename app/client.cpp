#include "client.hpp"
#include "card.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>
#include <unistd.h>

namespace tube {
namespace {
constexpr size_t max_json = 128u << 10;
constexpr size_t max_picture = 256u << 10;

Settings parse_settings(const std::string &raw, Settings settings, bool require_token) {
    std::set<std::string> keys;
    const auto j = Json::parse(raw, [&](int depth, Json::parse_event_t event, Json &value) {
        if (depth == 1 && event == Json::parse_event_t::key && !keys.insert(value.get<std::string>()).second)
            throw std::runtime_error("Repeated setting in pairing file");
        return true;
    });
    // Never infer the destination of a credential from defaults or an earlier pairing.
    settings.api = j.value("api_url", std::string{});
    settings.token = j.value("token", std::string{});
    if ((require_token || !settings.token.empty()) && settings.api.empty())
        throw std::runtime_error("Pairing needs api_url and token in the same file.");
    settings.quality = j.value("quality", settings.quality);
    settings.cleanup = j.value("delete_after_playback", settings.cleanup);
    settings.light = j.value("light_theme", settings.light);
    if ((!settings.api.empty() && !valid_server(settings.api)) || !valid_height(settings.quality) ||
        ((require_token || !settings.token.empty()) && !valid_token(settings.token)))
        throw std::runtime_error("Invalid server, pairing token, or resolution");
    return settings;
}

long https(const std::string &url, const std::string &auth, const char *method,
           const std::string &body, Transfer &transfer, long timeout) {
    return transmit(url, {auth}, method, body, transfer, timeout, false);
}

long request(const Settings &settings, const std::string &path, const char *method,
             const std::string &body, Transfer &transfer, long timeout = 12L) {
    if (!valid_server(settings.api) || !valid_token(settings.token))
        throw std::runtime_error("Pair Y2Tube to your catalog in Settings");
    return https(settings.api + path, "Authorization: Bearer " + settings.token,
                 method, body, transfer, timeout);
}

std::string encode(const std::string &value) {
    std::string result;
    constexpr auto hex = "0123456789ABCDEF";
    for (unsigned char c : value) {
        if (ascii_id(c)) result += c;
        else { result += '%'; result += hex[c >> 4]; result += hex[c & 15]; }
    }
    return result;
}

bool valid_key(const std::string &key) {
    return key.size() >= 30 && key.size() <= 128 && std::all_of(key.begin(), key.end(), ascii_id);
}

// The official search endpoint returns HTML entities in snippet titles.
std::string display_text(std::string text) {
    const std::pair<const char *, const char *> entities[] = {
        {"&quot;", "\""}, {"&#39;", "'"}, {"&apos;", "'"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&amp;", "&"}
    };
    for (auto [entity, replacement] : entities) {
        for (size_t pos = 0; (pos = text.find(entity, pos)) != std::string::npos; ++pos)
            text.replace(pos, strlen(entity), replacement);
    }
    return text;
}

// Only the disposable host test build uses loopback with a temporary trust root.
std::string public_origin(bool images) {
#if defined(Y2TUBE_TEST_SERVER) && !defined(__arm__)
    const char *url = std::getenv("Y2TUBE_TEST_SERVER");
    if (url && std::string_view(url).find("https://127.0.0.1:") == 0) return url;
#endif
    return images ? "https://i.ytimg.com" : "https://youtube.googleapis.com";
}

Page public_page(const std::string &key, const std::string &path, bool results,
                 const Progress &report) {
    if (!valid_key(key)) throw std::runtime_error("Import a YouTube search key in Settings.");
    Transfer response{max_json, 0, nullptr, {}, report};
    auto code = https(public_origin(false) + "/youtube/v3/" + path,
                      "X-Goog-Api-Key: " + key, "GET", "", response, 12L);
    if (code == 400 || code == 401 || code == 403) {
        if (response.body.find("quotaExceeded") != std::string::npos)
            throw std::runtime_error("YouTube search quota reached. Try again tomorrow.");
        throw std::runtime_error("YouTube rejected the request. Check the key and enable YouTube Data API v3.");
    }
    if (code != 200) throw std::runtime_error("YouTube search is unavailable. Please try again later.");
    const auto data = Json::parse(response.body);
    const auto &items = data.at("items");
    if (!items.is_array() || items.size() > 50) throw std::runtime_error("Invalid YouTube response");
    Page page;
    page.next = data.value("nextPageToken", "");
    page.previous = data.value("prevPageToken", "");
    if (page.next.size() > 512 || page.previous.size() > 512)
        throw std::runtime_error("Invalid YouTube result page");
    for (const auto &item : items) {
        const auto &snippet = item.at("snippet");
        const auto &identifier = item.at("id");
        auto id = (results ? identifier.at("videoId") : identifier).get<std::string>();
        if (!bare_id(id)) throw std::runtime_error("Invalid YouTube video ID");
        auto title = human_text(snippet, "title", 1024);
        auto channel = human_text(snippet, "channelTitle", 640);
        std::string thumb;
        if (snippet.contains("thumbnails") && snippet["thumbnails"].contains("medium")) {
            const auto url = snippet["thumbnails"]["medium"].value("url", "");
            const auto base = "https://i.ytimg.com/vi/" + id + "/";
            if (url == base + "mqdefault.jpg" || url == base + "mqdefault_live.jpg")
                thumb = url.substr(strlen("https://i.ytimg.com"));
        }
        auto cid = snippet.value("channelId", "");
        if (cid.size() != 24 || cid.compare(0, 2, "UC") != 0 ||
            !std::all_of(cid.begin(), cid.end(), ascii_id)) cid.clear();
        page.links.push_back({id, results ? display_text(title) : title, channel, thumb, cid});
    }
    return page;
}

const char *http_error(long status) {
    switch (status) {
    case 401: case 403: return "Pairing was refused. Check your server and token";
    case 404: return "The video or download was not found in your catalog";
    case 429: return "The server is busy. Wait before trying again";
    case 507: return "The server has no room for this video";
    default: return "The server did not complete the request";
    }
}

bool right_job(const Json &j, const std::string &id, const std::string &key) {
    return j.at("job") == key && j.at("video") == id && key.size() == 32 &&
           std::all_of(key.begin(), key.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

int percent(uint64_t done, uint64_t total) {
    if (!total) return -1;
    return static_cast<int>(std::min(done, total) * 100.0 / total);
}

}

bool valid_server(const std::string &url) {
    if (url.compare(0, 8, "https://") || url.size() < 16 || url.size() > 270 ||
        url.compare(url.size() - 7, 7, "/y2tube")) return false;
    return valid_authority(url.substr(8, url.size() - 15));
}

bool valid_token(const std::string &value) {
    return value.size() >= 43 && value.size() <= 128 && std::all_of(value.begin(), value.end(), ascii_id);
}

std::string search_key(y2_program *p) {
    size_t size = 0;
    std::unique_ptr<char, decltype(&free)> raw(y2_load(p, "youtube.key", &size), free);
    if (!raw || size > 128) return {};
    std::string key(raw.get(), size);
    return valid_key(key) ? key : "";
}

void store_key(y2_program *p, const std::string &key) {
    if ((!key.empty() && !valid_key(key)) || y2_save(p, "youtube.key", key.data(), key.size()))
        throw std::runtime_error("Could not save the search key.");
}

std::string import_key(y2_program *p) {
    int fd = y2_open_file(p, "internal/Y2Tube-search-key.txt");
    if (fd < 0) throw std::runtime_error("Put Y2Tube-search-key.txt at the top of Internal Storage. The file should contain just your YouTube Data API v3 key.");
    char buffer[256];
    size_t used = 0;
    while (used < sizeof(buffer)) {
        const auto n = read(fd, buffer + used, sizeof(buffer) - used);
        if (n < 0) { close(fd); throw std::runtime_error("Could not read the search key."); }
        if (!n) break;
        used += static_cast<size_t>(n);
    }
    close(fd);
    std::string key(buffer, used);
    if (key.compare(0, 3, "\xef\xbb\xbf") == 0) key.erase(0, 3);
    key.erase(key.find_last_not_of(" \r\n\t") + 1);
    key.erase(0, key.find_first_not_of(" \r\n\t"));
    if (used == sizeof(buffer) || !valid_key(key))
        throw std::runtime_error("Expected a plain text file with a single API key.");
    store_key(p, key);
    return key;
}

std::vector<std::string> load_links(y2_program *p) {
    size_t size = 0;
    std::unique_ptr<char, decltype(&free)> raw(y2_load(p, "links.json", &size), free);
    if (!raw) return {};
    if (size > 1024) throw std::runtime_error("Could not read saved links.");
    auto ids = Json::parse(raw.get(), raw.get() + size).get<std::vector<std::string>>();
    if (ids.size() > 40 || !std::all_of(ids.begin(), ids.end(), bare_id))
        throw std::runtime_error("Could not read saved links.");
    return ids;
}

void save_links(y2_program *p, const std::vector<std::string> &ids) {
    auto raw = Json(ids).dump();
    if (ids.size() > 40) throw std::runtime_error("Remove a saved link first. You can keep 40.");
    if (y2_save(p, "links.json", raw.data(), raw.size()))
        throw std::runtime_error("Could not save these links.");
}

Page youtube_search(const std::string &key, const std::string &query,
                    const std::string &page, const Progress &report) {
    if (query.empty() || query.size() > 120 || page.size() > 512)
        throw std::runtime_error("Enter 1 to 120 characters.");
    auto path = "search?part=snippet&type=video&order=relevance&safeSearch=strict&maxResults=15&q=" +
                encode(query);
    if (!page.empty()) path += "&pageToken=" + encode(page);
    return public_page(key, path, true, report);
}

Page youtube_links(const std::string &key, const std::vector<std::string> &ids, const Progress &report) {
    std::string path = "videos?part=snippet&id=";
    for (const auto &id : ids) {
        if (!bare_id(id)) throw std::runtime_error("Invalid video link");
        if (path.back() != '=') path += ',';
        path += id;
    }
    if (ids.empty()) return {};
    return public_page(key, path, false, report);
}

std::string youtube_thumbnail(const Link &link, const Progress &report) {
    const auto base = "/vi/" + link.id + "/";
    if (!bare_id(link.id) || (link.thumbnail != base + "mqdefault.jpg" &&
                             link.thumbnail != base + "mqdefault_live.jpg")) return {};
    Transfer answer{max_picture, 0, nullptr, {}, report};
    if (https(public_origin(true) + link.thumbnail, "", "GET", "", answer, 6L) != 200) return {};
    return answer.body;
}

std::string video_id(const std::string &input) {
    auto start = input.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    auto url = input.substr(start, input.find_last_not_of(" \t\r\n") - start + 1);
    if (bare_id(url)) return url;
    if (url.compare(0, 8, "https://") == 0) url.erase(0, 8);
    else if (url.compare(0, 7, "http://") == 0) url.erase(0, 7);
    else return {};
    auto slash = url.find('/');
    if (slash == std::string::npos) return {};
    auto host = url.substr(0, slash);
    auto resource = url.substr(slash + 1);
    resource = resource.substr(0, resource.find('#'));
    auto question = resource.find('?');
    auto path = resource.substr(0, question);
    if (host == "youtu.be") return bare_id(path) ? path : "";
    if (host != "youtube.com" && host != "www.youtube.com" && host != "m.youtube.com") return {};
    if (path.compare(0, 7, "shorts/") == 0) path.erase(0, 7);
    else if (path.compare(0, 6, "embed/") == 0) path.erase(0, 6);
    else if (path == "watch" && question != std::string::npos) {
        for (size_t a = question + 1; a < resource.size();) {
            auto b = resource.find('&', a);
            if (resource.compare(a, 2, "v=") == 0) {
                auto id = resource.substr(a + 2, b == std::string::npos ? b : b - a - 2);
                return bare_id(id) ? id : "";
            }
            if (b == std::string::npos) break;
            a = b + 1;
        }
        return {};
    } else return {};
    return bare_id(path) ? path : "";
}

Settings load_settings(y2_program *p) {
    size_t size = 0;
    std::unique_ptr<char, decltype(&free)> data(y2_load(p, "settings.json", &size), free);
    if (!data) return {};
    if (size > 4096) throw std::runtime_error("Saved settings are too large");
    return parse_settings(std::string(data.get(), size), {}, false);
}

void save_settings(y2_program *p, const Settings &s) {
    if (!s.token.empty() && (!valid_server(s.api) || !valid_token(s.token)))
        throw std::runtime_error("Invalid pairing");
    auto data = Json{{"api_url", s.api}, {"token", s.token}, {"quality", s.quality},
                     {"delete_after_playback", s.cleanup}, {"light_theme", s.light}}.dump();
    if (y2_save(p, "settings.json", data.data(), data.size()) != 0)
        throw std::runtime_error("Could not save settings");
}

Settings read_pairing(y2_program *p, const char *path, const Settings &current) {
    int fd = y2_open_file(p, path);
    if (fd < 0) throw std::runtime_error("Put Y2Tube-settings.json in the selected storage");
    char buffer[4097];
    size_t used = 0;
    while (used < sizeof(buffer)) {
        ssize_t n = read(fd, buffer + used, sizeof(buffer) - used);
        if (n <= 0) {
            close(fd);
            if (n < 0) throw std::runtime_error("Could not read the pairing file");
            return parse_settings(std::string(buffer, used), current, true);
        }
        used += static_cast<size_t>(n);
    }
    close(fd);
    throw std::runtime_error("The pairing file is too large");
}

Json Client::json(const std::string &path, const char *method, const std::string &body,
                  const Progress &report) const {
    Transfer answer{max_json, 0, nullptr, {}, report};
    auto code = request(settings, path, method, body, answer);
    if (code < 200 || code > 299) throw std::runtime_error(http_error(code));
    return Json::parse(answer.body);
}

static bool channel_id(const std::string &id) {
    return id.size() == 24 && id.compare(0, 2, "UC") == 0 && std::all_of(id.begin(), id.end(), ascii_id);
}

Permissions Client::permissions(const Progress &progress) const {
    const auto data = json("/permissions", "GET", "", progress);
    const auto &items = data.at("channels");
    Permissions result{data.at("can_add").get<bool>(), {}};
    if (!items.is_array() || items.size() > 2048) throw std::runtime_error("Invalid permission list");
    for (const auto &item : items) {
        Grant grant{item.at("id").get<std::string>(), human_text(item, "name", 480),
                    item.at("removable").get<bool>()};
        if (!channel_id(grant.id)) throw std::runtime_error("Invalid channel ID");
        result.channels.push_back(std::move(grant));
    }
    return result;
}

Video Client::from_search(const Link &hit, bool confirm_channel, const Progress &progress) const {
    if (!bare_id(hit.id) || !channel_id(hit.channel_id))
        throw std::runtime_error("No channel ID for this video.");
    Json body{{"action", confirm_channel ? "add" : "resolve"}, {"id", hit.id}, {"channel", hit.channel_id}};
    if (confirm_channel) body["channel_permission"] = true;
    Transfer response{max_json, 0, nullptr, {}, progress};
    long code = request(settings, "/permissions", "POST", body.dump(), response, 38L);
    if (code == 403) throw std::runtime_error("This pairing cannot add that video. Check channel permissions.");
    if (code == 409) throw std::runtime_error("Remove an unused channel in Settings first.");
    if (code == 422) throw std::runtime_error("Could not verify a public video from this channel within six hours.");
    if (code == 502 || code == 504) throw std::runtime_error("Could not check this video on YouTube. Try again.");
    if (code != 200) throw std::runtime_error(http_error(code));
    auto video = parse_video(Json::parse(response.body));
    if (video.id != hit.id) throw std::runtime_error("Unexpected video in catalog response");
    return video;
}

void Client::revoke(const Grant &grant, const Progress &progress) const {
    if (!grant.removable || !channel_id(grant.id)) throw std::runtime_error("Server-managed channel");
    const auto data = json("/permissions", "POST",
                           Json{{"action", "remove"}, {"channel", grant.id}}.dump(), progress);
    if (data.at("removed") != grant.id) throw std::runtime_error("Could not verify removal");
}

std::vector<Channel> Client::shortcuts(const Progress &progress) const {
    // A privately packaged list can point at existing server-side aliases. It cannot
    // supply media, credentials, or permissions. Never send aliases to another origin.
    const fs::path path = "assets/channels.json";
    if (!fs::is_regular_file(path)) throw std::runtime_error("Update the catalog server to browse channels.");
    auto file = Json::parse(bounded_read(path, 16384));
    const auto &items = file.at("channels");
    if (file.at("api_url") != settings.api || !items.is_array() || items.size() > 16)
        throw std::runtime_error("This channel list belongs to a different server.");
    std::vector<Channel> result;
    for (const auto &row : items) {
        Channel channel{row.at("id").get<std::string>(), human_text(row, "name", 480),
                        row.at("count").get<int>(), human_text(row, "alias", 32)};
        if (!channel_id(channel.id) || channel.count < 1 || channel.count > 10000 ||
            !std::all_of(channel.alias.begin(), channel.alias.end(), ascii_id))
            throw std::runtime_error("Invalid channel shortcut");
        // Check the last known page against the live catalog. A removed alias must
        // never turn into a cross-channel text search in the browser.
        int offset = (channel.count - 1) / 24 * 24;
        for (int tries = 0; tries < 3; ++tries) {
            bool more = false;
            auto videos = search(channel.alias, offset, more, progress);
            if (videos.empty() && offset) { offset = 0; continue; }
            if (videos.empty() || std::any_of(videos.begin(), videos.end(),
                [&](const Video &v) { return v.channel != channel.name; })) break;
            channel.count = offset + static_cast<int>(videos.size()) + int(more);
            if (more && tries < 2) { offset += 24; continue; }
            result.push_back(channel);
            break;
        }
    }
    return result;
}

std::vector<Channel> Client::channels(const Progress &progress) const {
    std::vector<Channel> result;
    int total;
    do {
        Transfer response{max_json, 0, nullptr, {}, progress};
        long code = request(settings, "/channels?offset=" + std::to_string(result.size()),
                            "GET", "", response);
        if (code == 404 && result.empty()) return shortcuts(progress);
        if (code != 200) throw std::runtime_error(http_error(code));
        auto page = Json::parse(response.body);
        const auto &items = page.at("items");
        total = page.at("total").get<int>();
        if (!items.is_array() || items.size() > 48 || total < 0 || total > 2048 ||
            (items.empty() && total > static_cast<int>(result.size())))
            throw std::runtime_error("Invalid channel directory");
        for (const auto &item : items) {
            Channel entry{item.at("id").get<std::string>(), human_text(item, "name", 480),
                          item.at("count").get<int>(), {}};
            if (!channel_id(entry.id) || entry.count < 1 || entry.count > 10000)
                throw std::runtime_error("Invalid channel");
            result.push_back(std::move(entry));
        }
    } while (static_cast<int>(result.size()) < total);
    return result;
}

Uploads Client::uploads(const Channel &channel, int offset, const Progress &progress) const {
    if (!channel_id(channel.id) || offset < 0 || offset > 10000)
        throw std::runtime_error("Invalid channel page");
    if (!channel.alias.empty()) {
        bool more = false;
        auto videos = search(channel.alias, offset, more, progress);
        for (const auto &v : videos)
            if (v.channel != channel.name) throw std::runtime_error("This channel is no longer available.");
        int end = offset + static_cast<int>(videos.size());
        return {offset, more ? std::max(channel.count, end + 1) : end, std::move(videos)};
    }
    const auto data = json("/uploads?channel=" + channel.id + "&offset=" + std::to_string(offset),
                           "GET", "", progress);
    const auto &items = data.at("items");
    Uploads page{offset, data.at("total").get<int>(), {}};
    if (data.at("channel") != channel.id || page.total < 0 || page.total > 10000 ||
        !items.is_array() || static_cast<int>(items.size()) != std::clamp(page.total - offset, 0, 24))
        throw std::runtime_error("Invalid uploads page");
    for (const auto &item : items) page.items.push_back(parse_video(item));
    return page;
}

std::vector<Video> Client::search(const std::string &query, int offset, bool &more, const Progress &report) const {
    if (query.empty() || query.size() > 120) throw std::runtime_error("Use a search of 1 to 120 bytes");
    const auto page = json("/search?q=" + encode(query) + "&offset=" + std::to_string(offset), "GET", "", report);
    const auto &data = page.at("items");
    more = page.value("more", false) && data.size() == 24 && offset <= 999975;
    if (!data.is_array() || data.size() > 24) throw std::runtime_error("Invalid catalog response");
    std::vector<Video> videos;
    for (const auto &item : data) videos.push_back(parse_video(item));
    return videos;
}

Video Client::info(const std::string &id, const Progress &report) const {
    if (!bare_id(id)) throw std::runtime_error("Enter a YouTube URL or an 11-character video ID");
    auto video = parse_video(json("/info?id=" + id, "GET", "", report));
    if (video.id != id) throw std::runtime_error("The server returned a different video");
    return video;
}

std::string Client::thumbnail(const std::string &id, const Progress &report) const {
    if (!bare_id(id)) return {};
    Transfer answer{max_picture, 0, nullptr, {}, report};
    if (request(settings, "/thumbnail?id=" + id, "GET", "", answer, 6L) != 200) return {};
    return answer.body;
}

void Client::download(const Video &video, int preferred, Shelf &shelf, const Status &status,
                      const bool &ending) const {
    if (!bare_id(video.id)) throw std::runtime_error("Invalid catalog ID");
    if (shelf.has(video.id)) throw std::runtime_error("This video is already saved");
    const auto room = shelf.room();
    const Progress live = [&](uint64_t, uint64_t) { return status("Contacting server", -1, 0); };
    // Opt in explicitly. Older servers understand only the hard resolution cap.
    Transfer response{max_json, 0, nullptr, {}, live};
    auto body = Json{{"id", video.id}, {"quality", preferred}, {"nearest", true}, {"max_bytes", room}};
    auto code = request(settings, "/download", "POST", body.dump(), response);
    Json j;
    int ceiling = preferred > 480 ? 1080 : 480;
    if (code == 400 && preferred > 480 && Json::parse(response.body).value("error", "") == "invalid_quality") {
        ceiling = quality_for(video, 480);
        j = json("/download", "POST", Json{{"id", video.id}, {"quality", ceiling}}.dump(), live);
    } else if (code == 400 && Json::parse(response.body).value("error", "") == "unexpected_field") {
        ceiling = quality_for(video, preferred);
        j = json("/download", "POST", Json{{"id", video.id}, {"quality", ceiling}}.dump(), live);
    } else {
        if (code != 202) throw std::runtime_error(http_error(code));
        j = Json::parse(response.body);
    }
    const auto key = j.at("job").get<std::string>();
    if (!right_job(j, video.id, key)) throw std::runtime_error("Invalid download job");
    auto clear = [&] {
        if (ending) return;
        try {
            const Progress brief = [&](uint64_t, uint64_t) { return status("Closing server job", -1, 0); };
            Transfer response{max_json, 0, nullptr, {}, brief};
            request(settings, "/file?job=" + key, "DELETE", "", response, 3L);
        } catch (const std::exception &) { /* The server also expires abandoned jobs. */ }
    };
    try {
        unsigned attempts = 0;
        while (right_job(j, video.id, key) && (j.at("state") == "queued" || j.at("state") == "running")) {
            if (++attempts > 21600) throw std::runtime_error("Server preparation timed out");
            const auto whole = j.find("total");
            int part = whole != j.end() && whole->is_number_unsigned()
                ? percent(j.value("bytes", uint64_t(0)), whole->get<uint64_t>()) : -1;
            if (!status("Preparing video", part, 2000)) throw std::runtime_error("Cancelled");
            j = json("/status?job=" + key, "GET", "", live);
        }
        if (right_job(j, video.id, key) && j.at("state") == "failed") {
            if (j.at("error") == "video_too_large")
                throw std::runtime_error("No available version fits the download limit or remaining space.");
            if (j.at("error") == "compatible_format_unavailable")
                throw std::runtime_error("No compatible MP4 fits at any available resolution.");
        }
        if (!right_job(j, video.id, key) || j.at("state") != "ready")
            throw std::runtime_error("The server could not prepare this video");
        const uint64_t bytes = j.at("bytes").get<uint64_t>();
        if (!j.at("height").is_number_unsigned() || j.at("height") < 1 || j.at("height") > ceiling)
            throw std::runtime_error("The server returned an unsupported resolution");
        const int actual_height = j.at("height").get<int>();
        if (!bytes || bytes > room || bytes > shelf.room())
            throw std::runtime_error("Not enough space for this video");
        constexpr uint64_t chunk = card::chunk;
        const bool split = bytes > chunk && j.value("part_bytes", uint64_t(0)) == chunk;
        if (!split && bytes > (256u << 20))
            throw std::runtime_error("Update your server for large downloads");
        const auto resolution = std::to_string(actual_height) + "p";
        if (actual_height != preferred) {
            const auto warning = "Resolution changed\n" + std::to_string(preferred) +
                                 "p unavailable. Using " + resolution + ".";
            if (!status(warning.c_str(), -1, 3500)) throw std::runtime_error("Cancelled");
        }
        const auto saving = "Saving at " + resolution;
        card::Download download(shelf.staging(), bytes);
        for (uint64_t start = 0; start < bytes;) {
            const auto length = split ? std::min(bytes - start, chunk) : bytes;
            const auto path = "/file?job=" + key + (split ? "&part=" + std::to_string(start / chunk) : "");
            auto *output = download.open_at(start);
            const auto position = ftello(output);
            if (position < 0) throw std::runtime_error("Cannot read SD file position");
            const Progress update = [&](uint64_t done, uint64_t) {
                return download.renew() && status(saving.c_str(), percent(start + done, bytes), 0);
            };
            for (int attempt = 0;; ++attempt) {
                Transfer transfer{static_cast<size_t>(length), 0, output, {}, update};
                try {
                    if (request(settings, path, "GET", "", transfer, split ? 300L : 1800L) != 200 ||
                        transfer.size != length) throw std::runtime_error("The file transfer was incomplete");
                    break;
                } catch (const std::runtime_error &) {
                    if (!split || attempt >= 2 || transfer.cancelled || ending || ferror(output) ||
                        fseeko(output, position, SEEK_SET) != 0) throw;
                    if (!status("Retrying transfer", percent(start, bytes), 1000))
                        throw std::runtime_error("Cancelled");
                }
            }
            start += length;
        }
        download.save(shelf, {video, bytes, actual_height});
    } catch (...) { clear(); throw; }
    clear();
}

}
