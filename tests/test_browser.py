#!/usr/bin/env python3
import os, sys, tempfile, threading, subprocess, shutil
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v103 as t

def main():
    if len(sys.argv) > 1:
        t.BIN = os.path.abspath(sys.argv[1])
    mock = t.http.server.ThreadingHTTPServer(("127.0.0.1", 0), t.Mock)
    threading.Thread(target=mock.serve_forever, daemon=True).start()
    try:
        for script in ["browser_v103.js", "browser_v104.js"]:
            tmp = tempfile.mkdtemp(prefix="ps5_browser_")
            e = t.Env(tmp, mock)
            try:
                t.write(os.path.join(e.pm, "local", "fgng", "ps5-fg-ng-1.0.0.elf"), t.OLD)
                e.start()
                rc = subprocess.run(["node", os.path.join(t.ROOT, "tests", script),
                                     e.base, tmp, str(t.free_port()), e.pm], timeout=90).returncode
                if rc:
                    return rc
            finally:
                e.stop()
                shutil.rmtree(tmp, ignore_errors=True)
        rc = subprocess.run([sys.executable, os.path.join(t.ROOT, "tests", "test_browser_v105.py"),
                             t.BIN], timeout=120).returncode
        if rc:
            return rc
        rc = subprocess.run([sys.executable, os.path.join(t.ROOT, "tests", "test_browser_v106.py"),
                             t.BIN], timeout=150).returncode
        if rc:
            return rc
        rc = subprocess.run([sys.executable, os.path.join(t.ROOT, "tests", "test_browser_v107.py"),
                             t.BIN], timeout=150).returncode
        if rc != 0:
            return rc
        rc = subprocess.run([sys.executable, os.path.join(t.ROOT, "tests", "test_browser_v109.py"),
                             t.BIN], timeout=150).returncode
        if rc != 0:
            return rc
        return subprocess.run([sys.executable, os.path.join(t.ROOT, "tests", "test_browser_rar.py"),
                               t.BIN], timeout=200).returncode
    finally:
        mock.shutdown()

if __name__ == "__main__":
    sys.exit(main())
