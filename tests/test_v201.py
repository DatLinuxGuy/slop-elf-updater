#!/usr/bin/env python3
"""v2.0.1: release tags must be retained when ELF filenames use build labels."""
import http.server
import json
import os
import shutil
import sys
import tempfile
import threading

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v103 as t

QSSR = "princ3-ali/VI.QSSR"
FG = "Swordpdf/ps5-fgng"


class Mock(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        base = f"http://127.0.0.1:{self.server.server_port}"
        if self.path.startswith("/download/"):
            data = t.ELF
        elif self.path.startswith("/repos/"):
            parts = self.path.split("/")
            repo = parts[2] + "/" + parts[3]
            release = next((v for k, v in self.server.releases.items() if k.lower() == repo.lower()), None)
            if not release:
                self.send_error(404)
                return
            tag, names = release
            data = json.dumps({
                "tag_name": tag, "name": tag, "body": "Test release",
                "html_url": f"https://github.com/{repo}/releases/tag/{tag}",
                "assets": [{"name": n, "size": len(t.ELF),
                            "browser_download_url": base + "/download/" + n} for n in names],
            }).encode()
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def main():
    if len(sys.argv) > 1:
        t.BIN = os.path.abspath(sys.argv[1])
    tmp = tempfile.mkdtemp(prefix="ps5_v201_")
    mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Mock)
    mock.releases = {}
    threading.Thread(target=mock.serve_forever, daemon=True).start()
    envs = []

    def release(repo, tag, *names):
        mock.releases[repo] = (tag, list(names))

    def start(flat=False):
        e = t.Env(tmp, mock)
        envs.append(e)
        if flat:
            e.flat = os.path.join(e.tmp, "flat")
            os.makedirs(e.flat)
            e.start(payload_override=e.flat)
        else:
            e.start()
        return e

    def status(e, repo=QSSR):
        return next(r for r in e.call("GET", "/api/repos")["repos"] if r["full_name"] == repo)

    def expect(e, version, update, repo=QSSR):
        r = status(e, repo)
        assert r["installed_tag"] == version and r["has_update"] is update, r
        return r

    def check(e):
        return e.call("POST", "/api/check-updates", {"force": True})

    def rewrite_state(e, repo, **changes):
        e.stop()
        path = os.path.join(e.data, "state.json")
        state = t.read_json(path)
        for r in state["repos"]:
            if r["full_name"] == repo:
                r.update(changes)
        t.write_json(path, state)
        e.start(payload_override=getattr(e, "flat", None))

    try:
        for mode in ["metadata", "nonnumeric metadata", "filename only", "flat"]:
            release(QSSR, "v28.0", "VI-QSSR-fgng-b28.elf")
            e = start(flat=mode == "flat")
            root = e.flat if mode == "flat" else e.pm
            inst = e.install(repo=QSSR)
            assert inst["ok"], inst
            r = expect(e, "v28.0", False)
            saved = next(r for r in e.state()["repos"] if r["full_name"] == QSSR)
            assert saved["installed_tag"] == "v28.0", saved

            if mode != "flat":
                mp = os.path.join(root, os.path.dirname(r["installed_file"]), "meta.json")
                meta = t.read_json(mp)
                assert meta["version"] == "v28.0", meta
                if mode == "nonnumeric metadata":
                    meta["version"] = "VI-QSSR-fgng-b28"
                    t.write_json(mp, meta)
                elif mode == "filename only":
                    os.unlink(mp)

            check(e)
            expect(e, "v28.0", False)
            preview = e.call("POST", "/api/update-all", {"preview": True})
            assert preview["would_update"] == 0, preview
            asset = e.release(QSSR)["elves"][0]
            assert asset["installed"] and asset["disk_version"] == "v28.0", asset

            release(QSSR, "v29.0", "VI-QSSR-fgng-b29.elf")
            checked = check(e)
            cr = next(r for r in checked["repos"] if r["full_name"] == QSSR)
            assert cr["installed_tag"] == "v28.0" and cr["has_update"] is True, cr
            preview = e.call("POST", "/api/update-all", {"preview": True})
            assert preview["would_update"] == 1, preview
            updated = e.call("POST", "/api/update-all", {})
            assert updated["updated"] == 1, updated
            expect(e, "v29.0", False)
            assert [os.path.basename(f) for f in t.files(root)] == ["VI-QSSR-fgng-b29.elf"], t.files(root)

            release(QSSR, "v30.0", "VI-QSSR-fgng-b30.elf")
            e.install(repo=QSSR)
            expect(e, "v30.0", False)
            assert [os.path.basename(f) for f in t.files(root)] == ["VI-QSSR-fgng-b30.elf"], t.files(root)
            e.stop()
            t.passed(f"Non-semver VI.QSSR build versions and subsequent updates ({mode})")

        # Payloads whose recorded version is the filename label, as shown in the reported case.
        release(QSSR, "v28.0", "VI-QSSR-fgng-b28.elf")
        e = start()
        inst = e.install(repo=QSSR)
        mp = os.path.join(e.pm, os.path.dirname(inst["filename"]), "meta.json")
        meta = t.read_json(mp)
        meta["version"] = "VI-QSSR-fgng-b28"
        t.write_json(mp, meta)
        rewrite_state(e, QSSR, installed_tag="VI-QSSR-fgng-b28")
        expect(e, "v28.0", False)
        release(QSSR, "v29.0", "VI-QSSR-fgng-b29.elf")
        check(e)
        expect(e, "v28.0", True)
        rewrite_state(e, QSSR, installed_tag="v28.0", installed_file="VI-QSSR-fgng-b28.elf")
        expect(e, "v28.0", True)
        e.stop()
        t.passed("Existing filename-derived and legacy saved versions resolve to the build release")

        release(QSSR, "v28.0", "VI-QSSR-fgng-b28.elf")
        e = start()
        fp = os.path.join(e.pm, "local", "vi-qssr-fgng-b28", "VI-QSSR-fgng-b28.elf")
        t.write(fp, t.ELF)
        e.call("POST", "/api/repos", {"url": QSSR, "tag": "v28.0", "assets": ["VI-QSSR-fgng-b28.elf"]})
        check(e)
        expect(e, "v28.0", False)
        release(QSSR, "v29.0", "VI-QSSR-fgng-b29.elf")
        check(e)
        expect(e, "v28.0", True)
        e.stop()
        t.passed("Manually copied VI.QSSR build files report their own build version")

        release(QSSR, "v0.2.7-fgng27", "VI.QSSR-fgng27.elf")
        e = start()
        e.install(repo=QSSR)
        other = os.path.join(e.pm, "local", "other", "VI-QSSR-fgng-b20.elf")
        t.write(other, t.OLD)
        t.write_json(os.path.join(os.path.dirname(other), "meta.json"), {
            "filename": "VI-QSSR-fgng-b20.elf", "version": "v30.0",
            "origin_detail": "https://github.com/another/project"})
        variant = os.path.join(e.pm, "local", "variant", "VI-QSSR-fgng-b28-debug.elf")
        t.write(variant, t.OLD)
        release(QSSR, "v28.0", "VI-QSSR-fgng-b28.elf")
        check(e)
        expect_repos = status(e)
        assert expect_repos["has_update"] is True, expect_repos
        e.install(repo=QSSR)
        remaining = t.files(e.pm)
        assert not any(f.endswith("/VI.QSSR-fgng27.elf") for f in remaining), remaining
        assert any(f.endswith("/VI-QSSR-fgng-b28.elf") for f in remaining), remaining
        assert os.path.exists(other) and os.path.exists(variant), remaining
        expect(e, "v28.0", False)
        e.stop()
        t.passed("Installing renamed VI.QSSR builds replaces the previous build only")

        repo = "owner/demo"
        release(repo, "v1.0.1", "demo-v1.0.1.elf")
        e = start()
        inst = e.install(repo=repo)
        old = os.path.join(e.pm, inst["filename"])
        os.unlink(os.path.join(os.path.dirname(old), "meta.json"))
        os.rename(old, os.path.join(os.path.dirname(old), "demo-v1.0.2.elf"))
        # Match the saved path to the replacement filename to exercise disk-version precedence.
        replaced = os.path.relpath(os.path.join(os.path.dirname(old), "demo-v1.0.2.elf"), e.pm)
        rewrite_state(e, repo, installed_file=replaced)
        release(repo, "v1.0.3", "demo-v1.0.3.elf")
        check(e)
        expect(e, "1.0.2", True, repo)
        release(repo, "v1.0.2", "demo-v1.0.2.elf")
        check(e)
        expect(e, "1.0.2", False, repo)

        mp = os.path.join(os.path.dirname(old), "meta.json")
        t.write_json(mp, {"filename": "demo-v1.0.2.elf", "version": "v1.0.0"})
        check(e)
        expect(e, "1.0.0", True, repo)
        e.stop()
        t.passed("Manually replaced files still use their different numeric versions")

        release(FG, "v1.0.1", "ps5-fg-ng-1.0.1.elf", "ps5-fg-ng-1.0.1-lsfg4.elf")
        e = start()
        e.install(index=1, repo=FG)
        release(FG, "v1.0.2", "ps5-fg-ng-1.0.2.elf", "ps5-fg-ng-1.0.2-lsfg4.elf")
        check(e)
        expect(e, "v1.0.1", True, FG)
        result = e.call("POST", "/api/update-all", {})
        assert result["updated"] == 1, result
        assert [os.path.basename(f) for f in t.files(e.pm)] == ["ps5-fg-ng-1.0.2-lsfg4.elf"], t.files(e.pm)
        expect(e, "v1.0.2", False, FG)
        e.install(index=0, repo=FG, replace_old=False)
        release(FG, "v1.0.3", "ps5-fg-ng-1.0.3.elf", "ps5-fg-ng-1.0.3-lsfg4.elf")
        result = e.call("POST", "/api/update-all", {})
        assert sorted(os.path.basename(f) for f in t.files(e.pm)) == [
            "ps5-fg-ng-1.0.3-lsfg4.elf", "ps5-fg-ng-1.0.3.elf"], (result, t.files(e.pm))
        e.stop()
        t.passed("FG NG standard and LSFG variants remain separate")
        print("\nALL v2.0.1 TESTS PASSED")
    finally:
        for e in envs:
            if e.proc:
                e.stop()
        mock.shutdown()
        mock.server_close()
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
