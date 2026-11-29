# Building and installing on Y2Linux

Y2Tube targets Reborn `1448fc72fffb9faee2a69d33672ab8e5f293ea8a` and Y2Linux `b137b752089bc2399244dc5184513815a2cad296`. Use a matching system. Reborn's GUI and media interfaces are internal. The integration is applied at source build time and reuses Reborn's UI, audio, H.264 video pipeline, skin handling and input router. Y2Tube is distributed separately from the platform and uses the `curl` executable and CA store the image already ships. The server performs extraction. The device requires no Python, Deno, yt-dlp or FFmpeg executable. Reborn's existing FFmpeg libraries still supply decoding.

## Build

Use an x86-64 Linux host with the packages listed by Y2Linux and Rust 1.99.0. Start with fresh sibling checkouts. [Y2Linux build requirements](https://github.com/SchulzCode/Y2Linux/blob/b137b752089bc2399244dc5184513815a2cad296/docs/BUILDING.md)

```sh
git clone -b feat/y2tube https://github.com/Lord-Funion/Y2Tube.git
git clone https://github.com/SchulzCode/Y2Reborn.git
git clone https://github.com/SchulzCode/Y2Linux.git
git -C Y2Reborn checkout --detach 1448fc72fffb9faee2a69d33672ab8e5f293ea8a
git -C Y2Linux checkout --detach b137b752089bc2399244dc5184513815a2cad296
rustup toolchain install 1.99.0 --profile minimal \
  --target armv7-unknown-linux-gnueabihf -c rustfmt -c clippy
python3 Y2Tube/tools/integrate.py Y2Reborn
(cd Y2Reborn && cargo fmt --all)
python3 Y2Tube/tools/build_armv7.py Y2Linux Y2Reborn "$PWD/y2tube-armv7"
```

The binary is under `y2tube-armv7/per-package/reborn/target/usr/bin/reborn`. The ARM build uses the pinned Buildroot, SDK and FFmpeg patches from Y2Linux. Check the build receipt before installing. If you already have the matching Buildroot SDK, use `Y2_BUILDROOT_OUTPUT=/path/to/buildroot sh Y2Reborn/tools/build/cross.sh` after applying the integration.

## Pair and install

For a development device with the matching image, copy the ARM binary and the pairing JSON through the owner-authorized SSH shell. Keep the pairing file out of USB-shared media. Use a root-owned private directory and file permissions. Ask your operator for a bearer token and put it only in the `token` value. The API URL must be HTTPS and end in `/y2tube`.

```json
{
  "api_url": "https://api.example.com/y2tube",
  "token": "",
  "quality": 360,
  "delete_after_playback": true
}
```

For a reversible on-device trial, stage the binary and settings under `/data/reborn/y2tube`, stop Reborn, bind-mount the test binary over the existing one, and restart the service. Run the following on the Y2 after transferring the two files to `/tmp`. Use a stock shell with a matching Reborn and platform library build.

```sh
install -d -m 0700 /data/reborn/y2tube
install -m 0600 /tmp/Y2Tube-settings.json /data/reborn/y2tube/settings.json
install -m 0755 /tmp/reborn-y2tube /data/reborn/y2tube/reborn
/etc/init.d/S90reborn stop
mount --bind /data/reborn/y2tube/reborn /usr/bin/reborn
/etc/init.d/S90reborn start
```

To roll back, stop Reborn, run `umount /usr/bin/reborn`, and restart Reborn. The bind mount is temporary and also disappears on reboot. For a persistent build, use the reviewed overlay in your own version-matched Y2Linux image and its standard installation procedure. Check that Reborn is running before using the click wheel. [Y2Linux installation](https://github.com/SchulzCode/Y2Linux/blob/b137b752089bc2399244dc5184513815a2cad296/docs/INSTALL.md)

## Storage and offline use

The private shelf stores MP4s and their metadata under `/data/reborn/y2tube/media`. It writes settings atomically and stages incomplete media before publication. On reboot, the next Y2Tube open cleans incomplete transfers. The download queue is per session. An interrupted or cancelled playback retains the file. A natural end releases the picture reader, stops audio, and checks that the media inode has no open descriptors in Reborn before removing the app-owned file. If release times out, the video remains on the shelf. Use **Downloaded Videos → Video Information → Delete video** to remove a retained item.

Changing the API server clears the old token. Install a new pairing file and restart Reborn. Existing videos remain playable offline. The settings file contains the bearer in plaintext within Reborn's private data directory. Protect backups of that directory as you would the token.

The initial integration supports owner development installs. The published Y2Linux SDK and installer workflow is still preliminary. Hardware display/audio, battery consumption, sleep behavior and 480p performance require testing on a matching physical Y2. [Y2Linux developer guide](https://github.com/SchulzCode/Y2Linux/blob/b137b752089bc2399244dc5184513815a2cad296/docs/developer/README.md)
