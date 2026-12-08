#!/usr/bin/env python3
"""
Compute real SHA-256 & byte sizes for built plugin release archives, emit resolved
manifest/index JSON files (static fallback), and optionally push a DRAFT release
to DeskFamiliar Hub via POST /v1/ci/apps/{appId}/plugins/{pluginId}/releases.

Zero third-party dependencies (Python 3 standard library only).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import sys
import tempfile
import urllib.error
import urllib.request
from datetime import datetime, timezone
from typing import Any


ZERO_SHA256 = "0" * 64


def sha256_and_size(path: pathlib.Path) -> tuple[str, int]:
    h = hashlib.sha256()
    total = 0
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
            total += len(chunk)
    return h.hexdigest().lower(), total


def infer_archive_format(filename: str) -> str:
    low = filename.lower()
    if low.endswith(".tar.gz") or low.endswith(".tgz"):
        return "tar.gz"
    return "zip"


def normalize_hub_target(target: str) -> str:
    t = target.strip().lower()
    mapping = {
        "windows-x64": "windows-x86_64",
        "windows-x86_64": "windows-x86_64",
        "macos-arm64": "darwin-aarch64",
        "darwin-aarch64": "darwin-aarch64",
        "macos-x64": "darwin-x86_64",
        "darwin-x86_64": "darwin-x86_64",
        "linux-x64": "linux-x86_64",
        "linux-x86_64": "linux-x86_64",
    }
    return mapping.get(t, t)


def resolve_release_artifacts(
    plugin_dir: pathlib.Path,
    version: str,
    assets_dir: pathlib.Path,
    repo: str,
    tag: str,
    mirror_base_url: str,
    index_path: pathlib.Path | None = None,
) -> tuple[dict[str, Any], dict[str, Any] | None, dict[str, Any]]:
    manifest_path = plugin_dir / "plugin.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    plugin_id = manifest["id"]
    clean_version = version.lstrip("v")
    manifest["version"] = clean_version

    platforms = manifest.get("platforms", {})
    hub_artifacts: list[dict[str, Any]] = []

    for target, spec in platforms.items():
        orig_url = spec.get("archiveUrl", "")
        archive_name = orig_url.rstrip("/").split("/")[-1]
        if not archive_name:
            ext = "tar.gz" if "macos" in target else "zip"
            archive_name = f"{plugin_id}-{target}.{ext}"

        asset_file = assets_dir / archive_name
        if not asset_file.is_file():
            # Also try target-based fallback matching in assets_dir
            candidates = sorted(
                p for p in assets_dir.iterdir()
                if p.is_file() and target in p.name and (p.name.endswith(".zip") or p.name.endswith(".tar.gz"))
            )
            if not candidates:
                raise FileNotFoundError(
                    f"Missing release archive for target '{target}': expected {asset_file}"
                )
            asset_file = candidates[0]
            archive_name = asset_file.name

        digest, size_bytes = sha256_and_size(asset_file)
        if digest == ZERO_SHA256 or size_bytes <= 0:
            raise ValueError(f"Invalid archive digest or size for {asset_file}")

        fmt = spec.get("archiveFormat") or infer_archive_format(archive_name)
        primary_url = f"https://github.com/{repo}/releases/download/{tag}/{archive_name}"
        mirror_url = None
        if mirror_base_url.strip():
            base = mirror_base_url.rstrip("/")
            mirror_url = f"{base}/{plugin_id}/v{clean_version}/{archive_name}"

        spec["archiveFormat"] = fmt
        spec["archiveUrl"] = primary_url
        if mirror_url:
            spec["mirrorUrl"] = mirror_url
        spec["sha256"] = digest
        spec["sizeBytes"] = size_bytes

        hub_art: dict[str, Any] = {
            "target": normalize_hub_target(target),
            "entrypoint": spec["entrypoint"],
            "archive_format": fmt,
            "primary_url": primary_url,
            "sha256": digest,
            "file_size": size_bytes,
            "required_permissions": spec.get("requiredPermissions", []),
        }
        if mirror_url:
            hub_art["mirror_url"] = mirror_url
        if spec.get("minOsVersion"):
            hub_art["min_os_version"] = spec["minOsVersion"]
        if spec.get("signature"):
            hub_art["signature"] = spec["signature"]
        hub_artifacts.append(hub_art)

    if not hub_artifacts:
        raise ValueError("No platform artifacts resolved from plugin.json")

    channel = "beta" if "-" in clean_version else "stable"
    release_page_url = f"https://github.com/{repo}/releases/tag/{tag}"
    hub_payload: dict[str, Any] = {
        "version": clean_version,
        "channel": channel,
        "min_app_version": manifest.get("minPieAicutVersion"),
        "max_app_version": manifest.get("maxPieAicutVersion"),
        "release_page_url": release_page_url,
        "notes_en": manifest.get("changelogEn") or f"{manifest.get('name', plugin_id)} v{clean_version}",
        "notes_zh": manifest.get("changelogZh") or f"{manifest.get('name', plugin_id)} v{clean_version} 自动构建草稿",
        "artifacts": hub_artifacts,
    }

    resolved_index: dict[str, Any] | None = None
    if index_path and index_path.is_file():
        resolved_index = json.loads(index_path.read_text(encoding="utf-8"))
        resolved_index["updatedAt"] = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        for item in resolved_index.get("plugins", []):
            if item.get("id") == plugin_id:
                item["version"] = clean_version
                item["platforms"] = list(platforms.keys())
                item["manifestUrl"] = f"https://github.com/{repo}/releases/download/{tag}/plugin.resolved.json"
                item["minPieAicutVersion"] = manifest.get("minPieAicutVersion", item.get("minPieAicutVersion"))

    return manifest, resolved_index, hub_payload


def push_to_hub(hub_url: str, app_id: str, plugin_id: str, payload: dict[str, Any], token: str) -> dict[str, Any]:
    endpoint = f"{hub_url.rstrip('/')}/v1/ci/apps/{app_id}/plugins/{plugin_id}/releases"
    body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    req = urllib.request.Request(
        endpoint,
        data=body,
        method="POST",
        headers={
            "Content-Type": "application/json; charset=utf-8",
            "X-Hub-Ci-Token": token,
            "User-Agent": "pie-aicut-plugins-ci/1.0",
        },
    )
    try:
        with urllib.request.urlopen(req, timeout=15) as resp:
            raw = resp.read().decode("utf-8")
            parsed = json.loads(raw)
            if not parsed.get("success"):
                raise RuntimeError(f"Hub rejected draft push: {raw}")
            return parsed
    except urllib.error.HTTPError as e:
        err_body = e.read().decode("utf-8", errors="replace")
        raise RuntimeError(f"Hub HTTP {e.code} from {endpoint}: {err_body}") from e


def run_self_test() -> int:
    repo_root = pathlib.Path(__file__).resolve().parent.parent
    plugin_dir = repo_root / "plugins" / "pie-recorder"
    index_path = repo_root / "registry" / "plugins.index.json"

    with tempfile.TemporaryDirectory(prefix="pie-plugin-sync-test-") as tmp:
        tmp_path = pathlib.Path(tmp)
        assets_dir = tmp_path / "assets"
        out_dir = tmp_path / "out"
        assets_dir.mkdir(parents=True)
        out_dir.mkdir(parents=True)

        win_zip = assets_dir / "pie-recorder-windows-x64.zip"
        mac_tgz = assets_dir / "pie-recorder-macos-arm64.tar.gz"
        win_zip.write_bytes(b"FAKE-WINDOWS-ZIP-CONTENT-FOR-SELF-TEST")
        mac_tgz.write_bytes(b"FAKE-MACOS-TARGZ-CONTENT-FOR-SELF-TEST")

        manifest, resolved_index, hub_payload = resolve_release_artifacts(
            plugin_dir=plugin_dir,
            version="0.1.0-alpha.1",
            assets_dir=assets_dir,
            repo="dsyze/pie-aicut-plugins",
            tag="pie-recorder-v0.1.0-alpha.1",
            mirror_base_url="https://mirror.deskfamiliar.com/pie-aicut/plugins",
            index_path=index_path,
        )

        assert manifest["version"] == "0.1.0-alpha.1"
        assert manifest["platforms"]["windows-x64"]["sha256"] != ZERO_SHA256
        assert manifest["platforms"]["macos-arm64"]["archiveFormat"] == "tar.gz"
        assert manifest["platforms"]["windows-x64"]["mirrorUrl"].startswith("https://mirror.deskfamiliar.com/")
        assert hub_payload["channel"] == "beta"
        assert len(hub_payload["artifacts"]) == 2
        targets = {a["target"] for a in hub_payload["artifacts"]}
        assert targets == {"windows-x86_64", "darwin-aarch64"}, f"Unexpected targets: {targets}"
        assert resolved_index is not None
        assert resolved_index["plugins"][0]["manifestUrl"].endswith("plugin.resolved.json")
        print("OK: sync-release-to-hub.py self-test passed (2 targets verified).")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Resolve plugin release checksums and push Hub draft.")
    parser.add_argument("--self-test", action="store_true", help="Run built-in self-test with synthetic archives")
    parser.add_argument("--plugin-dir", default="plugins/pie-recorder")
    parser.add_argument("--version", default="")
    parser.add_argument("--assets-dir", default="")
    parser.add_argument("--repo", default="dsyze/pie-aicut-plugins")
    parser.add_argument("--tag", default="")
    parser.add_argument("--mirror-base-url", default="")
    parser.add_argument("--index-file", default="registry/plugins.index.json")
    parser.add_argument("--out-dir", default="release-assets")
    parser.add_argument("--push", action="store_true")
    parser.add_argument("--hub-url", default="https://api.deskfamiliar.com")
    parser.add_argument("--app-id", default="pie-aicut")
    args = parser.parse_args()

    if args.self_test:
        return run_self_test()

    if not args.version or not args.assets_dir or not args.tag:
        parser.error("--version, --assets-dir, and --tag are required unless --self-test is passed")

    plugin_dir = pathlib.Path(args.plugin_dir)
    assets_dir = pathlib.Path(args.assets_dir)
    out_dir = pathlib.Path(args.out_dir)
    index_path = pathlib.Path(args.index_file) if args.index_file else None
    out_dir.mkdir(parents=True, exist_ok=True)

    manifest, resolved_index, hub_payload = resolve_release_artifacts(
        plugin_dir=plugin_dir,
        version=args.version,
        assets_dir=assets_dir,
        repo=args.repo,
        tag=args.tag,
        mirror_base_url=args.mirror_base_url,
        index_path=index_path,
    )

    (out_dir / "plugin.resolved.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    if resolved_index is not None:
        (out_dir / "plugins.index.resolved.json").write_text(
            json.dumps(resolved_index, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
        )
    (out_dir / "hub-draft-payload.json").write_text(
        json.dumps(hub_payload, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )

    print(f"Resolved {len(hub_payload['artifacts'])} artifacts for {manifest['id']} v{hub_payload['version']}")

    if args.push:
        token = os.environ.get("HUB_CI_TOKEN", "").strip()
        if not token:
            print("HUB_CI_TOKEN is not set; skipping Hub draft push (static resolved manifests still generated).")
        else:
            res = push_to_hub(args.hub_url, args.app_id, manifest["id"], hub_payload, token)
            rel = res.get("data", {})
            print(f"Pushed draft release id={rel.get('id')} status={rel.get('status')} to {args.hub_url}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
