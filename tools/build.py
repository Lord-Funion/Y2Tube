"""Build with the unmodified Y2Linux SDK and a statically linked MP4 decoder."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
from urllib.request import urlopen

ROOT = Path(__file__).resolve().parents[1]
DEPS = ROOT / ".deps"
APP = ROOT / "app"
FF = "ffmpeg-9.0.2"
JSON_SHA = "aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63"
FF_SHA = "8c3850283eb25fa026482078a04051e0be17347b09ef81a0849bec15a96e002e"


def fetch(url, path, sha):
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_file() and hashlib.sha256(path.read_bytes()).hexdigest() == sha:
        return
    with urlopen(url, timeout=120) as response:
        data = response.read(32 << 20)
    if hashlib.sha256(data).hexdigest() != sha:
        raise ValueError(f"Incorrect checksum for {path.name}")
    path.write_bytes(data)


def prepare(arm, sdk):
    includes = DEPS / "include"
    fetch("https://raw.githubusercontent.com/nlohmann/json/v3.12.0/single_include/nlohmann/json.hpp",
          includes / "nlohmann/json.hpp", JSON_SHA)
    # Include the curl headers only. Never add the host libc to the ARM include path.
    multiarch = subprocess.check_output(["gcc", "-print-multiarch"], text=True).strip()
    curl = Path("/usr/include") / multiarch / "curl"
    if not (curl / "curl.h").is_file():
        raise SystemExit("Install libcurl4-openssl-dev first")
    if not (includes / "curl").exists():
        (includes / "curl").symlink_to(curl)
    archive = DEPS / f"{FF}.tar.xz"
    fetch(f"https://ffmpeg.org/releases/{archive.name}", archive, FF_SHA)
    prefix = "arm-linux-gnueabihf-" if arm else ""
    work = DEPS / ("arm" if arm else "host")
    source = work / FF
    if not (source / "ffbuild/config.mak").is_file():
        with tarfile.open(archive) as tar:
            tar.extractall(work, filter="data")
        flags = ["--disable-everything", "--disable-network", "--disable-autodetect",
                 "--disable-debug", "--disable-doc", "--disable-programs", "--disable-avdevice",
                 "--disable-avfilter", "--disable-x86asm", "--disable-pthreads", "--disable-shared",
                 "--enable-small", "--enable-pic", "--enable-static", "--enable-protocol=file",
                 "--enable-decoder=h264,aac,mjpeg", "--enable-demuxer=mov", "--enable-parser=h264,aac",
                 "--extra-cflags=-ffunction-sections -fdata-sections"]
        if arm:
            flags.extend(["--enable-cross-compile", "--arch=arm", "--cpu=cortex-a7",
                          "--target-os=linux", f"--cross-prefix={prefix}",
                          "--extra-cflags=-mfpu=neon-vfpv4 -mfloat-abi=hard"])
        subprocess.run(["./configure", *flags], cwd=source, check=True)
    subprocess.run(["make", "-s", f"-j{min(8, os.cpu_count() or 2)}"], cwd=source, check=True)
    shutil.copyfile(source / "COPYING.LGPLv2.1", APP / "LICENSE-FFmpeg.txt")
    shutil.copyfile(sdk / "c/DejaVu-LICENSE.txt", APP / "LICENSE-DejaVu.txt")
    shutil.copyfile(ROOT / "LICENSE", APP / "LICENSE.txt")
    shutil.copyfile(ROOT / "docs/THIRD-PARTY.txt", APP / "LICENSE-notices.txt")
    # y2app chooses the C++ driver by replacing gcc with g++. Supply the same
    # toolchain for both, adding the decoder archives only at the link step.
    test_flag = "-DY2TUBE_TEST_SERVER" if not arm and os.getenv("Y2TUBE_SIM_TEST") == "1" else ""
    for name in ("gcc", "g++"):
        wrapper = work / name
        wrapper.write_text(f'''#!/bin/sh
set -eu
for arg do
    if [ "$arg" = "-c" ]; then exec {prefix}{name} {test_flag} "$@"; fi
done
exec {prefix}{name} "$@" -Wl,--start-group "$VIDEO_LIBS"/lib*/lib*.a -Wl,--end-group -lm -latomic
''')
        wrapper.chmod(0o755)
    return {**os.environ, "Y2_CC" if arm else "CC": str(work / "gcc"),
            "VIDEO_LIBS": str(source), "CPLUS_INCLUDE_PATH": f"{includes}:{source}"}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--sdk", type=Path, default=ROOT / "Y2Linux/sdk")
    parser.add_argument("action", choices=("sim", "pack", "check", "build"))
    args, other = parser.parse_known_args()
    sdk = args.sdk.resolve()
    if not (sdk / "y2app").is_file():
        raise SystemExit("Pass --sdk pointing to the Y2Linux sdk directory")
    env = prepare(args.action != "sim", sdk)
    subprocess.run([sys.executable, sdk / "y2app", args.action, APP, *other], env=env, check=True)


if __name__ == "__main__":
    main()
