#pragma once
#include "library.hpp"
#include <cstdio>

namespace tube::media {
enum class Service { jellyfin, plex };
const char *name(Service);
struct Account {
    Service service;
    std::string base, device, token, user, server, label;
};
struct Login {
    Account pending;
    std::string code, secret;
};
struct Server {
    Account account;
    std::vector<std::string> urls;
};
struct Item {
    std::string id, title, note;
    bool folder;
};
struct Listing {
    std::vector<Item> entries;
    bool more = false;
};
struct File {
    Service service = Service::jellyfin;
    std::string server, path;
    uint64_t size = 0;
};
struct Movie {
    Video video;
    File file;
    std::string art;
};

std::string jelly_address(y2_program *);
bool valid_base(const std::string &);
Account load(y2_program *, Service);
void forget(y2_program *, Service);
void save(y2_program *, const Account &);
Login begin(y2_program *, Service, std::string, const Progress &);
std::vector<Server> finish(const Login &, const Progress &);
Account connect(const Server &, const Progress &);
Listing browse(const Account &, const std::string &parent, int start, const Progress &);
Movie movie(const Account &, const Item &, int preference, const Progress &);
std::string thumbnail(const Account &, const Movie &, const Progress &);
void download(y2_program *, const Video &, const File &, Shelf &, const Status &);

// Common bounded transport. Account credentials stay in headers on one origin.
struct Response {
    long code;
    std::string body;
    size_t size;
};
Response send(const std::string &url, const std::vector<std::string> &headers, const char *method,
              const std::string &body, const Progress &, size_t limit, FILE *file = nullptr,
              bool allow_lan = false);
}
