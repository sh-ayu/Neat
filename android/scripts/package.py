"""Builds Neat.mcmod for LeviLauncher next to the built library."""
import json
import sys
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED

root = Path(__file__).resolve().parents[1]
lib = Path(sys.argv[1]).resolve()
# The icon is read from the Windows repository and never written there.
icon = root.parent / "assets/icon.png"
manifest = dict(type="preload-native", name="Neat", author="sh-ayu",
                description="Experimental mob health bars. Enable via config/enable-1.26.71.1.txt",
                version="0.1.4-android.1", minecraft_versions=["1.26.71.1"], entry=lib.name,
                icon="icon.png", overwrite_files=["icon.png"], overwrite_folders=[])

elf = lib.read_bytes()
if elf[:6] != b"\x7fELF\x02\x01" or elf[18:20] != b"\xb7\x00":
    raise ValueError("Expected little-endian ARM64 ELF")
entries = {"manifest.json": json.dumps(manifest, indent=2).encode(), lib.name: elf,
           "icon.png": icon.read_bytes(),
           "LICENSE": (root.parent / "LICENSE").read_bytes(),
           "THIRD_PARTY_NOTICES.md": (root / "THIRD_PARTY_NOTICES.md").read_bytes()}
path = lib.parent / "Neat.mcmod"
with ZipFile(path, "w", ZIP_DEFLATED) as archive:
    for key, data in entries.items():
        archive.writestr(key, data)
with ZipFile(path) as archive:
    if archive.testzip() or any(archive.read(k) != v for k, v in entries.items()):
        raise ValueError(path)
print(path)
