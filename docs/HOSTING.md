# Self-hosting Y2Tube

## Runtime and layout

Use Apache 2.4 with mod_rewrite, PHP 8.1 or later with `proc_open`, a persistent local filesystem, Python 3.11 or later with SQLite support, and cron. The API uses Python's standard library for the queue and serving an original MP4. The YouTube source also needs yt-dlp, yt-dlp-ejs and Deno at a stable absolute path. A shared host must permit short-lived subprocesses and outbound HTTPS. [yt-dlp JavaScript setup](https://github.com/yt-dlp/yt-dlp/wiki/EJS)

Install `backend/` in a directory outside the main site's public root. Configure the API vhost document root to the `public/` subdirectory. PHP needs read access to `config.json`, `catalog.json`, and the worker sources, plus write access to `state/`. Run PHP, the worker and cron as the same dedicated hosting account. On Apache, pass the `Authorization` header to PHP and allow the included rewrite and `Options -Indexes` directives. Use certificate verification on all clients. The API enforces HTTPS by default and accepts credentials only in the Authorization header.

```sh
umask 077
python3 -m venv "$HOME/y2tube-env"
"$HOME/y2tube-env/bin/python" -m pip install -r requirements.txt
install -d -m 0700 state state/media originals artwork
cp config.example.json config.json
chmod 0600 config.json
printf '{}\n' > catalog.json
"$HOME/y2tube-env/bin/python" service.py token
```

