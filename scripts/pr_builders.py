"""The pull requests' builders, published (.forgejo/workflows/pr-builder.yml's publish job; docs/dev/reference/releases.md,
"Pull requests' and main's builds"): the two platforms' programs the build jobs made, with their builder-<platform>.json,
checked against the commit the run built, each program split into parts the forge's tunnel takes (at most 90 MiB a
request), and published in this repository as the pre-release builder-<commit> (named the version, never latest, never
a channel's: nightly-* and vX.Y.Z only are), which the launcher downloads and checks by SHA-256. Then the old ones
pruned: the newest of each open pull request and of each branch kept, a closed pull request's deleted 7 days after it
closed. Python's standard library only; it runs nothing of the pull request.

    python -I scripts/pr_builders.py publish <artifacts folder> --commit <40 hex> --version <v> --ref <ref> [--pr N]
    python -I scripts/pr_builders.py prune

Env: GITHUB_TOKEN (the job's: this repository's releases), GITHUB_SERVER_URL, GITHUB_REPOSITORY, GITHUB_RUN_ID.
"""
import argparse
import datetime
import hashlib
import json
import os
import re
import sys
import urllib.error
import urllib.parse
import urllib.request

PART = 90 << 20
PLATFORMS = {"linux-x64": "longshot-builder-linux-x64", "windows-x64": "longshot-builder-windows-x64.exe"}
TAG = re.compile(r"^builder-([0-9a-f]{40})$")
VERSION = re.compile(r"^(?:pr-([1-9][0-9]*)|(main|mod-api))-[0-9a-f]{8}$")
CLOSED_DAYS = 7


def fail(text):
    print("pr_builders: " + text, file=sys.stderr)
    raise SystemExit(1)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def split(path, out, size=PART):
    """path in parts of at most size bytes, out/<name>.partNN: [{"name", "size", "sha256"}] in order"""
    parts = []
    with open(path, "rb") as f:
        while True:
            data = f.read(size)
            if not data and parts:
                break
            name = "%s.part%02d" % (os.path.basename(path), len(parts))
            with open(os.path.join(out, name), "wb") as p:
                p.write(data)
            parts.append({"name": name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()})
            if len(data) < size:
                break
    return parts


def prepare(folder, out, commit, version, ref, pr=None):
    """The release's files in out from the build jobs' artifacts in folder (both platforms' program and json): each json
    the run's commit, version, ref and pull request, each program its json's size and SHA-256, then split, the json
    naming its parts. The files' names, in order"""
    files = []
    for platform, file in PLATFORMS.items():
        jpath = os.path.join(folder, "builder-%s.json" % platform)
        path = os.path.join(folder, file)
        if not (os.path.isfile(jpath) and os.path.isfile(path)) or os.path.islink(path):
            fail("the artifacts have no %s or builder-%s.json" % (file, platform))
        with open(jpath, encoding="utf-8") as f:
            meta = json.load(f)
        want = {"v": 1, "commit": commit, "version": version, "platform": platform, "file": file, "ref": ref, "pr": pr}
        wrong = [k for k, v in want.items() if meta.get(k) != v]
        if wrong or meta.get("size") != os.path.getsize(path) or meta.get("sha256") != sha256_file(path):
            fail("builder-%s.json is not this run's program (%s)" % (platform, ", ".join(wrong) or "size, sha256"))
        meta["parts"] = split(path, out)
        with open(os.path.join(out, "builder-%s.json" % platform), "w", encoding="utf-8") as f:
            json.dump(meta, f, indent=1)
            f.write("\n")
        files += ["builder-%s.json" % platform] + [p["name"] for p in meta["parts"]]
    return files


def source_of(version):
    """("pr", N) or ("branch", name) of a builder release's name, or None"""
    m = VERSION.match(version or "")
    if not m:
        return None
    return ("pr", int(m.group(1))) if m.group(1) else ("branch", m.group(2))


def stamp(text):
    try:
        return datetime.datetime.fromisoformat((text or "").replace("Z", "+00:00"))
    except ValueError:
        return None


def prune_choice(releases, pulls, now, closed_days=CLOSED_DAYS):
    """The builder releases to delete: of releases (the API's), those tagged builder-<commit> with a builder's name, all
    but the newest of each open pull request and of each branch; a closed pull request's all, once it has been closed
    closed_days (pulls: number -> the API's pull request, or None when there is none)"""
    groups = {}
    for r in releases:
        source = source_of(r.get("name"))
        if TAG.match(r.get("tag_name") or "") and source and r["name"].endswith(r["tag_name"][8:16]):
            groups.setdefault(source, []).append(r)
    out = []
    for source, rs in groups.items():
        rs.sort(key=lambda r: (stamp(r.get("created_at")) or datetime.datetime.min.replace(tzinfo=datetime.timezone.utc),
                               r.get("id", 0)), reverse=True)
        if source[0] == "pr":
            pull = pulls.get(source[1])
            closed = pull is None or pull.get("state") == "closed"
            at = stamp((pull or {}).get("closed_at"))
            if closed and (pull is None or (at and (now - at).days >= closed_days)):
                out += rs
                continue
        out += rs[1:]
    return out


