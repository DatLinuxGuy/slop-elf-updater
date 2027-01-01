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
                   ["main", "util", "json", "github", "disk", "state", "server",
                    "rar_extract", "rar_install"]]
        sanitize = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer", "-fno-sanitize-recover=all"]
        unrar_dir = os.path.join(ROOT, "third_party", "unrar")
        names = ("rar strlist strfn pathfn smallfn global file filefn filcreat archive arcread unicode "
                 "system crypt crc rawread encname resource match timefn rdwrfn consio options errhnd rarvm "
                 "secpassword rijndael getbits sha1 sha256 blake2s hash extinfo extract volume list find unpack "
                 "headers threadpool rs16 cmddata ui largepage filestr scantree dll qopen").split()
        objs = []
        for name in names:
            obj = os.path.join(tmp, name + ".o")
            # UnRAR is third-party code; build it with ASan but without UBSan noise.
            subprocess.run([os.environ.get("HOST_CXX", "g++"), "-O1", "-g", "-std=c++11", "-w",
                            "-D_FILE_OFFSET_BITS=64", "-D_LARGEFILE_SOURCE", "-DRARDLL",
                            "-fsanitize=address", "-fno-omit-frame-pointer",
                            "-c", os.path.join(unrar_dir, name + ".cpp"), "-o", obj], check=True)
            objs.append(obj)
        cobjs = []
        for srcf in sources:
            obj = os.path.join(tmp, os.path.basename(srcf)[:-2] + ".o")
            subprocess.run([os.environ.get("HOST_CC", "gcc"), "-std=gnu11", "-O1", "-g",
                            "-Wall", "-Wextra", "-Isrc"] + sanitize +
                           ["-c", srcf, "-o", obj], cwd=ROOT, check=True)
            cobjs.append(obj)
        subprocess.run([os.environ.get("HOST_CXX", "g++"), "-o", binary] + cobjs + objs +
                       ["-fsanitize=address,undefined", "-lcurl", "-lcrypto", "-lpthread"],
                       cwd=ROOT, check=True)
        env = os.environ.copy()
        env["ASAN_OPTIONS"] = "detect_leaks=1:halt_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
        for test in ["test_v104.py", "test_v105.py", "test_v106.py", "test_v107.py", "test_v201.py", "test_rar.py"]:
            subprocess.run([sys.executable, os.path.join("tests", test), binary],
                           cwd=ROOT, env=env, check=True)
    print("[PASS] AddressSanitizer and UndefinedBehaviorSanitizer tests")
    return 0

if __name__ == "__main__":
    sys.exit(main())