The token command prints the new bearer and its SHA-256 digest on separate lines. Save the bearer privately and add the digest to `token_hashes` in `config.json`. Issue separate tokens to devices when practical. Reject a lost token by removing its digest. Set the Python and Deno paths in `config.json`. For cPanel, create a subdomain with a distinct document root, point the subdomain to the hosting address, and check AutoSSL status before pairing the device. [GoDaddy AutoSSL](https://www.godaddy.com/help/what-is-autossl-40020)

Schedule the worker so expired jobs get cleaned even during quiet periods. Preserve other crontab entries when adding this line and replace `USER` with the hosting account name.

```cron
*/5 * * * * /home/USER/y2tube-env/bin/python /home/USER/y2tube-site/service.py work >/dev/null 2>&1
```

The HTTP queue normally wakes the worker immediately. Cron provides a fallback if the web SAPI cannot detach a worker. Keep the database, journals and media on the same local filesystem. A worker lock serializes transfers. SQLite write transactions serialize queue reservations, rate limits and file state. A dead worker's partial files are cleaned on the next run. A locked file being downloaded by a client stays in quota until it can be removed.

## Catalog and authorization

The operator supplies accurate titles, channel names and durations. Search matches all words against those fields and the ID. Store authorized JPEG artwork in `artwork/VIDEO_ID.jpg` with a size of at most 256 KiB. The client requests thumbnails using its API token. The catalog may include originals and permitted YouTube sources. The example uses illustrative IDs and metadata.

```json
{
  "Example0001": {
    "title": "My exported clip",
    "channel": "My channel",
    "duration": 60,
    "height": 360,
    "source": "original"
  },
  "Example0002": {
    "title": "My authorized upload",
    "channel": "My channel",
    "duration": 120,
    "source": "youtube",
    "youtube_permission": true
  }
}
```

For an original source, give `originals/VIDEO_ID.mp4` the exact video ID from the catalog. Supply a progressive H.264/AAC MP4 and record its real duration and height. The host copies that file within the same size limits. For a YouTube source, set `youtube_enabled` only when applicable YouTube authorization covers automated access and delivery for offline playback, and mark individual entries only when you also have the rights to process them. Keep the authorization record with your private administrative files. Public availability alone does not grant those rights. The service uses no YouTube Data API quota or credentials. [YouTube Terms of Service](https://www.youtube.com/t/terms) · [YouTube API developer policies](https://developers.google.com/youtube/terms/developer-policies)

## Approved channels

Leave both `youtube_channels` and `channel_managers` empty for manual approval only. If your authorization covers a channel's public uploads, enable `youtube_enabled` and put its stable channel ID and display name in the private config. An optional lower-case alias filters results by that channel when used as the first word of a search. This is a configuration excerpt with an illustrative ID.

```json
{
  "youtube_channels": {"UCaaaaaaaaaaaaaaaaaaaaaa": "Example Creator"},
  "youtube_aliases": {"example": "UCaaaaaaaaaaaaaaaaaaaaaa"}
}
```

Run `python service.py sync-channels` in the service environment to rebuild up to 5,000 entries per channel from its Videos tab. Store the generated indexes under private `state/`. The scheduled worker checks one due channel per run, at most once a day per channel, and merges the newest 60 uploads into its index. If the refresh fails, the last successful index stays in place. A refresh reads listing metadata only. A search result never guarantees a compatible file. The worker checks the source ID, public visibility, age, live status, duration and channel ID again before downloading.

Replace configuration and manual catalog files atomically. To remove a shared channel, remove the ID and its aliases. Review any separate personal or manual grants as well. To exclude a specific upload, keep a manual record with `source` set to `youtube` and `youtube_permission` set to false. Manual entries take precedence even if an ID also appears in a channel listing. The server checks catalog membership on each file request. Copies already on devices remain until deleted.

## Personal channel permissions

Deploy the 1.4 versions of `service.py`, `channels.py`, `worker.py` and `public/index.php` together after backing up your private configuration and database. The service creates its two additional tables when it connects. Keep `channel_managers` empty to disable personal additions. With YouTube mode enabled, copy only the desired pairing's existing digest from `token_hashes` into the private `channel_managers` array. Use a separate pairing per person. Anyone using the same token shares its channel list and controls.

Use `GET /permissions` to check `can_add`. The player asks the user to confirm existing channel-wide authorization. The server checks the selected public upload and its channel ID before recording a personal grant, up to 32 per pairing. The database retains up to 128 recent selections per channel for that pairing. A background worker indexes recent uploads first and then attempts the full listing. A failed refresh leaves the selected video and any previous index available. Each lookup uses a separate per-minute allowance equal to `downloads_per_minute`.

Removal in the app clears the personal grant and its recent selections. Dropping the pairing from `channel_managers` disables access through personal grants while retaining their records. Reinstating that digest restores them. Channel metadata indexes can be reused between pairings, but each request and download job checks the owner's catalog.

## Channel browser

Since version 1.3, the player reads the approved channel list through authenticated `/channels` and `/uploads` requests. An empty channel, a one-off approval, or an explicit video denial does not create a directory entry. Removing the last grant for a channel removes its row on the next directory request.

For a server still on 1.2, the operator can bundle a private `assets/channels.json` file in the installer folder. Match `api_url` to the pairing exactly. Each entry in the `channels` array needs the public channel `id`, exact display `name`, existing server `alias` and a recent positive `count` as a paging hint. Do not include secrets. The client checks the live search results for matching names and only consults this file if the directory route returns 404. New videos come from the existing channel indexes. Adding a new shortcut requires updating the file until the directory endpoint is deployed.

## Limits and troubleshooting

Default bounds are 10 GiB per file, six hours per video, four pending jobs across all tokens, two pending per token and one active transfer. Each pending job reserves its maximum size against a 20 GiB transient cache. Tokens are limited to 240 requests and six submissions per fixed minute. Schedule cleanup at least every five minutes. Completed copies expire after an hour without an authorized file request. Source preparation has a six-hour deadline. Queued jobs expire after six hours, and failed or cancelled records are removed after an hour. Monitor hosting account limits and Apache access logs for invalid requests. Provision web-server connection and request timeouts appropriate to the file size and number of issued tokens.

- Check `/version` without a token and `/health` with a bearer. `/health` verifies Python, SQLite, and the YouTube runtimes through the web SAPI.
- If public version works and authenticated requests return 401, check how Apache passes `Authorization` into PHP. If PHP returns 503, check private filesystem permissions, `proc_open`, and the worker's absolute Python path.
- If a download stays queued, confirm the cron entry and try `python service.py work` with the exact virtualenv executable and hosting user. A stalled running job is recovered after its worker exits.
- Some videos do not offer a combined, unencrypted H.264/AAC HTTPS format. Y2Tube 1.8.1 requests the closest compatible format to the selected resolution. Older clients keep their resolution ceiling. If a rendition is too big, invalid, interrupted or unavailable, the worker tries the next eligible one. A denied source or cancelled job stops immediately. It uses no user cookies, PO-token workarounds, account access, manifest downloads or transcoding.
- To update yt-dlp or EJS, test a new virtualenv first. Record versions, update the pins and rerun extraction plus the download, cancellation and expiration checks against an authorized video. Roll back by restoring the previous paths and configuration.

For an older server, update the Python service, worker and PHP entry point together while the queue is idle, then copy the size, cache, rate and timeout values from backend/config.example.json into your existing configuration. Keep credentials, channel lists, and runtime paths unchanged. Use 64-bit PHP. Large transfers use numbered 8 MiB parts through part 1279.
