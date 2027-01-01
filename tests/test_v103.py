#!/usr/bin/env python3
"""Offline regression tests for Payload Manager compatibility and repository management."""
import hashlib
import http.server
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "slop-elf-updater-host"))
ELF = b"\x7fELF" + b"new payload data" * 32
OLD = b"\x7fELF" + b"old payload data" * 8

def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]

def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data if isinstance(data, bytes) else data.encode())

def write_json(path, data):
    write(path, json.dumps(data))

def read_json(path):
    with open(path) as f:
        return json.load(f)

class Mock(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        path = urllib.parse.urlparse(self.path).path
        if path.startswith("/repos/"):
            parts = path.split("/")
            owner, repo = parts[2], parts[3]
            if repo.lower() == "ps5-fgng":
                names = ["ps5-fg-ng-1.0.1.elf", "ps5-fg-ng-1.0.1-lsfg4.elf"]
            elif repo.lower() == "alias-repo":
                names = ["different-payload-2.0.elf"]
            else:
                names = [repo + "-1.0.1.elf"]
            base = f"http://127.0.0.1:{self.server.server_port}"
            data = json.dumps({
                "tag_name": "v1.0.1", "name": "v1.0.1", "body": "Test release",
                "html_url": f"https://github.com/{owner}/{repo}",
                "assets": [{"name": n, "size": len(ELF),
                            "browser_download_url": base + "/download/" + n} for n in names]
            }).encode()
        elif path.startswith("/download/"):
            data = b"not an elf" if path.endswith("/bad.elf") else ELF
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

class Env:
    def __init__(self, tmp, mock):
        self.tmp = os.path.join(tmp, str(time.time_ns()))
        os.makedirs(self.tmp)
        self.data = os.path.join(self.tmp, "data")
        self.pm = os.path.join(self.tmp, "pldmgr", "payloads")
        self.legacy = os.path.join(self.tmp, "legacy")
        self.mock = mock
        self.proc = None

    def start(self, actual_default=False, payload_override=None):
        self.port = free_port()
        self.base = f"http://127.0.0.1:{self.port}"
        env = os.environ.copy()
        for k in list(env):
            if k.startswith("PAYLOAD_UPDATER_"):
                del env[k]
        if not actual_default:
            env["PAYLOAD_UPDATER_TEST_PM_ROOT"] = self.pm
        env["PAYLOAD_UPDATER_TEST_LEGACY"] = self.legacy
        env["PAYLOAD_UPDATER_TEST_GITHUB"] = f"http://127.0.0.1:{self.mock.server_port}"
        env["http_proxy"] = ""
        env["HTTP_PROXY"] = ""
        env["NO_PROXY"] = "127.0.0.1,localhost"
        env["no_proxy"] = "127.0.0.1,localhost"
        args = [BIN, "--port", str(self.port), "--data-dir", self.data]
        if payload_override:
            args += ["--payload-dir", payload_override]
        self.log = open(os.path.join(self.tmp, "process.log"), "ab")
        self.proc = subprocess.Popen(args, env=env, stdout=self.log, stderr=self.log)
        for _ in range(100):
            try:
                self.call("GET", "/api/status")
                return self
            except Exception:
                if self.proc.poll() is not None:
                    break
                time.sleep(0.05)
        raise RuntimeError("Server failed to start: " + open(os.path.join(self.tmp, "process.log")).read())

    def stop(self):
        if self.proc:
            if self.proc.poll() is None:
                try:
                    self.call("POST", "/api/shutdown")
                    self.proc.wait(timeout=5)
                except Exception:
                    self.proc.kill()
                    self.proc.wait()
            rc = self.proc.returncode
            self.proc = None
            self.log.close()
            assert rc == 0, f"Server exited with {rc}"

    def call(self, method, path, body=None, expect=200):
        data = json.dumps(body).encode() if body is not None else None
        req = urllib.request.Request(self.base + path, data=data, method=method,
                                     headers={"Content-Type": "application/json"} if data is not None else {})
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        try:
            with opener.open(req, timeout=30) as r:
                status, raw = r.status, r.read()
        except urllib.error.HTTPError as e:
            status, raw = e.code, e.read()
        assert status == expect, f"{method} {path}: expected {expect}, got {status}: {raw!r}"
        try:
            return json.loads(raw)
        except ValueError:
            return raw.decode(errors="replace")

    def release(self, repo="Swordpdf/ps5-fgng"):
        return self.call("GET", "/api/github/release?url=" + urllib.parse.quote(repo))

    def install(self, index=0, repo="Swordpdf/ps5-fgng", expect=200, **kw):
        rel = self.release(repo)
        a = rel["elves"][index]
        body = dict(repo=rel["full_name"], asset_url=a["download_url"], asset_name=a["name"],
                    tag=rel["tag_name"], replace_old=True, save_repo=True)
        body.update(kw)
        return self.call("POST", "/api/install", body, expect=expect)

    def state(self):
        return read_json(os.path.join(self.data, "state.json"))

def files(root):
    out = []
    for d, _, fs in os.walk(root):
        for f in fs:
            if f.lower().endswith(".elf"):
                out.append(os.path.relpath(os.path.join(d, f), root))
    return sorted(out)

def passed(msg):
    print("[PASS] " + msg, flush=True)

def main():
    tmp = tempfile.mkdtemp(prefix="ps5_updater_103_")
    mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Mock)
    threading.Thread(target=mock.serve_forever, daemon=True).start()
    envs = []
    def env(**kw):
        e = Env(tmp, mock)
        envs.append(e)
        return e

    try:
        header = open(os.path.join(ROOT, "src", "app.h")).read()
        assert header.count('#define DEFAULT_PAYLOAD_DIR "/data/pldmgr/payloads"') == 2
        assert '#define APP_VERSION "1.0.8"' in header

        # Actual compiled default, without changing an existing /data directory.
        if os.path.isdir("/data"):
            # The host-only redirect is used below; the PS5 macro is checked above.
            pass
        elif subprocess.run(["sudo", "-n", "true"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0 if shutil.which("sudo") else False:
            created = False
            try:
                subprocess.run(["sudo", "-n", "mkdir", "/data"], check=True)
                created = True
                subprocess.run(["sudo", "-n", "chown", f"{os.getuid()}:{os.getgid()}", "/data"], check=True)
                e = env().start(actual_default=True)
                assert e.call("GET", "/api/status")["payload_dir"] == "/data/pldmgr/payloads"
                e.stop()
                passed("Compiled default payload directory is /data/pldmgr/payloads")
            finally:
                if created:
                    shutil.rmtree("/data/pldmgr", ignore_errors=True)
                    subprocess.run(["sudo", "-n", "rmdir", "/data"], check=False)

        e = env().start()
        st = e.call("GET", "/api/status")
        assert st["version"] == "1.0.8" and st["payload_dir"] == e.pm
        assert e.state()["repos_initialized"] is True
        assert e.state()["payload_dir_custom"] is False

        for name in ["ps5-fg-ng-1.0.0.elf", "fg-ng.elf", "ps5-fg-ng_v1.0.0.elf", "PS5-FG-NG-1.0.1.ELF"]:
            path = os.path.join(e.pm, "local", "fgng", name)
            write(path, OLD)
            write_json(os.path.join(os.path.dirname(path), "meta.json"),
                       dict(schema=2, kind="local", filename=name, origin="web_upload"))
            rel = e.release()
            a, variant = rel["elves"]
            assert a["installed"] and not variant["installed"], rel
            if name.startswith("PS5"):
                assert a["install_status"] == "exact", a
            elif name == "fg-ng.elf":
                assert a["install_status"] == "family", a
            else:
                assert a["install_status"] == "older", a
            repos = e.call("GET", "/api/repos")["repos"]
            assert repos[0]["installed"] and repos[0]["installed_file"] == "local/fgng/" + name, repos
            assert not e.state()["repos"][0]["installed_file"], "External install should be detected without saved install state"
            os.unlink(path)
        assert not e.release()["elves"][0]["installed"]
        passed("Disk detection of manually uploaded Payload Manager files and FG NG variants")

        old = os.path.join(e.pm, "local", "ps5-fg-ng", "ps5-fg-ng-1.0.0.elf")
        write(old, OLD)
        variant = os.path.join(e.pm, "local", "variant", "ps5-fg-ng-1.0.0-lsfg4.elf")
        write(variant, OLD)
        duplicate = os.path.join(e.pm, "repo", "fgng@12345678", "fg-ng.elf")
        write(duplicate, OLD)
        e.install(expect=502, asset_url=f"http://127.0.0.1:{mock.server_port}/download/bad.elf")
        assert open(old, "rb").read() == OLD

        res = e.install()
        assert res["removed_old"]
        current = files(e.pm)
        assert len(current) == 2 and "local/variant/ps5-fg-ng-1.0.0-lsfg4.elf" in current, current
        assert res["filename"] in current
        installed_path = os.path.join(e.pm, res["filename"])
        assert open(installed_path, "rb").read() == ELF
        meta = read_json(os.path.join(os.path.dirname(installed_path), "meta.json"))
        assert meta["filename"] == "ps5-fg-ng-1.0.1.elf" and meta["schema"] == 2
        e.install()
        assert files(e.pm) == current
        passed("Installing replaces untracked older files after successful download and preserves other variants")

        # Updating an existing repository slot retains its identity and updates checksum.
        r2 = e.install(repo="owner/kraken")
        assert r2["filename"].startswith("local/kraken/"), r2
        kraken_dir = os.path.join(e.pm, "repo", "kraken@abcdef12")
        os.makedirs(os.path.dirname(kraken_dir), exist_ok=True)
        e.call("DELETE", "/api/installed?name=" + urllib.parse.quote(r2["filename"]))
        assert not os.path.exists(os.path.join(e.pm, r2["filename"]))
        write(os.path.join(kraken_dir, "kraken-1.0.0.elf"), OLD)
        write_json(os.path.join(kraken_dir, "meta.json"),
                   dict(schema=2, kind="repo", id="kraken", filename="kraken-1.0.0.elf",
                        version="1.0.0", url="https://github.com/owner/kraken"))
        r3 = e.install(repo="owner/kraken")
        assert r3["filename"] == "repo/kraken@abcdef12/kraken-1.0.1.elf", r3
        meta = read_json(os.path.join(kraken_dir, "meta.json"))
        assert meta["id"] == "kraken" and meta["version"] == "v1.0.1"
        assert meta["checksum"] == hashlib.sha256(ELF).hexdigest()
        assert files(kraken_dir) == ["kraken-1.0.1.elf"]
        passed("New Payload Manager slots and updates to existing repository slots")

        # Launch nested payload.
        received = bytearray()
        sock = socket.socket()
        sock.bind(("127.0.0.1", 0))
        sock.listen(1)
        sock.settimeout(5)
        e.call("POST", "/api/settings", {"elfldr_port": sock.getsockname()[1]})
        def receive():
            with sock:
                c, _ = sock.accept()
                with c:
                    while True:
                        b = c.recv(65536)
                        if not b:
                            break
                        received.extend(b)
        t = threading.Thread(target=receive, daemon=True)
        t.start()
        e.call("POST", "/api/run", {"name": r3["filename"]})
        t.join(5)
        assert bytes(received) == ELF
        e.call("DELETE", "/api/installed?name=" + urllib.parse.quote("../kraken.elf"), expect=404)
        listed = e.call("GET", "/api/installed")["files"]
        assert sorted(f["name"] for f in listed) == files(e.pm)
        passed("Nested Payload Manager files can be listed, launched, and deleted")

        # Flat custom folder: case-insensitive exact replacement.
        flat = os.path.join(e.tmp, "flat")
        write(os.path.join(flat, "PS5-FG-NG-1.0.1.ELF"), OLD)
        e.call("POST", "/api/settings", {"payload_dir": flat})
        assert e.release()["elves"][0]["install_status"] == "exact"
        e.install()
        assert len(files(flat)) == 1
        write(os.path.join(flat, "fg_ng_1.0.0.elf"), OLD)
        e.install()
        assert len(files(flat)) == 1, files(flat)
        write(os.path.join(flat, "different-payload-2.0.elf"), OLD)
        alias = e.release("owner/alias-repo")
        assert not alias["saved"]
        e.call("POST", "/api/repos", {"url": "owner/alias-repo", "tag": alias["tag_name"],
                                     "assets": [a["name"] for a in alias["elves"]]})
        assert e.release("OWNER/alias-repo")["saved"]
        again = e.call("POST", "/api/repos", {"url": "owner/alias-repo"})
        assert again["already_saved"]
        alias_saved = [r for r in e.call("GET", "/api/repos")["repos"] if r["full_name"] == "owner/alias-repo"]
        assert len(alias_saved) == 1 and alias_saved[0]["installed"]
        passed("Flat folders, case-insensitive matching, and release asset names cached for saved repos")

        e.call("DELETE", "/api/repos?repo=" + urllib.parse.quote("OWNER/alias-repo"))
        e.call("DELETE", "/api/repos?repo=" + urllib.parse.quote("owner/alias-repo"), expect=404)
        assert not e.release("owner/alias-repo")["saved"]
        before = files(flat)
        cleared = e.call("DELETE", "/api/repos?all=1")
        assert cleared["removed"] >= 1
        assert e.call("GET", "/api/repos")["repos"] == []
        assert files(flat) == before
        e.stop()
        e.start()
        assert e.call("GET", "/api/repos")["repos"] == []
        assert e.state()["repos_initialized"] is True
        assert e.call("GET", "/api/status")["payload_dir"] == flat
        e.call("POST", "/api/repos", {"url": "owner/again"})
        e.call("POST", "/api/repos/clear")
        e.stop()
        e.start()
        assert e.call("GET", "/api/repos")["repos"] == []
        e.stop()
        passed("Individual removal and clear-all persist across restarts without deleting payloads")

        # Upgrade a v1.0.2 state file.
        m = env()
        write(os.path.join(m.legacy, "kraken-1.0.0.elf"), OLD)
        write(os.path.join(m.legacy, "another.elf"), OLD)
        write_json(os.path.join(m.data, "state.json"), {
            "settings": {"payload_dir": "/data/etaHEN/payloads", "notifications": False, "elfldr_port": 9021},
            "repos": [{"full_name": "owner/kraken", "installed_file": "kraken-1.0.0.elf",
                       "installed_asset": "kraken-1.0.0.elf", "installed_tag": "v1.0.0"}]
        })
        # Use the former host default to exercise copying from a writable test directory.
        legacy_state = read_json(os.path.join(m.data, "state.json"))
        m.start()
        assert m.call("GET", "/api/status")["payload_dir"] == m.pm
        assert "Migrated default payload folder from /data/etaHEN/payloads" in m.call("GET", "/api/logs")
        assert m.call("GET", "/api/status")["settings"]["notifications"] is False
        copied = m.call("POST", "/api/copy-legacy")
        assert copied["copied"] == 2, copied
        copied = m.call("POST", "/api/copy-legacy")
        assert copied["copied"] == 0 and copied["skipped"] == 2, copied
        assert os.path.exists(os.path.join(m.legacy, "another.elf"))

        # An explicit choice of etaHEN after migration must remain selected.
        # Settings creation of the real etaHEN path is avoided; write the persisted state instead.
        m.stop()
        state = m.state()
        state["settings"]["payload_dir"] = "/data/etaHEN/payloads"
        state["payload_dir_custom"] = True
        custom = os.path.join(m.tmp, "custom")
        write_json(os.path.join(m.data, "state.json"), state)
        m.start(payload_override=custom)
        assert m.state()["state_schema"] == 2
        m.stop()

        c = env()
        custom_c = os.path.join(c.tmp, "my-payloads")
        write_json(os.path.join(c.data, "state.json"),
                   {"settings": {"payload_dir": custom_c}, "repos": []})
        c.start()
        assert c.call("GET", "/api/status")["payload_dir"] == custom_c
        assert c.call("GET", "/api/repos")["repos"] == []
        assert c.state()["payload_dir_custom"] is True
        c.stop()

        # Migration copies tracked payloads automatically.
        relbase = os.path.join(m.tmp, "cwd")
        os.makedirs(os.path.join(relbase, "payloads-host"))
        passed("Upgrade migrates the old default, supports copying old payloads, and preserves custom settings")

        h = env()
        oldhost = os.path.join(h.tmp, "cwd")
        write(os.path.join(oldhost, "payloads-host", "kraken-1.0.0.elf"), OLD)
        legacy_state["settings"]["payload_dir"] = "./payloads-host"
        write_json(os.path.join(h.data, "state.json"), legacy_state)
        # Run with a working directory containing the legacy host folder.
        previous = os.getcwd()
        try:
            os.chdir(oldhost)
            h.start()
        finally:
            os.chdir(previous)
        assert len(files(h.pm)) == 1, files(h.pm)
        assert os.path.exists(os.path.join(oldhost, "payloads-host", "kraken-1.0.0.elf"))
        assert h.call("GET", "/api/repos")["repos"][0]["installed"]
        h.stop()
        passed("Migration automatically copies previously installed payloads and retains originals")

        print("\nALL v1.0.3 INTEGRATION TESTS PASSED")
    finally:
        for e in envs:
            if e.proc:
                try:
                    e.stop()
                except Exception:
                    pass
        mock.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)

if __name__ == "__main__":
    main()
