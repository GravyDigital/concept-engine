#!/usr/bin/env python3
"""Post a published Concept Engine release to the Concept Discord's #github-updates.

Run by .github/workflows/concept_discord_release.yml when a release is published. It reads the
release from the event payload (GITHUB_EVENT_PATH) and posts one embed: the release's name and
link, its notes (cut to fit), and a download link for each zip. The webhook comes from the
DISCORD_WEBHOOK_URL secret; without it the job does nothing.

Try it locally without posting:
    gh api repos/GravyDigital/concept-engine/releases/latest > release.json
    python3 .github/scripts/discord_release.py --release-json release.json --dry-run
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
import urllib.error
import urllib.request

USERNAME = "Concept Engine"
ACCENT = 0xC6FF3D          # SIGNAL acid lime, as the game's changelog posts
DESC_LIMIT = 3500          # Discord allows 4096 an embed description; leave room for the rest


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
        "Content-Type": "application/json", "User-Agent": "concept-engine-release (github actions)"})
    try:
        with urllib.request.urlopen(req, timeout=20) as r:
            r.read()
    except urllib.error.HTTPError as e:
        sys.exit(f"Discord refused the message: {e.code} {e.read().decode(errors='replace')[:300]}")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--release-json", help="a release as the GitHub API gives it, instead of the event")
    ap.add_argument("--dry-run", action="store_true", help="print the message, post nothing")
    args = ap.parse_args()

    if args.release_json:
        with open(args.release_json, encoding="utf-8") as f:
            release = json.load(f)
    else:
        with open(os.environ["GITHUB_EVENT_PATH"], encoding="utf-8") as f:
            release = json.load(f).get("release") or {}
    if not release or release.get("draft"):
        print("No published release in the event; nothing to post.")
        return

    embed = build_embed(release, os.environ.get("GITHUB_REPOSITORY", ""))
    if args.dry_run:
        sys.stdout.reconfigure(encoding="utf-8")
        print(json.dumps(embed, indent=2, ensure_ascii=False))
        return

    webhook = os.environ.get("DISCORD_WEBHOOK_URL", "").strip()
    if not webhook:
        print("::notice::DISCORD_WEBHOOK_URL is not set; skipping the Discord post.")
        return
    post(webhook, embed)
    print(f"Posted {release.get('tag_name')} to Discord.")


if __name__ == "__main__":
    main()
