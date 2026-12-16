#!/usr/bin/env python3
"""Publish a Concept Engine release from this PC and post it to the Concept Discord.

    py -3.11 .github/scripts/concept_release.py --notes notes.md              (publishes and posts)
    py -3.11 .github/scripts/concept_release.py --notes notes.md --dry-run    (checks and packs, publishes nothing)

`notes.md` is the release text, written for the build (see earlier releases for the shape: what each zip is,
then "New since `<last>`"). This script adds the SHA-256 lines itself.

What it does:
1. Reads which commit the editor and release template in bin/ were built from (their --version hash). Both must
   be the same commit, and it must be pushed (on the `concept` remote's main). The release is that commit:
   its tag is `concept-<7-char hash>`, which the project manager's update check compares with its own build's.
   Commits made after the build (docs, scripts) aren't in it, and the script says so. A build with uncommitted
   changes (its --version ends in "-dirty") is refused, and so is a working tree with uncommitted changes: commit,
   rebuild, then publish, so the tag always names the code that is in the zips.
2. Packs ConceptEngine-<hash>-editor-windows-x86_64.zip (the editor exe and its .console wrapper) and
   ConceptEngine-<hash>-export-templates-windows-x86_64.zip (the release template and its wrapper), each with the
   11 runtime DLLs next to the exe.
   If bin/ also holds the Linux release template (godot.linuxbsd.template_release.x86_64, built in WSL: see
   PROJECT_HANDOFF.md "Linux release template"), it must be from the same commit too, and it goes in
   ConceptEngine-<hash>-export-templates-linux-x86_64.zip (no DLLs: Streamline and FidelityFX are Windows-only).
   --no-linux leaves it out.
3. Publishes the release on GitHub with the zips (gh release create), then posts it to Discord's #github-engine
   with discord_release.py (the webhook: DISCORD_WEBHOOK_URL or the file it names). --no-discord skips the post.

Build first (PROJECT_HANDOFF.md section 1): `profile=custom.py` (full LTO) for the editor and
`profile=custom_template_release.py pgo=use` for the template, both with `d3d12=no`.
"""

from __future__ import annotations

import argparse
import hashlib
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import discord_release  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
BIN = ROOT / "bin"
REMOTE = "concept"
REPO = discord_release.REPO
DLLS = [
    "sl.interposer.dll", "sl.common.dll", "sl.dlss.dll", "sl.reflex.dll", "sl.pcl.dll", "sl.dlss_g.dll",
    "nvngx_dlss.dll", "nvngx_dlssg.dll", "NvLowLatencyVk.dll",
    "amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll",
]
EDITOR = ["godot.windows.editor.x86_64.exe", "godot.windows.editor.x86_64.console.exe"]
TEMPLATE = ["godot.windows.template_release.x86_64.exe", "godot.windows.template_release.x86_64.console.exe"]
LINUX_TEMPLATE = "godot.linuxbsd.template_release.x86_64"


