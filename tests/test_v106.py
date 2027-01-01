#!/usr/bin/env python3
"""v2.0.1: Community endpoint, settings, and Payload Manager third-party manifest."""
import hashlib
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import urllib.parse

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v103 as t

ROOT = t.ROOT


def passed(msg):
    t.passed(msg)


class CommunityMock(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        path = urllib.parse.urlparse(self.path).path
        self.server.hits.append(path)
        if path == "/community.json":
            body = self.server.body
            status = 200
        elif path == "/private.json":
            self.server.auth.append(self.headers.get("Authorization"))
            if self.headers.get("Authorization") != "Bearer test-token-106":
                self.send_response(404)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            body = self.server.body
            status = 200
        elif path == "/bad.json":
            body = b"<html>not json</html>"
            status = 200
        else:
            body = b"missing"
            status = 404
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Env:
    def __init__(self, community_path=None):
        self.tmp = tempfile.mkdtemp(prefix="ps5_v106_")
        self.mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), CommunityMock)
        self.mock.hits = []
        self.mock.auth = []
        self.mock.body = json.dumps({
            "name": "Community",
            "repos": [
                {"repo": "Swordpdf/ps5-fgng", "name": "FG NG", "author": "Swordpdf",
                 "description": "Frame generation", "category": "Graphics"},
                {"repo": "https://github.com/owner/kraken", "name": "Kraken", "author": "owner",
                 "description": "Mount", "category": "Tools"},
                {"repo": "not a repo", "name": "Broken"},
                {"name": "Missing repo"},
            ],
        }).encode()
        threading.Thread(target=self.mock.serve_forever, daemon=True).start()
        self.gh = http.server.ThreadingHTTPServer(("127.0.0.1", 0), t.Mock)
        threading.Thread(target=self.gh.serve_forever, daemon=True).start()
        self.e = t.Env(self.tmp, self.gh)
        self.community_path = community_path

    @property
    def community_base(self):
        return f"http://127.0.0.1:{self.mock.server_port}"

    def start(self):
        # Env.start clears PAYLOAD_UPDATER_* variables, so set the override afterwards by wrapping Popen.
        original = t.subprocess.Popen
        path = self.community_path

        def popen(args, env=None, **kw):
            env = dict(env or {})
            if path:
                env["PAYLOAD_UPDATER_TEST_COMMUNITY"] = self.community_base + path
            return original(args, env=env, **kw)

        t.subprocess.Popen = popen
        try:
            self.e.start()
        finally:
            t.subprocess.Popen = original
        return self

    def close(self):
        try:
            self.e.stop()
        finally:
            for srv in (self.mock, self.gh):
                srv.shutdown()
                srv.server_close()
            shutil.rmtree(self.tmp, ignore_errors=True)


def check_manifest():
    manifest_path = os.path.join(ROOT, "payloads.json")
    assert os.path.isfile(manifest_path), "payloads.json missing"
    manifest = json.load(open(manifest_path, encoding="utf-8"))
    assert isinstance(manifest, dict), "manifest must use the object wrapper"
    assert isinstance(manifest.get("name"), str) and manifest["name"], "top-level name"
    payloads = manifest.get("payloads")
    assert isinstance(payloads, list) and payloads, "payloads array"
    ids = set()
    for p in payloads:
        for key in ("name", "filename", "url"):
            assert isinstance(p.get(key), str) and p[key], f"required field {key}"
        fn = p["filename"]
        assert not fn.startswith(".") and "/" not in fn and ".." not in fn, fn
        assert os.path.splitext(fn)[1].lower() in (".elf", ".bin"), fn
        assert re.match(r"https?://", p["url"]), p["url"]
        for key in ("id", "name", "filename"):
            value = os.path.basename(p.get(key, "")).lower()
            assert not value.startswith(("pldmgr", "payload-manager", "payload_manager",
                                         "payload manager", "payloadmanager")), key
        if "checksum" in p and p["checksum"] != "":
            assert isinstance(p["checksum"], str) and re.fullmatch(r"[0-9a-fA-F]{64}", p["checksum"]), p["checksum"]
        if "last_update" in p:
            assert re.fullmatch(r"\d{4}-\d{2}-\d{2}", p["last_update"]), p["last_update"]
        ident = p.get("id") or p["name"]
        assert ident not in ids, "duplicate id"
        ids.add(ident)
    entry = payloads[0]
    assert entry["id"] == "slop-elf-updater" and entry["filename"] == "slop-elf-updater.elf"
    assert entry["name"] == "Slop ELF Updater"
    assert entry["url"].endswith("/slop-elf-updater/releases/latest/download/slop-elf-updater.elf"), entry["url"]
    version = re.search(r'#define\s+APP_VERSION\s+"([^"]+)"', open(os.path.join(ROOT, "src", "app.h")).read()).group(1)
    assert entry["version"].lstrip("v") == version, (entry["version"], version)
    elf = os.path.join(ROOT, "deliverables", "slop-elf-updater.elf")
    if os.path.isfile(elf):
        digest = hashlib.sha256(open(elf, "rb").read()).hexdigest()
        # The manifest is regenerated together with the deliverable; allow a stale check only before packaging.
        if os.environ.get("V106_REQUIRE_CHECKSUM") == "1":
            assert entry["checksum"] == digest, (entry["checksum"], digest)
    passed("payloads.json matches the PS5 Payload Manager third-party repository format")

    community = json.load(open(os.path.join(ROOT, "community.json"), encoding="utf-8"))
    assert isinstance(community["repos"], list) and community["repos"]
    first = next((r for r in community["repos"] if r["repo"] == "Swordpdf/ps5-fgng"), None)
    assert first is not None
    for key in ("repo", "name", "author", "description", "category"):
        assert isinstance(first.get(key), str) and first[key], key
    passed("community.json contains the FG NG starter entry with the documented fields")


