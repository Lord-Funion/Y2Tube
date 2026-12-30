// Only linked into a temporary simulator copy by check.py.
#include "web.hpp"
#include <cassert>
#include <cstdlib>
#include <cstring>

namespace reelay {
static string header(const y2_ask *options, const string &prefix) {
    for (auto h = options->headers; *h; ++h)
        if (string(*h).rfind(prefix, 0) == 0) return string(*h).substr(prefix.size());
    return {};
}

int fixture(y2_program *, const char *url, const y2_ask *options, char **body, size_t *length) {
    const string path = url;
    const auto token = header(options, "X-Plex-Token: ");
    const auto auth = header(options, "Authorization: ");
    auto send = [&](const char *text, int code = 200) {
        *body = strdup(text);
        *length = std::strlen(text);
        return code;
    };
    assert(header(options, "Accept: ") == "application/json");
    if (path.rfind("https://a/", 0) == 0) {
        assert(token.empty() && auth.find("MediaBrowser ") == 0);
        if (path == "https://a/QuickConnect/Initiate") {
            assert(string(options->method) == "POST" && auth.find("Token=") == string::npos);
            return send(R"({"Code":"123456","Secret":"test_approval"})");
        }
        if (path == "https://a/QuickConnect/Connect?secret=test_approval")
            return send(R"({"Authenticated":true})");
        if (path == "https://a/Users/AuthenticateWithQuickConnect") {
            assert(string(options->method) == "POST");
            assert(string(static_cast<const char *>(options->data), options->size) == R"({"Secret":"test_approval"})");
            return send(R"({"AccessToken":"test_jelly","ServerId":"jf","User":{"Id":"alice","Name":"Alice"}})");
        }
        assert(auth.find("Token=\"test_jelly\"") != string::npos);
        if (path == "https://a/UserViews?userId=alice")
            return send(R"({"Items":[{"Name":"TV","Id":"shows","CollectionType":"tvshows"}]})");
        if (path.find("parentId=shows&") != string::npos)
            return send(R"({"Items":[{"Name":"Series","Id":"season","Type":"Series","IsFolder":true}]})");
        if (path.find("parentId=season&") != string::npos)
            return send(R"({"Items":[{"Name":"Part one","Id":"i42","Type":"Episode","SeriesName":"Series","ParentIndexNumber":1,"IndexNumber":2,"RunTimeTicks":54000000000}]})");
        assert(false);
    }
    assert(auth.empty() && header(options, "X-Plex-Client-Identifier: ").size() == 32);
    if (path == "https://plex.tv/api/v2/pins") {
        assert(token.empty() && string(options->method) == "POST");
        return send(R"({"id":110,"code":"ABCD"})", 201);
    }
    if (path == "https://plex.tv/api/v2/pins/110") {
        assert(token.empty());
        static int poll = 0;
        if (!poll++) return send(R"({"authToken":null})");
        return send(R"({"authToken":"test_account"})");
    }
    if (path.find("https://clients.plex.tv/api/v2/resources?") == 0) {
        assert(token == "test_account");
        return send(R"([{"provides":"server","name":"Test","clientIdentifier":"machine","accessToken":"test_server","connections":[{"uri":"http://insecure.test"},{"uri":"https://wrong.test","local":true},{"uri":"https://right.test"}]}])");
    }
    if (path == "https://wrong.test/identity" || path == "https://right.test/identity") {
        assert(token.empty());
        return path == "https://wrong.test/identity" ?
            send(R"({"MediaContainer":{"machineIdentifier":"different"}})") :
            send(R"({"MediaContainer":{"machineIdentifier":"machine"}})");
    }
    assert(token == "test_server" && path.rfind("https://right.test/", 0) == 0);
    if (path == "https://right.test/library/sections")
        return send(R"({"MediaContainer":{"Directory":[{"key":"1","type":"movie","title":"Movies"}]}})");
    if (path == "https://right.test/library/sections/1/all?X-Plex-Container-Start=0&X-Plex-Container-Size=24")
        return send(R"({"MediaContainer":{"totalSize":2,"Metadata":[{"ratingKey":"42","type":"movie","title":"A film","duration":6000000}]}})");
    if (path == "https://right.test/library/sections/1/all?X-Plex-Container-Start=1&X-Plex-Container-Size=24")
        return send(R"({"MediaContainer":{"totalSize":2,"Metadata":[{"ratingKey":"43","type":"movie","title":"Next film","duration":480000}]}})");
    assert(false);
    return -1;
}
}
