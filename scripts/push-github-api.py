#!/usr/bin/env python3
"""Push local commits after BASE_LOCAL onto a GitHub branch, parented on BASE_REMOTE.

Local and remote histories have different SHAs (the M0-M10 history was replayed
through the GitHub git-data API), so the base mapping is explicit:

  push-github-api.py BASE_LOCAL BASE_REMOTE [BRANCH] [LOCAL_REF]

Only blobs changed in each commit are uploaded; trees are built on top of the
remote parent tree (base_tree). Auth goes through the custom.github-api
credential surrogate: no token ever appears here or in arguments.
"""
import base64, json, os, subprocess, sys, urllib.error, urllib.request
sys.path.insert(0, "/opt/muse/skills/custom-connector-setup/bin")
from dynamic_credentials import add_surrogate_to_request, read_json_response

# Repo root = parent of scripts/ (works from any checkout location).
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OWNER, NAME = "Tushi01", "tushi-os-next"

class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *a):
        raise RuntimeError("redirect refused")

def call(method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request("https://api.github.com" + path, data=data, method=method)
    req.add_header("Accept", "application/vnd.github+json")
    req.add_header("X-GitHub-Api-Version", "2022-11-28")
    if data:
        req.add_header("Content-Type", "application/json")
    add_surrogate_to_request(req, "custom.github-api",
                             allowed_hosts=["api.github.com", "uploads.github.com"])
    try:
        with urllib.request.build_opener(NoRedirect()).open(req, timeout=120) as r:
            return r.status, read_json_response(r)
    except urllib.error.HTTPError as e:
        raw = e.read().decode("utf-8", "replace")
        try:
            parsed = json.loads(raw)
        except Exception:
            parsed = raw[:500]
        return e.code, parsed

def git(*args, binary=False):
    out = subprocess.run(["git", "-C", REPO, *args], capture_output=True, check=True).stdout
    return out if binary else out.decode()

def main():
    if len(sys.argv) < 3:
        print(__doc__.strip().splitlines()[5]); return 2
    base_local, parent = sys.argv[1], sys.argv[2]
    branch = sys.argv[3] if len(sys.argv) > 3 else "main"
    ref = sys.argv[4] if len(sys.argv) > 4 else "main"
    commits = git("rev-list", "--reverse", f"{base_local}..{ref}").split()
    print(f"{len(commits)} commit da pushare su {branch}")
    st, pcommit = call("GET", f"/repos/{OWNER}/{NAME}/git/commits/{parent}")
    if st != 200:
        print("parent remoto non trovato", st, pcommit); return 1
    parent_tree = pcommit["tree"]["sha"]
    prev = base_local
    cache = {}
    for c in commits:
        # Merge commits cannot be replayed as a linear chain: refuse
        # loudly instead of silently dropping a parent.
        parents = git("show", "-s", "--format=%P", c).split()
        if len(parents) > 1:
            print("merge commit non supportato:", c); return 1
        entries = []
        # --name-status -z: STATUS\0path\0 (rename: R100\0old\0new\0)
        toks = [t for t in git("diff", "--name-status", "-z", prev, c).split("\x00") if t]
        i = 0
        while i < len(toks):
            status = toks[i]; i += 1
            if status[0] in "RC":
                old, new = toks[i], toks[i + 1]; i += 2
                if status[0] == "R":  # rename deletes the old path; copy does not
                    entries.append({"path": old, "mode": "100644",
                                    "type": "blob", "sha": None})
                path = new
            else:
                path = toks[i]; i += 1
                if status == "D":
                    entries.append({"path": path, "mode": "100644", "type": "blob", "sha": None})
                    continue
            meta = git("ls-tree", "-z", c, "--", path).strip("\x00")
            mode, typ, sha = meta.split()[0], meta.split()[1], meta.split()[2]
            if typ != "blob":  # submodule: not replayable as a blob
                print("entry non-blob non supportata:", path, typ); return 1
            if sha not in cache:
                content = git("cat-file", "blob", sha, binary=True)
                st, b = call("POST", f"/repos/{OWNER}/{NAME}/git/blobs",
                             {"content": base64.b64encode(content).decode(), "encoding": "base64"})
                if st != 201:
                    print("blob failed", path, st, b); return 1
                cache[sha] = b["sha"]
            entries.append({"path": path, "mode": mode, "type": "blob", "sha": cache[sha]})
        st, tree = call("POST", f"/repos/{OWNER}/{NAME}/git/trees",
                        {"base_tree": parent_tree, "tree": entries})
        if st != 201:
            print("tree failed", st, tree); return 1
        an, ae, ad, cn, ce, cd, msg = git(
            "show", "-s", "--format=%an%x00%ae%x00%aI%x00%cn%x00%ce%x00%cI%x00%B", c).split("\x00", 6)
        st, newc = call("POST", f"/repos/{OWNER}/{NAME}/git/commits",
                        {"message": msg.strip(), "tree": tree["sha"], "parents": [parent],
                         "author": {"name": an, "email": ae, "date": ad},
                         "committer": {"name": cn, "email": ce, "date": cd}})
        if st != 201:
            print("commit failed", st, newc); return 1
        parent, parent_tree, prev = newc["sha"], tree["sha"], c
        print(c[:7], "->", parent[:7], msg.strip().splitlines()[0][:70])
    st, r = call("PATCH", f"/repos/{OWNER}/{NAME}/git/refs/heads/{branch}",
                 {"sha": parent, "force": False})
    if st == 422:
        st, r = call("POST", f"/repos/{OWNER}/{NAME}/git/refs",
                     {"ref": f"refs/heads/{branch}", "sha": parent})
    print("ref", branch, st)
    print("REMOTE_HEAD", parent)
    return 0 if st in (200, 201) else 1

if __name__ == "__main__":
    sys.exit(main())
