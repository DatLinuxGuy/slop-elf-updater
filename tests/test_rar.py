#!/usr/bin/env python3
"""RAR release asset tests: discovery, extraction, cleanup, and notifications."""
import hashlib
import http.server
import json
import os
import shutil
import sys
import tempfile
import threading
import urllib.error
import urllib.request

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v103 as t

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIX = os.path.join(ROOT, "tests", "fixtures", "rar")

# repo name -> (release assets, tag)
RELEASES = {
    "zefie/ps5-app-dumper": (["ps5-app-dumper.rar", "ps5-dump-forge-2c2afd9-source.tar.gz"], "v2.10.6"),
    "owner/rarwith": (["with_elf.rar"], "v1.0.0"),
    "owner/rarnone": (["no_elf.rar"], "v1.0.0"),
    "owner/rar4": (["rar4_elf.rar"], "v1.0.0"),
    "owner/rarnested": (["nested.rar"], "v1.0.0"),
    "owner/rarsymlink": (["symlink.rar"], "v1.0.0"),
    "owner/rartrav": (["traversal.rar"], "v1.0.0"),
    "owner/rarpw": (["pw.rar"], "v1.0.0"),
    "owner/rartrunc": (["truncated.rar"], "v1.0.0"),
    "owner/rarfake": (["fake_elf.rar"], "v1.0.0"),
    "owner/both": (["both-1.0.0.elf", "both.rar"], "v1.0.0"),
    "owner/rarupdate": (["rarupdate.rar"], "v2.0.0"),
}


