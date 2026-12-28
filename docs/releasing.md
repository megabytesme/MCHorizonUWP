# Releasing MCHorizonUWP (Two-Track Release Architecture)

MCHorizonUWP decouples **Launcher releases (Track A)** from **Per-Engine releases (Track B)** so that launcher updates never re-upload engine binaries, and engine bugfixes or new Minecraft versions never steal GitHub's `Latest` release badge.

## Track A — Launcher Releases (`v<ver>`)

- Holds GitHub's `Latest` badge when published as a non-prerelease.
- Uses **evergreen versionless filenames** so `/releases/latest/download/<filename>` links in `README.md` stay stable:
  - `MCHorizonUWP-x64.appx`
  - `MCHorizonUWP-arm64.appx`
  - `MCHorizonUWP-x86.appx`
  - `MCHorizonUWP-arm.appx`
  - `windows-app-signing.cer`
  - `releases-v1.json`
  - `SHA256SUMS.txt`
- Never bundles engine `.appx` packages or `horizon-oracles-*.zip`.

```bash
python tools/cut_release.py --mode launcher --version 1.0.0 --artifacts-dir ./dist/launcher
```

## Track B — Individual Engine Releases (`engine-<mc_ver>-v<engine_ver>`)

- Always published with `--latest=false` so it never replaces the Launcher as `Latest`.
- Contains **only** that single Minecraft version's artifacts:
  - `MCHorizonUWP.Engine.<slug>_{x64,arm64,x86,arm}.appx`
  - `horizon-oracles-<mc_ver>.zip`
  - `engine.json`
  - `SHA256SUMS.txt`
- Automatically generates a **Dual Changelog** (`Launcher / Port Changes` + `Upstream Horizon Nightly Changes`), updates `catalog/releases-v1.json`, and syncs `releases-v1.json` onto the active Launcher release (`gh release upload <latest_launcher_tag> catalog/releases-v1.json --clobber`).

```bash
python tools/cut_release.py --mode engine --mc-version 26.4.1 --engine-version 1.0.1 \
  --artifacts-dir ./dist/engine-26.4.1 --horizon-repo ../upstream-horizon \
  --prev-horizon-commit 02ad9d395e --new-horizon-commit <new_sha>
```

## Custom Native-Mod Engines

User-compiled native-mod engines use a custom `id` (e.g. `26.3-custom`, `channel: "custom"`), which generates a distinct UWP `<Identity Name="MCHorizonUWP.Engine.26-3-custom" />` and `<uap:Protocol Name="mchorizon-engine-26-3-custom" />`. They coexist side-by-side with official engines, share `resources/<minecraft_version>/horizon-data.bin`, and are never overwritten by official catalog updates.
