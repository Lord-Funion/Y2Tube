"""Drive the SDK simulator against the real PHP/Python application over local TLS."""
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import runpy
import secrets
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import parse_qs, urlsplit
import media_fixture

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "app/build"
MANIFEST = json.loads((ROOT / "app/manifest.json").read_text())
REELAY = json.loads((ROOT / "reelay/manifest.json").read_text())
REELAY_BUILD = ROOT / "reelay/build"
PNG = runpy.run_path(str(ROOT / "Y2Linux/sdk/y2app"))["png"]
VID = "aaaaaaaaaaa"
DONE = "back; back; previous; select; "
TYPE_A = "play; select; " + DONE
SEARCH = "wheel 1; select; wheel 1; select; " + TYPE_A + "wait 550; shot 04-search; select; wait 500; shot 05-details"
PLAY = "wheel 2; select; select; select"
CALLS = []
SEARCH_CALLS = []
TEST_CHANNEL = "UC" + "Z" * 22
PERMISSION_POSTS = []
DOWNLOADS = []
PARTS = []
BROWSE = []
FAKE_KEY = secrets.token_urlsafe(30)


class TLS(BaseHTTPRequestHandler):
    """Terminate HTTPS for a disposable loopback-only PHP development server."""
    fail_transfer = False
    legacy = False

    def forward(self):
        request = urlsplit(self.path)
        if request.path.startswith("/jfactual/") and hasattr(self.server, "jellyfin"):
            return self.server.jellyfin.forward(self)
        if media_fixture.reply(self, request):
            return
        if request.path.startswith(("/youtube/v3/", "/vi/")):
            assert "Authorization" not in self.headers and FAKE_KEY not in self.path
            args = parse_qs(request.query)
            SEARCH_CALLS.append((request.path, args))
            if request.path.startswith("/vi/"):
                assert "X-Goog-Api-Key" not in self.headers
                data = self.server.art.read_bytes()
            else:
                assert self.headers["X-Goog-Api-Key"] == FAKE_KEY
                search = request.path == "/youtube/v3/search"
                video_id = "Example0001"
                hit = dict(id={"videoId": video_id} if search else video_id,
                           snippet=dict(title="Mountains &amp; clouds" if search else "Mountains & clouds",
                                        channelTitle="Test channel", channelId=TEST_CHANNEL,
                                        thumbnails={"medium": {
                                            "url": "https://i.ytimg.com/vi/Example0001/mqdefault.jpg"}}))
                payload = {"items": [hit]}
                if search:
                    assert args["q"] == ["a"] and args["safeSearch"] == ["strict"]
                    assert args["type"] == ["video"] and args["order"] == ["relevance"]
                    payload["nextPageToken"] = "abc+/="
                else:
                    assert args["id"] == [video_id]
                data = json.dumps(payload).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return
        assert "X-Goog-Api-Key" not in self.headers
        if request.path in ("/y2tube/channels", "/y2tube/uploads"):
            assert "Authorization" in self.headers
            BROWSE.append((request.path, parse_qs(request.query)))
            if self.legacy:
                self.send_error(404)
                return
        conn = http.client.HTTPConnection("127.0.0.1", self.server.php, timeout=6)
        headers = {name: self.headers[name] for name in ("Authorization", "Content-Type") if name in self.headers}
        try:
            body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
            if request.path == "/y2tube/download":
                DOWNLOADS.append(json.loads(body))
            if request.path == "/y2tube/permissions":
                assert "Authorization" in headers and not request.query and FAKE_KEY.encode() not in body
                if self.command == "POST":
                    PERMISSION_POSTS.append(json.loads(body))
            conn.request(self.command, self.path, body, headers)
            resp = conn.getresponse()
            data = resp.read()
            CALLS.append((self.command, self.path.split("?")[0], resp.status))
            self.send_response(resp.status)
            self.send_header("Content-Type", resp.getheader("Content-Type"))
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            if self.command == "GET" and self.path.startswith("/y2tube/file?"):
                if "part" in parse_qs(request.query):
                    part = int(parse_qs(request.query)["part"][0])
                    PARTS.append(part)
                    if part == 2 and PARTS.count(part) == 1:
                        self.wfile.write(data[:12345])
                        return
                    self.wfile.write(data)
                    return
                if self.fail_transfer:
                    self.wfile.write(data[:1200])
                    return
                for start in range(0, len(data), 8192):
                    self.wfile.write(data[start:start + 8192])
                    time.sleep(0.025)
            else:
                self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            pass
        finally:
            conn.close()

    do_GET = do_POST = do_DELETE = forward


