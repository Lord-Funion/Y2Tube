# Y2Tube

Y2Tube brings an authorized video catalog and temporary offline playback to the Innioasis Y2 running Y2Linux and Y2Reborn.

This branch is a standalone, sideloadable app built with the [Y2Linux SDK](https://github.com/SchulzCode/Y2Linux/blob/baseline-344/docs/developer/APP-GUIDE.md) for Beta 9.3.80 or newer. Reborn and Y2Linux stay unchanged.

- **Channels** opens the paired catalog without a keyboard. Turn the wheel and press Select to open a channel, or press Play to see its latest upload.
- **Media servers** connects to Jellyfin with Quick Connect or Plex with a device code. Browse libraries, seasons and episodes, then download compatible videos to the same offline library. Neither service requires a Y2Tube catalog pairing.
- **Search → Search YouTube** uses your YouTube Data API v3 key. Open a result to save its link or, on an enabled pairing, confirm you have permission to download from that channel. Choose **Download video** to start the transfer.
- **Settings → Channel permissions** lets you remove channels you added. Saved videos stay on your player.
- **Search → Search catalog** finds authorized videos on your private server, including indexed channels. Use More results to browse older uploads. Select a result to download, or press Next to queue it.
- **Saved videos** plays offline MP4s inside Y2Tube. Turn off **Delete after playback** in Settings to keep them.

In 1.5, **Open catalog link** lives under **Search**. Use **Update** on the player to retain existing data. A pairing file must supply both the full HTTPS catalog URL and its token. See [device setup](docs/DEVICE.md#media-servers) for supported formats, connection options and sign-in instructions.

**Settings → Theme** switches between Reborn and Reborn Light. On the keyboard, use Previous and Next for left and right, Back and Play for up and down, and Select to type. Hold Select briefly and release to submit.

See [installation, keys, playback and builds](docs/DEVICE.md), [self-hosting and catalog management](docs/HOSTING.md), [API](docs/API.md) and [testing](docs/VALIDATION.md).
