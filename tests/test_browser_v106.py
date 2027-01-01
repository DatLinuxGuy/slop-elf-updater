#!/usr/bin/env python3
import os, subprocess, sys
sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import test_v106 as u

def main():
    if len(sys.argv) > 1:
        u.t.BIN = os.path.abspath(sys.argv[1])
    env = u.Env("/community.json").start()
    try:
        return subprocess.run(["node", os.path.join(u.ROOT, "tests", "browser_v106.js"),
                               env.e.base, env.tmp, str(u.t.free_port()), env.e.pm], timeout=120).returncode
    finally:
        env.close()

if __name__ == "__main__":
    sys.exit(main())
