#!/usr/bin/env python3
"""Post a published Concept Engine release to the Concept Discord's #github-updates.

It posts one embed: the release's name and link, its notes (cut to fit, without the checksums),
and a download link for each zip.

GitHub Actions is off for this repo (no minutes), so it is run on the publishing PC:
.github/scripts/concept_release.py calls it after publishing, or by hand for a release that exists:
    py -3.11 .github/scripts/discord_release.py --tag concept-<hash>            (posts)
    py -3.11 .github/scripts/discord_release.py --tag concept-<hash> --dry-run  (prints, posts nothing)
--tag reads the release with the GitHub CLI (gh). The webhook comes from DISCORD_WEBHOOK_URL, or else
from the file WEBHOOK_FILE below (one line, the #github-updates webhook URL; outside the repo, never
committed). Without either it posts nothing.

.github/workflows/concept_discord_release.yml runs the same script (with the event payload in
GITHUB_EVENT_PATH and the DISCORD_WEBHOOK_URL repo secret) if Actions is ever turned on again. Then
publish with concept_release.py --no-discord, or each release posts twice.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path
import urllib.error
import urllib.request

USERNAME = "Concept Engine"
ACCENT = 0xC6FF3D          # SIGNAL acid lime, as the game's changelog posts
DESC_LIMIT = 3500          # Discord allows 4096 an embed description; leave room for the rest
REPO = "GravyDigital/concept-engine"
WEBHOOK_FILE = Path.home() / ".config" / "concept-engine" / "discord_webhook"


def notes(body: str) -> str:
    """GitHub release markdown, made to read well in Discord."""
    text = (body or "").replace("\r\n", "\n").strip()
    # The checksum block is for people downloading, not for the channel.
    text = re.split(r"\n\s*SHA-256:\s*\n", text, maxsplit=1)[0].rstrip()
    # Discord shows only #, ## and ### headings; deeper ones become bold lines.
    text = re.sub(r"^#{4,}\s*(.+)$", r"**\1**", text, flags=re.M)
    if len(text) > DESC_LIMIT:
        text = text[:DESC_LIMIT].rsplit("\n", 1)[0].rstrip() + "\n…"
    return text


def size(n: int) -> str:
    return f"{n / 1_048_576:.0f} MB" if n >= 1_048_576 else f"{max(1, n // 1024)} KB"


def build_embed(release: dict, repo: str) -> dict:
    title = release.get("name") or release.get("tag_name") or "New Concept Engine build"
    embed = {
        "title": title[:256],
        "url": release.get("html_url", ""),
        "description": notes(release.get("body", "")) or "_No release notes._",
        "color": ACCENT,
    }
    assets = release.get("assets") or []
    if assets:
        lines = [f"[{a['name']}]({a['browser_download_url']}) · {size(a.get('size', 0))}" for a in assets]
        embed["fields"] = [{"name": "Downloads", "value": "\n".join(lines)[:1024]}]
    footer = " · ".join(x for x in (repo, release.get("tag_name", "")) if x)
    if footer:
        embed["footer"] = {"text": footer}
    if release.get("published_at"):
        embed["timestamp"] = release["published_at"]
    return embed


def post(webhook: str, embed: dict) -> None:
    body = json.dumps({"username": USERNAME, "embeds": [embed],
                       "allowed_mentions": {"parse": []}}).encode()
    req = urllib.request.Request(webhook, data=body, method="POST", headers={
        "Content-Type": "application/json", "User-Agent": "concept-engine-release"})
    try:
        with urllib.request.urlopen(req, timeout=20) as r:
            r.read()
    except urllib.error.HTTPError as e:
        sys.exit(f"Discord refused the message: {e.code} {e.read().decode(errors='replace')[:300]}")


def webhook_url() -> str:
    """DISCORD_WEBHOOK_URL, else the first line of WEBHOOK_FILE, else ""."""
    url = os.environ.get("DISCORD_WEBHOOK_URL", "").strip()
    if not url and WEBHOOK_FILE.is_file():
        lines = WEBHOOK_FILE.read_text(encoding="utf-8-sig").split()
        url = lines[0] if lines else ""
    return url


def fetch_release(tag: str, repo: str) -> dict:
    out = subprocess.run(["gh", "api", f"repos/{repo}/releases/tags/{tag}"], capture_output=True, text=True,
                         encoding="utf-8")
    if out.returncode != 0:
        sys.exit(f"Couldn't read release {tag} from {repo}: {out.stderr.strip()[:300]}")
    return json.loads(out.stdout)


def post_release(release: dict, repo: str = REPO, dry_run: bool = False) -> bool:
    """Post a published release. Returns True when it was posted (or printed, with dry_run)."""
    if not release or release.get("draft"):
        print("Not a published release; nothing to post.")
        return False
    embed = build_embed(release, repo)
    if dry_run:
        sys.stdout.reconfigure(encoding="utf-8")
        print(json.dumps(embed, indent=2, ensure_ascii=False))
        return True
    webhook = webhook_url()
    if not webhook:
        print(f"No Discord webhook: set DISCORD_WEBHOOK_URL or save it in {WEBHOOK_FILE}. Nothing posted.")
        return False
    post(webhook, embed)
    print(f"Posted {release.get('tag_name')} to Discord.")
    return True


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--tag", help="post this release of the repo (read with gh), e.g. concept-7d9b4a7")
    ap.add_argument("--release-json", help="a release as the GitHub API gives it, instead of the event")
    ap.add_argument("--dry-run", action="store_true", help="print the message, post nothing")
    args = ap.parse_args()
    repo = os.environ.get("GITHUB_REPOSITORY") or REPO

    if args.tag:
        release = fetch_release(args.tag, repo)
    elif args.release_json:
        with open(args.release_json, encoding="utf-8") as f:
            release = json.load(f)
    else:
        with open(os.environ["GITHUB_EVENT_PATH"], encoding="utf-8") as f:
            release = json.load(f).get("release") or {}
    post_release(release, repo, args.dry_run)


if __name__ == "__main__":
    main()
