# Slop ELF Updater

**Slop ELF Updater** is a small PS5 ELF payload that runs a mobile-friendly web UI on a jailbroken PS5. Open it from your phone, paste any GitHub repository URL, and install or update that project's latest `.elf` release directly into your PS5 payload folder.

It is built with `ps5-payload-sdk` and has been tested on firmware 12.00, 12.70 and 13.60 with etaHEN and kstuff-NG. It stores payloads in PS5 Payload Manager's folder layout by default, and it can itself be installed and updated from Payload Manager as a third-party repository.

- Source: https://github.com/DatLinuxGuy/slop-elf-updater
- Current version: **1.0.6**

---

## Features

- **Phone-first web UI.** Open `http://<PS5-IP>:9095` in your phone's browser. Everything is embedded in the ELF, with no external CDN.
- **Any GitHub repository.** Paste `https://github.com/owner/repo`, `github.com/owner/repo` or `owner/repo`. The app reads the latest release, falls back to pre-releases when there is no stable release, and falls back to the GitHub releases page if the unauthenticated API is rate-limited.
- **FG NG preset.** [Swordpdf/ps5-fgng](https://github.com/Swordpdf/ps5-fgng) is saved on first start.
- **Safe downloads.** Files are streamed to a temporary file, checked for the `\x7fELF` header, and renamed into place only after validation.
- **Payload Manager layout.** New payloads go to `/data/pldmgr/payloads/local/<payload>/<file>.elf` with a `meta.json`. Updates reuse the existing subfolder, so favourites and autoload entries are kept. `/data/etaHEN/payloads`, `/data/payloads` and custom folders are also supported.
- **Variant-aware updates.** FG NG publishes a standard build and an LSFG (lossless) build. Updates match the installed variant, so an LSFG file is never replaced by the standard file, including when the LSFG suffix changes (for example `lsfg4` to `lsfg5`).
- **Update All.** Checks every saved repository and updates each installed payload to the matching variant. If a repository has several variants and none is installed, or the match is ambiguous, it is skipped with "Skipped (multiple variants — choose manually)" instead of guessing.
- **Update notifications.** The web UI shows an update banner, and the PS5 shows on-screen notifications.
- **My Repos.** Save repositories, check for updates, re-download an ELF, or remove an ELF. **Remove Repo always asks for confirmation**, even when no ELF is installed.
- **Community tab.** A curated list of payload repositories from `community.json`, with **View Release** and **Add to My Repos**.
- **Installed payloads.** List ELF files, delete them, or launch one through local `elfldr` (port 9021).
- **HTTPS on the PS5.** libcurl and OpenSSL are linked statically with an embedded CA bundle.
- **Logs and shutdown.** Logs are stored in `/data/payload-updater/log.txt` and can be viewed in Settings. Settings also has a Stop Server button.

---

## Quick start

1. Start etaHEN or kstuff-NG so `elfldr` is listening on port `9021`.
2. Send the payload from your computer:

   ```bash
   nc -w 3 <PS5-IP> 9021 < slop-elf-updater.elf
   ```

   You can also upload `slop-elf-updater.elf` with PS5 Payload Manager and launch it there, or install it from the third-party repository described below.
3. Wait for the PS5 notification:

   ```
   Slop ELF Updater v1.0.6
   Open http://<PS5-IP>:9095 on your phone
   ```

4. On your phone, connected to the same network, open `http://<PS5-IP>:9095`.
5. In **Explore**, tap the FG NG preset or paste a GitHub repository URL, then tap **Fetch Latest Release**.
6. Choose an `.elf` and tap **Download & Install to PS5**.
7. Use **My Repos** to check for updates later, or tap **Update All**.

Upgrading from an earlier build keeps your saved repositories and settings, which stay in `/data/payload-updater`.

---

## Removing repositories

**Remove Repo** in My Repos never deletes anything on the first tap. It opens an inline confirmation:

- If the repository has no ELF installed: **Cancel** and **Confirm Remove**.
- If the repository has an ELF installed: **Cancel**, **Remove Repo Only**, and **Remove Repo & ELF**.

**Cancel** is the first button, so a second tap in the same place does not confirm the removal.

---

## Community list

The **Community** tab shows repositories listed in [`community.json`](community.json):

`https://raw.githubusercontent.com/DatLinuxGuy/slop-elf-updater/main/community.json`

Each card shows the name, developer, description and category, plus **View Release** and **Add to My Repos**. A repository that is already saved shows a disabled **Already in My Repos** button.

To add a developer repository, edit `community.json` and commit it to `main`:

```json
{
  "name": "Slop ELF Updater Community",
  "repos": [
    {
      "repo": "Swordpdf/ps5-fgng",
      "name": "FG NG",
      "author": "Swordpdf",
      "description": "Frame Generation NG for PS5.",
      "category": "Graphics"
    },
    {
      "repo": "owner/another-payload",
      "name": "Another Payload",
      "author": "owner",
      "description": "Short description shown on the card.",
      "category": "Utilities"
    }
  ]
}
```

`repo` is required and can be `owner/repo` or a GitHub URL. `name`, `author`, `description` and `category` are optional. Invalid entries are ignored.

A copy of `community.json` is built into the ELF and is shown when the online list cannot be loaded. **Settings → Community List URL** can point the tab at a different list. If a GitHub token is saved in Settings, it is sent when the list is loaded from GitHub, so the list still works while this repository is private. The token is only sent to GitHub hosts (`raw.githubusercontent.com`, `github.com`, `api.github.com`).

---

## PS5 Payload Manager

### Folder layout

- New payloads are saved to `/data/pldmgr/payloads/local/<payload>/`, with a `meta.json`.
- Slop ELF Updater scans both `local/` and `repo/`, including payloads installed by Payload Manager.
- Other folders, such as `/data/etaHEN/payloads`, store flat `.elf` files.
- Settings can copy payloads from the old etaHEN folder into Payload Manager. The originals are kept.

### Third-party repository

[`payloads.json`](payloads.json) follows the third-party repository format from [itsPLK/ps5-payload-manager](https://github.com/itsPLK/ps5-payload-manager/blob/main/CUSTOM_REPOSITORIES.md).

Once this repository is public, add this source in Payload Manager under **Settings → Manage Sources → Add Source**:

```
https://raw.githubusercontent.com/DatLinuxGuy/slop-elf-updater/main/payloads.json
```

Payload Manager needs the direct JSON URL, not the GitHub repository page. The manifest downloads the latest release asset:

```
https://github.com/DatLinuxGuy/slop-elf-updater/releases/latest/download/slop-elf-updater.elf
```

It also records the version and SHA-256 checksum, so Payload Manager can offer updates and verify the download. The stable id `slop-elf-updater` keeps favourites and autoload entries across updates.

After publishing a new release, refresh the manifest and commit it:

```bash
make ps5 PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make pldmgr-repo PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
```

**While this repository is private, Payload Manager cannot download the manifest or the release ELF**, because it does not send a GitHub token. Make the repository public before adding the source.

---

## Release files

Each GitHub release includes:

- `slop-elf-updater.elf` — the PS5 payload
- `payloads.json` — Payload Manager third-party repository manifest
- `community.json` — Community tab list
- `slop-elf-updater-src.zip` — source code
- `SHA256SUMS` — checksums of the release files

---

## Building from source

### Prerequisites

- [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk), including the homebrew packages `libcurl`, `openssl`, `zlib`, `zstd` and `libpsl`
- `clang`, `lld`, `llvm`, `make` and `python3`
- For host tests: `gcc`, `libcurl4-openssl-dev` and Node.js. The optional browser test uses Google Chrome.

### Build the PS5 ELF

```bash
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make
```

This produces `slop-elf-updater.elf`.

To send it to a PS5 running `elfldr`:

```bash
make deploy PS5_HOST=192.168.1.50
```

### Host tests

```bash
make host
make test
python3 tests/test_browser.py ./slop-elf-updater-host
```

`make test` runs the JavaScript syntax check, the HTTP and feature tests, and AddressSanitizer/UndefinedBehaviorSanitizer builds.

To preview the web UI on a computer:

```bash
./slop-elf-updater-host --port 9095 --payload-dir ./payloads-host
```

---

## Files on the PS5

- **Payload folder:** `/data/pldmgr/payloads` by default, changeable in Settings
- **Saved repositories and settings:** `/data/payload-updater/state.json`
- **Logs:** `/data/payload-updater/log.txt` (the previous run is kept as `log.prev.txt`)

## Troubleshooting

- **TLS or certificate error:** check that the PS5 clock is reasonably accurate. If the clock has drifted, you can temporarily enable **Skip TLS cert check** in Settings.
- **GitHub API rate limit:** unauthenticated requests are limited to 60 per hour per IP. The app falls back to the GitHub releases page, or you can save a read-only GitHub token in Settings.
- **Port conflict:** the web UI uses port `9095`.
