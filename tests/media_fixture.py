"""Loopback Jellyfin and Plex fixtures for the SDK simulator. No live account data."""
import json
import secrets
from pathlib import Path
from urllib.parse import parse_qs

APP_VERSION = json.loads((Path(__file__).resolve().parents[1] / "reelay/manifest.json").read_text())["version"]
JELLY = secrets.token_hex(16)
CLOUD = secrets.token_urlsafe(21)
SERVER = secrets.token_urlsafe(21)
CID = "7"*40
SID = "1"*32
UID = "2"*32
ITEM = "3"*32
SOURCE = "4"*32
REQUESTS = []
MODE = ""
DEVICES = {}


def reply(h, request):
    path = request.path
    if not path.startswith(("/plex/", "/clients/", "/pms/", "/jellyfin/")):
        assert "X-Plex-Token" not in h.headers and JELLY not in h.headers.get("Authorization", "")
        return False
    params = parse_qs(request.query)
    auth = h.headers.get("Authorization", "")
    token = h.headers.get("X-Plex-Token")
    client = h.headers.get("X-Plex-Client-Identifier")
    assert not h.headers.get("X-Goog-Api-Key")
    assert not any(secret in h.path for secret in [JELLY, CLOUD, SERVER])
    REQUESTS.append((h.command, path))
    data = h.server.clip.read_bytes() if path.endswith(("/Download", "/file.mp4", "/stream.mp4")) else b""
    origin = "https://127.0.0.1:" + str(h.server.server_port)
    code, payload = 200, {}
    if path.startswith("/jellyfin/"):
        assert not token and not client and auth.startswith('MediaBrowser Client="Reelay"')
        device = auth.split('DeviceId="')[1].split('"')[0]
        assert len(device) == 32 and DEVICES.setdefault("jellyfin", device) == device
        if path.startswith(("/jellyfin/QuickConnect/", "/jellyfin/Users/Authenticate")):
            assert 'Token=' not in auth
        else:
            assert auth.endswith('Token="' + JELLY + '"')
        if path == "/jellyfin/QuickConnect/Initiate":
            assert h.command == "POST"
            payload = dict(Code="125643", Secret="abc1234")
        elif path == "/jellyfin/QuickConnect/Connect":
            assert params == {"secret": ["abc1234"]}
            payload = dict(Authenticated=MODE != "pending")
        elif path == "/jellyfin/Users/AuthenticateWithQuickConnect":
            assert h.command == "POST" and json.loads(h.rfile.read(int(h.headers["Content-Length"]))) == {"Secret":"abc1234"}
            payload = dict(User=dict(Id=UID, Name="Alex"), AccessToken=JELLY, ServerId=SID)
        elif path == "/jellyfin/UserViews":
            assert params["userId"] == [UID]
            payload = dict(Items=[dict(Id="music", Name="Music", CollectionType="music"),
                                  dict(Id="films", Name="Home movies", CollectionType="homevideos")])
        elif path == "/jellyfin/Items":
            assert params["userId"] == [UID] and params["parentId"] == ["films"]
            payload = dict(Items=[dict(Id=ITEM, Name="A trip to the mountains", Type="Video", RunTimeTicks=20000000)],
                           TotalRecordCount=1)
        elif path == "/jellyfin/Items/" + ITEM:
            src = dict(Id=SOURCE, Container="mp4", Size=h.server.clip.stat().st_size, MediaStreams=[
                dict(Type="Video", Codec="h264", Width=640, Height=360 if MODE == "direct" else 1080),
                dict(Type="Audio", Codec="aac", Channels=2)])
            payload = dict(Id=ITEM, Type="Video", CanDownload=True, Name="A trip to the mountains",
                           MediaSources=[src], RunTimeTicks=80000000 if MODE == "short" else 20000000)
        elif path == "/jellyfin/Users/Me":
            payload = dict(Id=UID, Policy=dict(EnableContentDownloading=MODE != "deny",
                           EnableAudioPlaybackTranscoding=True, EnableVideoPlaybackTranscoding=True,
                           EnableMediaPlayback=True))
        elif path.endswith("/Images/Primary"):
            data = h.server.art.read_bytes()
        elif path.endswith("/stream.mp4"):
            assert params["mediaSourceId"] == [SOURCE] and params["videoCodec"] == ["h264"]
            assert params["audioCodec"] == ["aac"] and params["maxHeight"] == ["360"]
            if MODE == "invalid":
                data = b"<html>failure</html>"
        elif path.endswith("/Download"):
            assert MODE == "direct"
        else:
            raise AssertionError(path)
    else:
        assert not auth and client and len(client) == 32 and h.headers["X-Plex-Product"] == "Reelay"
        assert DEVICES.setdefault("plex", client) == client
        if path.startswith("/plex/") or path == "/pms/identity":
            assert token is None
        elif path.startswith("/clients/"):
            assert token == CLOUD
        else:
            assert token == SERVER
        if path == "/plex/api/v2/pins":
            assert h.command == "POST"
            assert h.headers["X-Plex-Version"] == APP_VERSION
            code = {"legacy-pin": 200, "unavailable-pin": 503}.get(MODE, 201)
            payload = dict(id=223, code="42MN", authToken=None, expiresIn=900)
        elif path == "/plex/api/v2/pins/223":
            assert h.command == "GET"
            if MODE == "bad-poll":
                code = 201
            payload = dict(id=223, authToken=None if MODE == "legacy-pin" else CLOUD)
        elif path == "/clients/api/v2/resources":
            payload = [dict(name="Media room", provides="server", clientIdentifier=CID, accessToken=SERVER,
                            connections=[dict(uri="http://insecure.invalid"), dict(uri=origin + "/pms")])]
        elif path == "/pms/identity":
            payload = dict(MediaContainer=dict(machineIdentifier=CID))
        elif path == "/pms/library/sections":
            payload = dict(MediaContainer=dict(Directory=[dict(key="1", title="Series", type="show"),
                                                         dict(key="2", title="Family movies", type="movie")]))
            if MODE == "expired":
                code = 401
        elif path == "/pms/library/sections/1/all":
            assert params["X-Plex-Container-Size"] == ["24"]
            page = int(params["X-Plex-Container-Start"][0])
            shows = [dict(title=f"Forest walks {x}", ratingKey=str(10+x), type="show") for x in range(25)]
            payload = dict(MediaContainer=dict(totalSize=25, Metadata=shows[page:page+24]))
        elif path in ["/pms/library/metadata/10/children", "/pms/library/metadata/34/children"]:
            payload = dict(MediaContainer=dict(Metadata=[dict(title="Season 1", ratingKey="41", type="season")]))
        elif path == "/pms/library/metadata/41/children":
            payload = dict(MediaContainer=dict(Metadata=[dict(title="Winding path", ratingKey="92", type="episode",
                                                parentIndex=1, index=2, duration=2000)]))
        elif path == "/pms/library/metadata/92":
            part = dict(key="/library/parts/199/29/file.mp4", size=h.server.clip.stat().st_size)
            if MODE == "unsafe":
                part["key"] = "https://other.invalid/file.mp4"
            video = dict(container="mp4", videoCodec="h264", audioCodec="aac", height=360, width=640, Part=[part])
            payload = dict(MediaContainer=dict(Metadata=[dict(title="Winding path", grandparentTitle="Forest walks",
                ratingKey="92", type="episode", parentIndex=1, index=2, duration=2000, thumb="poster",
                Media=[dict(video, height=1080), video])]))
        elif path == "/pms/library/metadata/92/thumb":
            data = h.server.art.read_bytes()
        elif path == "/pms/library/parts/199/29/file.mp4":
            assert params == {"download":["1"]}
            if MODE == "refused":
                code, data = 403, b""
            if MODE == "truncated":
                data = data[:1200]
        else:
            raise AssertionError(path)
    if not data:
        data = json.dumps(payload).encode()
    h.send_response(code)
    if not path.endswith("stream.mp4"):
        h.send_header("Content-Length", str(len(data)))
    h.end_headers()
    h.wfile.write(data)
    return True

