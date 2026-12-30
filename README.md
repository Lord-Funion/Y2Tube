# Reelay for Y2Reborn

Reelay puts movies and episodes from your Plex and Jellyfin libraries in one watchlist on your Y2. Use the wheel to browse, Select to open a title, and Back to return. Select a saved title for details, to move it to the top, or to remove it.

- **Plex** — Choose Plex and enter the displayed code at [plex.tv/link](https://plex.tv/link) on a signed-in device. Choose a server with secure connections enabled.
- **Jellyfin** — Enter the server address on the Y2. For a home server, a bare private IPv4 address uses HTTP on port 8096 after confirmation. For other hosts the default is HTTPS. Approve the code from your signed-in Jellyfin profile under Quick Connect.
- **Saved queue** — Keep up to 150 titles across restarts. Your list stays on the Y2. This edition browses metadata and does not stream, download or play video.

## Privacy

Network is the only permission. Plex pairing contacts plex.tv, then clients.plex.tv for discovery. Reelay checks server identity before sending its server token over HTTPS. Jellyfin talks directly to the server you enter. Each service receives its own random device ID, app and device information and sign-in requests. Browsing sends the service token and the IDs and page needed to list the selected library. Use HTTPS whenever possible. HTTP sends unencrypted login and library data over your network.

Log out clears the local login. Saved titles remain until removed. Reelay does not ask for account passwords, collect analytics or upload your queue.

## Build

The store source is in [reelay](reelay) on this branch. Its app ID is `reelay-queue`. With the [Y2Linux SDK](https://github.com/SchulzCode/Y2Linux/tree/main/sdk) in `Y2Linux/sdk` on Linux, run

```sh
python3 Y2Linux/sdk/y2app check reelay
python3 Y2Linux/sdk/y2app sim reelay --shots shots
python3 tests/check.py
```

The last command runs the SDK simulator with synthetic Plex and Jellyfin responses in a temporary copy. No account or live server is required.

Released under the [MIT license](reelay/LICENSE). Reelay is an independent app.
