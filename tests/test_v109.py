#!/usr/bin/env python3
"""v2.0.0: A-Z Community sort, firmware pill, zero-quota versions, favourites, locking, What's new, export/import, release picker."""
import http.server
import json
import os
import shutil
import sys
import tempfile
import threading
import urllib.request

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v103 as t

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class Mock109(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def _record(self, method):
        self.server.hits.append({
            "method": method,
            "path": self.path,
            "accept": self.headers.get("Accept"),
        })

    def do_HEAD(self):
        self._record("HEAD")
        path = self.path.split("?", 1)[0]
        if path == "/web/Swordpdf/ps5-fgng/releases/latest":
            self.send_response(302)
            self.send_header("Location", "https://github.com/Swordpdf/ps5-fgng/releases/tag/v1.0.9-fg")
            self.end_headers()
            return
        if path == "/web/owner/betaonly/releases/latest":
            self.send_response(302)
            self.send_header("Location", "https://github.com/owner/betaonly/releases")
            self.end_headers()
            return
        self.send_response(404)
        self.end_headers()

    def do_GET(self):
        self._record("GET")
        path = self.path.split("?", 1)[0]
        base = f"http://127.0.0.1:{self.server.server_port}"
        if path == "/community.json":
            data = json.dumps({
                "name": "Test Community",
                "repos": [
                    {"repo": "z/zebra", "name": "Zebra", "author": "z", "description": "Last", "category": "Tools", "firmware": "12.00+"},
                    {"repo": "Swordpdf/ps5-fgng", "name": "FG NG", "author": "Swordpdf", "description": "Frame gen", "category": "Graphics", "firmware": "10.00-13.60"},
                    {"repo": "a/alpha", "name": "alpha", "author": "a", "description": "First", "category": "Core"},
                ],
            }).encode()
            ctype = "application/json"
        elif path == "/web/owner/betaonly/releases":
            data = b'<html><a href="/owner/betaonly/releases/tag/v0.9.0-beta1">beta</a></html>'
            ctype = "text/html"
        elif path == "/repos/owner/lockedrepo/releases/latest":
            data = json.dumps({
                "tag_name": "v2.0.0",
                "name": "Release 2.0",
                "body": "Major rewrite with faster frame pacing and bug fixes.",
                "html_url": "https://github.com/owner/lockedrepo/releases/tag/v2.0.0",
                "published_at": "2027-01-01T10:00:00Z",
                "assets": [{
                    "name": "demo-2.0.0.elf",
                    "size": len(t.ELF),
                    "browser_download_url": base + "/download/demo-2.0.0.elf",
                }],
            }).encode()
            ctype = "application/json"
        elif path == "/repos/owner/lockedrepo/releases":
            data = json.dumps([
                {"tag_name": "v2.0.0", "name": "Release 2.0", "published_at": "2027-01-01T10:00:00Z", "prerelease": False, "draft": False, "html_url": "https://github.com/owner/lockedrepo/releases/tag/v2.0.0"},
                {"tag_name": "v1.5.0-rc1", "name": "RC1", "published_at": "2026-12-20T10:00:00Z", "prerelease": True, "draft": False, "html_url": "https://github.com/owner/lockedrepo/releases/tag/v1.5.0-rc1"},
                {"tag_name": "v1.0.0", "name": "Initial", "published_at": "2026-12-01T10:00:00Z", "prerelease": False, "draft": False, "html_url": "https://github.com/owner/lockedrepo/releases/tag/v1.0.0"},
                {"tag_name": "v0.9.0", "name": "Draft", "published_at": "2026-11-01T10:00:00Z", "prerelease": False, "draft": True, "html_url": "https://github.com/owner/lockedrepo/releases/tag/v0.9.0"},
            ]).encode()
            ctype = "application/json"
        elif path == "/repos/owner/lockedrepo/releases/tags/v1.0.0":
            data = json.dumps({
                "tag_name": "v1.0.0",
                "name": "Initial",
                "body": "Old release body",
                "html_url": "https://github.com/owner/lockedrepo/releases/tag/v1.0.0",
                "published_at": "2026-12-01T10:00:00Z",
                "assets": [{
                    "name": "demo-1.0.0.elf",
                    "size": len(t.ELF),
                    "browser_download_url": base + "/download/demo-1.0.0.elf",
                }],
            }).encode()
            ctype = "application/json"
        elif path.startswith("/download/"):
            data = t.ELF
            ctype = "application/octet-stream"
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def main():
    if len(sys.argv) > 1:
        t.BIN = os.path.abspath(sys.argv[1])

    cj = json.load(open(os.path.join(ROOT, "community.json"), encoding="utf-8"))
    names = [r["name"] for r in cj["repos"]]
    assert names == sorted(names, key=lambda x: x.lower()), f"community.json not A-Z: {names}"
    t.passed("community.json is sorted alphabetically by name")

    tmp = tempfile.mkdtemp(prefix="ps5_v109_")
    mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Mock109)
    mock.hits = []
    threading.Thread(target=mock.serve_forever, daemon=True).start()
    env = t.Env(tmp, mock)
    original = t.subprocess.Popen

    def popen(args, env=None, **kw):
        e = dict(env or {})
        e["PAYLOAD_UPDATER_TEST_COMMUNITY"] = f"http://127.0.0.1:{mock.server_port}/community.json"
        return original(args, env=e, **kw)

    t.subprocess.Popen = popen
    try:
        env.start()

        comm = env.call("GET", "/api/community")
        got_names = [r["name"] for r in comm["repos"]]
        assert got_names == ["alpha", "FG NG", "Zebra"], got_names
        assert comm["repos"][1]["firmware"] == "10.00-13.60", comm["repos"][1]
        assert comm["repos"][2]["firmware"] == "12.00+", comm["repos"][2]
        t.passed("GET /api/community sorts dynamically A-Z and exposes optional firmware field")

        mock.hits.clear()
        vers = env.call("GET", "/api/community/versions?repos=Swordpdf/ps5-fgng,owner/betaonly")
        assert vers["versions"]["Swordpdf/ps5-fgng"] == "v1.0.9-fg", vers
        assert vers["versions"]["owner/betaonly"] == "v0.9.0-beta1", vers
        assert not any(h["path"].startswith("/repos/") for h in mock.hits), f"Should not hit API: {mock.hits}"
        assert any(h["method"] == "HEAD" and "/web/Swordpdf/ps5-fgng/releases/latest" in h["path"] for h in mock.hits)
        mock.hits.clear()
        vers2 = env.call("GET", "/api/community/versions?repos=Swordpdf/ps5-fgng")
        assert vers2["cached"] == 1 and vers2["resolved"] == 0 and len(mock.hits) == 0, (vers2, mock.hits)
        vers3 = env.call("GET", "/api/community/versions?repos=Swordpdf/ps5-fgng&refresh=1")
        assert vers3["resolved"] == 1 and len(mock.hits) >= 1, (vers3, mock.hits)
        t.passed("Zero-quota /api/community/versions resolves via HEAD redirect + HTML fallback and caches")

        f1 = env.call("POST", "/api/favorites", {"repo": "z/zebra", "favorite": True})
        assert f1["favorite"] is True, f1
        f2 = env.call("POST", "/api/favorites", {"repo": "Swordpdf/ps5-fgng", "favorite": True})
        assert f2["favorite"] is True, f2
        comm2 = env.call("GET", "/api/community")
        fav_map = {r["repo"]: r["favorite"] for r in comm2["repos"]}
        assert fav_map["z/zebra"] is True and fav_map["Swordpdf/ps5-fgng"] is True and fav_map["a/alpha"] is False, fav_map

        rel_old = env.call("GET", "/api/github/release?url=owner/lockedrepo&tag=v1.0.0")
        assert rel_old["tag_name"] == "v1.0.0" and rel_old["elves"][0]["name"] == "demo-1.0.0.elf", rel_old
        rels = env.call("GET", "/api/github/releases?url=owner/lockedrepo&limit=5")
        tags = [r["tag_name"] for r in rels["releases"]]
        assert tags == ["v2.0.0", "v1.5.0-rc1", "v1.0.0"], tags
        assert rels["releases"][0]["is_latest"] is True and rels["releases"][1]["prerelease"] is True, rels
        t.passed("Release picker lists up to 5 non-draft releases and fetches specific older tags")

        inst = env.call("POST", "/api/install", {
            "repo": "owner/lockedrepo",
            "asset_url": f"http://127.0.0.1:{mock.server_port}/download/demo-1.0.0.elf",
            "asset_name": "demo-1.0.0.elf",
            "tag": "v1.0.0",
            "replace_old": True,
            "save_repo": True,
        })
        assert inst["ok"], inst

        cu = env.call("POST", "/api/check-updates", {"force": True})
        locked_entry = next(r for r in cu["repos"] if r["full_name"] == "owner/lockedrepo")
        assert locked_entry["has_update"] is True, locked_entry
        assert "Major rewrite" in locked_entry["latest_notes"], locked_entry
        assert locked_entry["latest_url"].endswith("/releases/tag/v2.0.0"), locked_entry
        t.passed("Check updates stores trimmed latest_notes and latest_url for What's new preview")

        lk = env.call("POST", "/api/repos/lock", {"repo": "owner/lockedrepo", "locked": True})
        assert lk["locked"] is True, lk
        mock.hits.clear()
        ua = env.call("POST", "/api/update-all", {})
        locked_res = next(r for r in ua["results"] if r["repo"] == "owner/lockedrepo")
        assert locked_res["status"] == "skipped" and "version locked" in locked_res["reason"].lower(), locked_res
        assert not any("/repos/owner/lockedrepo/" in h["path"] for h in mock.hits), mock.hits
        t.passed("Locked repositories are skipped in Update All with 'Skipped (version locked)'")

        env.stop()
        env.start()
        repos_after = env.call("GET", "/api/repos")["repos"]
        le2 = next(r for r in repos_after if r["full_name"] == "owner/lockedrepo")
        fg2 = next(r for r in repos_after if r["full_name"] == "Swordpdf/ps5-fgng")
        assert le2["locked"] is True and "Major rewrite" in le2["latest_notes"], le2
        assert fg2["favorite"] is True, fg2
        t.passed("Favourites, lock state, and latest_notes persist across server restarts")

        with urllib.request.urlopen(env.base + "/api/repos/export", timeout=10) as resp:
            cd = resp.headers.get("Content-Disposition", "")
            assert "slop-elf-updater-repos.json" in cd, cd
            exported = json.loads(resp.read().decode())
        assert exported["format"] == "slop-elf-updater-repos" and len(exported["repos"]) >= 2, exported

        imp_merge = env.call("POST", "/api/repos/import", {
            "mode": "merge",
            "repos": [{"repo": "newowner/newrepo", "label": "New Repo", "favorite": True, "locked": True}],
            "favorites": ["extra/fav"],
        })
        assert imp_merge["imported"] == 1 and imp_merge["total"] == 3, imp_merge
        repos_m = {r["full_name"]: r for r in env.call("GET", "/api/repos")["repos"]}
        assert repos_m["newowner/newrepo"]["favorite"] is True and repos_m["newowner/newrepo"]["locked"] is True

        imp_rep = env.call("POST", "/api/repos/import", {
            "mode": "replace",
            "repos": exported["repos"],
            "favorites": exported["favorites"],
        })
        assert imp_rep["total"] == len(exported["repos"]), imp_rep
        repos_r = {r["full_name"]: r for r in env.call("GET", "/api/repos")["repos"]}
        assert "newowner/newrepo" not in repos_r and repos_r["owner/lockedrepo"]["locked"] is True
        t.passed("Export and Import (merge and replace) round-trip repos, favourites, and lock states")

        print("\nALL v2.0.0 TESTS PASSED")
    finally:
        t.subprocess.Popen = original
        try:
            env.stop()
        except Exception:
            pass
        mock.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
