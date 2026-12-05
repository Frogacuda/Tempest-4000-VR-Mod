"""Build the Steam setup executable without bundling game assets."""

import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import struct
from tempfile import TemporaryDirectory

from game_patch import STEAM_EXE_SHA256, patch
from steam_layout import PATCHED_SHA256, PATCH_RESOURCE_SHA256, patch_buffers

ROOT = Path(__file__).resolve().parents[1]


def executable_edits(source, patched):
    start = None
    for i, (old, new) in enumerate(zip(source, patched)):
        if old != new:
            if start is None:
                start = i
        elif start is not None:
            yield start, i, patched[start:i]
            start = None
    if start is not None:
        yield start, len(source), patched[start:]
    elif len(patched) > len(source):
        yield len(source), len(source), patched[len(source):]


def patch_resource(game):
    if game is None:
        source, patched = patch_buffers()
        output_hash = bytes.fromhex(PATCHED_SHA256)
    else:
        source = (game / "Tempest4000.exe").read_bytes()
        patched = bytearray(source)
        patch(patched)
        output_hash = hashlib.sha256(patched).digest()
    data = bytearray(struct.pack("<I", len(patched)))
    data.extend(bytes.fromhex(STEAM_EXE_SHA256))
    data.extend(output_hash)
    for start, end, replacement in executable_edits(source, patched):
        data.extend(struct.pack("<III", start, end - start, len(replacement)))
        data.extend(replacement)
    if game is None and hashlib.sha256(data).hexdigest() != PATCH_RESOURCE_SHA256:
        raise ValueError("The generated patch differs from the verified retail-build delta.")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, nargs="?",
                        help="Steam Win10 folder, or omit to use the verified build 3286015 layout.")
    parser.add_argument("bridge", type=Path, help="Path to the Release t4k_openxr.dll.")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    preflight = args.bridge.with_name("t4k_xr_preflight.exe")
    csc = Path(os.environ["WINDIR"]) / "Microsoft.NET/Framework64/v4.0.30319/csc.exe"
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory() as temporary:
        diff = Path(temporary) / "t4k.patch"
        diff.write_bytes(patch_resource(args.game))
        notices = Path(temporary) / "ThirdPartyNotices.txt"
        notices.write_bytes((ROOT / "LICENSE").read_bytes().rstrip() + b"\n\n" +
                            (ROOT / "ThirdPartyNotices.txt").read_bytes())
        subprocess.run([
            str(csc), "/nologo", "/target:winexe", "/optimize+",
            f"/resource:{notices},ThirdPartyNotices.txt",
            "/reference:System.Windows.Forms.dll",
            "/reference:System.Drawing.dll",
            "/reference:System.Web.Extensions.dll",
            f"/out:{args.output.resolve()}",
            f"/resource:{diff},t4k.patch",
            f"/resource:{args.bridge.resolve()},t4k_openxr.dll",
            f"/resource:{preflight.resolve()},t4k_xr_preflight.exe",
            str(ROOT / "installer" / "Program.cs"), str(ROOT / "installer" / "ShortcutFile.cs"),
            str(ROOT / "installer" / "SteamVrHandoff.cs"),
        ], check=True)


if __name__ == "__main__":
    main()
