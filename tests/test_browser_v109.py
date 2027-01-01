#!/usr/bin/env python3
import os, subprocess, sys, threading, tempfile, shutil, http.server
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v109 as u

def main():
    if len(sys.argv) > 1:
        u.t.BIN = os.path.abspath(sys.argv[1])
    tmp = tempfile.mkdtemp(prefix="ps5_browser109_")
    mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), u.Mock109)
    mock.hits = []
    threading.Thread(target=mock.serve_forever, daemon=True).start()
    env = u.t.Env(tmp, mock)
    original = u.t.subprocess.Popen
    def popen(args, env=None, **kw):
        e = dict(env or {})
        e["PAYLOAD_UPDATER_TEST_COMMUNITY"] = f"http://127.0.0.1:{mock.server_port}/community.json"
        return original(args, env=e, **kw)
    u.t.subprocess.Popen = popen
    try:
        env.start()
        env.call("POST", "/api/install", {
            "repo": "owner/lockedrepo",
            "asset_url": f"http://127.0.0.1:{mock.server_port}/download/demo-1.0.0.elf",
            "asset_name": "demo-1.0.0.elf",
            "tag": "v1.0.0",
            "replace_old": True,
            "save_repo": True,
        })
        env.call("POST", "/api/check-updates", {"force": True})
        env.call("POST", "/api/repos/lock", {"repo": "owner/lockedrepo", "locked": True})
        return subprocess.run(["node", os.path.join(u.ROOT, "tests", "browser_v109.js"),
                               env.base, tmp, str(u.t.free_port())], timeout=120).returncode
    finally:
        u.t.subprocess.Popen = original
        try:
            env.stop()
        except Exception:
            pass
        mock.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)

if __name__ == "__main__":
    raise SystemExit(main())
