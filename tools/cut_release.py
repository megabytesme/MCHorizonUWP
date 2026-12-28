#!/usr/bin/env python3
"""Two-Track Release Automation for MCHorizonUWP.

Track A (--mode launcher):
  Publishes Launcher-only release `v<version>` (holds GitHub Latest when non-prerelease)
  with evergreen asset names (`MCHorizonUWP-{x64,arm64,x86,arm}.appx`,
  `windows-app-signing.cer`, `releases-v1.json`, `SHA256SUMS.txt`).
  Never bundles engine binaries or parity oracles.

Track B (--mode engine):
  Publishes single-engine release `engine-<mc_ver>-v<engine_ver>` with `--latest=false`,
  containing ONLY that engine's 4-arch `.appx` packages, `horizon-oracles-<mc_ver>.zip`,
  `engine.json`, and `SHA256SUMS.txt`. Updates `catalog/releases-v1.json` and syncs
  `releases-v1.json` onto the active Launcher release (`--clobber`).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CATALOG_PATH = ROOT / "catalog" / "releases-v1.json"
DEFAULT_REPO = "MegaBytesMe/MCHorizonUWP"
ARCHES = ("x64", "arm64", "x86", "arm")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest().lower()


def git_log_lines(repo_dir: Path, rev_range: str | None, limit: int = 12) -> list[str]:
    cmd = ["git", "-C", str(repo_dir), "log", f"-n{limit}", "--pretty=format:%h %s"]
    if rev_range:
        cmd.append(rev_range)
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        return []
    return [line.strip() for line in res.stdout.splitlines() if line.strip()]


def build_dual_changelog(
    local_since: str | None,
    horizon_repo: Path | None,
    prev_horizon: str | None,
    new_horizon: str | None,
) -> tuple[list[str], str]:
    local_range = f"{local_since}..HEAD" if local_since else None
    local_changes = git_log_lines(ROOT, local_range, limit=10)
    upstream_changes: list[str] = []
    if horizon_repo and horizon_repo.is_dir() and prev_horizon and new_horizon and prev_horizon != new_horizon:
        upstream_changes = git_log_lines(horizon_repo, f"{prev_horizon}..{new_horizon}", limit=15)

    bullets: list[str] = []
    for line in local_changes[:4]:
        bullets.append(line.split(" ", 1)[-1] if " " in line else line)
    for line in upstream_changes[:4]:
        bullets.append(f"Upstream: {line.split(' ', 1)[-1] if ' ' in line else line}")

    md_parts = ["### Launcher / Port Changes"]
    if local_changes:
        md_parts.extend(f"- {c}" for c in local_changes)
    else:
        md_parts.append("- Maintenance and packaging updates.")

    md_parts.append("")
    md_parts.append("### Upstream Horizon Nightly Changes")
    if upstream_changes:
        md_parts.extend(f"- {c}" for c in upstream_changes)
    elif new_horizon:
        md_parts.append(f"- Built against upstream Horizon commit `{new_horizon}`.")
    else:
        md_parts.append("- No upstream engine commit change.")

    return bullets, "\n".join(md_parts)


def write_sha256sums(files: list[Path], out_path: Path) -> None:
    lines = [f"{sha256_file(p)}  {p.name}" for p in files]
    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def run_gh(args: list[str], dry_run: bool) -> None:
    print("+", " ".join(["gh", *args]))
    if not dry_run:
        subprocess.run(["gh", *args], check=True)


def engine_table_markdown(catalog: dict, repo: str) -> str:
    rows = [
        "### Available Engine Releases (Track B)",
        "",
        "| Engine | Channel | Engine Version | Release | Xbox Dev Mode (`x64`) |",
        "| --- | --- | --- | --- | --- |",
    ]
    for e in catalog.get("engines", []):
        tag = e.get("release_tag") or f"engine-{e['minecraft_version']}-v{e.get('engine_version', '1.0.0')}"
        rel_url = f"https://github.com/{repo}/releases/tag/{tag}"
        x64_url = e.get("packages", {}).get("x64", {}).get("download_url", e.get("download_url", ""))
        x64_name = x64_url.rsplit("/", 1)[-1] if x64_url else "N/A"
        rows.append(
            f"| {e['display_name']} | `{e['channel']}` | `v{e.get('engine_version', '1.0.0')}` "
            f"| [`{tag}`]({rel_url}) | [`{x64_name}`]({x64_url}) |"
        )
    return "\n".join(rows)


def cut_launcher(args: argparse.Namespace) -> None:
    catalog = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
    tag = f"v{args.version}"
    art_dir = Path(args.artifacts_dir).resolve()
    repo = args.repo

    packages: dict[str, dict] = {}
    upload_files: list[Path] = []
    for arch in ARCHES:
        f = art_dir / f"MCHorizonUWP-{arch}.appx"
        if f.is_file():
            packages[arch] = {
                "download_url": f"https://github.com/{repo}/releases/download/{tag}/{f.name}",
                "sha256": sha256_file(f),
                "size_bytes": f.stat().st_size,
            }
            upload_files.append(f)

    cert = art_dir / "windows-app-signing.cer"
    if cert.is_file():
        upload_files.append(cert)

    bullets, changelog_md = build_dual_changelog(args.since_tag, None, None, None)
    if args.changelog:
        bullets = args.changelog

    x64_info = packages.get("x64") or next(iter(packages.values()), {"download_url": "", "sha256": "", "size_bytes": 0})
    catalog["launcher"] = {
        "version": args.version,
        "release_tag": tag,
        "abi_version": 1,
        "download_url": x64_info["download_url"],
        "sha256": x64_info["sha256"],
        "size_bytes": x64_info["size_bytes"],
        "changelog": bullets,
        "packages": packages,
    }
    CATALOG_PATH.write_text(json.dumps(catalog, indent=2) + "\n", encoding="utf-8")

    stage_catalog = art_dir / "releases-v1.json"
    stage_catalog.write_text(CATALOG_PATH.read_text(encoding="utf-8"), encoding="utf-8")
    upload_files.append(stage_catalog)

    sums_path = art_dir / "SHA256SUMS.txt"
    write_sha256sums(upload_files, sums_path)
    upload_files.append(sums_path)

    notes_parts = []
    if args.prerelease:
        notes_parts.append("> [!WARNING]\n> **Test Pre-Release** — For end-to-end validation prior to stable release.\n")
    notes_parts.append(
        f"## MCHorizonUWP Launcher `{tag}` (Track A — Launcher Only)\n\n"
        "This release contains **only** the modular MCHorizonUWP Launcher shell packages "
        "(`x64`, `arm64`, `x86`, `arm`), signing certificate, and `releases-v1.json` catalog.\n\n"
        + engine_table_markdown(catalog, repo)
        + "\n\n"
        + changelog_md
    )
    notes_file = art_dir / f"RELEASE_NOTES_{tag}.md"
    notes_file.write_text("\n".join(notes_parts) + "\n", encoding="utf-8")

    gh_cmd = [
        "release", "create", tag,
        "--repo", repo,
        "--title", f"MCHorizonUWP {tag}" + (" (Test Pre-Release)" if args.prerelease else ""),
        "--notes-file", str(notes_file),
    ]
    if args.prerelease:
        gh_cmd.append("--prerelease")
    else:
        gh_cmd.append("--latest")
    gh_cmd.extend(str(p) for p in upload_files)
    run_gh(gh_cmd, args.dry_run)


def cut_engine(args: argparse.Namespace) -> None:
    catalog = json.loads(CATALOG_PATH.read_text(encoding="utf-8"))
    mc_ver = args.mc_version
    eng_id = args.engine_id or mc_ver
    eng_ver = args.engine_version
    tag = f"engine-{mc_ver}-v{eng_ver}"
    clean_id = "".join(c if c.isalnum() else "-" for c in eng_id)
    pkg_name = f"MCHorizonUWP.Engine.{clean_id}"
    art_dir = Path(args.artifacts_dir).resolve()
    repo = args.repo

    packages: dict[str, dict] = {}
    upload_files: list[Path] = []
    for arch in ARCHES:
        f = art_dir / f"{pkg_name}_{arch}.appx"
        if f.is_file():
            packages[arch] = {
                "download_url": f"https://github.com/{repo}/releases/download/{tag}/{f.name}",
                "sha256": sha256_file(f),
                "size_bytes": f.stat().st_size,
                "package_name": pkg_name,
            }
            upload_files.append(f)

    oracle_zip = art_dir / f"horizon-oracles-{mc_ver}.zip"
    if not oracle_zip.is_file():
        raise FileNotFoundError(f"Missing parity oracles zip: {oracle_zip}")
    oracle_sha = sha256_file(oracle_zip)
    oracle_url = f"https://github.com/{repo}/releases/download/{tag}/{oracle_zip.name}"
    upload_files.append(oracle_zip)

    bullets, changelog_md = build_dual_changelog(
        args.since_tag,
        Path(args.horizon_repo) if args.horizon_repo else None,
        args.prev_horizon_commit,
        args.new_horizon_commit,
    )
    if args.changelog:
        bullets = args.changelog

    existing = next((e for e in catalog.get("engines", []) if e["id"] == eng_id), {})
    x64_info = packages.get("x64") or next(iter(packages.values()), {"download_url": "", "sha256": "", "size_bytes": 0})
    entry = {
        "id": eng_id,
        "engine_version": eng_ver,
        "release_tag": tag,
        "display_name": args.display_name or existing.get("display_name") or f"Minecraft {mc_ver}",
        "channel": args.channel or existing.get("channel") or "latest",
        "default": existing.get("default", mc_ver == "26.4.1"),
        "minecraft_version": mc_ver,
        "protocol_version": args.protocol_version or existing.get("protocol_version", 779),
        "data_version": args.data_version or existing.get("data_version", 5141),
        "horizon_commit": args.new_horizon_commit or existing.get("horizon_commit", ""),
        "launcher_abi_min": 1,
        "launcher_abi_max": 1,
        "resource_schema": 7,
        "archive_format": "hzdata-v2",
        "package_name": pkg_name,
        "entrypoint": "horizon_uwp_game_bridge.dll",
        "download_url": x64_info["download_url"],
        "sha256": x64_info["sha256"],
        "size_bytes": x64_info["size_bytes"],
        "oracles_url": oracle_url,
        "oracles_sha256": oracle_sha,
        "changelog": bullets,
        "packages": packages,
        "capabilities": existing.get("capabilities") or {
            "content_mods": True,
            "wasm_mods": True,
            "shader_packs": True,
            "baked_native_mods": ["touch_controls", "device_vibration"],
        },
    }

    engine_manifest = {
        "contract_version": 1,
        "launcher_abi_min": 1,
        "launcher_abi_max": 1,
        "id": eng_id,
        "engine_version": eng_ver,
        "release_tag": tag,
        "display_name": entry["display_name"],
        "channel": entry["channel"],
        "minecraft_version": mc_ver,
        "protocol_version": entry["protocol_version"],
        "data_version": entry["data_version"],
        "horizon_commit": entry["horizon_commit"],
        "resource_schema": 7,
        "archive_format": "hzdata-v2",
        "entrypoint": "horizon_uwp_game_bridge.dll",
        "sha256": x64_info["sha256"],
        "oracles_url": oracle_url,
        "oracles_sha256": oracle_sha,
        "changelog": bullets,
        "capabilities": entry["capabilities"],
    }
    engine_json_path = art_dir / "engine.json"
    engine_json_path.write_text(json.dumps(engine_manifest, indent=2) + "\n", encoding="utf-8")
    upload_files.append(engine_json_path)

    sums_path = art_dir / "SHA256SUMS.txt"
    write_sha256sums(upload_files, sums_path)
    upload_files.append(sums_path)

    engines = [e for e in catalog.get("engines", []) if e["id"] != eng_id]
    engines.append(entry)
    engines.sort(key=lambda e: (not e.get("default", False), e["id"]))
    catalog["engines"] = engines
    CATALOG_PATH.write_text(json.dumps(catalog, indent=2) + "\n", encoding="utf-8")

    notes_parts = []
    if args.prerelease:
        notes_parts.append("> [!WARNING]\n> **Test Pre-Release** — Individual Engine Release (`--latest=false`).\n")
    notes_parts.append(
        f"## Horizon Engine `{mc_ver}` (`{tag}` — Track B)\n\n"
        f"- **Minecraft Version:** `{mc_ver}` (Protocol `{entry['protocol_version']}`, Data `{entry['data_version']}`)\n"
        f"- **Upstream Horizon Commit:** `{entry['horizon_commit']}`\n"
        f"- **Xbox Dev Mode Package:** `{pkg_name}_x64.appx`\n\n"
        + changelog_md
    )
    notes_file = art_dir / f"RELEASE_NOTES_{tag}.md"
    notes_file.write_text("\n".join(notes_parts) + "\n", encoding="utf-8")

    gh_cmd = [
        "release", "create", tag,
        "--repo", repo,
        "--latest=false",
        "--title", f"Horizon Engine {mc_ver} v{eng_ver}" + (" (Test Pre-Release)" if args.prerelease else ""),
        "--notes-file", str(notes_file),
    ]
    if args.prerelease:
        gh_cmd.append("--prerelease")
    gh_cmd.extend(str(p) for p in upload_files)
    run_gh(gh_cmd, args.dry_run)

    launcher_tag = args.sync_launcher_tag or catalog.get("launcher", {}).get("release_tag") or "v1.0.0"
    run_gh(["release", "upload", launcher_tag, str(CATALOG_PATH), "--repo", repo, "--clobber"], args.dry_run)


def main() -> int:
    parser = argparse.ArgumentParser(description="Two-Track Release Tool for MCHorizonUWP")
    parser.add_argument("--mode", choices=("launcher", "engine"), required=True)
    parser.add_argument("--repo", default=DEFAULT_REPO)
    parser.add_argument("--artifacts-dir", required=True)
    parser.add_argument("--version", default="1.0.0", help="Launcher version (Track A)")
    parser.add_argument("--mc-version", help="Minecraft version (Track B, e.g. 26.4.1)")
    parser.add_argument("--engine-id", help="Optional custom engine ID (defaults to --mc-version)")
    parser.add_argument("--engine-version", default="1.0.0", help="Engine release version (Track B)")
    parser.add_argument("--display-name", help="Override engine display name")
    parser.add_argument("--channel", choices=("latest", "legacy-mods", "experimental", "custom"))
    parser.add_argument("--protocol-version", type=int)
    parser.add_argument("--data-version", type=int)
    parser.add_argument("--since-tag", help="Local git tag for port changelog diff")
    parser.add_argument("--horizon-repo", help="Path to upstream horizon-rust/horizon git repo")
    parser.add_argument("--prev-horizon-commit", help="Previous upstream Horizon commit")
    parser.add_argument("--new-horizon-commit", help="New upstream Horizon commit")
    parser.add_argument("--sync-launcher-tag", help="Launcher tag to sync releases-v1.json onto")
    parser.add_argument("--changelog", action="append", help="Explicit concise changelog bullet (repeatable)")
    parser.add_argument("--prerelease", action="store_true")
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args()

    if args.mode == "launcher":
        cut_launcher(args)
    else:
        if not args.mc_version:
            parser.error("--mc-version is required for --mode engine")
        cut_engine(args)
    return 0


if __name__ == "__main__":
    sys.exit(main())
