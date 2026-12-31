# Y2Tube

Y2Tube brings an authorized video catalog and temporary offline playback to the Innioasis Y2 running Y2Linux and Y2Reborn.

The self-hosted API serves a private catalog, queues bounded downloads, and removes expired server copies. A source integration targets a specific Reborn revision so the app can reuse the player and click-wheel interface. The Y2Linux developer documentation describes the current platform interfaces and the preliminary SDK. [Y2Linux developer guide](https://github.com/SchulzCode/Y2Linux/blob/main/docs/developer/README.md)

## Use Y2Tube

Apply the integration to the supported Reborn revision, build for your matching Y2Linux image, and install the private pairing file. Open **Home → Y2Tube** to browse your server's catalog or paste a YouTube ID or URL. The **Download Queue** shows preparation and device transfer progress. Select a queued item to cancel it. **Downloaded Videos** works without Wi-Fi.

**Delete after playback** is enabled by default. Turn it off in Y2Tube Settings to retain videos. Cancelled playback, decoder failure and shutdown keep the saved video. An interrupted download leaves no selectable MP4. The client caps each file at 64 MiB and the shelf at 256 MiB.

- [ARMv7 build, installation, and removal](docs/DEVICE.md)
- [Self-hosting, catalog and operations](docs/HOSTING.md)
- [API specification](docs/API.md)
- [Validation](docs/VALIDATION.md)

Use Y2Tube only for media you are authorized to download and make available offline. The server accepts only catalog IDs. YouTube-backed entries require the operator to have the relevant authorization from YouTube and the rights holder. [YouTube Terms of Service](https://www.youtube.com/t/terms)
