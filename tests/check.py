"""Use the real SDK, keyboard, persistence and navigation with in-memory HTTP responses."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SDK = ROOT / "Y2Linux/sdk/y2app"


def exercise(folder):
    shutil.copytree(ROOT / "reelay", folder, ignore=shutil.ignore_patterns("build"))
    shutil.copyfile(ROOT / "tests/fixture.cpp", folder / "fixture.cpp")
    web = folder / "web.cpp"
    code = web.read_text()
    assert code.count("y2_request(") == 1
    web.write_text(code.replace("namespace reelay {", """namespace reelay {
int fixture(y2_program *, const char *, const y2_ask *, char **, size_t *);""")
                   .replace("y2_request(", "fixture("))
    subprocess.run([sys.executable, SDK, "sim", folder, "--script", "wait 100; end"], check=True)
    work = folder / "build/sim"
    data = work / "data"
    shots = folder / "shots"
    shots.mkdir()

    def run(keys):
        env = dict(os.environ, Y2_PROGRAM_ID="reelay-queue", HOME=str(data), Y2_PROGRAM_DATA=str(data),
                   Y2_SIM_PERMISSIONS="network", Y2_SIM_SHOTS=str(shots), Y2_SIM_SCRIPT=keys + "; wait 180; end",
                   ASAN_OPTIONS="detect_leaks=1:halt_on_error=1")
        subprocess.run([work / "app"], cwd=work, env=env, timeout=20, check=True)

    def queue():
        return (data / "watchlist").read_text().splitlines()

    run("select; wait 300; back")
    assert not (data / "plex").exists()
    run("select; wait 350; shot code; select; wait 300; select; wait 350; select; wait 400; "
        "select; wait 300; select; wait 300; select; select; wait 100; wheel 1; select; wait 300; select; select")
    plex = (data / "plex").read_text()
    assert "test_server" in plex and "test_account" not in plex and "right.test" in plex
    assert queue() == ["Plex", "machine", "machine", "i42", "A film", "1 hr 40 min",
                       "Plex", "machine", "machine", "i43", "Next film", "8 min"], queue()
    print("OK: cancel, Plex 201 code, pending approval, HTTPS identity, pagination and saves", flush=True)
    run("wheel 1; select; select; play; wait 300; select; wait 300; select; wait 300; "
        "select; wait 300; select; wait 300; select; select")
    assert queue()[-6:] == ["Jellyfin", "jf", "alice", "i42", "Series S1 E2 Part one", "1 hr 30 min"], queue()
    assert len(queue()) == 18 and "test_jelly" in (data / "jellyfin").read_text()
    assert "test_" not in (data / "watchlist").read_text()
    print("OK: native keyboard, Quick Connect, nested TV, same item ID on two services", flush=True)
    run("wheel 2; select; wheel 2; select; select")
    assert queue()[0] == "Jellyfin" and len(queue()) == 18
    run("wheel 2; select; select; wheel 2; select; select")
    assert len(queue()) == 18
    run("wheel 2; select; select; wheel 2; select; wheel 1; select")
    assert len(queue()) == 12 and queue()[0] == "Plex"
    for name, step in [("plex", ""), ("jellyfin", "wheel 1; ")]:
        run(step + "select; wheel 2; select; wheel 1; select")
        assert (data / name).read_bytes() == b"" and len(queue()) == 12
    print("OK: restart, offline reorder, removal confirmation and clearing both logins", flush=True)


with tempfile.TemporaryDirectory() as temp:
    exercise(Path(temp) / "reelay")
