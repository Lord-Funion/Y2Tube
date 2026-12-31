"""Exercise 64-bit seeks with sparse files on Linux."""
import hashlib
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import service
import worker


class LargeFileTest(unittest.TestCase):
    @unittest.skipUnless(shutil.which("php") and os.name == "posix", "Linux PHP deployment")
    def test_part_1279_and_expiry(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        source = Path(service.__file__).parent
        for f in ("public/index.php", "channels.py", "service.py", "worker.py"):
            (root / f).parent.mkdir(exist_ok=True)
            shutil.copyfile(source / f, root / f)
        state = root / "state"
        media = state / "media"
        for module in (service, worker):
            for key, value in dict(ROOT=root, STATE=state, MEDIA=media).items():
                self.enterContext(patch.object(module, key, value))
        cfg = json.loads((source / "config.example.json").read_text())
        token = secrets.token_urlsafe(32)
        owner = hashlib.sha256(token.encode()).hexdigest()
        cfg.update(token_hashes=[owner], python=sys.executable)
        (root / "config.json").write_text(json.dumps(cfg))
        video = "test0000001"
        (root / "catalog.json").write_text(json.dumps({
            video: dict(title="Boundary", channel="Local", duration=2, height=360, source="original")
        }))
        db = service.connect()
        self.addCleanup(db.close)
        job = service.enqueue(db, cfg, owner, video, 360)["job"]
        size = 10 << 30
        self.assertEqual(cfg["max_bytes"], size)
        with (media / (job + ".mp4")).open("wb") as file:
            file.seek(size - 8)
            file.write(b"boundary")
        now = int(time.time())
        db.execute("UPDATE jobs SET state='ready', bytes=?, updated=? WHERE job=?", (size, now - 3200, job))
        script = '''
            $_SERVER["REQUEST_URI"]="/y2tube/file";
            $_SERVER["REQUEST_METHOD"]="GET";
            $_SERVER["HTTPS"]="on";
            $_SERVER["HTTP_AUTHORIZATION"]="Bearer ".getenv("TEST_TOKEN");
            $_GET=["job"=>getenv("JOB"),"part"=>getenv("PART")];
            require "public/index.php";
        '''

        def part(index):
            return subprocess.check_output(["php", "-r", script], cwd=root, timeout=20,
                                           env=dict(os.environ, JOB=job, PART=str(index), TEST_TOKEN=token))
        last = part(1279)
        self.assertEqual(len(last), 8 << 20)
        self.assertEqual(last[-8:], b"boundary")
        self.assertGreaterEqual(db.execute("SELECT updated FROM jobs").fetchone()[0], now)
        self.assertEqual(json.loads(part(1280))["error"], "invalid_part")
        self.assertEqual(json.loads(part(-1))["error"], "invalid_part")
        with self.assertRaises(service.Problem) as error:
            worker.BoundStream(db, job, size).check(size + 1)
        self.assertEqual(error.exception.code, "video_too_large")