def exercises(work, drive, pairing, clip, files):
    global MODE
    data = work / "data"
    videos = data / "videos"
    jelly, plex = "wheel 1; select; ", "select; "
    drive("Reelay home and light mode", "shot 00-reelay; wheel 4; select; wheel 2; select; back; shot 44-light-servers")
    opts = data / "settings.json"
    assert json.loads(opts.read_text()) == dict(quality=360, delete_after_playback=True, light_theme=True)
    drive("Reelay independent settings", "shot 44-restart; wheel 4; select; wheel 2; select")
    assert not json.loads(opts.read_text())["light_theme"]
    assert not REQUESTS
    step = "select; wait 470; "
    login = jelly + "back; previous; select; wait 500; "
    raw = files / "Reelay-jellyfin.txt"
    origin = pairing["api_url"].removesuffix("/y2tube")
    jf = data / "jellyfin-account.json"
    px = data / "plex-account.json"
    raw.write_text("http://not-local.invalid")
    drive("reject public plaintext and credentials", jelly)
    assert not REQUESTS and not jf.exists()
    raw.write_text(origin + "/jellyfin\n")
    MODE = "pending"
    drive("cancel pending Jellyfin Quick Connect", login + step + "back")
    assert not jf.exists() and REQUESTS[-1][1].endswith("/QuickConnect/Connect")
    MODE = "direct"
    drive("Jellyfin Quick Connect", login + "shot 45-quick; " + step + "shot 46-jelly")
    assert json.loads(jf.read_text())["token"] == JELLY
    raw.unlink()
    target = videos / ("jf-32-" + SID + "-" + ITEM + ".mp4")
    go = jelly + step * 3
    drive("Jellyfin direct save", go + "shot 47-jelly-video; " + step + "shot 48-jelly-saved")
    assert target.read_bytes() == clip.read_bytes()
    assert REQUESTS[-1] == ("GET", "/jellyfin/Items/" + ITEM + "/Download")
    start = len(REQUESTS)
    drive("offline Jellyfin playback", "wheel 2; select; select; select; wait 3100")
    assert not target.exists() and len(REQUESTS) == start
    for MODE in ["deny", "short", "invalid"]:
        drive("reject Jellyfin " + MODE, go + step)
        assert not target.exists() and not list(videos.glob("*.part"))
        if MODE == "deny":
            assert REQUESTS[-1][1] == "/jellyfin/Users/Me"
        else:
            assert REQUESTS[-1][1].endswith("/stream.mp4")
    MODE = "convert"
    drive("converted video without content length", go + "shot 49-convert; " + step)
    assert target.read_bytes() == clip.read_bytes()
    # A 201 carrying valid-looking JSON is success only at PIN creation.
    for MODE in ["legacy-pin", "unavailable-pin", "bad-poll"]:
        start = len(REQUESTS)
        poll = "" if MODE == "unavailable-pin" else step
        drive("Plex pairing " + MODE, plex + "wait 500; " + poll + "shot 50-" + MODE + "; back")
        expected = [("POST", "/plex/api/v2/pins")]
        if MODE != "unavailable-pin":
            expected.append(("GET", "/plex/api/v2/pins/223"))
        assert REQUESTS[start:] == expected and not px.exists()
    MODE = "created-pin"
    drive("Plex 201 Created, approval and server discovery", plex + "wait 500; shot 50-pin; " + step +
          "shot 51-select; " + step + "shot 52-plex")
    assert (work / "50-pin.ppm").read_bytes() == (work / "50-legacy-pin.ppm").read_bytes()
    auth = json.loads(px.read_text())
    assert auth["token"] == SERVER and CLOUD not in px.read_text()
    assert DEVICES["plex"] != DEVICES["jellyfin"]
    assert auth["base"] == origin + "/pms"
    target = videos / ("px-40-" + CID + "-92.mp4")
    go = plex + step * 5
    for MODE in ["unsafe", "refused", "truncated"]:
        drive("Plex " + MODE, go + step)
        assert not target.exists() and not list(videos.glob("*.part"))
        assert REQUESTS[-1][1].endswith("/metadata/92" if MODE == "unsafe" else "/file.mp4")
    MODE = "expired"
    drive("Plex session expired", plex + step + "shot 53-expired")
    assert REQUESTS[-1][1] == "/pms/library/sections"
    MODE = ""
    drive("Plex library, pagination, seasons, episodes and queue",
          "shot 54-servers; select; " + step + "shot 55-libraries; " +
          step + "wheel 24; " + step + "shot 56-page; " + step * 2 + "shot 57-episodes; " + step +
          "shot 58-plex-video; next; select; " + "back; wait 400; " * 5 +
          "wheel 3; select; shot 59-queue; " + step + "shot 60-plex-saved")
    assert target.read_bytes() == clip.read_bytes()
    assert REQUESTS[-1] == ("GET", "/pms/library/parts/199/29/file.mp4")
    assert ("GET", "/pms/library/metadata/34/children") in REQUESTS
    for prefix, account in [(jelly, jf), (plex, px)]:
        drive("forget service account", prefix + "wheel 2; select; wheel 1; select")
        assert not account.read_bytes()
    assert target.read_bytes() == clip.read_bytes()
    assert set(json.loads(opts.read_text())) == {"quality", "delete_after_playback", "light_theme"}
    assert not (data / "youtube.key").exists()
    print("Media library and account tests passed", flush=True)
