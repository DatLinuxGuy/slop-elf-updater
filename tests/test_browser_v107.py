#!/usr/bin/env python3
import os, subprocess, sys, threading, tempfile, shutil, http.server
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v107 as u

def main():
    if len(sys.argv) > 1:
        u.t.BIN = os.path.abspath(sys.argv[1])
    tmp = tempfile.mkdtemp(prefix="ps5_browser107_")
    mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), u.Mock)
    mock.hits = []
    mock.self_tag = "v1.0.10"
    threading.Thread(target=mock.serve_forever, daemon=True).start()
    env = u.t.Env(tmp, mock)
    original = u.t.subprocess.Popen
    def popen(args, env=None, **kw):
        env = dict(env or {})
        env["PAYLOAD_UPDATER_TEST_COMMUNITY"] = "http://127.0.0.1:%d/community.json" % mock.server_port
        return original(args, env=env, **kw)
    u.t.subprocess.Popen = popen
    try:
        env.start()
        return subprocess.run(["node", os.path.join(u.ROOT, "tests", "browser_v107.js"),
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
    sys.exit(main())
