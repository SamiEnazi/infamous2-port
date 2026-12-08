#!/usr/bin/env python3
"""Build a Mods-menu switch for the radio beeps from a verified 1.04 bank."""

import argparse
import hashlib
import json
from pathlib import Path
import runpy
import struct
import tempfile

# BCUS98125 1.04, install1/infamous1.psarc_s. Raw mod offsets have no
# signature check in the loader, so only generate them for this asset.
BANK_SHA256 = "38315ca846e57ce346a2d8fcc1b42b9564c51b39ad7505673b66686701c29a2a"
PACKED_FILE_START = 0x140
# Offsets within packed file 0. Each is Volume on a CAkSound whose
# source is 36519968. The voice nodes in the same sequences are separate.
BEEP_VOLUMES = {
    730489221: (0xB125D9, -24.0),
    803239686: (0xB14CFB, -24.0),
    324260890: (0xB14E33, -24.0),
    610355689: (0xB22060, -16.0),
    795608904: (0xB24C32, -16.0),
}
WWISE_FLOOR_DB = -96.3


def read_asset(source):
    with source.open("rb") as stream:
        magic = stream.read(4)
    if magic == b"PACK":
        return source.read_bytes()
    if magic != b"PSAR":
        raise ValueError("expected common_sound.xpps or its PSARC archive")
    reader = runpy.run_path(str(
        Path(__file__).resolve().parents[1] / "base/infamous2-lle/tools/psarc.py"
    ))
    stream, entries, block_sizes, block_size, names = reader["names"](source)
    with stream:
        for index, name in enumerate(names, 1):
            if name.strip().lstrip("/").lower() == "common_sound.xpps":
                return reader["read_entry"](stream, entries[index], block_sizes, block_size)
    raise ValueError("common_sound.xpps was not found in the archive")


def create_mod(source, mods_dir):
    asset = read_asset(source)
    if hashlib.sha256(asset).hexdigest() != BANK_SHA256:
        raise ValueError("unsupported common_sound.xpps. Use the tested BCUS98125 1.04 asset.")
    for sound_id, (offset, original_gain) in BEEP_VOLUMES.items():
        if struct.unpack_from(">f", asset, PACKED_FILE_START + offset)[0] != original_gain:
            raise ValueError(f"unexpected gain for Wwise sound {sound_id}")

    target = mods_dir / "RadioBeepsOff"
    if target.exists():
        raise FileExistsError(f"mod already exists at {target}")
    mods_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".radio-beeps-", dir=mods_dir) as staging:
        mod = Path(staging) / target.name
        patches = mod / "files/xpps_patches/common_sound.xpps"
        patches.mkdir(parents=True)
        gain = struct.pack(">f", WWISE_FLOOR_DB)
        for offset, _ in BEEP_VOLUMES.values():
            (patches / f"file_0_{PACKED_FILE_START:08x}_offset_{offset:08x}.bin").write_bytes(gain)
        manifest = {"game": "inf2", "name": "Radio Beeps Off", "version": "1.0.0"}
        (mod / "mod.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        mod.rename(target)
    return target


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="infamous1.psarc_s or extracted common_sound.xpps")
    parser.add_argument("--mods-dir", type=Path, default=Path("mods"), help="port's mods directory")
    args = parser.parse_args()
    try:
        installed = create_mod(args.source, args.mods_dir)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"{exc}\n")
    print(f"Created {installed}. Enable or disable Radio Beeps Off in the Mods menu and restart.")


if __name__ == "__main__":
    main()
