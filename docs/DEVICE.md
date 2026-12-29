# Y2Tube on the Y2

## Install or update

Use Y2Linux with program interface 2, Beta 9.3.80 or newer. The build uses [Beta 9.3.81](https://github.com/SchulzCode/Y2Linux/releases/tag/baseline-344).

1. Extract the Y2Tube ZIP on a computer. Copy its Apps folder onto Internal Storage or an SD card. Check for `Apps/y2tube/manifest.json`. An installer folder can also have a version suffix.
2. Disconnect USB. In **Home → Apps**, choose the Y2Tube entry on storage. Check the version and choose **Install** or **Update**. Update preserves settings and app data. Remove erases them. Get Apps is the separate store.
3. Choose the installed Y2Tube entry and select **Open**. If Apps is hidden, check **Settings → Library → Home Menu**. See the [player guide](https://github.com/SchulzCode/Y2Linux/blob/baseline-344/docs/APPS.md).

## Public YouTube search

1. In a personal [Google Cloud project](https://console.cloud.google.com/projectcreate), enable [YouTube Data API v3](https://console.cloud.google.com/apis/library/youtube.googleapis.com). On [Credentials](https://console.cloud.google.com/apis/credentials), create an API key restricted to that API. Use a separate key for this player. See [Google's guide](https://docs.cloud.google.com/docs/authentication/api-keys).
2. Use a plain-text editor on your computer. Save just the key on one line in `Y2Tube-search-key.txt`. In Windows Notepad, select **All files** and UTF-8. Copy the file to the top of Internal Storage, alongside Apps. Disconnect.
3. Open **Y2Tube → Search → Search YouTube → Import from Internal Storage**. After the import, delete the key file from shared storage with the computer. Treat it like a password. Anyone with the key can use its quota. The app keeps it in its own storage in plain text. You can replace or forget it in **Settings → YouTube search key**. Revoke it in Google Cloud if the player is lost or the file is exposed.
4. Use the wheel and Select to type. Next changes character sets, Previous deletes and Play submits. Select a result to see its channel, thumbnail when available and short URL. Select again to save the link. Reopen it from **Search → Saved links**. Select it again to remove it.

Public queries go directly to Google's [search endpoint](https://developers.google.com/youtube/data/reference/rest/v3/search/list), using video results, relevance ranking, strict SafeSearch and 15 results per page. More results requests another page. Ranking may differ from the signed-in website. Google sees the query, selected page, API key and network address. Thumbnails come from i.ytimg.com without credentials. Up to 40 bookmarked IDs are saved locally. Opening Saved links refreshes their metadata from Google and requires Wi-Fi. Unavailable videos may disappear from that list.

Public results are links. Searching or saving a link never queues a download, changes server permissions or adds a video to the server. See [YouTube terms](https://www.youtube.com/t/terms), [Google privacy policy](https://policies.google.com/privacy) and [API policies](https://developers.google.com/youtube/terms/developer-policies).

## Private catalog and playback

Place a private `Y2Tube-settings.json` in the root of Internal Storage or the SD card. Import it from **Settings → Pairing file from Internal Storage** or **Pairing file from SD card**. Remove this setup file from shared storage after pairing. Its token is separate from the Google key. If you run the catalog, see [hosting](HOSTING.md) for token issuance and permitted entries.

```json
{
  "api_url": "https://YOUR-HOST/y2tube",
  "token": "YOUR_PRIVATE_CATALOG_TOKEN",
  "quality": 360,
  "delete_after_playback": true
}
```

Use **Search → Search catalog** or **Open catalog ID or link**. Direct links only identify an entry already authorized by the server. On the details screen Select starts a transfer and Next queues one. The eight-entry queue lasts until exit. Keep the app open. Back cancels. The app checks available storage and server size before streaming to a temporary file. Interrupted files are discarded. At most 128 videos or 256 MiB can be kept. Individual files are capped at 64 MiB with a 48 MiB device reserve. Select a preferred 240p, 360p or 480p cap in Settings.

**Saved videos** works offline. The player decodes H.264/AAC locally with a statically linked subset of FFmpeg. Play pauses or resumes. Back stops and keeps the file. Natural completion releases the file before the optional deletion. The default is to delete it. Manual deletion requires confirmation.

For Reborn's built-in player, use a computer to put a separate authorized MP4 in **Internal Storage → Videos**. After scanning, open **Home → Videos**. The [SDK](https://github.com/SchulzCode/Y2Linux/blob/baseline-344/docs/developer/PROGRAMS.md) gives apps read-only access to shared media and no command to launch Reborn with a private file. Y2Tube never deletes the copy in Videos.

## Build and relink

On Ubuntu 24.04 with a clean checkout of this branch, run

```sh
sudo apt-get install git python3 gcc g++ make g++-arm-linux-gnueabihf libcurl4-openssl-dev libasound2-dev pkg-config libsdl2-dev
git clone --depth 1 --branch baseline-344 https://github.com/SchulzCode/Y2Linux.git Y2Linux
python3 tools/build.py pack
python3 tools/build.py sim
```

The ZIP appears under `app/build/`. The build downloads hash-pinned nlohmann/json and FFmpeg sources. The SDK drives compilation and packaging. To change or relink the decoder, modify the extracted `.deps/arm/ffmpeg-9.0.2` sources after the first build and rerun pack. The build runs make and links the archives again. The source archive and notices accompany the CI artifacts. No compiler, separate FFmpeg installation, Python or Deno is needed on the Y2.
