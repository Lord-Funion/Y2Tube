# Validation

## Live GoDaddy deployment

`https://api.lordfunion.dev/y2tube/version` returned HTTP 200 with API v1 using the normal certificate trust store. The plaintext request returned 403. The main site's HTTPS root returned 200 after subdomain creation. cPanel listed the API hostname as AutoSSL Domain Validated. The private worker entry was present in cron and the command completed successfully when run from the hosting shell.

The authenticated health endpoint reported Python 3.11.18, SQLite 3.54.1, Deno 2.9.8, yt-dlp 2026.11.23 and yt-dlp-ejs 0.8.0 through PHP web execution. A missing bearer returned 401 and a malformed video ID returned 400. Search, metadata and thumbnail requests resolved the creator-supplied authorized video. Eight simultaneous searches returned 200.

The server's status API showed the job's queued, running and ready states. PHP sent all 8,998,072 bytes. FFprobe identified the file as a 130.403-second H.264/AAC MP4 at 640 × 360. The DELETE request removed the ready cache file. A separate job moved from running to cancelling to cancelled, and its file endpoint returned 409. The downloaded video and deployment credentials are excluded from source control.

## Local and continuous checks

```sh
php -l backend/public/index.php
python3 -m unittest discover -s backend/tests -v
```

The backend tests cover catalog admission, malformed inputs, limits under concurrent enqueue, per-token ownership, cancellation, interrupted transfers, cache expiration, and format selection. The native tests cover ID and URL parsing, HTTPS pairing, settings persistence, partial-file recovery, bounded network failure, and the open-file guard used by the player integration.

The workflow runs the integrated Reborn workspace tests and lints on Linux, Y2Linux's platform gate, and the ARMv7 hard-float cross-build. The run records provide the individual outcomes. [GitHub Actions](https://github.com/Lord-Funion/Y2Tube/actions)

A cross-build or host test does not exercise the Innioasis display, click wheel, video decode hardware, battery, or speaker. Physical-device playback and retention still require a matching Y2 development unit.
