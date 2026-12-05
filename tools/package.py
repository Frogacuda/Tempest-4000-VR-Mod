"""Build the Steam setup executable without bundling game assets."""

import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import struct
from tempfile import TemporaryDirectory

from game_patch import patch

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


def write_patch(path, source, patched, edits):
    data = bytearray(struct.pack("<I", len(patched)))
    data.extend(hashlib.sha256(source).digest())
    data.extend(hashlib.sha256(patched).digest())
    for start, end, replacement in edits:
        data.extend(struct.pack("<III", start, end - start, len(replacement)))
        data.extend(replacement)
    path.write_bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, help="Steam Tempest 4000 Win10 folder.")
    parser.add_argument("bridge", type=Path, help="Path to the Release t4k_openxr.dll.")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    stock = (args.game / "Tempest4000.exe").read_bytes()
    patched = bytearray(stock)
    patch(patched)
    preflight = args.bridge.with_name("t4k_xr_preflight.exe")
    csc = Path(os.environ["WINDIR"]) / "Microsoft.NET/Framework64/v4.0.30319/csc.exe"
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory() as temporary:
        diff = Path(temporary) / "t4k.patch"
        write_patch(diff, stock, patched, executable_edits(stock, patched))
        subprocess.run([
            str(csc), "/nologo", "/target:winexe", "/optimize+",
            f"/resource:{ROOT / 'ThirdPartyNotices.txt'},ThirdPartyNotices.txt",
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
