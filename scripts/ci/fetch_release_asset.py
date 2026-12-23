#!/usr/bin/env python3
"""T-043: download one asset of a pinned GitHub release, verify its pinned SHA-256, then unpack it.

Used by .github/workflows/oss-plugin.yml for the open-source VST3 plugin check. Nothing is unpacked or run unless
the SHA-256 of the downloaded file equals the pinned value; an empty pin is refused (the log then shows the
computed hash and the release's own `digest` so that a maintainer can review and pin it).

Steps:
  1. read the release metadata (GET /repos/<repo>/releases/tags/<tag>, token from GITHUB_TOKEN/GH_TOKEN if set);
     on HTTP 404 list the repo's recent releases as `AVAILABLE_TAG <tag>` lines (GET /releases?per_page=20), then fail,
  2. pick the single asset whose name matches --asset-regex (fails on zero or several matches),
  3. download it into <dest>/download, compute SHA-256, compare with --sha256 (and print the release digest),
  4. unpack into <dest>/unpacked: .zip with Python's zipfile (members that escape the folder are refused),
     .deb with `dpkg-deb -x` (extracts files only, runs no maintainer scripts).

--metadata-file / --asset-file replace the two network reads (offline tests).
Log lines for pinning: `ASSET <name> DIGEST <digest|null>` for every release asset, then
`ASSET <name> DIGEST <digest|null> COMPUTED_SHA256 <hex>` for the selected one (printed before the pin is checked,
so also when the pin is empty or wrong, and when the release publishes no digest).
Prints `ASSET_PATH=<file>` and `UNPACKED=<folder>` at the end. Exit code 0 = verified and unpacked, 1 = failure.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.request
import zipfile
from pathlib import Path

API = "https://api.github.com"
RETRIES = 3
RELEASES_LISTED = 20


class FetchError(Exception):
    pass


def _request(url: str, accept: str) -> urllib.request.Request:
    headers = {"Accept": accept, "User-Agent": "vibe-daw-ci", "X-GitHub-Api-Version": "2022-11-28"}
    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    if token and url.startswith(API):
        headers["Authorization"] = f"Bearer {token}"
    return urllib.request.Request(url, headers=headers)


def _with_retries(action, what: str):  # type: ignore[no-untyped-def]
    for attempt in range(1, RETRIES + 1):
        try:
            return action()
        except OSError as error:  # urllib errors are OSErrors
            print(f"warning: {what} failed (attempt {attempt}/{RETRIES}): {error}", file=sys.stderr)
            if attempt == RETRIES:
                raise FetchError(f"{what} failed: {error}") from error
            time.sleep(10 * attempt)
    raise AssertionError("unreachable")


class NotFound(Exception):
    """HTTP 404: not retried (not an OSError, so _with_retries lets it through)."""


def _get_json(url: str):  # type: ignore[no-untyped-def]
    def get():  # type: ignore[no-untyped-def]
        try:
            with urllib.request.urlopen(_request(url, "application/vnd.github+json"), timeout=60) as response:
                return json.load(response)
        except urllib.error.HTTPError as error:
            if error.code == 404:
                raise NotFound(f"GET {url} failed: HTTP Error 404") from error
            raise

    return _with_retries(get, f"GET {url}")


def print_available_tags(repo: str) -> None:
    """After a 404 on the tag: one `AVAILABLE_TAG <tag>` line per recent release, so the failure explains itself."""
    url = f"{API}/repos/{repo}/releases?per_page={RELEASES_LISTED}"
    try:
        releases = _get_json(url)
    except (FetchError, NotFound, ValueError) as error:
        print(f"could not list the releases of {repo}: {error}")
        return
    if not isinstance(releases, list) or not releases:
        print(f"{repo} has no releases (or the repository does not exist)")
        return
    print(f"recent releases of {repo}:")
    for release in releases:
        if isinstance(release, dict):
            print(f"AVAILABLE_TAG {release.get('tag_name')}")


def read_release(repo: str, tag: str) -> dict:
    url = f"{API}/repos/{repo}/releases/tags/{tag}"
    try:
        return _get_json(url)
    except NotFound as error:
        print_available_tags(repo)
        raise FetchError(f"{error} (release tag {tag!r} not found in {repo}; see AVAILABLE_TAG lines)") from error


def select_asset(release: dict, pattern: str) -> dict:
    assets = release.get("assets", [])
    matches = [a for a in assets if re.search(pattern, a["name"])]
    if len(matches) != 1:
        names = "\n  ".join(a["name"] for a in assets) or "(none)"
        raise FetchError(f"expected exactly one asset matching {pattern!r}, got {len(matches)}; assets:\n  {names}")
    return matches[0]


def sha256_of(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def download(url: str, target: Path) -> None:
    def get() -> None:
        partial = target.with_name(target.name + ".part")
        with urllib.request.urlopen(_request(url, "application/octet-stream"), timeout=300) as response:
            with partial.open("wb") as f:
                shutil.copyfileobj(response, f, 1 << 20)
        partial.replace(target)

    _with_retries(get, f"download {url}")


def digest_text(digest: object) -> str:
    """The release's `digest` field for the log; `null`/missing (older releases) prints as `null`."""
    return digest if isinstance(digest, str) and digest else "null"