def run(*cmd: str, check: bool = True) -> str:
    out = subprocess.run(list(cmd), cwd=ROOT, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if check and out.returncode != 0:
        sys.exit(f"{' '.join(cmd[:3])}... failed: {(out.stderr or out.stdout).strip()[:400]}")
    return out.stdout.strip()


def built_hash(exe: Path) -> str:
    """The commit an exe was built from: the end of `--version` (4.8.rc.custom_build.<hash>)."""
    version = run(str(exe), "--version").splitlines()[0].strip()
    return version.rsplit(".", 1)[-1]


def linux_built_from(path: Path, commit: str) -> str:
    """Whether the Linux template (which can't be run here) was built from `commit`: its version hash is in the
    binary as text. Returns "yes", "dirty" or "no"."""
    data = path.read_bytes()
    if (commit + "-dirty").encode() in data:
        return "dirty"
    return "yes" if commit.encode() in data else "no"


def pack(path: Path, exes: list[str], dlls: list[str] = DLLS) -> str:
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name in exes + dlls:
            info = zipfile.ZipInfo.from_file(BIN / name, name)
            info.compress_type = zipfile.ZIP_DEFLATED
            if not name.endswith((".exe", ".dll")):
                info.external_attr = (0o100755 << 16)   # a Linux binary keeps its executable bit when unzipped
                info.create_system = 3   # Unix: unzip tools only apply the mode bits of entries made on Unix
            with open(BIN / name, "rb") as f:
                z.writestr(info, f.read(), compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--notes", required=True, help="the release notes (markdown); SHA-256 lines are added")
    ap.add_argument("--dry-run", action="store_true", help="check and pack only: publish and post nothing")
    ap.add_argument("--no-discord", action="store_true", help="publish without posting to Discord")
    ap.add_argument("--no-linux", action="store_true", help="leave the Linux release template out")
    args = ap.parse_args()
    sys.stdout.reconfigure(encoding="utf-8")

    notes = Path(args.notes).read_text(encoding="utf-8-sig").strip()
    if "SHA-256:" in notes:
        sys.exit("The notes already have a SHA-256 block; leave it out, the script adds it.")

    missing = [n for n in EDITOR + TEMPLATE + DLLS if not (BIN / n).is_file()]
    if missing:
        sys.exit(f"Missing in {BIN}: {', '.join(missing)}")

    editor_h = built_hash(BIN / EDITOR[1])
    template_h = built_hash(BIN / TEMPLATE[1])
    dirty = [name for name, h in ((EDITOR[1], editor_h), (TEMPLATE[1], template_h)) if h.endswith("-dirty")]
    if dirty:
        sys.exit(f"{' and '.join(dirty)} {'was' if len(dirty) == 1 else 'were'} built with uncommitted changes "
                 "(--version ends in -dirty), so no commit matches its code. Commit, rebuild, then publish.")
    if editor_h != template_h:
        sys.exit(f"The editor was built from {editor_h} and the template from {template_h}: rebuild one so they match.")
    commit = run("git", "rev-parse", "--verify", f"{editor_h}^{{commit}}")
    short = commit[:7]
    run("git", "fetch", "-q", REMOTE)
    pushed = subprocess.run(["git", "merge-base", "--is-ancestor", commit, f"{REMOTE}/main"], cwd=ROOT).returncode == 0
    if not pushed:
        sys.exit(f"The builds' commit {short} isn't on {REMOTE}/main: push it first (git push {REMOTE} main).")
    later = run("git", "log", "--oneline", f"{commit}..HEAD")
    if later:
        print(f"The builds are from {short}; these later commits are not in this release:\n{later}")
    changes = run("git", "status", "--porcelain")
    if changes:
        sys.exit("The working tree has uncommitted changes, so it can't be told whether the builds contain them. "
                 f"Commit (or stash) them, rebuild if they are engine code, then publish:\n{changes}")
    linux = None if args.no_linux or not (BIN / LINUX_TEMPLATE).is_file() else BIN / LINUX_TEMPLATE
    if linux is not None:
        state = linux_built_from(linux, commit)
        if state != "yes":
            sys.exit(f"bin/{LINUX_TEMPLATE} wasn't built from {short}" + (" (it has uncommitted changes)" if state == "dirty" else "")
                     + ": rebuild it in WSL from this commit (PROJECT_HANDOFF.md), or pass --no-linux.")
    head = commit
    tag = f"concept-{short}"
    if subprocess.run(["gh", "release", "view", tag, "-R", REPO], capture_output=True).returncode == 0:
        if not args.dry_run:
            sys.exit(f"Release {tag} already exists.")
        print(f"Release {tag} already exists: publishing it again would be refused.")

    work = Path(tempfile.mkdtemp(prefix="concept-release-"))
    try:
        zips = {
            work / f"ConceptEngine-{short}-editor-windows-x86_64.zip": EDITOR,
            work / f"ConceptEngine-{short}-export-templates-windows-x86_64.zip": TEMPLATE,
        }
        if linux is not None:
            zips[work / f"ConceptEngine-{short}-export-templates-linux-x86_64.zip"] = [LINUX_TEMPLATE]
        sums = []
        for path, exes in zips.items():
            digest = pack(path, exes, [] if exes == [LINUX_TEMPLATE] else DLLS)
            sums.append(f"- {digest} *{path.name}")
            print(f"Packed {path.name}: {path.stat().st_size / 1e6:.1f} MB")
        body = notes + "\n\nSHA-256:\n" + "\n".join(sums) + "\n"
        notes_file = work / "notes.md"
        notes_file.write_text(body, encoding="utf-8")
        title = f"Concept Engine {short} (Windows" + (" and Linux" if linux is not None else "") + " x86_64)"
        if args.dry_run:
            print(f"Dry run: would publish {tag} ({title}) at {head} with:\n{body}")
            return
        run("gh", "release", "create", tag, "-R", REPO, "--target", head, "--title", title,
            "--notes-file", str(notes_file), *[str(p) for p in zips])
        print(f"Published https://github.com/{REPO}/releases/tag/{tag}")
    finally:
        shutil.rmtree(work, ignore_errors=True)

    if args.no_discord:
        print(f"Not posted to Discord (--no-discord). Later: py -3.11 .github/scripts/discord_release.py --tag {tag}")
        return
    if not discord_release.post_release(discord_release.fetch_release(tag, REPO), REPO):
        print(f"Post it once the webhook is set: py -3.11 .github/scripts/discord_release.py --tag {tag}")


if __name__ == "__main__":
    main()
