"""Check the two ARM launcher packages for mixed assets and endpoints."""
import json
from pathlib import Path

root = Path(__file__).resolve().parents[1]
for folder, name, assets, forbidden in [
    ("app", "y2tube", {"y2tube.bgra"}, (b"plex.tv", b"QuickConnect", b"X-Plex-", b"Reelay")),
    ("reelay", "reelay", {"reelay.bgra", "jellyfin.bgra", "plex.bgra", "jellyfin.png", "plex.png"},
     (b"youtube.googleapis.com", b"Y2Tube-settings.json", b"youtube.key", b"i.ytimg.com"))
]:
    app = root / folder / "build" / name
    manifest = json.loads((app / "manifest.json").read_text())
    assert manifest["id"] == manifest["exec"] == name
    assert {path.name for path in (app / "assets").iterdir()} == assets
    binary = (app / name).read_bytes()
    assert manifest["name"].encode() in binary and b"Y2_TEST_AUDIO" not in binary
    assert ("full_access" in manifest["permissions"]) == (name == "y2tube")
    if name == "y2tube":
        assert all(s in binary for s in (b"ftello64", b"fseeko64", b"pread64", b"statvfs64", b"/media/sd"))
        assert b"Y2_TEST_SPLIT" not in binary
    assert all(pattern not in binary for pattern in forbidden)
    assert (app / "icon.png").read_bytes() == (root / folder / "icon.png").read_bytes()
    print("Verified independent launcher package", name)
