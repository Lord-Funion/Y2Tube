# Y2Tube on the Y2

## Install or update

Use Y2Linux with program interface 2, Beta 9.3.80 or newer. The build uses [Beta 9.3.81](https://github.com/SchulzCode/Y2Linux/releases/tag/baseline-344).

1. Extract the Y2Tube ZIP on a computer. Copy its Apps folder onto Internal Storage or an SD card. Check for `Apps/y2tube/manifest.json`. An installer folder can also have a version suffix.
2. Disconnect USB. In **Home → Apps**, choose the Y2Tube entry on storage. Check the version and choose **Install** or **Update**. Update preserves settings and app data. Remove erases them. Get Apps is the separate store.
3. Choose the installed Y2Tube entry and select **Open**. If Apps is hidden, check **Settings → Library → Home Menu**. See the [player guide](https://github.com/SchulzCode/Y2Linux/blob/baseline-344/docs/APPS.md).

## Media servers

From **Media servers**, choose **Plex** or **Jellyfin**. You can use both without configuring a YouTube key or a Y2Tube catalog. Each service remembers one account and server. Sign-ins are stored in the app's private data. The server's own account permissions still apply.

### Plex

1. Choose **Plex**. On a phone or computer signed in to Plex, open [plex.tv/link](https://plex.tv/link) and enter the four characters shown on your Y2.
2. Choose your server from the list and select **Browse libraries**. The app tries secure local connections first. A server must advertise a reachable HTTPS address. If your server address changes, use **Change server or account** to discover it again.
3. Choose a movie or open a show, season and episode. Select downloads the file. Next adds it to the queue.

Plex uses the [device PIN and resource discovery flow](https://developer.plex.tv/pms/). The account token is used for discovery. Y2Tube stores the selected server token locally. It requests a download from the server and respects download restrictions. Put a compatible single-part MP4 version in Plex if a title only has larger or unsupported versions. Y2Tube can select an existing compatible version, including a separate smaller rendition. It does not invoke the Plex transcoder.

### Jellyfin

1. Enable [Quick Connect](https://jellyfin.org/docs/general/server/quick-connect/) on your server. Choose **Jellyfin**, enter its address, including any base path, and choose **Done**. To prefill the keyboard, put just the address in `Y2Tube-jellyfin.txt` at the top of Internal Storage. This file needs no password or key.
2. Use HTTPS with a trusted certificate. For a server on a trusted home network, a private IPv4 address such as `http://192.168.1.20:8096` also works after a warning. HTTP exposes the session token and video to anyone who can observe the connection.
3. In a signed-in Jellyfin client, go to **Profile → Quick Connect**, enter the displayed code and authorize it. On the Y2 select **Browse libraries**. Use Select to download or Next to queue.

For an eligible video, the app prefers an original MP4. It can request server conversion when the original exceeds the chosen size or resolution or needs a different codec. This requires server-side transcoding and permission to download. The app checks both media tracks and their length against the source before adding a file to the library.

### Offline storage and accounts

All sources share the 256 MiB per video, six-hour, 512 MiB library and 128-video limits. Use H.264 with AAC mono or stereo, up to 854 × 480. Keep the app open during transfers. **Back** cancels a transfer. **Saved videos** works offline. Turn off **Settings → Delete after playback** to retain videos after they finish.

Use **Change server or account** to reconnect. **Forget account** clears the local login and that service's queued transfers. It leaves saved videos intact. Revoke the device from your server or account separately if needed. The app never sends Jellyfin or Plex tokens to the paired Y2Tube server.

## Browse channels

Open **Channels** from the first line of the home screen. The list comes from the paired catalog, so you can browse without a public YouTube search key. Counts reflect indexed videos. File size, permission and format checks still apply at download time.

| Screen | Control | Result |
| --- | --- | --- |
| Channels | Wheel, then Select | Browse a creator's uploads |
| Channels | Play | View the latest upload without downloading it |
| Uploads | Wheel | Scroll one video at a time, including across pages |
| Uploads | Previous or Next | Jump 24 videos in longer lists |
| Uploads | Play | Return to the top |
| Uploads | Select | Open a video's details |
| Details | Select | Download the video or play the saved copy |
| Details | Next | Add an unsaved video to the queue |
| Any list or details page | Back | Go up one level |

The app remembers each channel's position until you close it or change the pairing. Video previews load in the background. The app asks i.ytimg.com for public video thumbnails using the video ID, without the catalog token or Google key. It keeps up to twelve decoded previews in memory. Scrolling and downloads work without preview images.

## Keyboard and appearance

Use **Previous** and **Next** to move left and right. Tap **Back** to move up or **Play** to move down. Select types a key. Rows wrap. Choose **Search** or **Done** to submit, or hold Select for half a second and release. Choose **Cancel** to discard edits. Holding Back too long exits the app.

**Shift** switches between one capital letter, caps lock and lowercase. **123**, **#+=**, **àé** and **abc** switch pages. **Del** erases one character. Use the wheel to navigate lists once the keyboard closes.

The app adapts the [Reborn keyboard](https://github.com/SchulzCode/Y2Reborn/blob/ddbfa71794ea81dc20a306635d8ad5f17654935d/crates/reborn-ui/src/keyboard.rs) for Y2Linux app buttons and fonts. **Settings → Theme** switches between Reborn and Reborn Light. The SDK does not expose the active shell skin or a system keyboard dialog. Y2Tube saves its own choice.

## Public YouTube search

1. In a personal [Google Cloud project](https://console.cloud.google.com/projectcreate), enable [YouTube Data API v3](https://console.cloud.google.com/apis/library/youtube.googleapis.com). On [Credentials](https://console.cloud.google.com/apis/credentials), create an API key restricted to that API. Use a separate key for this player. See [Google's guide](https://docs.cloud.google.com/docs/authentication/api-keys).
2. Use a plain-text editor on your computer. Save just the key on one line in `Y2Tube-search-key.txt`. In Windows Notepad, select **All files** and UTF-8. Copy the file to the top of Internal Storage, alongside Apps. Disconnect.
3. Open **Y2Tube → Search → Search YouTube → Import from Internal Storage**. After the import, delete the key file from shared storage with the computer. Treat it like a password. Anyone with the key can use its quota. The app keeps it in its own storage in plain text. You can replace or forget it in **Settings → YouTube search key**. Revoke it in Google Cloud if the player is lost or the file is exposed.
4. Type a query and choose **Search**. Select a result to see its channel, thumbnail when available and short URL. Select again to save the link. Reopen it from **Search → Saved links**. Select it again to remove it.

Public queries go directly to Google's [search endpoint](https://developers.google.com/youtube/data/reference/rest/v3/search/list), using video results, relevance ranking, strict SafeSearch and 15 results per page. More results requests another page. Ranking may differ from the signed-in website. Google sees the query, selected page, API key and network address. Thumbnails come from i.ytimg.com without credentials. Up to 40 bookmarked IDs are saved locally. Opening Saved links refreshes their metadata from Google and requires Wi-Fi. Unavailable videos may disappear from that list.

## Add a channel from search

Use version 1.4 or later on the app and server. Your pairing needs [channel management enabled](HOSTING.md#personal-channel-permissions). Confirm only when you already have permission for automated downloading and offline playback across that channel. If permission covers just one video, use **Save link** and request an individual catalog entry instead.

1. Open a result in **Search → Search YouTube** or **Search → Saved links**. Check the channel name at the top.
2. Scroll down once from **Save link** and select **I have permission to download from this channel**. For an existing channel, choose **Open download**.
3. The server checks the video and channel. Once the details appear, press Select on **Download video** or Next to queue it. Back leaves without downloading.
4. Browse **Channels** for more uploads. The selected video is available first. Other eligible videos appear as the server indexes the channel.

Opening a result checks the paired server's channel list. The query and Google key stay out of that request. Saving a link only updates local bookmarks. Choosing the download option sends the video and channel IDs to your server. The confirmation records your statement for this pairing. It does not independently verify your rights.

To undo a personal addition, go to **Settings → Channel permissions**, select a channel marked **Remove**, and confirm. This stops future access through that permission. It keeps saved videos and bookmarks. Rows marked **Server** come from the shared catalog.

See [YouTube terms](https://www.youtube.com/t/terms), [Google privacy policy](https://policies.google.com/privacy) and [API policies](https://developers.google.com/youtube/terms/developer-policies).

## Private catalog and playback

Version 1.5 requires `api_url` and `token` together. The app starts with no default destination. An incomplete import leaves a working pairing unchanged. Check the address of any pairing previously imported on 1.4. If a token was paired with the wrong server, replace it at the issuing server and import a complete pairing file.

Place a private `Y2Tube-settings.json` in the root of Internal Storage or the SD card. Import it from **Settings → Pairing file from Internal Storage** or **Pairing file from SD card**. Remove this setup file from shared storage after pairing. Its token is separate from the Google key. If you run the catalog, see [hosting](HOSTING.md) for token issuance and permitted entries.

```json
{
  "api_url": "https://YOUR-HOST/y2tube",
  "token": "YOUR_PRIVATE_CATALOG_TOKEN",
  "quality": 360,
  "delete_after_playback": true
}
```

Use **Search → Search catalog** or **Search → Open catalog link** to find a specific video by title, ID or URL. Direct links only identify an entry already authorized by the server. On the details screen Select starts a transfer and Next queues one. The eight-entry queue lasts until exit. Keep the app open. Back cancels. The app checks available storage and server size before streaming to a temporary file. Large transfers retry interrupted 8 MiB parts twice. Cancelling or leaving the app discards unfinished files. **More results** and **Previous page** move through 24 catalog entries at a time. When the server has a channel alias configured, type the alias alone or add words from the title.

The library can hold up to 128 videos or 512 MiB, subject to available space. Y2Tube reserves 64 MiB for the device. Each video must be six hours or shorter and available as a compatible MP4 no larger than 256 MiB. Select a preferred 240p, 360p or 480p cap in Settings.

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
