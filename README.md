# Slop ELF Updater

**Slop ELF Updater** is built for PS5 payload projects that do not publish a `payloads.json` feed for updates through [PS5 Payload Manager](https://github.com/itsPLK/ps5-payload-manager) — [FG NG](https://github.com/Swordpdf/ps5-fgng) being a perfect example — so you do not have to manually download and upload new `.elf` releases every time a developer pushes an update.

Run it on your PS5, open the mobile-friendly web UI from your phone, paste any GitHub repository URL, and install or update its latest `.elf` release straight into PS5 Payload Manager's folder layout. Slop ELF Updater itself is built with `ps5-payload-sdk` and publishes its own `payloads.json` so you can install and update it directly inside Payload Manager as a third-party source.

- Source: https://github.com/DatLinuxGuy/slop-elf-updater
- Current version: **2.0.0**

---

## Features

- **Phone-first web UI.** Open `http://<PS5-IP>:9095` in your phone's browser. Everything is embedded in the ELF, with no external CDN.
- **Any GitHub repository.** Paste `https://github.com/owner/repo`, `github.com/owner/repo` or `owner/repo`. The app reads the latest release, falls back to pre-releases when there is no stable release, and falls back to the GitHub releases page if the unauthenticated API is rate-limited.
- **FG NG preset.** [Swordpdf/ps5-fgng](https://github.com/Swordpdf/ps5-fgng) is included as a built-in example.
- **Safe downloads.** Files are streamed to a temporary file, checked for the `\x7fELF` header, and renamed into place only after validation.
- **Payload Manager layout.** New payloads go to `/data/pldmgr/payloads/local/<payload>/<file>.elf` with a `meta.json`. Updates reuse the existing subfolder so favourites and autoload entries are kept. `/data/payloads` and custom folders are also supported.
- **Variant-aware updates.** FG NG publishes a standard build and an LSFG (lossless) build. Updates match the installed variant, so an LSFG file is never replaced by the standard file, including when the LSFG suffix changes (for example `lsfg4` to `lsfg5`).
- **Update All.** Checks every saved repository and updates each installed payload to the matching variant. If a repository has several variants and none is installed, or the match is ambiguous, it is skipped with "Skipped (multiple variants — choose manually)" instead of guessing.
- **Update notifications.** The web UI shows an update banner, and the PS5 shows on-screen notifications.
- **My Repos.** Save repositories, check for updates, re-download an ELF, or remove an ELF. **Remove Repo always asks for confirmation**, even when no ELF is installed.
- **Community tab.** A curated, alphabetically sorted list of payload repositories from `community.json`, with search, category and **Favourites** filter pills, pagination (`15`, `20`, `50`, `100`, `All`), optional `firmware` pills, star toggles, and live latest-version badges resolved without consuming your GitHub API rate limit. Refresh bypasses GitHub's short CDN cache, so edits to `community.json` show up immediately.
- **Release picker & rollback.** Explore lets you choose from the last 5 releases of any repository to inspect or roll back to an older `.elf` in one tap.
- **Favourites, version locking, What's new & Export/Import.** Star repositories to pin a **Favourites** section at the top of My Repos, use **Lock Version** to make **Update All** skip individual repositories, preview **"What's new"** release notes before updating, and export/import your repository list across multiple PS5s.
- **Named PS5 process.** Sets its process name (`slopelfupdater.elf`) so it appears cleanly as a user daemon in PS5 Payload Manager's Active Processes instead of `payload.elf`.
- **README viewer.** Opening **View Release** or **View** also loads that repository's README, rendered safely, so you can read what a payload does before downloading it.
- **Self-Update.** Settings can check DatLinuxGuy/slop-elf-updater for a newer release, download it, or download it and restart into the new version.
- **GitHub links.** The header, footer, Settings, release view, Community cards and My Repos cards link to the matching GitHub project.
- **Installed payloads.** List ELF files, delete them, or launch one through local `elfldr` (port 9021).
- **HTTPS on the PS5.** libcurl and OpenSSL are linked statically with an embedded CA bundle.
- **Logs and shutdown.** Logs are stored in `/data/payload-updater/log.txt` and can be viewed in Settings. Settings also has a Stop Server button.

---

## Usage

1. Run `slop-elf-updater.elf` on your PS5 (or install and launch it from PS5 Payload Manager using the third-party repository below).
2. Watch for the PS5 notification:

   ```
   Slop ELF Updater v2.0.0
   Open http://<PS5-IP>:9095 on your phone
   ```

3. On your phone, connected to the same network, open `http://<PS5-IP>:9095`.
4. In **Explore**, tap the FG NG preset or paste a GitHub repository URL, then tap **Fetch Latest Release**.
5. Choose an `.elf` and tap **Download & Install to PS5**.
6. Use **My Repos** to check for updates later, or tap **Update All**.

Upgrading from an earlier build keeps your saved repositories and settings in `/data/payload-updater`.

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

The list includes FG NG, Breeze, kstuff-ng, kstuff Classic, ps5debug-NG, ftpsrv, websrv, elfldr, klogsrv, AirPSX, shsrv, gdbsrv, RunGames-NG and ytps5-sponsorblock.

Each card shows the name, developer, description and category, plus **View Release**, **GitHub** and **Add to My Repos**. **Refresh** requests the list with a cache-busting timestamp. A repository that is already saved shows a disabled **Already in My Repos** button.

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

`repo` is required and can be `owner/repo` or a GitHub URL. `name`, `author`, `description`, `category`, and `firmware` (e.g. `"10.00-13.60"`) are optional. Entries are sorted alphabetically by `name` automatically, and invalid entries are ignored.

A copy of `community.json` is built into the ELF and is shown if the online list cannot be loaded. **Settings → Community List URL** can point the tab at a different list.

---


## Appearance & themes

The default **Crimson Stealth Cockpit** interface features chamfered cards, a matching Stealth S logo, and a responsive layout for desktop and mobile. In **Settings → Appearance & Theme Studio**, you can switch between six built-in themes: Crimson Stealth, PS5 Midnight Glass, Industrial Deck, Obsidian Gold, Phosphor Terminal, and DualSense Ceramic (light mode). Your selection is saved on the PS5.

Use **Browse Repo Themes** to download and install additional themes from [`themes.json`](themes.json). Themes added to `themes.json` on `main` become available without updating the ELF. You can also upload a theme as a `.json` file, create one with the live-preview builder, export it to share, or delete installed custom themes. Downloaded and custom themes are stored in `/data/payload-updater/themes/`.

---

## Self-Update

The **Self-Update** card at the top of Settings checks the latest release of [DatLinuxGuy/slop-elf-updater](https://github.com/DatLinuxGuy/slop-elf-updater). If a newer version exists, a small pill appears near the header.

- **Download Only** saves `slop-elf-updater.elf` into the payload folder. In the Payload Manager layout it updates the existing copy when one is present, otherwise it saves `local/slop-elf-updater/slop-elf-updater.elf` with `meta.json`.
- **Download & Restart into New Version** saves the new ELF, frees the web port, starts the new version, and the page reloads after a few seconds.

## README viewer

When you open a release from Explore, Community or My Repos, the repository README is shown below the `.elf` files. Markdown headings, paragraphs, lists, code blocks and links are rendered as text-safe HTML.

## PS5 Payload Manager

### Folder layout

- New payloads are saved to `/data/pldmgr/payloads/local/<payload>/`, with a `meta.json`.
- Slop ELF Updater scans both `local/` and `repo/`, including payloads installed directly through Payload Manager.
- Other custom folders store flat `.elf` files.

### Third-party repository

[`payloads.json`](payloads.json) follows the third-party repository format from [itsPLK/ps5-payload-manager](https://github.com/itsPLK/ps5-payload-manager/blob/main/CUSTOM_REPOSITORIES.md).

Add this source in Payload Manager under **Settings → Manage Sources → Add Source**:

```
https://raw.githubusercontent.com/DatLinuxGuy/slop-elf-updater/main/payloads.json
```

Payload Manager needs the direct JSON URL, not the GitHub repository page. The manifest points to the latest release asset:

```
https://github.com/DatLinuxGuy/slop-elf-updater/releases/latest/download/slop-elf-updater.elf
```

It also records the version and SHA-256 checksum so Payload Manager can offer updates and verify downloads. The stable id `slop-elf-updater` keeps favourites and autoload entries across updates.

After publishing a new release, refresh the manifest and commit it:

```bash
make ps5 PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make pldmgr-repo PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
```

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
- **Custom themes:** `/data/payload-updater/themes/`
- **Logs:** `/data/payload-updater/log.txt` (the previous run is kept as `log.prev.txt`)

## Troubleshooting

- **TLS or certificate error:** check that the PS5 clock is reasonably accurate. If the clock has drifted, you can temporarily enable **Skip TLS cert check** in Settings.
- **GitHub API rate limit:** unauthenticated requests are limited to 60 per hour per IP. The app falls back to the GitHub releases page, or you can save a read-only GitHub token in Settings.
- **Port conflict:** the web UI uses port `9095`.
