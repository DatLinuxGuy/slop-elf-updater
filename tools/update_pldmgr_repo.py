#!/usr/bin/env python3
"""Generate payloads.json, the PS5 Payload Manager third-party repository manifest.

The format follows itsPLK/ps5-payload-manager CUSTOM_REPOSITORIES.md:
an object with "name" and a "payloads" array; each payload needs name, filename
and url, and may carry id, version, checksum (SHA-256), description, author,
category, last_update, source and details_url.

Usage:
  python3 tools/update_pldmgr_repo.py --elf deliverables/slop-elf-updater.elf [--owner USER] [--version 1.0.6]

The owner defaults to GITHUB_OWNER below, then to the "origin" git remote.
"""
import argparse
import datetime
import hashlib
import json
import os
import re
import subprocess
import sys

# Set this to the GitHub account that hosts slop-elf-updater once it is known.
GITHUB_OWNER = "DatLinuxGuy"
REPO_NAME = "slop-elf-updater"
ELF_NAME = "slop-elf-updater.elf"

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def detect_owner():
    if GITHUB_OWNER and GITHUB_OWNER != "YOUR_GITHUB_USERNAME":
        return GITHUB_OWNER
    try:
        url = subprocess.check_output(["git", "-C", ROOT, "remote", "get-url", "origin"],
                                      text=True, stderr=subprocess.DEVNULL).strip()
        m = re.search(r"github\.com[:/]([^/]+)/", url)
        if m:
            return m.group(1)
    except Exception:
        pass
    return GITHUB_OWNER


def source_version():
    text = open(os.path.join(ROOT, "src", "app.h"), encoding="utf-8").read()
    m = re.search(r'#define\s+APP_VERSION\s+"([^"]+)"', text)
    if not m:
        raise SystemExit("APP_VERSION not found in src/app.h")
    return m.group(1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--elf", default=os.path.join(ROOT, "deliverables", ELF_NAME))
    ap.add_argument("--owner", default=None)
    ap.add_argument("--version", default=None)
    ap.add_argument("--date", default=datetime.date.today().isoformat())
    ap.add_argument("--out", default=os.path.join(ROOT, "payloads.json"))
    ap.add_argument("--allow-placeholder", action="store_true",
                    help="write the manifest even if the GitHub owner is still the placeholder")
    args = ap.parse_args()

    owner = args.owner or detect_owner()
    if not re.fullmatch(r"[A-Za-z0-9_](?:[A-Za-z0-9_-]{0,38})", owner or ""):
        raise SystemExit("Invalid GitHub owner: %r" % owner)
    if owner == "YOUR_GITHUB_USERNAME" and not args.allow_placeholder:
        print("warning: GitHub owner is still the placeholder YOUR_GITHUB_USERNAME", file=sys.stderr)

    version = (args.version or source_version()).lstrip("vV")
    if not re.fullmatch(r"\d+\.\d+\.\d+", version):
        raise SystemExit("Version must be major.minor.patch, got %r" % version)
    if not re.fullmatch(r"\d{4}-\d{2}-\d{2}", args.date):
        raise SystemExit("Date must be YYYY-MM-DD")

    data = open(args.elf, "rb").read()
    if data[:4] != b"\x7fELF":
        raise SystemExit("%s is not an ELF file" % args.elf)
    checksum = hashlib.sha256(data).hexdigest()

    base = "https://github.com/%s/%s" % (owner, REPO_NAME)
    manifest = {
        "name": "Slop ELF Updater",
        "payloads": [
            {
                "id": "slop-elf-updater",
                "name": "Slop ELF Updater",
                "filename": ELF_NAME,
                "url": base + "/releases/latest/download/" + ELF_NAME,
                "source": base,
                "description": "Update PS5 ELF payloads from GitHub repos that don't publish a Payload Manager JSON feed (like FG NG), right from a browser."
                               "install or update payloads in PS5 Payload Manager folders, and keep each "
                               "variant (such as FG NG LSFG) separate.",
                "version": "v" + version,
                "last_update": args.date,
                "category": "Utilities",
                "checksum": checksum,
                "author": owner,
                "details_url": "https://raw.githubusercontent.com/%s/%s/main/README.md" % (owner, REPO_NAME),
            }
        ],
    }
    tmp = args.out + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2, ensure_ascii=False)
        f.write("\n")
    os.replace(tmp, args.out)
    print("Wrote %s: version v%s, sha256 %s, owner %s" % (args.out, version, checksum, owner))


if __name__ == "__main__":
    main()
