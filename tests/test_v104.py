#!/usr/bin/env python3
import os
import sys
import tempfile
import threading
import shutil
import urllib.parse

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v103 as t

def q(s):
    return urllib.parse.quote(s, safe="")

def assert_untracked(r):
    for key in ["installed_file", "installed_tag", "installed_asset", "installed_at"]:
        assert not r.get(key), (key, r)
    assert not r.get("has_update"), r

def slot(root, rel, data=t.OLD):
    path = os.path.join(root, rel)
    t.write(path, data)
    t.write_json(os.path.join(os.path.dirname(path), "meta.json"),
                 {"schema": 2, "kind": rel.split("/")[0], "filename": os.path.basename(rel)})
    return path

def main():
    if len(sys.argv) > 1:
        t.BIN = os.path.abspath(sys.argv[1])
    tmp = tempfile.mkdtemp(prefix="ps5_updater_104_")
    mock = t.http.server.ThreadingHTTPServer(("127.0.0.1", 0), t.Mock)
    threading.Thread(target=mock.serve_forever, daemon=True).start()
    e = t.Env(tmp, mock)
    try:
        e.start()
        ins = e.install()
        main_file = os.path.join(e.pm, ins["filename"])
        assert os.path.isfile(main_file)
        # Re-download overwrites existing content in the same slot.
        t.write(main_file, t.OLD)
        again = e.install()
        assert again["filename"] == ins["filename"]
        assert open(main_file, "rb").read() == t.ELF
        assert t.files(e.pm) == [ins["filename"]]

        e.call("DELETE", "/api/installed?name=" + q(ins["filename"]))
        assert not os.path.exists(os.path.dirname(main_file))
        assert_untracked(e.state()["repos"][0])
        repo = e.call("GET", "/api/repos")["repos"][0]
        assert repo["full_name"] == "Swordpdf/ps5-fgng" and not repo["installed"]
        assert not e.release()["elves"][0]["installed"]
        e.stop()
        e.start()
        assert_untracked(e.state()["repos"][0])
        t.passed("Deleting a nested Payload Manager ELF removes its metadata and empty folder and resets saved state")

        # Keep a slot when another ELF remains, and point metadata at the remaining file.
        a = slot(e.pm, "repo/shared/shared-1.0.0.elf")
        b = os.path.join(os.path.dirname(a), "shared-1.0.1.elf")
        t.write(b, t.ELF)
        e.call("DELETE", "/api/installed?name=" + q("repo/shared/shared-1.0.0.elf"))
        assert os.path.exists(b)
        assert t.read_json(os.path.join(os.path.dirname(a), "meta.json"))["filename"] == "shared-1.0.1.elf"
        e.call("DELETE", "/api/installed?name=" + q("repo/shared/shared-1.0.1.elf"))
        assert not os.path.exists(os.path.dirname(a))

        # Custom alias names must remain detectable if the user uploads the file again later.
        custom = e.install(target_name="my-custom-name.elf")
        e.call("DELETE", "/api/installed?name=" + q(custom["filename"]))
        assert_untracked(e.state()["repos"][0])
        t.passed("Shared slots retain remaining payloads and custom-named installations reset after deletion")

        e.call("POST", "/api/repos", {"url": "owner/kraken"})
        slot(e.pm, "repo/kraken@12345678/kraken-1.0.0.elf")
        slot(e.pm, "local/kraken-copy/kraken.elf")
        fg = e.install()
        e.call("DELETE", "/api/repos?repo=" + q("owner/kraken"))
        assert os.path.exists(os.path.join(e.pm, "repo/kraken@12345678/kraken-1.0.0.elf"))

        e.call("POST", "/api/repos", {"url": "owner/kraken"})
        e.call("DELETE", "/api/repos?repo=" + q("owner/kraken") + "&delete_elf=bad", expect=400)
        e.call("DELETE", "/api/repos?repo=" + q("owner/missing") + "&delete_elf=1", expect=404)
        res = e.call("DELETE", "/api/repos?repo=" + q("OWNER/kraken") + "&delete_elf=1")
        assert res["deleted_elves"] == 2, res
        assert t.files(e.pm) == [fg["filename"]], t.files(e.pm)
        assert not os.path.exists(os.path.join(e.pm, "repo/kraken@12345678"))
        assert not os.path.exists(os.path.join(e.pm, "local/kraken-copy"))
        assert [r["full_name"] for r in e.state()["repos"]] == ["Swordpdf/ps5-fgng"]
        t.passed("Single repository removal keeps ELF files by default and deletes matching files with delete_elf=1")

        e.install(index=1)
        alias = e.release("owner/alias-repo")
        e.call("POST", "/api/repos", {"url": "owner/alias-repo", "assets": [x["name"] for x in alias["elves"]]})
        slot(e.pm, "local/alias/different-payload-2.0.elf")
        unrelated = slot(e.pm, "local/unrelated/unrelated.elf")
        t.write(os.path.join(e.legacy, "kraken-1.0.0.elf"), t.OLD)

        res = e.call("DELETE", "/api/repos?all=1&delete_elf=1")
        assert res["removed"] == 2 and res["deleted_elves"] == 3, res
        assert t.files(e.pm) == ["local/unrelated/unrelated.elf"], t.files(e.pm)
        assert os.path.exists(unrelated)
        assert os.path.exists(os.path.join(os.path.dirname(unrelated), "meta.json"))
        assert os.path.exists(os.path.join(e.legacy, "kraken-1.0.0.elf"))
        e.stop()
        e.start()
        assert e.call("GET", "/api/repos")["repos"] == []
        assert e.state()["repos_initialized"] is True
        t.passed("Clear-all with delete_elf=1 deletes associated ELF files, preserves unrelated files, and persists")

        flat = os.path.join(e.tmp, "flat")
        t.write(os.path.join(flat, "Kraken-1.0.0.ELF"), t.OLD)
        t.write(os.path.join(flat, "keep.elf"), t.OLD)
        e.call("POST", "/api/settings", {"payload_dir": flat})
        e.call("POST", "/api/repos", {"url": "owner/kraken"})
        res = e.call("POST", "/api/repos/clear?delete_elf=1")
        assert res["deleted_elves"] == 1
        assert t.files(flat) == ["keep.elf"]
        t.passed("Removing repository ELF files also works in a flat payload folder")
        print("\nALL v1.0.4 DELETION TESTS PASSED")
    finally:
        e.stop()
        mock.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)

if __name__ == "__main__":
    main()
