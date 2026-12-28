#!/usr/bin/env python3
"""Colibri OS and Colibri Lite: each public repository also holds the whole source of the other, in a folder.

    python3 tools/both.py                 bring both folders up to date
    python3 tools/both.py --try FOLDER    only put both together in FOLDER, nothing is sent

tools/publish.py does this by itself after a new version of Colibri OS; run it by hand after a new
version of Colibri Lite. The copy is what the other repository shows to everyone, never a folder of
this computer: nothing unfinished or private can get in this way. The copy inside the copy is left out.
"""
import json, pathlib, shutil, subprocess, sys, tempfile

SISTER = {"colibri-os": "colibri-lite", "colibri-lite": "colibri-os"}


def out(*cmd, cwd=None):
    return subprocess.run(cmd, cwd=cwd, check=True, capture_output=True, text=True).stdout.strip()


def put_in(folder, repo, owner):
    """The whole source of the other system into folder/<its name>. Returns its version."""
    other = SISTER[repo]
    place = pathlib.Path(folder) / other
    shutil.rmtree(place, ignore_errors=True)
    out("git", "clone", "-q", "--depth", "1", f"https://github.com/{owner}/{other}.git", str(place))
    shutil.rmtree(place / ".git")
    shutil.rmtree(place / repo, ignore_errors=True)
    readme = place / "README.md"                      # links to its own page must not lead to this one
    readme.write_text(readme.read_text().replace("](../../", f"](https://github.com/{owner}/{other}/"))
    return (place / "VERSION").read_text().strip()


def update(repo, user, send=True, folder=None):
    """The public repository `repo`: its folder with the other system as that is now."""
    from publish import as_public
    owner, other = user["login"], SISTER[repo]
    with tempfile.TemporaryDirectory() as t:
        copy = pathlib.Path(folder or t) / repo
        out("git", "clone", "-q", "--depth", "1", f"https://github.com/{owner}/{repo}.git", str(copy))
        v = put_in(copy, repo, owner)
        out("git", "add", "-A", "-f", ".", cwd=copy)
        if not out("git", "status", "--porcelain", cwd=copy):
            return print(f"{repo}: the folder {other} is up to date ({v})")
        if not send:
            return print(f"{repo}: {other} {v} would come in, see {copy}")
        as_public(copy, user)
        out("git", "commit", "-q", "-m", f"{other} {v} in its folder\n\nCo-Authored-By: Claude Opus 5.6 <noreply@anthropic.com>", cwd=copy)
        out("git", "push", "-q", "origin", "main", cwd=copy)
        print(f"{repo}: the folder {other} is {v} now")


if __name__ == "__main__":
    me = json.loads(out("gh", "api", "user"))
    dry = sys.argv[2] if sys.argv[1:2] == ["--try"] else None
    for r in SISTER:
        update(r, me, send=not dry, folder=dry)
