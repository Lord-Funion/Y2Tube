# Validation

## Physical controls and resume

After building both host apps with Y2TUBE_SIM_TEST=1, run `python3 tests/controls.py`. It drives the SDK volume buttons in menus, during playback and while paused. It checks hold and release, reopens each app to test Resume and Start over, rejects damaged progress records and measures how much audio actually plays after a seek past ten seconds. The two fixtures cover ordinary and fragmented MP4 files. The simulator uses no physical audio output.

## Original deployment checks

`https://api.lordfunion.dev/y2tube/version` returned HTTP 200 with API v1 using the normal certificate trust store. The plaintext request returned 403. The main site's HTTPS root returned 200 after subdomain creation. cPanel listed the API hostname as AutoSSL Domain Validated. The private worker entry was present in cron and the command completed successfully when run from the hosting shell.

The authenticated health endpoint reported Python 3.11.18, SQLite 3.54.1, Deno 2.9.8, yt-dlp 2026.11.23 and yt-dlp-ejs 0.8.0 through PHP web execution. A missing bearer returned 401 and a malformed video ID returned 400. Search, metadata and thumbnail requests resolved the creator-supplied authorized video. Eight simultaneous searches returned 200.

The server's status API showed the job's queued, running and ready states. PHP sent all 8,998,072 bytes. FFprobe identified the file as a 130.403-second H.264/AAC MP4 at 640 × 360. The DELETE request removed the ready cache file. A separate job moved from running to cancelling to cancelled, and its file endpoint returned 409. The downloaded video and deployment credentials are excluded from source control.

## Separate apps

The two SDK builds produce independent launchers. The package checks verify each manifest, icon, asset list and executable, and reject service endpoints from the other app. The host suite uses separate program IDs and private directories. It checks that Reelay makes no catalog requests, preserves the Y2Tube pairing, remembers its own theme and stores only its own accounts. The upgrade test plays a sample Plex download saved in the old Y2Tube format, then checks that the copy in Reelay is untouched.

The test builds wrap the SDK sound functions only in the host simulator. Both apps must open 44.1 kHz stereo. A generated one-second test tone exercises mono and stereo input, including 48 kHz resampling. The probe counts accepted frames and checks for nonzero samples on both channels. It also exercises temporary device contention, explicit retry, muted fallback on refusal and disconnection during playback. The latter two must keep the file. The host cannot verify the actual speaker or headphones.

Reelay 1.0.1 tests the HTTP 201 Created response observed on a live Plex PIN request. The test server also returns 200 for compatibility and simulates pending approval, a refused request, an unexpected 201 on polling and successful server discovery. Only creating the PIN accepts 201. Device codes in automated screenshots are fictitious.

## Earlier combined build

The [1.5.0 CI run](https://github.com/Lord-Funion/Y2Tube/actions/runs/52770575420) builds the ARM player and a separate sanitized host executable. The host imports incomplete, malformed and duplicate-key pairing files before and after a valid pairing. Checks ensure rejected imports issue no requests and leave the existing pairing intact.

The service tests use generated, silent test clips. The loopback HTTPS fixtures exercise Jellyfin Quick Connect and Plex PIN approval, discovery, credential isolation, local account removal, libraries, seasons, episodes, pagination, queueing, disk persistence and offline playback. They reject a forbidden download, an expired session, an arbitrary Plex part URL, an incomplete file, invalid MP4 content and a conversion shorter than its metadata. The Plex fixtures use generated server and account tokens. They do not exercise a personal Plex account or physical Y2.

For an independent server test, run `python3 tests/jellyfin_e2e.py` after building the test simulator on Linux with Docker available. It starts a temporary Jellyfin 10.11.6 container on loopback, creates a temporary user, authorizes Quick Connect for the simulator, indexes two generated clips and exercises both direct download and on-demand conversion. FFmpeg checks the two saved files. The container is stopped at test exit. The CI runner uses no personal media, tokens or library addresses.

The [1.4.0 build and simulator run](https://github.com/Lord-Funion/Y2Tube/actions/runs/52637219581) covers the ARMv7 package, PHP lint, twelve backend tests and the SDK's headless simulator. The simulator runs with AddressSanitizer and UndefinedBehaviorSanitizer. Reproduce on Ubuntu 24.04 with the [build dependencies](DEVICE.md), PHP CLI, openssl and ffmpeg.

```sh
php -l backend/public/index.php
python3 -m unittest discover -s backend/tests -v
python3 tools/build.py pack
python3 tools/build.py pack --app reelay
python3 tests/packages.py
Y2TUBE_SIM_TEST=1 python3 tools/build.py sim --shots app/build/shots
Y2TUBE_SIM_TEST=1 python3 tools/build.py sim --app reelay --shots reelay/build/shots
python3 tests/audio.py
python3 tests/simulator.py
```

The backend tests cover catalog admission, malformed inputs, limits under concurrent enqueue, per-token ownership, cancellation, interrupted transfers, cache expiration and format selection. The simulator contacts a disposable copy of the actual PHP and Python backend over loopback HTTPS. It uses a generated 640 × 360 H.264 clip with silent AAC audio. The suite checks pairing, direct ID lookup, catalog search, thumbnail decoding, preparation cancellation, early connection closure, queue transfers, byte equality, offline playback, pause, wake, stop, retention, automatic deletion and manual deletion.

The channel tests cover private directory access, revoked and empty channels, two themes, page transitions, position retention, queueing and the latest upload shortcut. They compare the 1.2 shortcut view with the 1.3 directory using the same simulated channel data.

The simulator tests adding a sample channel from search, queueing the selected video, reopening it, removing the channel and seeing the confirmation option return. It checks the exact request bodies and verifies that bookmarking issues no permission changes. Backend tests cover mandatory confirmation, disabled management, rejected sources, manual exclusions, isolation between tokens and file access after revocation.

The 1.4 deployment returned 401 for an anonymous permission request. An authenticated request listed the three existing channels, and resolving an indexed upload returned its details without changing permissions. New personal grants were exercised only on the disposable test server.

The resolution tests use a 360p-only original. They check a direct 240p request and a queued 480p request, show the warning for each direction and verify the preference stays unchanged. Cancelling at the warning must release the job without fetching a file. The worker tests cover exact matches, ties, size limits, permission checks and cleanup after a partial transfer.

The suite also exercises the Reborn keyboard, theme persistence, approved channel limits and revocation, and catalog pagination. A generated MP4 with a 65 MiB free-space box and six-hour catalog metadata passes through the HTTPS simulator. The server deliberately cuts off the third part once. The test verifies that the client retries only that part and saves the exact file.

A separate local backend test used a six-hour synthetic H.264 video with silent AAC and an MP4 free-space box to reach exactly 268,435,456 bytes. FFprobe measured 21,600 seconds before and after processing. The worker output matched the source SHA-256. These tests do not measure sustained playback on the physical device.

YouTube tests use sample metadata, a temporary test key and the same loopback TLS certificate. They verify the search parameters, separate credential headers, pagination, thumbnail display, saved IDs, key import and removal. The test origin is compiled out of the ARM executable. Live Google search and actual device playback need separate confirmation.

The host simulator has a silent audio sink. It cannot measure the player's speaker output, frame rate, battery use or controls. Copying an installer to the player and checking its contents does not confirm installation or on-device execution.