def site(work):
    base = work / "server"
    for name in ("public", "originals", "artwork", "state"):
        (base / name).mkdir(parents=True)
    for name in ("public/index.php", "service.py", "worker.py", "channels.py"):
        shutil.copyfile(ROOT / "backend" / name, base / name)
    # A local metadata provider for the disposable server. Never contact YouTube.
    (base / "yt_dlp.py").write_text(f"""
class YoutubeDL:
    def __init__(self, options): pass
    def __enter__(self): return self
    def __exit__(self, *args): pass
    def extract_info(self, url, download):
        assert not download
        video = dict(id="Example0001", duration=95, title="Mountains & clouds",
                     channel_id="{TEST_CHANNEL}", channel="Test channel", availability="public",
                     live_status="not_live", age_limit=0)
        if url == "https://www.youtube.com/channel/{TEST_CHANNEL}/videos":
            return dict(channel_id="{TEST_CHANNEL}", _type="playlist", entries=[video])
        assert url == "https://www.youtube.com/watch?v=Example0001"
        return video
""")
    cfg = json.loads((ROOT / "backend/config.example.json").read_text())
    token = secrets.token_urlsafe(32)
    cfg.update(python=sys.executable, token_hashes=[hashlib.sha256(token.encode()).hexdigest()],
               require_https=False)
    (base / "config.json").write_text(json.dumps(cfg))
    clip = base / "originals" / (VID + ".mp4")
    entry = dict(source="original", title="Color and motion", channel="Y2Tube tests", height=360, duration=2)
    (base / "catalog.json").write_text(json.dumps({VID: entry}))
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=640x360:rate=24",
                    "-f", "lavfi", "-i", "anullsrc=r=44100:cl=stereo", "-t", "2", "-c:v", "libx264",
                    "-pix_fmt", "yuv420p", "-c:a", "aac", "-movflags", "+faststart", clip], check=True)
    subprocess.run(["ffmpeg", "-v", "error", "-i", clip, "-frames:v", "1", "-vf", "scale=320:180",
                    base / "artwork" / (VID + ".jpg")], check=True)
    key, cert = work / "key.pem", work / "ca.pem"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                    "-subj", "/CN=localhost", "-addext", "subjectAltName=IP:127.0.0.1",
                    "-keyout", key, "-out", cert], check=True, stderr=subprocess.DEVNULL)
    https = ThreadingHTTPServer(("127.0.0.1", 0), TLS)
    https.art = base / "artwork" / (VID + ".jpg")
    https.clip = clip
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    https.socket = ctx.wrap_socket(https.socket, server_side=True)
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        https.php = sock.getsockname()[1]
    proc = subprocess.Popen(["php", "-S", f"127.0.0.1:{https.php}", "public/index.php"], cwd=base)
    threading.Thread(target=https.serve_forever, daemon=True).start()
    pairing = dict(api_url=f"https://127.0.0.1:{https.server_port}/y2tube", token=token, quality=360,
                   delete_after_playback=True, light_theme=False)
    return https, proc, pairing, clip


