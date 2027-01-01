#!/usr/bin/env python3
import os, subprocess, sys
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v105 as u

def main():
    if len(sys.argv) > 1:
        u.t.BIN = os.path.abspath(sys.argv[1])
    with u.fixture() as f:
        f.release(u.FG, [u.STANDARD, u.LSFG])
        f.put("ps5-fg-ng-1.0.0-lsfg4.elf", slot="lsfg")
        f.release("owner/multi", ["multi-1.0.1.elf", "multi-1.0.1-lite.elf"])
        f.release("owner/current", ["current-1.0.1.elf"])
        f.put("current-1.0.1.elf", slot="current")
        f.mock.delay = 1.0
        f.start()
        return subprocess.run(["node", os.path.join(u.t.ROOT, "tests", "browser_v105.js"),
                               f.e.base, f.tmp, str(u.t.free_port()), f.e.pm], timeout=90).returncode

if __name__ == "__main__":
    sys.exit(main())
