#include "library.hpp"
#include "brand.hpp"
#ifdef Y2TUBE_SD
#include "card.hpp"
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <curl/curl.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <sys/statvfs.h>
#include <unistd.h>

namespace tube {
#ifndef Y2TUBE_SD
constexpr size_t max_items = 128;
#endif

static uint64_t movie_size(const fs::path &file) {
#ifdef Y2TUBE_SD
    return card::size(file);
#else
    return fs::file_size(file);
#endif
}

bool ascii_id(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') || c == '-' || c == '_';
}

bool bare_id(const std::string &value) {
    return value.size() == 11 && std::all_of(value.begin(), value.end(), ascii_id);
}

#ifdef Y2TUBE_SD
constexpr int max_saved_height = 1080;
constexpr size_t quality_count = 5;
#else
constexpr int max_saved_height = 480;
constexpr size_t quality_count = 3;
#endif

bool valid_height(int height) {
    return height == 240 || height == 360 || height == 480 ||
           (max_saved_height == 1080 && (height == 720 || height == 1080));
}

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

Video parse_video(const Json &j, bool local) {
    Video v{j.at("id").get<std::string>(), human_text(j, "title", 720),
            human_text(j, "channel", 480), j.at("duration").get<int>(),
            j.at("thumbnail").get<bool>(), j.at("qualities").get<std::vector<int>>()};
    if (!(local ? local_id(v.id) : bare_id(v.id)) || v.duration <= 0 || v.duration > 21600 || v.qualities.empty() ||
        v.qualities.size() > quality_count || !std::all_of(v.qualities.begin(), v.qualities.end(), valid_height))
        throw std::runtime_error("Invalid video metadata");
    return v;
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

namespace {
struct Curl {
    void *library = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
    template<typename T> T symbol(const char *name) const {
        auto ptr = library ? reinterpret_cast<T>(dlsym(library, name)) : nullptr;
        if (!ptr) throw std::runtime_error("The HTTPS library is unavailable");
        return ptr;
    }
    ~Curl() { if (library) dlclose(library); }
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
    option(CURLOPT_USERAGENT, APP_NAME "/" APP_VERSION);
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

bool valid_authority(std::string host) {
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

Shelf::Shelf(const fs::path &home) : directory(home / "videos") {
    fs::create_directories(directory);
    std::error_code ec;
    fs::remove(staging(), ec);
    fs::remove(directory / "metadata.part", ec);
    fs::remove(directory / "resume.part", ec);
    for (const auto &item : fs::directory_iterator(directory)) {
        const auto file = item.path();
        if (file.extension() == ".mp4" && local_id(file.stem()) &&
            !fs::exists(directory / (file.stem().string() + ".json")))
            fs::remove(file, ec);
    }
}

fs::path Shelf::film(const std::string &id) const {
    if (!local_id(id)) throw std::runtime_error("Invalid saved video ID");
#ifdef Y2TUBE_SD
    auto index = directory / (id + ".json");
    if (fs::exists(index)) {
        const auto record = Json::parse(bounded_read(index, 4096));
        if (record.contains("card")) {
            auto path = card::resolve(record);
            if (movie_size(path) != record.at("bytes").get<uint64_t>())
                throw std::runtime_error("SD video has changed");
            return path;
        }
    }
#endif
    return directory / (id + ".mp4");
}

fs::path Shelf::staging() const { return directory / "download.part"; }

std::vector<Saved> Shelf::items() const {
    std::vector<Saved> list;
    for (const auto &item : fs::directory_iterator(directory)) {
#ifndef Y2TUBE_SD
        if (list.size() == max_items) break;
#endif
        if (item.path().extension() != ".json" || !item.is_regular_file()) continue;
        try {
            const auto j = Json::parse(bounded_read(item.path(), 4096));
            auto v = parse_video(j.at("video"), true);
            const auto bytes = j.at("bytes").get<uint64_t>();
            const int height = j.at("height").get<int>();
            if (v.id == item.path().stem() && height > 0 && height <= max_saved_height && bytes > 0 &&
                bytes <= file_limit && movie_size(film(v.id)) == bytes)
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
    try { return fs::exists(film(id)); }
    catch (const std::exception &) { return false; }
}

// Keep a bad or interrupted progress write independent of the video index.
// Positions belong to this app, this media ID and this copy of the video.
int64_t Shelf::resume_ms(const Video &v) const {
    try {
        const auto movie = film(v.id);
        auto path = directory / (v.id + ".resume");
        if (!fs::is_regular_file(path)) return 0;
        auto record = Json::parse(bounded_read(path, 512));
        if (!record.at("ms").is_number_integer() || record.at("bytes") != movie_size(movie) ||
            record.at("id") != v.id || record.at("duration") != v.duration) return 0;
        auto pos = record.at("ms").get<int64_t>();
        if (pos >= 1000 && pos < v.duration * 1000LL) return pos;
    } catch (const std::exception &) { /* A missing or unreadable marker starts at zero. */ }
    return 0;
}

void Shelf::remember(const Video &v, int64_t position) const {
    const auto movie = film(v.id);
    const auto path = directory / (v.id + ".resume");
    if (position < 1000 || position >= v.duration * 1000LL) {
        fs::remove(path);
        return;
    }
    auto data = Json{{"id", v.id}, {"bytes", movie_size(movie)}, {"duration", v.duration},
                     {"ms", position}}.dump();
    auto stage = directory / "resume.part";
    RemoveOnExit clean{stage};
    std::unique_ptr<FILE, int (*)(FILE *)> file(fopen(stage.c_str(), "wb"), fclose);
    if (!file || fwrite(data.data(), 1, data.size(), file.get()) != data.size() ||
        fflush(file.get()) || fsync(fileno(file.get())))
        throw std::runtime_error("Could not save your position. Check free space.");
    file.reset();
    fs::rename(stage, path);
}

void Shelf::remove(const std::string &id) {
    const auto movie = film(id);
#ifdef Y2TUBE_SD
    if (movie.parent_path() != directory) card::erase(movie);
    else
#endif
        fs::remove(movie);
    fs::remove(directory / (id + ".json"));
    fs::remove(directory / (id + ".resume"));
}

void Shelf::commit(const Saved &s, const fs::path &partial) {
    auto output = film(s.video.id);
#ifdef Y2TUBE_SD
    const bool sd = partial.parent_path() != directory;
    if (sd) {
        if (partial.parent_path() != card::folder()) throw std::runtime_error("SD card changed");
        output = partial;
        output.replace_extension(partial.extension() == ".pieces" ? ".parts" : ".mp4");
    }
#endif
    if (fs::exists(output)) throw std::runtime_error("This video is already saved");
    const auto &v = s.video;
    Json video{{"id", v.id}, {"title", v.title}, {"channel", v.channel}, {"duration", v.duration},
               {"thumbnail", v.thumbnail}, {"qualities", v.qualities}};
    const auto stage = directory / "metadata.part";
    RemoveOnExit clean{stage};
    Json metadata{{"video", video}, {"bytes", s.bytes}, {"height", s.height}};
#ifdef Y2TUBE_SD
    if (sd) metadata["card"] = output.filename().string();
#endif
    const auto raw = metadata.dump();
    std::unique_ptr<FILE, int (*)(FILE *)> record(fopen(stage.c_str(), "wb"), fclose);
    if (!record || fwrite(raw.data(), 1, raw.size(), record.get()) != raw.size() ||
        fflush(record.get()) != 0 || fsync(fileno(record.get())) != 0)
        throw std::runtime_error("Could not save video metadata");
    record.reset();
    fs::remove(directory / (v.id + ".resume"));
    fs::rename(partial, output);
    try { fs::rename(stage, directory / (v.id + ".json")); }
    catch (...) { std::error_code ec; fs::rename(output, partial, ec); throw; }
    int fd = open(directory.c_str(), O_RDONLY | O_DIRECTORY);
    if (fd >= 0) { fsync(fd); close(fd); }
}

uint64_t Shelf::room() const {
    auto target = directory;
#ifdef Y2TUBE_SD
    card::require_mounted();
    if (!card::root().empty()) target = card::root();
#else
    if (items().size() >= max_items) throw std::runtime_error("Delete a saved video first");
#endif
    struct statvfs space{};
    if (statvfs(target.c_str(), &space) < 0)
        throw std::runtime_error("Could not check available storage");
    const uint64_t free = uint64_t(space.f_frsize) * space.f_bavail;
    constexpr uint64_t reserve = 64u << 20;
    const auto remaining = shelf_limit - std::min(shelf_limit, used());
    const uint64_t room = std::min({file_limit, remaining, free > reserve ? free - reserve : 0});
    if (room < 12) throw std::runtime_error("Video storage is full");
    return room;
}

int quality_for(const Video &v, int preferred) {
    int picked = 0;
    for (int height : v.qualities) if (height <= preferred && height > picked) picked = height;
    return picked ? picked : *std::min_element(v.qualities.begin(), v.qualities.end());
}

std::string size_label(uint64_t bytes) {
    char display[40];
    if (bytes >= (1ULL << 30)) std::snprintf(display, sizeof(display), "%.2f GiB", bytes / 1073741824.0);
    else std::snprintf(display, sizeof(display), "%.1f MiB", bytes / 1048576.0);
    return display;
}
}
