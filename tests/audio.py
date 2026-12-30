"""Check player sound with a brief synthetic diagnostic tone in the silent SDK simulator."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from simulator import BUILD, MANIFEST, REELAY, REELAY_BUILD, ROOT, PNG, PLAY


def test(work, build, manifest, hz, channels, mode):
    print(f"Testing {manifest['name']} {hz} Hz, {channels} channel(s), {mode}", flush=True)
    data = work / "data"
    videos = data / "videos"
    videos.mkdir(parents=True)
    shutil.copytree(build.parent / "assets", work / "assets")
    vid = "audio000001" if manifest == MANIFEST else "px-40-" + "7"*40 + "-92"
    clip = videos / (vid + ".mp4")
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=24",
                    "-f", "lavfi", "-i", f"sine=frequency=400:sample_rate={hz}", "-ac", str(channels),
                    "-t", "1", "-c:v", "libx264", "-c:a", "aac", "-movflags", "+faststart", clip], check=True)
    video = dict(id=vid, title="Sound check", channel="Simulator", duration=1, thumbnail=False, qualities=[240])
    meta = clip.with_suffix(".json")
    meta.write_text(json.dumps(dict(video=video, height=180, bytes=clip.stat().st_size)))
    script = PLAY + "; wait 280; "
    if mode == "refused":
        script += "shot 80-output; wheel 1; select; wait 500; shot 81-muted; "
    if mode == "retry":
        script += "select; "
    if mode == "disconnect":
        script += "shot 82-disconnected; "
    script += "wait 2350; end"
    env = dict(os.environ, Y2_PROGRAM_ID=manifest["id"], Y2_PROGRAM_DATA=str(data), HOME=str(data),
               Y2_SIM_PERMISSIONS=" ".join(manifest["permissions"]), Y2_SIM_SHOTS=str(work),
               Y2_SIM_SCRIPT=script, Y2_TEST_AUDIO=mode, ASAN_OPTIONS="detect_leaks=0:hard_rss_limit_mb=1024")
    subprocess.run([build / "sim/app"], cwd=work, env=env, timeout=14, check=True)
    for shot in work.glob("*.ppm"):
        (build / "shots" / (shot.stem + ".png")).write_bytes(PNG(shot.read_bytes()))
    report = (work / "probe.txt").read_text()
    opens, closes, frames, left, right = map(int, report.split())
    print("Open attempts, closes, accepted frames, left/right activity", report.strip())
    assert opens == {"busy": 3, "retry": 2}.get(mode, 1)
    if mode == "refused":
        assert frames == closes == 0 and (work / "81-muted.ppm").is_file()
        raw = (work / "81-muted.ppm").read_bytes().split(b"\n", 3)[-1]
        assert len(set(raw[i:i+3] for i in range(0, 480*280*3, 15))) > 300
    else:
        assert closes == left == right == 1
        if mode == "disconnect":
            assert 4096 < frames < 10000
        else:
            assert 43800 <= frames < 45700, frames
    keep = mode in ("refused", "disconnect")
    assert clip.exists() == meta.exists() == keep


if __name__ == "__main__":
    for build, manifest, hz, channels, mode in [
        (BUILD, MANIFEST, 48000, 1, "normal"),
        (REELAY_BUILD, REELAY, 44100, 2, "busy"),
        (BUILD, MANIFEST, 48000, 2, "retry"),
        (BUILD, MANIFEST, 44100, 2, "refused"),
        (REELAY_BUILD, REELAY, 48000, 2, "disconnect")
    ]:
        with tempfile.TemporaryDirectory() as folder:
            test(Path(folder), build, manifest, hz, channels, mode)