def test(work, pairing, clip):
    shutil.copytree(ROOT / "app/assets", work / "assets")
    data = work / "data"
    data.mkdir()
    files = work / "files/internal"
    files.mkdir(parents=True)
    setup = files / "Y2Tube-settings.json"
    setup.write_text(json.dumps(pairing))
    settings = data / "settings.json"
    videos = data / "videos"
    saved = videos / (VID + ".mp4")
    meta = saved.with_suffix(".json")
    shots = BUILD / "shots"
    shots.mkdir(exist_ok=True)

    def drive(name, script, *, manifest=MANIFEST, build=BUILD, directory=work):
        data = directory / "data"
        shots = build / "shots"
        print("Testing", name, flush=True)
        env = dict(os.environ, Y2_PROGRAM_ID=manifest["id"], Y2_PROGRAM_DATA=str(data), HOME=str(data),
                   Y2TUBE_TEST_SERVER=pairing["api_url"].removesuffix("/y2tube"),
                   Y2_SIM_PERMISSIONS=" ".join(manifest["permissions"]), Y2_SIM_FILES=str(files.parent),
                   Y2_SIM_SHOTS=str(directory), Y2_SIM_SCRIPT=script + "; end", SSL_CERT_FILE=str(work / "ca.pem"),
                   ASAN_OPTIONS="detect_leaks=0:hard_rss_limit_mb=1024")
        result = subprocess.run([build / "sim/app"], cwd=directory, env=env, timeout=35)
        for shot in directory.glob("*.ppm"):
            (shots / (shot.stem + ".png")).write_bytes(PNG(shot.read_bytes()))
        result.check_returncode()

    def colorful(name, x, y, w, h):
        raw = (work / (name + ".ppm")).read_bytes().split(b"\n", 3)[-1]
        colors = {raw[i:i + 3] for row in range(y, y + h)
                  for i in range((row * 480 + x) * 3, (row * 480 + x + w) * 3, 12)}
        assert len(colors) > 300, (name, len(colors))

    # A token must never inherit a default server or a previously paired endpoint.
    setup.write_text(json.dumps({"token": secrets.token_urlsafe(32)}))
    drive("unbound credential on first install", "wheel 5; select; select; shot 43-no-origin")
    assert not settings.exists() and not CALLS
    setup.write_text(json.dumps(pairing))
    drive("pairing and restart", "wheel 5; select; select; shot paired")
    assert json.loads(settings.read_text()) == pairing
    for bad in [dict(token=secrets.token_urlsafe(32)), dict(api_url=pairing["api_url"]),
                dict(pairing, api_url=""), dict(pairing, api_url="https://user@invalid.test/y2tube")]:
        setup.write_text(json.dumps(bad))
        drive("reject incomplete pairing on upgrade", "wheel 5; select; select")
        assert json.loads(settings.read_text()) == pairing and not CALLS
    setup.write_text('{"api_url":"https://bad.test/y2tube",' + json.dumps(pairing)[1:])
    drive("reject conflicting destinations", "wheel 5; select; select")
    assert json.loads(settings.read_text()) == pairing and not CALLS
    setup.unlink()
    (videos / "download.part").write_bytes(b"abandoned")
    unrelated = videos / "family.mp4"
    unrelated.write_bytes(b"unrelated")
    drive("direct ID", "wheel 1; select; wheel 3; select; shot 17-keyboard; play; " + "select; " * 11 + DONE + "wait 750; shot direct")
    assert ("GET", "/y2tube/info", 200) in CALLS
    assert not (videos / "download.part").exists() and unrelated.exists()
    colorful("direct", 20, 79, 192, 108)
    drive("cancel during job preparation", SEARCH + "; select; wait 550; shot 06-progress; back; wait 600")
    assert ("POST", "/y2tube/download", 202) in CALLS and ("DELETE", "/y2tube/file", 200) in CALLS
    assert not saved.exists() and not list(videos.glob("*.part"))
    TLS.fail_transfer = True
    drive("truncated transfer", SEARCH + "; select; wait 3300; shot interrupted")
    assert ("GET", "/y2tube/file", 200) in CALLS
    assert not saved.exists() and not list(videos.glob("*.part"))
    TLS.fail_transfer = False
    drive("queue and download", SEARCH + "; next; select; back; wheel 2; select; shot 07-queue; select; "
          "wait 4500; shot 08-downloaded")
    assert ("GET", "/y2tube/search", 200) in CALLS and ("GET", "/y2tube/status", 200) in CALLS
    assert saved.read_bytes() == clip.read_bytes() and meta.is_file()
    assert not list((work / "server/state/media").glob("*.mp4"))
    requests = len(CALLS)
    drive("pause, wake and stop", PLAY + "; wait 600; shot 09-video; play; wait 200; shot 10-paused; "
          "dark; wait 200; light; play; wait 150; back; wait 200")
    colorful("09-video", 20, 38, 420, 214)
    assert saved.exists() and meta.exists()
    drive("disable automatic deletion", "wheel 5; select; wheel 4; select")
    assert not json.loads(settings.read_text())["delete_after_playback"]
    drive("retain after EOF", PLAY + "; wait 3100; shot 11-retained")
    assert saved.is_file()
    drive("enable automatic deletion", "wheel 5; select; wheel 4; select")
    assert json.loads(settings.read_text())["delete_after_playback"]
    metadata = meta.read_bytes()
    drive("delete after EOF", PLAY + "; wait 3100; shot 12-finished")
    assert not saved.exists() and not meta.exists()
    saved.write_bytes(clip.read_bytes())
    meta.write_bytes(metadata)
    drive("manual deletion with confirmation", "wheel 2; select; select; wheel 1; select; wheel 1; select")
    assert not saved.exists() and not meta.exists() and unrelated.exists()
    assert len(CALLS) == requests
    print("Simulator and offline playback checks passed")
    keyfile = files / "Y2Tube-search-key.txt"
    keyfile.write_text("\ufeff" + FAKE_KEY + "\r\n")
    config = work / "server/config.json"
    original = config.read_text()
    cfg = json.loads(original)
    cfg.update(youtube_enabled=True, channel_managers=cfg["token_hashes"])
    config.write_text(json.dumps(cfg))
    drive("separate YouTube key import", "wheel 1; select; select; select; shot 13-key")
    assert (data / "youtube.key").read_text() == FAKE_KEY
    keyfile.unlink()
    drive("YouTube search, artwork, link saving and pagination",
          "wheel 1; select; select; " + TYPE_A + "wait 600; shot 14-search; select; wait 500; shot 15-link; "
          "select; select; wheel 1; select; wait 500")
    assert json.loads((data / "links.json").read_text()) == ["Example0001"]
    assert SEARCH_CALLS[-1][1]["pageToken"] == ["abc+/="]
    colorful("15-link", 20, 76, 192, 108)
    drive("load and remove bookmark", "wheel 1; select; wheel 2; select; wait 500; shot 16-links; "
          "select; wait 500; select; select")
    assert json.loads((data / "links.json").read_text()) == []
    assert CALLS[requests:] == [("GET", "/y2tube/permissions", 200)] * 2
    hit = "wheel 1; select; select; " + TYPE_A + "wait 600; select; wait 850; wheel 1; "
    drive("confirm a channel and open selected video",
          hit + "shot 35-confirm; select; wait 1000; shot 36-download; next; select; back; "
          "wheel 2; select; shot 37-queued")
    drive("return to known channel", hit + "shot 38-known; select; wait 900; shot 39-reopen")
    assert (work / "36-download.ppm").read_bytes() == (work / "39-reopen.ppm").read_bytes()
    assert (work / "35-confirm.ppm").read_bytes() != (work / "38-known.ppm").read_bytes()
    drive("remove personal channel", "wheel 5; select; wheel 7; select; wait 650; shot 40-permissions; "
          "select; wheel 1; select; wait 750; shot 41-removed")
    assert PERMISSION_POSTS == [
        dict(action="add", id="Example0001", channel=TEST_CHANNEL, channel_permission=True),
        dict(action="resolve", id="Example0001", channel=TEST_CHANNEL),
        dict(action="remove", channel=TEST_CHANNEL)]
    drive("permission required again", hit + "shot 42-recheck")
    assert (work / "35-confirm.ppm").read_bytes() == (work / "42-recheck.ppm").read_bytes()
    config.write_text(original)
    drive("forget YouTube key", "wheel 5; select; wheel 5; select; wheel 1; select; wheel 1; select")
    assert not (data / "youtube.key").read_bytes()
    assert json.loads(settings.read_text()) == pairing
    print("YouTube search contract tests passed using fixture responses")
    drive("no channel grants", "select; wait 650; shot 22-empty")
    assert BROWSE == [("/y2tube/channels", {"offset": ["0"]})]
    creators = {"UC" + "A"*21 + c: name for c, name in zip("DBC", [
        "MountainFilms", "AfterHours", "City Engineering Lab"])}
    for index, cid in enumerate(creators):
        titles = ["Building a lookout on the highest peak",
                  "A trip across the longest railway in the valley",
                  "Four seasons in the mountains", "The hidden lake"]
        items = {f"v{index}{i:09d}": [titles[i % 4], 509 + 1367 * (i % 8)]
                 for i in range([1284, 34, 91][index])}
        (work / "server/state" / f"uploads-{cid}.json").write_text(json.dumps(items))
    aliases = {f"channel{n}": cid for n, cid in enumerate(creators)}
    config.write_text(json.dumps(dict(json.loads(original), youtube_enabled=True,
                                      youtube_channels=creators, youtube_aliases=aliases)))
    drive("browse and browse back", "select; wait 650; shot 23-channels; wheel 1; select; wait 1150; "
          "shot 24-uploads; next; wait 750; wheel 1; select; wait 500; shot 25-details; "
          "next; select; back; shot 26-return; select; wait 650; shot 27-resumed; "
          "previous; wait 650; back; back; wheel 3; select; shot 28-queued")
    step = list(creators)[1]
    assert [item[1] for item in BROWSE if item[0] == "/y2tube/uploads"] == [
        {"channel": [step], "offset": [str(i)]} for i in (0, 24, 24, 0)]
    assert any(path == "/vi/v1000000025/mqdefault.jpg" for path, _ in SEARCH_CALLS)
    assert (work / "26-return.ppm").read_bytes() != (work / "23-channels.ppm").read_bytes()
    drive("wheel crosses page boundary, latest shortcut", "select; wait 650; select; wait 650; "
          "wheel 24; wait 650; wheel -1; wait 650; back; wheel 2; play; wait 1000; shot 29-latest; back")
    assert BROWSE[-1][1] == {"channel": [list(creators)[2]], "offset": ["0"]}
    assert [item[1]["offset"] for item in BROWSE[-4:]] == [["0"], ["24"], ["0"], ["0"]]
    assert not any(path == "/y2tube/download" for _, path, _ in CALLS[requests:])
    drive("light theme", "wheel 5; select; wheel 6; select; shot 18-light; back; wheel -1; select; "
          "shot 44-link; back; wheel -3; select; wheel 3; select; shot 19-light-keys")
    assert json.loads(settings.read_text())["light_theme"]
    drive("light channel view", "shot 30-home-light; select; wait 650; wheel 2; shot 31-light; "
          "select; wait 1100; shot 32-uploads-light")
    TLS.legacy = True
    shortcuts = [dict(id=cid, name=creators[cid], alias=alias, count=count)
                 for (alias, cid), count in zip(aliases.items(), [1284, 31, 91])]
    (work / "assets/channels.json").write_text(json.dumps(dict(api_url=pairing["api_url"],
                                                               channels=shortcuts)))
    drive("paired 1.2 server shortcuts", "select; wait 1600; wheel 2; shot 33-shortcuts; "
          "select; wait 1100; shot 34-uploads; back")
    assert (work / "31-light.ppm").read_bytes() == (work / "33-shortcuts.ppm").read_bytes()
    assert (work / "32-uploads-light.ppm").read_bytes() == (work / "34-uploads.ppm").read_bytes()
    TLS.legacy = False
    config.write_text(original)
    drive("restore theme", "wheel 5; select; wheel 6; select")
    assert json.loads(settings.read_text()) == pairing
    catalog = work / "server/catalog.json"
    rows = json.loads(catalog.read_text())
    for i in range(26):
        rows[f'page{i:07d}'] = dict(rows[VID], title=f"Page item {i}")
    catalog.write_text(json.dumps(rows))
    drive("catalog pages", "wheel 1; select; wheel 1; select; " + TYPE_A +
          "wait 650; wheel 24; select; wait 650; shot 20-page; wheel 3; select; wait 650")
    assert CALLS[-3:] == [("GET", "/y2tube/search", 200)] * 3
    # Different launch targets and private program directories, just like Reborn.
    assert REELAY["id"] == REELAY["exec"] == "reelay" and MANIFEST["id"] == "y2tube"
    assert not media_fixture.REQUESTS
    relay = work / "reelay"
    (relay / "data").mkdir(parents=True)
    shutil.copytree(ROOT / "reelay/assets", relay / "assets")
    def relay_drive(name, script):
        drive(name, script, manifest=REELAY, build=REELAY_BUILD, directory=relay)
    old_calls = list(CALLS)
    media_fixture.exercises(relay, relay_drive, pairing, clip, files)
    assert CALLS == old_calls and json.loads(settings.read_text()) == pairing
    assert not list(data.glob("*-account.json")) and not list(videos.glob("px-*.mp4"))
    # The old combined build's server downloads are still playable on upgrade.
    old_id = "px-40-" + media_fixture.CID + "-92"
    for ext in [".mp4", ".json"]:
        shutil.copyfile(relay / "data/videos" / (old_id + ext), videos / (old_id + ext))
    drive("play 1.5.0 offline media in upgraded Y2Tube", PLAY + "; wait 3100")
    assert not (videos / (old_id + ".mp4")).exists()
    assert (relay / "data/videos" / (old_id + ".mp4")).exists()
    assert CALLS == old_calls
    sd = files.parent / "sd"
    sd.mkdir()
    (sd / "Y2Tube").symlink_to(files)
    drive("refuse redirected SD directory", SEARCH + "; select; wait 3700")
    assert not meta.exists() and not list(files.glob("*.mp4"))
    (sd / "Y2Tube").unlink()
    # A 360p-only original forces both directions through a real server and UI.
    settings.write_text(json.dumps(dict(pairing, quality=240)))
    before = len(CALLS)
    drive("cancel during upward warning", SEARCH + "; select; wait 3200; shot 45-higher; back; wait 700")
    assert not meta.exists() and ("DELETE", "/y2tube/file", 200) in CALLS[before:]
    assert not any(method == "GET" and path == "/y2tube/file" for method, path, _ in CALLS[before:])
    assert DOWNLOADS[-1]["nearest"] is True and DOWNLOADS[-1]["quality"] == 240
    assert 12 <= DOWNLOADS[-1]["max_bytes"] <= 10 << 30
    drive("direct SD fallback to 360p from 240p", SEARCH + "; select; wait 7900")
    assert json.loads(settings.read_text())["quality"] == 240
    assert json.loads(meta.read_text())["height"] == 360
    drive("remove first fallback", PLAY + "; wait 3400")
    assert not meta.exists()
    settings.write_text(json.dumps(dict(pairing, quality=480)))
    drive("queue fallback to 360p from 480p", SEARCH + "; next; select; back; wheel 2; select; select; "
          "wait 3200; shot 46-lower; wait 4800")
    assert (work / "45-higher.ppm").read_bytes() != (work / "46-lower.ppm").read_bytes()
    assert DOWNLOADS[-1]["quality"] == 480 and json.loads(settings.read_text())["quality"] == 480
    assert json.loads(meta.read_text())["height"] == 360
    settings.write_text(json.dumps(pairing))
    mp4 = sd / "Y2Tube" / json.loads(meta.read_text())["card"]
    assert mp4.read_bytes() == clip.read_bytes() and not saved.exists()
    # Ten sparse records reach the exact library cap without consuming runner space.
    full = []
    for i in range(10):
        key = f"cap{i:08d}"
        record = json.loads(meta.read_text())
        record["video"]["id"] = key
        record["bytes"] = 10 << 30
        record["card"] = f"{i:032x}.mp4"
        target = mp4.parent / record["card"]
        with target.open("wb") as stream:
            stream.truncate(record["bytes"])
        sidecar = videos / (key + ".json")
        sidecar.write_text(json.dumps(record))
        full.extend([target, sidecar])
    parked = meta.with_suffix(".parked")
    meta.rename(parked)
    before = CALLS.count(("POST", "/y2tube/download", 202))
    drive("100 GiB library refuses another download", SEARCH + "; select; wait 800")
    assert CALLS.count(("POST", "/y2tube/download", 202)) == before
    assert all(p.exists() for p in full)
    for p in full:
        p.unlink()
    parked.rename(meta)
    drive("SD playback and cleanup", PLAY + "; wait 3400")
    assert not mp4.exists() and not meta.exists() and unrelated.exists()
    os.environ["Y2_TEST_SPLIT"] = "1"
    rows[VID]["duration"] = 21600
    catalog.write_text(json.dumps(rows))
    # A valid top-level ISO BMFF free-space box exercises large transfers without a big fixture.
    with clip.open("ab") as f:
        f.write((65 << 20).to_bytes(4, "big") + b"free")
        f.truncate(f.tell() + (65 << 20) - 8)
    drive("over 64 MiB, six-hour metadata, one interrupted part", SEARCH + "; select; wait 13500; shot 21-large")
    assert PARTS == [0, 1, 2, 2, 3, 4, 5, 6, 7, 8], PARTS
    chunks = sd / "Y2Tube" / json.loads(meta.read_text())["card"]
    assert chunks.suffix == ".parts"
    assert b"".join((chunks / str(n)).read_bytes() for n in range(9)) == clip.read_bytes()
    assert not saved.exists() and not list(chunks.parent.glob("*.pieces"))
    assert json.loads(meta.read_text())["video"]["duration"] == 21600
    drive("play segmented SD movie", PLAY + "; wait 1600; back; wait 300")
    assert meta.with_suffix(".resume").exists()
    drive("resume segmented SD movie", PLAY + "; wait 3600")
    assert not chunks.exists() and not meta.exists()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        work = Path(folder)
        https, proc, pairing, clip = site(work)
        try:
            test(work, pairing, clip)
        finally:
            https.shutdown()
            https.server_close()
            proc.terminate()
            proc.wait(timeout=5)