class Mock(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        base = f"http://127.0.0.1:{self.server.server_port}"
        if path.startswith("/repos/") and path.endswith("/releases/latest"):
            full = path[len("/repos/"):-len("/releases/latest")]
            if full not in RELEASES:
                self.send_error(404)
                return
            names, tag = RELEASES[full]
            data = json.dumps({
                "tag_name": tag, "name": tag, "body": "notes",
                "html_url": "https://github.com/" + full,
                "assets": [{"name": n, "size": 1, "browser_download_url": base + "/download/" + n} for n in names],
            }).encode()
        elif path.startswith("/download/"):
            name = path[len("/download/"):]
            fp = os.path.join(FIX, name)
            if name.endswith(".elf") and not os.path.exists(fp):
                data = t.ELF
            elif os.path.exists(fp):
                data = open(fp, "rb").read()
            else:
                self.send_error(404)
                return
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def call_raw(env, method, path, body=None):
    req = urllib.request.Request(env.base + path, method=method,
                                 data=json.dumps(body).encode() if body is not None else None,
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status, json.loads(r.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())


def walk(root):
    out = []
    for dp, dns, fns in os.walk(root):
        for n in dns + fns:
            out.append(os.path.relpath(os.path.join(dp, n), root))
    return sorted(out)


def sha(p):
    return hashlib.sha256(open(p, "rb").read()).hexdigest()


def install(env, mock, repo, asset, **kw):
    body = {"repo": repo, "asset_url": f"http://127.0.0.1:{mock.server_port}/download/{asset}",
            "asset_name": asset, "tag": RELEASES[repo][1], "replace_old": True, "save_repo": True}
    body.update(kw)
    return call_raw(env, "POST", "/api/install", body)


def log_text(env):
    p = os.path.join(env.data, "log.txt")
    if not os.path.exists(p):
        for dp, _, fns in os.walk(env.data):
            for f in fns:
                if f.endswith(".log"):
                    p = os.path.join(dp, f)
    return open(p, errors="replace").read() if os.path.exists(p) else ""


def assert_tmp_clean(env):
    root = os.path.join(env.data, "rar-tmp")
    assert not os.path.exists(root) or walk(root) == [], walk(root) if os.path.exists(root) else None
    leftovers = [p for p in walk(env.pm) if p.endswith(".rar") or ".rar" in os.path.basename(p)]
    assert not leftovers, leftovers


def main():
    if len(sys.argv) > 1:
        t.BIN = os.path.abspath(sys.argv[1])
    tmp = tempfile.mkdtemp(prefix="ps5_rar_")
    mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Mock)
    threading.Thread(target=mock.serve_forever, daemon=True).start()
    env = t.Env(tmp, mock)
    try:
        env.start()

        # Discovery
        rel = env.call("GET", "/api/github/release?url=zefie/ps5-app-dumper")
        assert [a["name"] for a in rel["elves"]] == ["ps5-app-dumper.rar"], rel
        assert rel["elves"][0]["is_rar"] is True, rel
        assert rel["tag_name"] == "v2.10.6"
        rel = env.call("GET", "/api/github/release?url=owner/both")
        assert [a["name"] for a in rel["elves"]] == ["both-1.0.0.elf"], rel
        assert rel["elves"][0]["is_rar"] is False, rel
        t.passed("RAR-only releases expose the .rar asset (is_rar=true); releases with an .elf prefer the .elf")

        # Real zefie archive
        st, res = install(env, mock, "zefie/ps5-app-dumper", "ps5-app-dumper.rar")
        assert st == 200, (st, res)
        dest = os.path.join(env.pm, res["filename"])
        assert res["filename"] == "local/ps5-app-dumper/ps5-app-dumper.elf", res
        real = os.path.join(tmp, "ref.elf")
        assert sha(dest) == "c3c76ea7857d9995f4fa9c4f6eb6f2e7245cf6ec208a492e1d6320843d079c83", "extracted ELF differs"
        meta = json.load(open(os.path.join(os.path.dirname(dest), "meta.json")))
        assert "v2.10.6" in json.dumps(meta), meta
        assert_tmp_clean(env)
        assert sorted(os.listdir(os.path.dirname(dest))) == ["meta.json", "ps5-app-dumper.elf"]
        t.passed("Real zefie/ps5-app-dumper v2.10.6 RAR5 archive extracts to local/ps5-app-dumper/ps5-app-dumper.elf (sha256 matches unrar), .rar and temp dir deleted")

        # RAR5 with elf + readme
        st, res = install(env, mock, "owner/rarwith", "with_elf.rar")
        assert st == 200 and res["filename"] == "local/with-elf/with_elf.elf", (st, res)
        assert sha(os.path.join(env.pm, res["filename"])) == sha(os.path.join(FIX, "demo.elf"))
        assert not any(p.endswith("readme.txt") for p in walk(env.pm)), walk(env.pm)
        assert_tmp_clean(env)
        t.passed("RAR5 archive with an ELF installs the ELF and discards non-ELF files")

        for repo, asset in [("owner/rar4", "rar4_elf.rar"), ("owner/rarnested", "nested.rar")]:
            st, res = install(env, mock, repo, asset)
            assert st == 200, (st, res)
            assert sha(os.path.join(env.pm, res["filename"])) == sha(os.path.join(FIX, "demo.elf")), res
            assert_tmp_clean(env)
        t.passed("RAR4 archives and ELFs nested in subfolders extract correctly")

        # custom target name
        st, res = install(env, mock, "owner/rarwith", "with_elf.rar", target_name="custom-dumper")
        assert st == 200 and res["filename"].endswith("/custom-dumper.elf"), (st, res)
        t.passed("Custom target filename works for .rar assets")

        # No ELF cases
        for repo, asset in [("owner/rarnone", "no_elf.rar"), ("owner/rarsymlink", "symlink.rar"),
                            ("owner/rarfake", "fake_elf.rar")]:
            before = walk(env.pm)
            st, res = install(env, mock, repo, asset)
            assert st == 502, (st, res)
            assert "No .elf file was found" in res.get("error", "") and "deleted" in res.get("error", ""), res
            after = walk(env.pm)
            new = [p for p in after if p not in before]
            assert not new, new
            assert_tmp_clean(env)
        logs = log_text(env)
        assert "NOTIFY" in logs and "no .elf found in no_elf.rar" in logs, logs[-2000:]
        assert "no .elf found in symlink.rar" in logs and "no .elf found in fake_elf.rar" in logs
        t.passed("RAR without a valid ELF returns an error, sends a notification, and deletes the RAR and all extracted files")

        # Corrupt / unsafe / encrypted
        for repo, asset in [("owner/rartrav", "traversal.rar"), ("owner/rarpw", "pw.rar"),
                            ("owner/rartrunc", "truncated.rar")]:
            before = walk(env.pm)
            st, res = install(env, mock, repo, asset)
            assert st == 502, (st, res)
            assert "deleted" in res.get("error", ""), res
            assert [p for p in walk(env.pm) if p not in before] == []
            assert_tmp_clean(env)
        assert not os.path.exists(os.path.join(env.tmp, "trav_escape.elf"))
        assert not os.path.exists("/tmp/trav_escape.elf")
        t.passed("Path traversal, password-protected, and truncated RAR archives are rejected and cleaned up")

        # Update All: install older versions, then preview and update
        st, res = install(env, mock, "zefie/ps5-app-dumper", "ps5-app-dumper.rar", tag="v2.10.3")
        assert st == 200, (st, res)
        st, res = install(env, mock, "owner/rarupdate", "rarupdate.rar", tag="v1.0.0")
        assert st == 200 and res["filename"] == "local/rarupdate/rarupdate.elf", (st, res)
        before = walk(env.pm)
        st, prev = call_raw(env, "POST", "/api/update-all", {"preview": True})
        assert st == 200 and prev["preview"] is True, prev
        rar_repos = sorted(x["repo"] for x in prev["rar_assets"])
        assert prev["rar_count"] == 2 and rar_repos == ["owner/rarupdate", "zefie/ps5-app-dumper"], prev
        assert walk(env.pm) == before, "preview must not change files"
        t.passed("Update All preview reports queued .rar updates without downloading or changing files")

        st, res = call_raw(env, "POST", "/api/update-all", {})
        assert st == 200 and res["updated"] == 2 and res["failed"] == 0, res
        upd = os.path.join(env.pm, "local/rarupdate/rarupdate.elf")
        assert open(upd, "rb").read(4) == b"\x7fELF"
        repos = env.call("GET", "/api/repos")
        rlist = repos["repos"] if isinstance(repos, dict) else repos
        tags = {r["full_name"]: r["installed_tag"] for r in rlist}
        assert tags.get("zefie/ps5-app-dumper") == "v2.10.6" and tags.get("owner/rarupdate") == "v2.0.0", tags
        files = {r["full_name"]: r.get("installed_file") for r in rlist}
        assert files["zefie/ps5-app-dumper"] == "local/ps5-app-dumper/ps5-app-dumper.elf", files
        assert_tmp_clean(env)
        st, prev = call_raw(env, "POST", "/api/update-all", {"preview": True})
        assert prev["rar_count"] == 0, prev
        t.passed("Update All updates payloads installed from .rar assets in place and keeps .elf filenames")
    finally:
        try:
            env.stop()
        except Exception:
            pass
        mock.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
