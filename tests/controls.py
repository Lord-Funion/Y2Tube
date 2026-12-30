"""Exercise both offline players across independent simulator launches."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from simulator import BUILD, MANIFEST, REELAY, REELAY_BUILD, PLAY, PNG

OPEN = "wheel 2; select; select"
LENGTH = 15


def check(work, build, manifest, vid, fragmented):
    data = work / "data"
    shelf = data / "videos"
    shelf.mkdir(parents=True)
    shutil.copytree(build.parent / "assets", work / "assets")
    clip = shelf / (vid + ".mp4")
    meta = clip.with_suffix(".json")
    marker = clip.with_suffix(".resume")
    mux = ["-movflags", "+frag_keyframe+empty_moov", "-frag_duration", "500000"] if fragmented else ["-movflags", "+faststart"]
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=size=320x180:rate=24",
                    "-f", "lavfi", "-i", "sine=frequency=400:sample_rate=48000", "-t", str(LENGTH),
                    "-c:v", "libx264", "-g", "48", "-c:a", "aac", *mux, clip], check=True)
    record = dict(id=vid, title="A trip to the coast", channel="Simulator", duration=LENGTH,
                  thumbnail=False, qualities=[240])
    meta.write_text(json.dumps(dict(video=record, height=180, bytes=clip.stat().st_size)))

    def drive(script, check_live=False):
        volume = work / "volume.txt"
        volume.unlink(missing_ok=True)
        env = dict(os.environ, Y2_PROGRAM_ID=manifest["id"], Y2_PROGRAM_DATA=str(data), HOME=str(data),
                   Y2_SIM_PERMISSIONS=" ".join(manifest["permissions"]), Y2_SIM_SHOTS=str(work),
                   Y2_SIM_SCRIPT=script + "; end", Y2_TEST_AUDIO="controls",
                   ASAN_OPTIONS="detect_leaks=0:hard_rss_limit_mb=1024")
        with subprocess.Popen([build / "sim/app"], cwd=work, env=env) as proc:
            if check_live:
                import time
                until = time.monotonic() + 15
                while not marker.exists() and time.monotonic() < until and proc.poll() is None:
                    time.sleep(0.05)
                assert proc.poll() is None and marker.is_file()
                assert 10000 <= json.loads(marker.read_text())["ms"] <= 11000
            assert proc.wait(timeout=18) == 0
        for shot in work.glob("*.ppm"):
            (build / "shots" / (shot.stem + ".png")).write_bytes(PNG(shot.read_bytes()))
        if volume.exists():
            return [int(n) for n in volume.read_text().split()]
        return []

    assert drive("louder; quieter; wait 120") == [42, 40]
    levels = drive(PLAY + "; wait 1650; louder; shot 90-playing; play; quieter; shot 91-paused; "
                   "hold louder; wait 825; let louder; wait 1400; shot 92-released; back; wait 200")
    assert levels[:2] == [42, 40] and 5 <= len(levels) <= 7, levels
    assert levels[2:] == list(range(42, 42 + 2 * (len(levels) - 2), 2)), levels
    pos = json.loads(marker.read_text())
    assert 1400 <= pos["ms"] <= 2300, pos
    assert clip.exists() and meta.exists() and not (shelf / "resume.part").exists()
    print(manifest["name"], "menu, playing, paused, hold/release and pause checkpoint", levels, pos["ms"], flush=True)
    # Another launch resumes. Leave through Y2_END without pressing Back.
    drive(OPEN + "; shot 93-resume; select; wait 1350")
    moved = json.loads(marker.read_text())["ms"]
    assert 1000 <= moved - pos["ms"] <= 1800, (pos, moved)
    drive(OPEN + "; wheel 1; select; wait 1200; back; wait 250")
    assert 1000 <= json.loads(marker.read_text())["ms"] <= 1650
    # Ignore a corrupt marker or a different file with the same ID.
    for invalid in ("{", json.dumps(dict(pos, bytes=1)), json.dumps(dict(pos, ms=-12))):
        marker.write_text(invalid)
        drive(PLAY + "; wait 280; back; wait 120")
        assert not marker.exists() and clip.exists()
    # A ten-second checkpoint must exist before Back or app exit.
    drive(PLAY + "; wait 11400; back; wait 200", check_live=True)
    later = json.loads(marker.read_text())["ms"]
    assert 11000 <= later <= 12000, later
    drive(PLAY + "; wait 5100")
    samples = int((work / "probe.txt").read_text().split()[2])
    assert 120000 <= samples <= 195000, samples
    assert not clip.exists() and not marker.exists() and not meta.exists()
    print(manifest["name"], "restart, Start over, invalid records, periodic save, late seek and completion",
          later, samples, flush=True)


if __name__ == "__main__":
    for build, manifest, vid, fragmented in [(BUILD, MANIFEST, "resume00001", True),
                                              (REELAY_BUILD, REELAY, "px-40-" + "7"*40 + "-92", False)]:
        with tempfile.TemporaryDirectory() as folder:
            check(Path(folder), build, manifest, vid, fragmented)