def list_assets(release: dict) -> None:
    """One greppable line per release asset: `ASSET <name> DIGEST <digest|null>`."""
    for a in release.get("assets", []):
        print(f"ASSET {a.get('name')} DIGEST {digest_text(a.get('digest'))}")


def verify(path: Path, pinned: str, release_digest: str | None) -> str:
    actual = sha256_of(path)
    # Greppable line used to review and pin a new release: `grep '^ASSET .* COMPUTED_SHA256 '`.
    print(f"ASSET {path.name} DIGEST {digest_text(release_digest)} COMPUTED_SHA256 {actual}")
    print(f"sha256 of {path.name}: {actual}")
    print(f"release digest:        {release_digest or '(not published)'}")
    print(f"pinned sha256:         {pinned or '(empty)'}")
    if not re.fullmatch(r"[0-9a-f]{64}", pinned):
        raise FetchError("no valid pinned SHA-256 (64 lowercase hex digits); refusing to use the file")
    if actual != pinned:
        raise FetchError("SHA-256 mismatch; refusing to use the file")
    if isinstance(release_digest, str) and release_digest and release_digest != f"sha256:{pinned}":
        print("warning: the release's digest differs from the pin (the pinned file was verified)", file=sys.stderr)
    return actual


def unpack(archive: Path, dest: Path) -> None:
    dest.mkdir(parents=True)
    name = archive.name.lower()
    if name.endswith(".zip"):
        root = dest.resolve()
        with zipfile.ZipFile(archive) as z:
            for member in z.namelist():
                target = (dest / member).resolve()
                if target != root and root not in target.parents:
                    raise FetchError(f"zip member escapes the destination: {member!r}")
            z.extractall(dest)
    elif name.endswith(".deb"):
        subprocess.run(["dpkg-deb", "-x", str(archive), str(dest)], check=True)
    else:
        raise FetchError(f"unsupported archive type: {archive.name}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--repo", required=True, help="owner/name of the GitHub repository")
    parser.add_argument("--tag", required=True, help="pinned release tag")
    parser.add_argument("--asset-regex", required=True, help="regular expression selecting exactly one asset")
    parser.add_argument("--sha256", required=True, help="pinned SHA-256 of the asset (lowercase hex)")
    parser.add_argument("--dest", required=True, help="new folder for the download and the unpacked files")
    parser.add_argument("--metadata-file", help="offline: release JSON instead of the GitHub API")
    parser.add_argument("--asset-file", help="offline: the asset file instead of downloading it")
    args = parser.parse_args()

    dest = Path(args.dest).resolve()
    try:
        if dest.exists():
            raise FetchError(f"destination already exists: {dest}")
        if args.metadata_file:
            release = json.loads(Path(args.metadata_file).read_text(encoding="utf-8"))
        else:
            release = read_release(args.repo, args.tag)
        if release.get("tag_name") != args.tag:
            raise FetchError(f"release tag is {release.get('tag_name')!r}, expected {args.tag!r}")
        list_assets(release)
        asset = select_asset(release, args.asset_regex)
        print(f"release {args.repo} {args.tag}: asset {asset['name']} ({asset.get('size', '?')} bytes)")
        downloads = dest / "download"
        downloads.mkdir(parents=True)
        archive = downloads / Path(asset["name"]).name
        if args.asset_file:
            shutil.copyfile(args.asset_file, archive)
        else:
            download(asset["browser_download_url"], archive)
        verify(archive, args.sha256.strip().lower(), asset.get("digest"))
        unpacked = dest / "unpacked"
        unpack(archive, unpacked)
    except (FetchError, subprocess.CalledProcessError, KeyError, ValueError, zipfile.BadZipFile) as error:
        print(f"FAIL: {error}")
        return 1
    print(f"ASSET_PATH={archive}")
    print(f"UNPACKED={unpacked}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
