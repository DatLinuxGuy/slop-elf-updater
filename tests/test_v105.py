#!/usr/bin/env python3
import contextlib
import hashlib
import http.server
import json
import os
import shutil
import sys
import tempfile
import threading
import urllib.parse

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v103 as t

FG = "Swordpdf/ps5-fgng"
STANDARD = "ps5-fg-ng-1.0.1.elf"
LSFG = "ps5-fg-ng-1.0.1-lsfg4.elf"

class Mock(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        path = urllib.parse.urlparse(self.path).path
        base = f"http://127.0.0.1:{self.server.server_port}"
        if path.startswith("/repos/"):
            parts = path.split("/")
            name = (parts[2] + "/" + parts[3]).lower()
            info = self.server.releases.get(name)
            if not info:
                self.send_error(404)
                return
            data = json.dumps({
                "tag_name": info["tag"], "name": info["tag"], "body": "",
                "assets": [{"name": n, "size": len(t.ELF),
                            "browser_download_url": base + "/download/" + urllib.parse.quote(n)}
                           for n in info["assets"]]
            }).encode()
        elif path.startswith("/download/"):
            name = urllib.parse.unquote(path[len("/download/"):])
            self.server.downloads.append(name)
            data = b"invalid download" if name in self.server.bad else t.ELF + name.encode()
            if self.server.delay:
                import time
                time.sleep(self.server.delay)
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

class Fixture:
    def __init__(self):
        self.tmp = tempfile.mkdtemp(prefix="ps5_update_all_")
        self.mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Mock)
        self.mock.releases = {}
        self.mock.downloads = []
        self.mock.bad = set()
        self.mock.delay = 0
        self.thread = threading.Thread(target=self.mock.serve_forever, daemon=True)
        self.thread.start()
        self.e = t.Env(self.tmp, self.mock)
        self.repos = []

    def release(self, repo, assets, tag="v1.0.1", **tracked):
        self.mock.releases[repo.lower()] = {"tag": tag, "assets": list(assets)}
        self.repos.append(dict(full_name=repo, **tracked))

    def put(self, name, kind="local", slot=None, metadata=True, owner=None):
        slot = slot or os.path.splitext(name)[0]
        rel = f"{kind}/{slot}/{name}"
        path = os.path.join(self.e.pm, rel)
        t.write(path, t.OLD)
        if metadata:
            m = {"schema": 2, "kind": kind, "filename": name, "id": slot}
            if kind == "repo":
                m["url"] = "https://github.com/" + (owner or FG)
            t.write_json(os.path.join(os.path.dirname(path), "meta.json"), m)
        return rel

    def start(self, flat=False):
        self.e_dir = os.path.join(self.e.tmp, "flat") if flat else self.e.pm
        os.makedirs(self.e_dir, exist_ok=True)
        t.write_json(os.path.join(self.e.data, "state.json"), {
            "state_schema": 2, "repos_initialized": True, "payload_dir_custom": flat,
            "settings": {"payload_dir": self.e_dir, "notifications": True},
            "repos": self.repos
        })
        self.e.start()
        return self

    def update(self):
        return self.e.call("POST", "/api/update-all", {})

    def close(self):
        try:
            self.e.stop()
        finally:
            self.mock.shutdown()
            self.mock.server_close()
            shutil.rmtree(self.tmp, ignore_errors=True)

@contextlib.contextmanager
def fixture():
    f = Fixture()
    try:
        yield f
    finally:
        f.close()

def verify_installed(f, rel, version):
    path = os.path.join(f.e_dir, rel)
    assert os.path.isfile(path), (rel, t.files(f.e_dir))
    assert open(path, "rb").read() == t.ELF + os.path.basename(rel).encode()
    meta = t.read_json(os.path.join(os.path.dirname(path), "meta.json"))
    assert meta["filename"] == os.path.basename(rel), meta
    assert meta["version"] == version, meta
    if meta["kind"] == "repo":
        assert meta["checksum"] == hashlib.sha256(open(path, "rb").read()).hexdigest()

