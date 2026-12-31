# Y2Tube and Reelay

Two independent apps for the Innioasis Y2 running Y2Linux and Y2Reborn. Both use the [Y2Linux SDK](https://github.com/SchulzCode/Y2Linux/blob/13163a0865048508eedd19ff4d5f93bf3ab497e3/docs/developer/APP-GUIDE.md) for Beta 9.3.80 or newer. Install either app on its own or use both. Y2Tube uses **Full access** for SD downloads. This permission can change anything on the player. Only install a build you trust.

| Home → Apps | What it does | Installer folder |
| --- | --- | --- |
| **Y2Tube 1.9.0** | Search YouTube, browse your authorized catalog, save links and play offline videos | `Apps/y2tube` |
| **Reelay 1.1.0** | Connect Plex and Jellyfin, browse libraries and download videos | `Apps/reelay` |

## Reelay

Open **Plex** and enter the four-character code at [plex.tv/link](https://plex.tv/link), or choose **Jellyfin** and authorize the code with Quick Connect. Select **Browse libraries** and open a movie or episode. **Select** downloads a copy. **Next** queues it. Open **Saved videos** for offline playback.

Plex needs a compatible MP4 version. Jellyfin can convert a source during download when the account and server support it. See [Reelay setup](docs/DEVICE.md#reelay) for formats, private LAN options and account management.

## Y2Tube

- **Channels** opens the paired catalog without a keyboard. Turn the wheel and press Select to open a channel, or press Play to see its latest upload.
- **Search → Search YouTube** uses your YouTube Data API v3 key. Open a result to save its link or, on an enabled pairing, confirm you have permission to download from that channel. Choose **Download video** to start the transfer.
- **Settings → Channel permissions** lets you remove channels you added. Saved videos stay on your player.
- **Search → Search catalog** finds authorized videos on your private server, including indexed channels. Use More results to browse older uploads. Select a result to download, or press Next to queue it.
- **Settings → Preferred resolution** sets your target. If it is unavailable, Y2Tube shows the closest compatible option and automatically uses it unless you press Back.
- **Saved videos** plays older internal videos and new SD downloads. New videos go to **SD Card/Y2Tube**, up to 10 GiB each and 100 GiB total. Turn off **Delete after playback** in Settings to keep them.

**Open catalog link** is available on the home screen and under **Search**. A pairing file must supply the full HTTPS catalog URL and its token together.

The standard firmware still controls the display timeout. An optional [personal firmware patch](firmware/README.md) disables automatic screen blanking in Y2Tube only.

## Upgrading

Choose **Update** for Y2Tube to keep your existing data. **Install** Reelay separately and sign in there. Files saved in Y2Tube 1.5 stay playable in Y2Tube. Each app has independent sign-ins, settings, queue and offline storage. To keep videos after watching, turn off **Settings → Delete after playback** in each app.

**Settings → Theme** switches between Reborn and Reborn Light. On the keyboard, use Previous and Next for left and right, Back and Play for up and down, and Select to type. Hold Select briefly and release to submit.

See [installation, keys, playback and builds](docs/DEVICE.md), [self-hosting and catalog management](docs/HOSTING.md), [API](docs/API.md) and [testing](docs/VALIDATION.md).