class Api:
    def __init__(self, server, repo, token):
        self.base, self.repo, self.token = server.rstrip("/") + "/api/v1", repo, token

    def call(self, method, path, body=None, data=None, ctype=None, missing_ok=False):
        url = self.base + path
        headers = {"Authorization": "token " + self.token, "Accept": "application/json"}
        if body is not None:
            data, ctype = json.dumps(body).encode(), "application/json"
        if ctype:
            headers["Content-Type"] = ctype
        req = urllib.request.Request(url, data=data, method=method, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=600) as r:
                text = r.read()
        except urllib.error.HTTPError as e:
            if e.code == 404 and missing_ok:
                return None
            fail("%s %s: %d %s" % (method, path, e.code, e.read()[:300].decode("utf-8", "replace")))
        return json.loads(text) if text.strip() else None

    def releases(self):
        out, page = [], 1
        while True:
            got = self.call("GET", "/repos/%s/releases?limit=50&page=%d" % (self.repo, page)) or []
            if not got:
                return out
            out += got
            page += 1

    def delete_release(self, r):
        self.call("DELETE", "/repos/%s/releases/%d" % (self.repo, r["id"]), missing_ok=True)
        self.call("DELETE", "/repos/%s/tags/%s" % (self.repo, urllib.parse.quote(r["tag_name"])), missing_ok=True)

    def upload(self, release_id, path):
        name = os.path.basename(path)
        boundary = "pr-builders-" + hashlib.sha256(name.encode()).hexdigest()[:16]
        with open(path, "rb") as f:
            data = (("--%s\r\nContent-Disposition: form-data; name=\"attachment\"; filename=\"%s\"\r\n"
                     "Content-Type: application/octet-stream\r\n\r\n" % (boundary, name)).encode()
                    + f.read() + ("\r\n--%s--\r\n" % boundary).encode())
        self.call("POST", "/repos/%s/releases/%d/assets?name=%s" % (self.repo, release_id, urllib.parse.quote(name)),
                  data=data, ctype="multipart/form-data; boundary=" + boundary)


def publish(api, folder, files, commit, version, body):
    """builder-<commit> made again from files: a draft, its assets, then published as a pre-release"""
    tag = "builder-" + commit
    old = api.call("GET", "/repos/%s/releases/tags/%s" % (api.repo, tag), missing_ok=True)
    if old:
        api.delete_release(old)
    r = api.call("POST", "/repos/%s/releases" % api.repo, body={
        "tag_name": tag, "target_commitish": commit, "name": version, "body": body, "draft": True, "prerelease": True})
    for name in files:
        api.upload(r["id"], os.path.join(folder, name))
    api.call("PATCH", "/repos/%s/releases/%d" % (api.repo, r["id"]), body={"draft": False, "prerelease": True})
    print("pr_builders: published %s (%s)" % (tag, version), flush=True)


def env_api():
    token = os.environ.get("GITHUB_TOKEN") or ""
    if not token:
        fail("no GITHUB_TOKEN")
    return Api(os.environ.get("GITHUB_SERVER_URL") or "https://git.magicbean.dev",
               os.environ.get("GITHUB_REPOSITORY") or "MagicBeanDev/Longshot", token)


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    s = p.add_subparsers(dest="what", required=True)
    u = s.add_parser("publish")
    u.add_argument("folder")
    u.add_argument("--out", required=True, help="where the release's files are made")
    u.add_argument("--commit", required=True)
    u.add_argument("--version", required=True)
    u.add_argument("--ref", required=True)
    u.add_argument("--pr", type=int)
    s.add_parser("prune")
    a = p.parse_args(argv)
    api = env_api()
    if a.what == "publish":
        if not re.fullmatch(r"[0-9a-f]{40}", a.commit) or not VERSION.match(a.version):
            fail("--commit: 40 hex; --version: pr-<n>-, main- or mod-api-<8 hex>")
        os.makedirs(a.out)   # (a new folder: never one another user made)
        files = prepare(a.folder, a.out, a.commit, a.version, a.ref, a.pr)
        run = "%s/%s/actions/runs/%s" % ((os.environ.get("GITHUB_SERVER_URL") or "").rstrip("/"), api.repo,
                                        os.environ.get("GITHUB_RUN_NUMBER") or os.environ.get("GITHUB_RUN_ID") or "")
        body = ("Longshot's builder of %s, built by its CI (%s) for the launcher's pull request versions. Not a "
                "release: unreviewed code." % (("pull request #%d" % a.pr) if a.pr else a.ref, run))
        publish(api, a.out, files, a.commit, a.version, body)
    rels = api.releases()
    pulls = {}
    for r in rels:
        source = source_of(r.get("name"))
        if source and source[0] == "pr" and source[1] not in pulls:
            pulls[source[1]] = api.call("GET", "/repos/%s/pulls/%d" % (api.repo, source[1]), missing_ok=True)
    for r in prune_choice(rels, pulls, datetime.datetime.now(datetime.timezone.utc)):
        print("pr_builders: pruned %s (%s)" % (r["tag_name"], r.get("name")), flush=True)
        api.delete_release(r)
    return 0


if __name__ == "__main__":
    sys.exit(main())