def main():
    if len(sys.argv) > 1:
        t.BIN = os.path.abspath(sys.argv[1])

    with fixture() as f:
        f.release(FG, [STANDARD, LSFG])
        f.put("ps5-fg-ng-1.0.0-lsfg4.elf", slot="fg-lsfg")
        f.start()
        r = f.update()
        assert r["updated"] == 1 and r["failed"] == 0, r
        assert f.mock.downloads == [LSFG], f.mock.downloads
        assert t.files(f.e.pm) == ["local/fg-lsfg/" + LSFG]
        verify_installed(f, "local/fg-lsfg/" + LSFG, "v1.0.1")
        state = f.e.state()["repos"][0]
        assert state["installed_asset"] == LSFG and state["installed_tag"] == "v1.0.1"
        assert "Update All: 1 payload(s) updated" in f.e.call("GET", "/api/logs")
        r = f.update()
        assert r["updated"] == 0 and r["up_to_date"] == 1, r
        assert f.mock.downloads == [LSFG]
        t.passed("Update All updates only the LSFG variant and does not redownload an up-to-date file")

    with fixture() as f:
        f.release(FG, [LSFG, STANDARD])
        f.put("ps5-fg-ng-1.0.0.elf", kind="repo", slot="fg@12345678")
        f.start()
        r = f.update()
        assert r["updated"] == 1, r
        assert f.mock.downloads == [STANDARD]
        assert t.files(f.e.pm) == ["repo/fg@12345678/" + STANDARD]
        verify_installed(f, "repo/fg@12345678/" + STANDARD, "v1.0.1")
        t.passed("Update All updates only the standard variant, independently of release asset order")

    with fixture() as f:
        f.release(FG, [STANDARD, LSFG],
                  installed_file="local/standard/ps5-fg-ng-1.0.1.elf",
                  installed_asset=STANDARD, installed_tag="v1.0.1")
        f.put(STANDARD, slot="standard")
        f.put("ps5-fg-ng-1.0.0-lsfg4.elf", kind="repo", slot="lsfg")
        f.start()
        r = f.update()
        assert r["updated"] == 1 and r["up_to_date"] == 1, r
        assert f.mock.downloads == [LSFG]

        f.mock.releases[FG.lower()] = {
            "tag": "v1.0.2",
            "assets": ["ps5-fg-ng-1.0.2-lsfg4.elf", "ps5-fg-ng-1.0.2.elf"]
        }
        f.mock.downloads.clear()
        r = f.update()
        assert r["updated"] == 2, r
        assert sorted(f.mock.downloads) == ["ps5-fg-ng-1.0.2-lsfg4.elf", "ps5-fg-ng-1.0.2.elf"]
        assert t.files(f.e.pm) == [
            "local/standard/ps5-fg-ng-1.0.2.elf",
            "repo/lsfg/ps5-fg-ng-1.0.2-lsfg4.elf"
        ], t.files(f.e.pm)
        t.passed("Update All handles both installed variants independently, including mixed versions")

    with fixture() as f:
        new = "ps5-fg-ng-1.1.0-lsfg5.elf"
        f.release(FG, ["ps5-fg-ng-1.1.0.elf", new], tag="v1.1.0")
        f.put("ps5-fg-ng-1.0.1-lsfg4.elf", slot="lsfg")
        f.start()
        r = f.update()
        assert r["updated"] == 1 and f.mock.downloads == [new], r
        verify_installed(f, "local/lsfg/" + new, "v1.1.0")
        t.passed("LSFG 4 upgrades to LSFG 5 without switching to the standard variant")

    with fixture() as f:
        f.release(FG, [LSFG, STANDARD])
        f.release("owner/single-uninstalled", ["single-uninstalled-1.0.1.elf"])
        f.start()
        r = f.update()
        assert r["skipped"] == 2 and r["updated"] == 0, r
        assert r["results"][0]["reason"] == "Skipped (multiple variants — choose manually)", r
        assert not f.mock.downloads and not t.files(f.e.pm)
        t.passed("Update All skips repositories with no installed payloads instead of choosing an asset")

    with fixture() as f:
        f.release(FG, [STANDARD])
        f.put("ps5-fg-ng-1.0.0-lsfg4.elf", slot="lsfg")
        f.start()
        r = f.update()
        assert r["skipped"] == 1 and not f.mock.downloads, r
        assert t.files(f.e.pm) == ["local/lsfg/ps5-fg-ng-1.0.0-lsfg4.elf"]

    with fixture() as f:
        f.release(FG, [LSFG])
        f.put("ps5-fg-ng-1.0.0.elf")
        f.start()
        r = f.update()
        assert r["skipped"] == 1 and not f.mock.downloads, r

    with fixture() as f:
        f.release(FG, ["ps5-fg-ng-1.0.1-lsfg5.elf", "ps5-fg-ng-1.0.1-lsfg6.elf", STANDARD])
        f.put("ps5-fg-ng-1.0.0-lsfg4.elf")
        f.start()
        r = f.update()
        assert r["skipped"] == 1 and not f.mock.downloads, r
        t.passed("Missing or ambiguous LSFG variants are skipped and never replaced by another variant")

    with fixture() as f:
        old = f.put("custom-name.elf", slot="custom", metadata=False)
        f.release(FG, [STANDARD, LSFG], installed_file=old,
                  installed_asset="ps5-fg-ng-1.0.0-lsfg4.elf", installed_tag="v1.0.0")

        f.release("owner/single", ["renamed-single-1.0.1.elf"],
                  installed_file="local/single/single-1.0.0.elf",
                  installed_asset="single-1.0.0.elf", installed_tag="v1.0.0")
        f.put("single-1.0.0.elf", slot="single")

        f.release("owner/platform", ["platform-1.0.1-ps5.elf", "platform-1.0.1-ps4.elf",
                                     "platform-1.0.1-ps5-debug.elf"])
        f.put("platform-1.0.0-ps4.elf", slot="platform")

        f.release("owner/revision", ["revision-r3-lite.elf", "revision-r3.elf"], tag="r3")
        f.put("revision-r2-lite.elf", slot="revision")
        f.start()
        r = f.update()
        assert r["updated"] == 4, r
        assert sorted(f.mock.downloads) == sorted([
            LSFG, "renamed-single-1.0.1.elf", "platform-1.0.1-ps4.elf", "revision-r3-lite.elf"
        ]), f.mock.downloads
        t.passed("Tracked custom filenames, single-asset renames, platform variants, and revision numbers are handled")

    with fixture() as f:
        f.release("owner/broken", ["broken-1.0.1.elf"])
        bad = f.put("broken-1.0.0.elf", slot="broken", owner="owner/broken")
        f.mock.bad.add("broken-1.0.1.elf")
        f.release("owner/good", ["good-1.0.1.elf"])
        f.put("good-1.0.0.elf", slot="good")
        f.release("owner/newer", ["newer-1.0.1.elf"])
        newer = f.put("newer-1.0.2.elf", slot="newer")
        f.release("owner/unknown", ["unknown-1.0.1.elf"])
        f.put("unknown.elf", slot="unknown")
        f.start()
        r = f.update()
        assert (r["updated"], r["failed"], r["up_to_date"], r["skipped"]) == (1, 1, 1, 1), r
        assert open(os.path.join(f.e.pm, bad), "rb").read() == t.OLD
        assert os.path.exists(os.path.join(f.e.pm, newer))
        t.passed("Failed downloads preserve old files while other updates continue; newer and unknown versions remain unchanged")

    with fixture() as f:
        f.release(FG, [STANDARD, LSFG])
        flat = os.path.join(f.e.tmp, "flat")
        t.write(os.path.join(flat, "ps5-fg-ng-1.0.0-lsfg4.elf"), t.OLD)
        f.start(flat=True)
        r = f.update()
        assert r["updated"] == 1, r
        assert t.files(flat) == [LSFG]
        t.passed("Update All preserves variants in flat payload folders")

    print("\nALL v1.0.5 UPDATE ALL TESTS PASSED")

if __name__ == "__main__":
    main()
