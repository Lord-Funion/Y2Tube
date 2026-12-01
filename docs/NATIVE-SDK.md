# Standalone Y2Tube media import

This branch depends on the proposed Y2Linux local media SDK v1 and matching
Reborn implementation. Until those changes land, use paired development
builds that include them. The command runs independently under an ordinary
Unix user with access to the media socket. The existing self-hosted backend
and its paired HTTPS API can still prepare authorized media off-device.

1. Enable the development build's local video import endpoint and grant the
   dedicated Y2Tube account membership in its import group.
2. Build and install the SDK's `y2-media-import-example` on the device.
   Put it on that user's `PATH` or set `Y2_MEDIA_IMPORT_CLIENT` to its path.
3. Build `y2tube-sdk` from this repository. Cross-compile with the matching
   Y2Linux Buildroot compiler and sysroot for the device.

```sh
cargo build --manifest-path native/Cargo.toml --release --bin y2tube-sdk
# After setting CARGO_TARGET_ARMV7_UNKNOWN_LINUX_GNUEABIHF_LINKER:
cargo build --manifest-path native/Cargo.toml --release --bin y2tube-sdk \
  --target armv7-unknown-linux-gnueabihf
```

Transfer the executable to the device outside the firmware. Copy an authorized,
completed H.264/AAC MP4 to a location readable by the Y2Tube account, then run
one of these commands. An import ID follows the SDK rules and can differ from
the backend video ID, which is case-sensitive.

```sh
y2tube-sdk import-file /path/to/completed.mp4 example-clip
y2tube-sdk import-saved /path/to/y2tube-shelf 'aB123cDeF_g' saved-clip
```

`import-saved` uses the existing shelf metadata to find a complete local copy.
The SDK validates the file, publishes it and requests indexing. After the
command succeeds, open **Videos** on Reborn and choose the imported entry.
The command makes no network requests and does not acquire a wake lock. The
current SDK provides no programmatic playback, completion, release or cleanup
operation. The owner manages imported copies through the Videos library.
