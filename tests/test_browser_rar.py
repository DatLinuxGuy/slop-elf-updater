#!/usr/bin/env python3
"""Browser test for the pre-download .rar warning."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_rar as rt

ROOT = rt.ROOT


class RecordingMock(rt.Mock):
    def do_GET(self):
        p = self.path.split("?", 1)[0]
        if p.startswith("/download/"):
            log = os.path.join(self.server.tmp, "downloads.json")
            items = json.load(open(log)) if os.path.exists(log) else []
            items.append(p[len("/download/"):])
            json.dump(items, open(log, "w"))
        return rt.Mock.do_GET(self)


def main():
    if len(sys.argv) > 1:
        rt.t.BIN = os.path.abspath(sys.argv[1])
    tmp = tempfile.mkdtemp(prefix="ps5_browser_rar_")
    mock = rt.t.http.server.ThreadingHTTPServer(("127.0.0.1", 0), RecordingMock)
    mock.tmp = tmp
    threading.Thread(target=mock.serve_forever, daemon=True).start()
    env = rt.t.Env(tmp, mock)
    try:
        env.start()
        # Older installs so Update All has queued .rar updates.
        for repo, asset in [("zefie/ps5-app-dumper", "ps5-app-dumper.rar"), ("owner/rarupdate", "rarupdate.rar")]:
            st, res = rt.install(env, mock, repo, asset, tag="v1.0.0")
            assert st == 200, (st, res)
        # Remove the dumper install so the Explore download is a fresh install.
        shutil.rmtree(os.path.join(env.pm, "local", "ps5-app-dumper"))
        json.dump([], open(os.path.join(tmp, "downloads.json"), "w"))
        return subprocess.run(["node", os.path.join(ROOT, "tests", "browser_rar.js"),
                               env.base, tmp, str(rt.t.free_port()), env.pm,
                               str(mock.server_port)], timeout=180).returncode
    finally:
        try:
            env.stop()
        except Exception:
            pass
        mock.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
