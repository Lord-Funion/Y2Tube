#include "client.hpp"
#include "media.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <curl/curl.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>
#include <sys/statvfs.h>
#include <unistd.h>

namespace tube {
namespace {
constexpr size_t max_json = 128u << 10;
constexpr size_t max_picture = 256u << 10;
constexpr size_t max_items = 128;

bool ascii_id(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') || c == '-' || c == '_';
}

bool bare_id(const std::string &value) {
    return value.size() == 11 && std::all_of(value.begin(), value.end(), ascii_id);
}

bool valid_height(int height) { return height == 240 || height == 360 || height == 480; }

std::string human_text(const Json &j, const char *key, size_t limit) {
    auto value = j.at(key).get<std::string>();
    if (value.empty() || value.size() > limit) throw std::runtime_error("Invalid catalog text");
    for (char &c : value) if (static_cast<unsigned char>(c) < 32 || c == 127) c = ' ';
    return value;
}

// Local media IDs have a distinct namespace. Catalog requests still require bare IDs.
bool local_id(const std::string &id) {
    return bare_id(id) || (id.size() > 11 && id.size() <= 145 &&
        (id.compare(0, 3, "jf-") == 0 || id.compare(0, 3, "px-") == 0) &&
        std::all_of(id.begin(), id.end(), ascii_id));
}

Video parse_video(const Json &j, bool local = false) {
    Video v{j.at("id").get<std::string>(), human_text(j, "title", 720),
            human_text(j, "channel", 480), j.at("duration").get<int>(),
            j.at("thumbnail").get<bool>(), j.at("qualities").get<std::vector<int>>()};
    if (!(local ? local_id(v.id) : bare_id(v.id)) || v.duration <= 0 || v.duration > 21600 || v.qualities.empty() ||
        v.qualities.size() > 3 || !std::all_of(v.qualities.begin(), v.qualities.end(), valid_height))
        throw std::runtime_error("Invalid video metadata");
    return v;
}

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

std::string bounded_read(const fs::path &path, size_t limit) {
    std::ifstream input(path, std::ios::binary);
    std::string output(limit + 1, '\0');
    input.read(output.data(), static_cast<std::streamsize>(output.size()));
    if (input.bad() || !input.is_open() || static_cast<size_t>(input.gcount()) > limit)
        throw std::runtime_error("Could not read saved metadata");
    output.resize(static_cast<size_t>(input.gcount()));
    return output;
}

struct Curl {
    void *library = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
    template<typename T> T symbol(const char *name) const {
        auto ptr = library ? reinterpret_cast<T>(dlsym(library, name)) : nullptr;
        if (!ptr) throw std::runtime_error("The HTTPS library is unavailable");
        return ptr;
    }
    ~Curl() { if (library) dlclose(library); }
};

struct Transfer {
    size_t limit, size = 0;
    FILE *file;
    std::string body;
    const Progress &report;
    bool cancelled = false;
};

size_t receive(char *data, size_t size, size_t count, void *opaque) {
    auto &t = *static_cast<Transfer *>(opaque);
    if (size && count > (t.limit - t.size) / size) return 0;
    const size_t bytes = size * count;
    if (t.file) {
        if (fwrite(data, 1, bytes, t.file) != bytes) return 0;
    } else {
        try { t.body.append(data, bytes); } catch (...) { return 0; }
    }
    t.size += bytes;
    return bytes;
}

int progress(void *opaque, curl_off_t total, curl_off_t done, curl_off_t, curl_off_t) {
    auto &t = *static_cast<Transfer *>(opaque);
    try {
        t.cancelled = !t.report(std::max<curl_off_t>(0, done), std::max<curl_off_t>(0, total));
    } catch (...) { t.cancelled = true; }
    return t.cancelled ? 1 : 0;
}

long transmit(const std::string &url, const std::vector<std::string> &fields, const char *method,
              const std::string &body, Transfer &transfer, long timeout, bool allow_lan) {
    static const Curl curl;
    const auto init = curl.symbol<decltype(&curl_easy_init)>("curl_easy_init");
    const auto cleanup = curl.symbol<decltype(&curl_easy_cleanup)>("curl_easy_cleanup");
    const auto set = curl.symbol<decltype(&curl_easy_setopt)>("curl_easy_setopt");
    const auto run = curl.symbol<decltype(&curl_easy_perform)>("curl_easy_perform");
    const auto info = curl.symbol<decltype(&curl_easy_getinfo)>("curl_easy_getinfo");
    const auto append = curl.symbol<decltype(&curl_slist_append)>("curl_slist_append");
    const auto free_headers = curl.symbol<decltype(&curl_slist_free_all)>("curl_slist_free_all");
    std::unique_ptr<CURL, decltype(cleanup)> handle(init(), cleanup);
    if (!handle) throw std::runtime_error("Could not open an HTTPS request");
    std::unique_ptr<curl_slist, decltype(free_headers)> headers(append(nullptr, "Expect:"), free_headers);
    if (!headers || (!body.empty() && !append(headers.get(), "Content-Type: application/json")))
        throw std::runtime_error("Could not create request headers");
    for (const auto &field : fields) {
        if (field.empty()) continue;
        if (field.find_first_of("\r\n\0", 0, 3) != std::string::npos || !append(headers.get(), field.c_str()))
            throw std::runtime_error("Invalid request header");
    }
    CURL *h = handle.get();
    auto option = [&](CURLoption name, auto value) {
        if (set(h, name, value) != CURLE_OK) throw std::runtime_error("HTTPS option unavailable");
    };
    option(CURLOPT_URL, url.c_str());
    option(CURLOPT_PROTOCOLS_STR, allow_lan ? "http,https" : "https");
    option(CURLOPT_FOLLOWLOCATION, 0L);
    option(CURLOPT_PROXY, "");
    option(CURLOPT_SSL_VERIFYPEER, 1L);
    option(CURLOPT_SSL_VERIFYHOST, 2L);
    // The desktop simulator can use a private CA without installing it system-wide.
    if (const char *ca = std::getenv("SSL_CERT_FILE"); ca && *ca)
        option(CURLOPT_CAINFO, ca);
    option(CURLOPT_NOSIGNAL, 1L);
    option(CURLOPT_TIMEOUT, timeout);
    option(CURLOPT_CONNECTTIMEOUT, 6L);
    option(CURLOPT_LOW_SPEED_TIME, timeout > 30L ? 35L : 12L);
    option(CURLOPT_LOW_SPEED_LIMIT, 1L);
    option(CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(transfer.limit));
    option(CURLOPT_USERAGENT, "Y2Tube/1.5");
    option(CURLOPT_HTTPHEADER, headers.get());
    option(CURLOPT_CUSTOMREQUEST, method);
    option(CURLOPT_WRITEFUNCTION, receive);
    option(CURLOPT_WRITEDATA, &transfer);
    option(CURLOPT_NOPROGRESS, 0L);
    option(CURLOPT_XFERINFOFUNCTION, progress);
    option(CURLOPT_XFERINFODATA, &transfer);
    if (!body.empty() || std::strcmp(method, "POST") == 0) {
        option(CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
        option(CURLOPT_POSTFIELDS, body.c_str());
    }
    long code = 0;
    if (run(h) != CURLE_OK || info(h, CURLINFO_RESPONSE_CODE, &code) != CURLE_OK)
        throw std::runtime_error(transfer.cancelled ? "Cancelled" : "Transfer failed. Check Wi-Fi, the server and the device clock");
    return code;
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

struct RemoveOnExit {
    fs::path path;
    ~RemoveOnExit() { std::error_code ec; fs::remove(path, ec); }
};
}

media::Response media::send(const std::string &url, const std::vector<std::string> &headers,
                            const char *method, const std::string &body, const Progress &progress,
                            size_t limit, FILE *file, bool allow_lan) {
    Transfer t{limit, 0, file, {}, progress};
    const long result = transmit(url, headers, method, body, t, file ? 1800L : 16L, allow_lan);
    return {result, std::move(t.body), t.size};
}

bool valid_server(const std::string &url) {
    if (url.compare(0, 8, "https://") || url.size() < 16 || url.size() > 270 ||
        url.compare(url.size() - 7, 7, "/y2tube")) return false;
    auto host = url.substr(8, url.size() - 15);
    auto colon = host.find(':');
    if (colon != std::string::npos) {
        auto port = host.substr(colon + 1);
        if (port.empty() || port.size() > 5 ||
            !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; }) ||
            std::stoul(port) == 0 || std::stoul(port) > 65535) return false;
        host.resize(colon);
    }
    for (size_t begin = 0; begin < host.size();) {
        size_t end = host.find('.', begin);
        if (end == std::string::npos) end = host.size();
        if (end == begin || end - begin > 63 || host[begin] == '-' || host[end - 1] == '-') return false;
        for (size_t at = begin; at < end; ++at)
            if (!ascii_id(host[at]) || host[at] == '_') return false;
        begin = end + 1;
    }
    return !host.empty() && host.size() <= 253 && host.back() != '.';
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

Shelf::Shelf(const fs::path &home) : directory(home / "videos") {
    fs::create_directories(directory);
    std::error_code ec;
    fs::remove(staging(), ec);
    fs::remove(directory / "metadata.part", ec);
    for (const auto &item : fs::directory_iterator(directory)) {
        const auto file = item.path();
        if (file.extension() == ".mp4" && local_id(file.stem()) &&
            !fs::exists(directory / (file.stem().string() + ".json")))
            fs::remove(file, ec);
    }
}

fs::path Shelf::film(const std::string &id) const {
    if (!local_id(id)) throw std::runtime_error("Invalid saved video ID");
    return directory / (id + ".mp4");
}

fs::path Shelf::staging() const { return directory / "download.part"; }

std::vector<Saved> Shelf::items() const {
    std::vector<Saved> list;
    for (const auto &item : fs::directory_iterator(directory)) {
        if (list.size() == max_items) break;
        if (item.path().extension() != ".json" || !item.is_regular_file()) continue;
        try {
            const auto j = Json::parse(bounded_read(item.path(), 4096));
            auto v = parse_video(j.at("video"), true);
            const auto bytes = j.at("bytes").get<uint64_t>();
            const int height = j.at("height").get<int>();
            if (v.id == item.path().stem() && height > 0 && height <= 480 && bytes > 0 &&
                bytes <= file_limit && fs::file_size(film(v.id)) == bytes)
                list.push_back({std::move(v), bytes, height});
        } catch (const std::exception &) { /* An incomplete record never becomes selectable. */ }
    }
    std::sort(list.begin(), list.end(), [](const Saved &a, const Saved &b) {
        return a.video.title < b.video.title;
    });
    return list;
}

uint64_t Shelf::used() const {
    uint64_t total = 0;
    for (const auto &item : items()) total += item.bytes;
    return total;
}

bool Shelf::has(const std::string &id) const {
    return fs::exists(film(id));
}

void Shelf::remove(const std::string &id) {
    fs::remove(film(id));
    fs::remove(directory / (id + ".json"));
}

void Shelf::commit(const Saved &s, const fs::path &partial) {
    auto output = film(s.video.id);
    if (fs::exists(output)) throw std::runtime_error("This video is already saved");
    const auto &v = s.video;
    Json video{{"id", v.id}, {"title", v.title}, {"channel", v.channel}, {"duration", v.duration},
               {"thumbnail", v.thumbnail}, {"qualities", v.qualities}};
    const auto stage = directory / "metadata.part";
    RemoveOnExit clean{stage};
    const auto raw = Json{{"video", video}, {"bytes", s.bytes}, {"height", s.height}}.dump();
    std::unique_ptr<FILE, decltype(&fclose)> record(fopen(stage.c_str(), "wb"), fclose);
    if (!record || fwrite(raw.data(), 1, raw.size(), record.get()) != raw.size() ||
        fflush(record.get()) != 0 || fsync(fileno(record.get())) != 0)
        throw std::runtime_error("Could not save video metadata");
    record.reset();
    fs::rename(partial, output);
    try { fs::rename(stage, directory / (v.id + ".json")); }
    catch (...) { std::error_code ec; fs::remove(output, ec); throw; }
    int fd = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
    if (fd >= 0) { fsync(fd); close(fd); }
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

uint64_t Shelf::room() const {
    if (items().size() >= max_items) throw std::runtime_error("Delete a saved video first");
    struct statvfs space{};
    if (statvfs(directory.c_str(), &space) < 0)
        throw std::runtime_error("Could not check available storage");
    const uint64_t free = uint64_t(space.f_frsize) * space.f_bavail;
    constexpr uint64_t reserve = 64u << 20;
    const auto remaining = shelf_limit - std::min(shelf_limit, used());
    const uint64_t room = std::min({file_limit, remaining, free > reserve ? free - reserve : 0});
    if (room < 12) throw std::runtime_error("Y2Tube storage is full");
    return room;
}

void Client::download(const Video &video, int height, Shelf &shelf, const Status &status,
                      const bool &ending) const {
    if (!bare_id(video.id)) throw std::runtime_error("Invalid catalog ID");
    if (shelf.has(video.id)) throw std::runtime_error("This video is already saved");
    auto partial = shelf.staging();
    RemoveOnExit cleanup{partial};
    const auto room = shelf.room();
    const auto live = [&](uint64_t, uint64_t) { return status("Contacting server", -1, 0); };
    auto j = json("/download", "POST", Json{{"id", video.id}, {"quality", height}}.dump(), live);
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
            if (++attempts > 900) throw std::runtime_error("Server preparation timed out");
            const auto whole = j.find("total");
            int part = whole != j.end() && whole->is_number_unsigned()
                ? percent(j.value("bytes", uint64_t(0)), whole->get<uint64_t>()) : -1;
            if (!status("Preparing video", part, 2000)) throw std::runtime_error("Cancelled");
            j = json("/status?job=" + key, "GET", "", live);
        }
        if (right_job(j, video.id, key) && j.at("state") == "failed") {
            if (j.at("error") == "video_too_large")
                throw std::runtime_error("Over 256 MiB. Try a shorter video or lower resolution.");
            if (j.at("error") == "compatible_format_unavailable")
                throw std::runtime_error("No compatible MP4 fits this resolution and the 256 MiB limit.");
        }
        if (!right_job(j, video.id, key) || j.at("state") != "ready")
            throw std::runtime_error("The server could not prepare this video");
        const uint64_t bytes = j.at("bytes").get<uint64_t>();
        const int actual_height = j.at("height").get<int>();
        if (!bytes || bytes > room || actual_height < 1 || actual_height > height)
            throw std::runtime_error("Video exceeds the requested resolution or available storage");
        std::unique_ptr<FILE, decltype(&fclose)> output(fopen(partial.c_str(), "w+b"), fclose);
        if (!output) throw std::runtime_error("Could not open temporary storage");
        constexpr uint64_t chunk = 8u << 20;
        const bool split = bytes > chunk && j.value("part_bytes", uint64_t(0)) == chunk;
        for (uint64_t start = 0; start < bytes;) {
            const auto length = split ? std::min(bytes - start, chunk) : bytes;
            const auto path = "/file?job=" + key + (split ? "&part=" + std::to_string(start / chunk) : "");
            const Progress update = [&](uint64_t done, uint64_t) {
                return status("Saving video", percent(start + done, bytes), 0);
            };
            for (int attempt = 0;; ++attempt) {
                Transfer transfer{static_cast<size_t>(length), 0, output.get(), {}, update};
                try {
                    if (request(settings, path, "GET", "", transfer, split ? 300L : 1800L) != 200 ||
                        transfer.size != length) throw std::runtime_error("The file transfer was incomplete");
                    break;
                } catch (const std::runtime_error &) {
                    if (!split || attempt >= 2 || transfer.cancelled || ending || ferror(output.get()) ||
                        fseek(output.get(), static_cast<long>(start), SEEK_SET) != 0) throw;
                    if (!status("Retrying transfer", percent(start, bytes), 1000))
                        throw std::runtime_error("Cancelled");
                }
            }
            start += length;
        }
        if (fflush(output.get()) != 0 || fseek(output.get(), 0, SEEK_SET) != 0)
            throw std::runtime_error("The file transfer was incomplete");
        char header[8];
        if (fread(header, 1, sizeof(header), output.get()) != sizeof(header) ||
            memcmp(header + 4, "ftyp", 4) != 0 || fsync(fileno(output.get())) != 0)
            throw std::runtime_error("The transfer did not contain a usable MP4");
        output.reset();
        shelf.commit({video, bytes, actual_height}, partial);
    } catch (...) { clear(); throw; }
    clear();
}

int quality_for(const Video &v, int preferred) {
    int picked = 0;
    for (int height : v.qualities) if (height <= preferred && height > picked) picked = height;
    return picked ? picked : *std::min_element(v.qualities.begin(), v.qualities.end());
}

std::string size_label(uint64_t bytes) {
    char display[40];
    std::snprintf(display, sizeof(display), "%.1f MiB", bytes / 1048576.0);
    return display;
}
}
