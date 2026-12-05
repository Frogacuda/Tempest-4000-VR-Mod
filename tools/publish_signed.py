"""Promote the verified signed v1.0.1 installer on the existing GitHub release."""

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

REPO = "Frogacuda/Tempest-4000-VR-Mod"
TAG = "v1.0.1"
EXE = "Tempest.4000.VR.Setup.exe"
SUMS = "SHA256SUMS.txt"
SOURCE = "Tempest-4000-VR-1.0.1-source.zip"
ORIGINAL = {
    EXE: "31b3f190464af4a94934bc2c8557411557ab84d8346a78397364727d2cde7ae2",
    SUMS: "0f195a1c90456b59ce4c38f1fa15c7b86216875ce3310c02f38ea0773af77b85",
    SOURCE: "9b4c4d557bdf87c4be3e1297023985dadc6e081047f348dfa53054ea921a37fd",
}


def gh(*args):
    return subprocess.check_output(["gh", *args], text=True)


def assets():
    release = json.loads(gh("api", f"repos/{REPO}/releases/tags/{TAG}"))
    if release["tag_name"] != TAG or release["draft"] or release["immutable"]:
        raise ValueError("Expected the published, editable v1.0.1 release.")
    result = {a["name"]: a for a in release["assets"]}
    if digest(result.get(SOURCE)) != ORIGINAL[SOURCE]:
        raise ValueError("The published source archive changed.")
    return result


def digest(asset):
    return asset["digest"].removeprefix("sha256:") if asset else None


def rename(asset, name):
    gh("api", "-X", "PATCH", f"repos/{REPO}/releases/assets/{asset['id']}", "-f", "name=" + name)


def link_policy():
    release = json.loads(gh("api", f"repos/{REPO}/releases/tags/{TAG}"))
    url = f"https://github.com/{REPO}#code-signing-policy"
    body = release.get("body") or ""
    if url not in body:
        updated = body.rstrip() + f"\n\n[Code signing policy]({url})"
        gh("api", "-X", "PATCH", f"repos/{REPO}/releases/{release['id']}", "-f", "body=" + updated)


def promote(folder, desired):
    # Keep both original assets on GitHub until the new pair has been verified.
    # Stable staging names also let a retry resume after an interrupted rename.
    pending = {n: "pending-" + n for n in desired}
    backup = {n: "original-" + n for n in desired}
    for name, new_hash in desired.items():
        current = assets()
        live = digest(current.get(name))
        saved = digest(current.get(backup[name]))
        staged = digest(current.get(pending[name]))
        if (live not in (ORIGINAL[name], new_hash, None) or saved not in (None, ORIGINAL[name])
                or staged not in (None, new_hash) or (live is None and saved is None)):
            raise ValueError("Unexpected release asset state for " + name)
        if live != new_hash and staged is None:
            gh("release", "upload", TAG, str(folder / pending[name]), "--repo", REPO)

    current = assets()
    for name, new_hash in desired.items():
        if digest(current.get(name)) != new_hash and digest(current.get(pending[name])) != new_hash:
            raise ValueError("Staged upload failed verification for " + name)
    try:
        for name, new_hash in desired.items():
            if digest(current.get(name)) == new_hash:
                continue
            if name in current:
                rename(current[name], backup[name])
            rename(current[pending[name]], name)
        current = assets()
        if any(digest(current.get(n)) != h for n, h in desired.items()):
            raise ValueError("Published asset hashes do not match the signed release.")
    except Exception:
        current = assets()
        for name, new_hash in desired.items():
            if digest(current.get(backup[name])) != ORIGINAL[name]:
                continue
            if digest(current.get(name)) == new_hash:
                rename(current[name], pending[name])
            elif name in current:
                continue
            rename(current[backup[name]], name)
        raise
    for name in desired:
        saved = current.get(backup[name])
        if digest(saved) == ORIGINAL[name]:
            gh("api", "-X", "DELETE", f"repos/{REPO}/releases/assets/{saved['id']}")


def main():
    if os.environ.get("GITHUB_REPOSITORY") != REPO:
        raise SystemExit("This release step runs in the original repository.")
    installer = Path(sys.argv[1])
    signed_hash = hashlib.sha256(installer.read_bytes()).hexdigest()
    if signed_hash == ORIGINAL[EXE]:
        raise ValueError("Refusing to publish the unsigned release asset.")
    with TemporaryDirectory() as temp:
        folder = Path(temp)
        shutil.copyfile(installer, folder / ("pending-" + EXE))
        sums = (f"{signed_hash}  Tempest 4000 VR Setup.exe\r\n"
                f"{ORIGINAL[SOURCE]}  {SOURCE}\r\n").encode("ascii")
        (folder / ("pending-" + SUMS)).write_bytes(sums)
        promote(folder, {EXE: signed_hash, SUMS: hashlib.sha256(sums).hexdigest()})
        link_policy()


if __name__ == "__main__":
    main()