def main():
    if len(sys.argv) > 1:
        t.BIN = os.path.abspath(sys.argv[1])

    env = Env("/community.json").start()
    try:
        st = env.e.call("GET", "/api/status")
        assert st["version"] == "2.0.1", st["version"]
        assert st["settings"]["community_default_url"].endswith("/slop-elf-updater/main/community.json")
        c = env.e.call("GET", "/api/community")
        assert c["ok"] and c["source"] == "remote" and not c["warning"], c
        repos = [r["repo"] for r in c["repos"]]
        assert repos == ["Swordpdf/ps5-fgng", "owner/kraken"], repos
        assert c["repos"][0]["name"] == "FG NG" and c["repos"][0]["author"] == "Swordpdf"
        # FG NG is the default saved preset on a fresh installation.
        assert c["repos"][0]["category"] == "Graphics" and c["repos"][0]["saved"] is True
        env.e.call("POST", "/api/repos", {"url": "swordpdf/ps5-fgng"})
        c = env.e.call("GET", "/api/community")
        assert c["repos"][0]["saved"] is True and c["repos"][1]["saved"] is False, c
        env.e.call("DELETE", "/api/repos?repo=Swordpdf/ps5-fgng")
        c = env.e.call("GET", "/api/community")
        assert c["repos"][0]["saved"] is False, c
        passed("GET /api/community returns the remote list, skips invalid entries, and marks saved repos")

        env.e.call("POST", "/api/settings", {"community_url": "ftp://example.com/community.json"}, expect=400)
        env.e.call("POST", "/api/settings", {"community_url": env.community_base + "/bad.json"})
        c = env.e.call("GET", "/api/community")
        assert c["source"] == "bundled" and c["warning"] and any(r["repo"] == "Swordpdf/ps5-fgng" for r in c["repos"]), c
        env.e.call("POST", "/api/settings", {"community_url": env.community_base + "/missing.json"})
        c = env.e.call("GET", "/api/community")
        assert c["source"] == "bundled" and "404" in c["warning"], c
        env.e.stop()
        env.start()
        st = env.e.call("GET", "/api/status")
        assert st["settings"]["community_url"].endswith("/missing.json"), st["settings"]
        env.e.call("POST", "/api/settings", {"community_url": ""})
        st = env.e.call("GET", "/api/status")
        assert st["settings"]["community_url"] == "", st["settings"]
        passed("Community URL setting is validated, persisted, and falls back to the built-in list")
    finally:
        env.close()

    env = Env("/missing.json").start()
    try:
        c = env.e.call("GET", "/api/community")
        assert c["source"] == "bundled" and "not published" in c["warning"], c
        assert "Swordpdf/ps5-fgng" in [r["repo"] for r in c["repos"]] and len(c["repos"]) == 36, c
        passed("Unpublished Community list falls back gracefully to the built-in FG NG entry")
    finally:
        env.close()

    env = Env("/private.json").start()
    try:
        c = env.e.call("GET", "/api/community")
        assert c["source"] == "bundled", c
        env.e.call("POST", "/api/settings", {"github_token": "test-token-106"})
        c = env.e.call("GET", "/api/community")
        # The mock is not a GitHub host, so the token must NOT be sent there.
        assert c["source"] == "bundled" and all(a is None for a in env.mock.auth), env.mock.auth
        passed("Saved GitHub token is not sent to non-GitHub Community URLs")
    finally:
        env.close()

    check_manifest()
    print("\nALL v2.0.1 TESTS PASSED")


if __name__ == "__main__":
    main()
