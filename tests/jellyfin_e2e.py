"""Use a disposable Jellyfin server on an isolated CI runner and a generated, silent MP4."""
import http.client
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import tempfile
import time

from simulator import site, REELAY as MANIFEST, REELAY_BUILD as BUILD, ROOT, PNG

# Official Jellyfin 10.11.6 image. Avoid a moving tag.
IMAGE = "jellyfin/jellyfin@sha256:333b647716631443a43c7fabac4b0c46b4e2f036bad19547e00958f10f721b85"


class Jelly:
    def __init__(self, port):
        self.port = port
        self.auth = 'MediaBrowser Client="Private test", Device="Loopback", DeviceId="ci-local", Version="1"'
        self.requests = []

    def api(self, path, body=None):
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        try:
            conn.request("GET" if body is None else "POST", path,
                         None if body is None else json.dumps(body),
                         {"Authorization": self.auth, "Content-Type": "application/json"})
            response = conn.getresponse()
            result = response.read()
            if response.status not in (200, 204):
                raise RuntimeError(f"{path.split('?')[0]} HTTP {response.status}")
            return json.loads(result) if result else None
        finally:
            conn.close()

    def setup(self):
        for _ in range(90):
            try:
                info = self.api("/System/Info/Public")
                if info and self.api("/Startup/User") is not None:
                    print("Jellyfin", info.get("Version", info.get("version","10.11.6")), flush=True)
                    break
            except (OSError, RuntimeError, ValueError):
                pass
            time.sleep(1)
        else:
            raise RuntimeError("Jellyfin did not start")
        pw = secrets.token_urlsafe(32)
        self.api("/Startup/User", dict(Name="Viewer", Password=pw))
        self.api("/Startup/Complete", {})
        session = self.api("/Users/AuthenticateByName", dict(Username="Viewer", Pw=pw))
        self.auth += ', Token="' + session["AccessToken"] + '"'
        self.api("/Library/VirtualFolders?name=Scenes&collectionType=homevideos&paths=%2Fmedia&refreshLibrary=true",
                 dict(LibraryOptions={"EnableRealtimeMonitor": False}))
        for _ in range(40):
            rows = self.api("/Items?recursive=true&includeItemTypes=Video,Movie&fields=MediaSources")
            if len(rows["Items"]) == 2 and all(r.get("RunTimeTicks") for r in rows["Items"]):
                return
            time.sleep(1)
        raise RuntimeError("Jellyfin did not index both test videos")

    def forward(self, h):
        # Only this disposable server receives requests. Never log a login secret.
        path = h.path[len("/jfactual"):]
        endpoint = path.split("?")[0]
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=25)
        try:
            body = h.rfile.read(int(h.headers.get("Content-Length", 0)))
            headers = {k: h.headers[k] for k in ("Content-Type", "Authorization", "Accept") if k in h.headers}
            assert headers["Authorization"].startswith("MediaBrowser ")
            conn.request(h.command, path, body, headers)
            r = conn.getresponse()
            data = r.read(5 << 20)
            self.requests.append((endpoint, r.status))
            print(h.command, endpoint, r.status, len(data), flush=True)
            if endpoint == "/QuickConnect/Initiate" and r.status == 200:
                code = json.loads(data)["Code"]
                assert code.isdigit()
                self.api("/QuickConnect/Authorize?code=" + code, {})
            h.send_response(r.status)
            h.send_header("Content-Length", str(len(data)))
            h.end_headers()
            h.wfile.write(data)
        finally:
            conn.close()


def test(work, https, pairing, clip):
    media = work / "media"
    media.mkdir()
    shutil.copyfile(clip, media / "A.mp4")
    subprocess.run(["ffmpeg", "-v", "error", "-i", clip, "-vf", "scale=1280:720",
                    "-c:v", "libx264", "-c:a", "copy", media / "B.mp4"], check=True)
    subprocess.run(["docker", "pull", IMAGE], check=True)
    container = subprocess.check_output([
        "docker", "run", "-d", "--rm", "--user", f"{os.getuid()}:{os.getgid()}",
        "-v", f"{media}:/media:ro", "--tmpfs", "/config:mode=1777", "--tmpfs", "/cache:mode=1777",
        "-p", "127.0.0.1::8096", IMAGE], text=True).strip()
    try:
        port = subprocess.check_output(["docker", "port", container, "8096/tcp"], text=True).strip()
        assert port.startswith("127.0.0.1:")
        https.jellyfin = Jelly(int(port.rsplit(":", 1)[-1]))
        https.jellyfin.setup()
        data = work / "data"
        data.mkdir()
        files = work / "files/internal"
        files.mkdir(parents=True)
        shutil.copytree(ROOT / "reelay/assets", work / "assets")
        (files / "Y2Tube-jellyfin.txt").write_text(pairing["api_url"].removesuffix("/y2tube") + "/jfactual")
        def drive(script):
            env = dict(os.environ, Y2_PROGRAM_ID=MANIFEST["id"], Y2_PROGRAM_DATA=str(data), HOME=str(data),
                       Y2_SIM_PERMISSIONS=" ".join(MANIFEST["permissions"]), Y2_SIM_FILES=str(files.parent),
                       Y2_SIM_SHOTS=str(work), Y2_SIM_SCRIPT=script + "; end", SSL_CERT_FILE=str(work / "ca.pem"),
                       ASAN_OPTIONS="detect_leaks=0:hard_rss_limit_mb=1024")
            subprocess.run([BUILD / "sim/app"], cwd=work, env=env, timeout=65, check=True)
            for img in work.glob("*.ppm"):
                (BUILD / "shots" / (img.stem + ".png")).write_bytes(PNG(img.read_bytes()))
        start = "wheel 1; select; "
        drive(start + "back; previous; select; wait 1800; select; wait 1800; shot 70-connected")
        assert (data / "jellyfin-account.json").is_file()
        for n in range(2):
            drive(start + "select; wait 1100; select; wait 1100; shot 71-real-list; " +
                  ("wheel 1; " if n else "") + f"select; wait 1600; shot 72-{n}-details; select; wait 8000; shot 73-{n}-saved")
            assert len(list((data / "videos").glob("*.mp4"))) == n+1
        assert any(path.endswith("/Download") and code == 200 for path, code in https.jellyfin.requests)
        assert any(path.endswith("/stream.mp4") and code == 200 for path, code in https.jellyfin.requests)
        for movie in (data / "videos").glob("*.mp4"):
            subprocess.run(["ffmpeg", "-xerror", "-v", "error", "-i", movie, "-f", "null", "-"], check=True)
    finally:
        subprocess.run(["docker", "stop", "-t", "5", container], check=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        work = Path(folder)
        https, proc, pairing, clip = site(work)
        try:
            test(work, https, pairing, clip)
        finally:
            https.shutdown()
            https.server_close()
            proc.terminate()
            proc.wait(timeout=5)
