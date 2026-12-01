# Y2Tube

Y2Tube brings an authorized video catalog and temporary offline playback to the Innioasis Y2 running Y2Linux and Y2Reborn.

The self-hosted API serves a private catalog, queues bounded downloads, and removes expired server copies. This branch imports completed local videos through the proposed Y2Linux media SDK. The command runs independently of Reborn and works offline on a paired development build.

## Use Y2Tube

- [Standalone SDK build and import instructions](docs/NATIVE-SDK.md)
- [Self-hosting, catalog and operations](docs/HOSTING.md)
- [API specification](docs/API.md)

Use Y2Tube only for media you are authorized to download and make available offline. The server accepts only catalog IDs. YouTube-backed entries require the operator to have the relevant authorization from YouTube and the rights holder. [YouTube Terms of Service](https://www.youtube.com/t/terms)
