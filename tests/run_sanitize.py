#!/usr/bin/env python3
"""Build a temporary host binary with AddressSanitizer and UndefinedBehaviorSanitizer."""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

def main():
    with tempfile.TemporaryDirectory(prefix="ps5_sanitize_") as tmp:
        binary = os.path.join(tmp, "updater-sanitize")
        sources = ["src/" + n + ".c" for n in
                   ["main", "util", "json", "github", "disk", "state", "server"]]
        subprocess.run([os.environ.get("HOST_CC", "gcc"), "-std=gnu11", "-O1", "-g",
                        "-Wall", "-Wextra", "-Isrc", "-fsanitize=address,undefined",
                        "-fno-omit-frame-pointer", "-fno-sanitize-recover=all",
                        "-o", binary] + sources + ["-lcurl", "-lcrypto", "-lpthread"],
                       cwd=ROOT, check=True)
        env = os.environ.copy()
        env["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
        for test in ["test_v104.py", "test_v105.py", "test_v106.py", "test_v107.py"]:
            subprocess.run([sys.executable, os.path.join("tests", test), binary],
                           cwd=ROOT, env=env, check=True)
    print("[PASS] AddressSanitizer and UndefinedBehaviorSanitizer tests")
    return 0

if __name__ == "__main__":
    sys.exit(main())
