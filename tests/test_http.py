#!/usr/bin/env python3
"""Low-level HTTP, TLS configuration, and logging regression tests."""
import concurrent.futures
import http.server
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "slop-elf-updater-host"))

def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]

def connect(port):
    s = socket.create_connection(("127.0.0.1", port), timeout=40)
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    return s

def read_response(s):
    data = bytearray()
    while True:
        b = s.recv(65536)
        if not b:
            break
        data.extend(b)
    head, sep, body = bytes(data).partition(b"\r\n\r\n")
    assert sep, f"No HTTP response header: {bytes(data)!r}"
    lines = head.decode("latin1").split("\r\n")
    status = int(lines[0].split()[1])
    headers = {}
    for line in lines[1:]:
        k, v = line.split(":", 1)
        headers[k.lower()] = v.strip()
    assert headers.get("connection", "").lower() == "close", headers
    assert "content-length" in headers, headers
    assert int(headers["content-length"]) == len(body), (headers, len(body))
    assert "access-control-allow-origin" not in headers, headers
    return status, headers, body

def exchange(port, chunks):
    with connect(port) as s:
        for c in chunks:
            s.sendall(c)
            time.sleep(0.03)
        return read_response(s)

def call(port, method, path, obj=None):
    body = b"" if obj is None else json.dumps(obj).encode()
    h = (f"{method} {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n"
         f"Content-Type: application/json\r\nContent-Length: {len(body)}\r\n\r\n").encode()
    return exchange(port, [h + body])

def main():
    with tempfile.TemporaryDirectory(prefix="ps5_http_test_") as tmp:
        data = os.path.join(tmp, "data")
        payloads = os.path.join(tmp, "payloads")
        changed = os.path.join(tmp, "changed")
        trace = os.path.join(tmp, "curl.trace")
        lib = os.path.join(tmp, "trace.so")
        subprocess.run([os.environ.get("HOST_CC", "gcc"), "-shared", "-fPIC", "-o", lib,
                        os.path.join(ROOT, "tests", "trace_curl.c"), "-ldl", "-lpthread"], check=True)
        env = dict(os.environ)
        env.update({
            "LD_PRELOAD": lib,
            "UPDATER_CURL_TRACE": trace,
            # Make the host's system certificate locations unusable, as on PS5.
            "SSL_CERT_FILE": os.path.join(tmp, "missing-ca.pem"),
            "SSL_CERT_DIR": os.path.join(tmp, "missing-ca-dir"),
        })
        port = free_port()
        proc = subprocess.Popen([BIN, "--port", str(port), "--data-dir", data, "--payload-dir", payloads],
                                env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        try:
            for _ in range(100):
                try:
                    if call(port, "GET", "/api/status")[0] == 200:
                        break
                except OSError:
                    time.sleep(0.05)
            else:
                raise RuntimeError("Server did not start")

            st, _, page = call(port, "GET", "/")
            assert st == 200
            assert b"loadStatus().then(() => checkUpdates(false))" not in page
            time.sleep(0.2)
            assert not os.path.exists(trace), "Loading the page unexpectedly started an outbound request"
            print("[PASS] Initial page load does not start GitHub requests")

            # Split inside the CRLFCRLF terminator and send the JSON body separately.
            body = json.dumps({"payload_dir": changed}).encode()
            head = (f"POST /api/settings HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n"
                    f"Origin: http://127.0.0.1:{port}\r\nContent-Type: application/json\r\n"
                    f"content-length: {len(body)}\r\n\r").encode()
            st, _, resp = exchange(port, [head, b"\n", body[:5], body[5:]])
            assert st == 200, (st, resp)
            assert json.loads(resp)["payload_dir"] == changed
            assert os.path.isdir(changed)
            with open(os.path.join(data, "state.json")) as f:
                assert json.load(f)["settings"]["payload_dir"] == changed
            print("[PASS] POST /api/settings with separately sent headers and JSON body")

            # A body larger than the initial 4 KiB buffer forces buffer growth.
            large = json.dumps({"payload_dir": payloads, "padding": "x" * 12000}).encode()
            h = (f"POST /api/settings HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n"
                 f"CONTENT-LENGTH: {len(large)}\r\nExpect: 100-continue\r\n\r\n").encode()
            with connect(port) as s:
                s.sendall(h)
                interim = b""
                while b"\r\n\r\n" not in interim:
                    interim += s.recv(1024)
                assert interim == b"HTTP/1.1 100 Continue\r\n\r\n", interim
                for i in range(0, len(large), 1000):
                    s.sendall(large[i:i+1000])
                st, _, resp = read_response(s)
                assert st == 200 and json.loads(resp)["payload_dir"] == payloads, (st, resp)
            print("[PASS] Growing request buffer and Expect: 100-continue")

            for headers, expected in [
                (b"Content-Length: nope\r\n", 400),
                (b"Content-Length: -1\r\n", 400),
                (b"Content-Length: 999999999\r\n", 413),
                (b"Content-Length: 1\r\nContent-Length: 2\r\n", 400),
                (b"Transfer-Encoding: chunked\r\n", 501),
                (b"Content-Length: 2\r\nOrigin: http://evil.example\r\n", 403),
            ]:
                suffix = b"{}" if expected == 403 else b""
                st, _, _ = exchange(port, [f"POST /api/settings HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n".encode()
                                           + headers + b"\r\n" + suffix])
                assert st == expected, (headers, st, expected)

            with connect(port) as s:
                s.sendall(b"POST /api/settings HTTP/1.1\r\nHost: localhost\r\nContent-Length: 20\r\n\r\n{")
                s.shutdown(socket.SHUT_WR)
                assert read_response(s)[0] == 400
            assert call(port, "OPTIONS", "/api/settings")[0] == 204
            assert call(port, "GET", "/missing")[0] == 404
            print("[PASS] Invalid, oversized, incomplete, and cross-origin requests rejected")

            for _ in range(5):
                s = connect(port)
                s.sendall(b"GET / HTTP/1.1\r\nHost: localhost\r\n\r\n")
                s.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
                s.close()
            time.sleep(0.2)
            assert proc.poll() is None
            with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
                results = list(pool.map(lambda _: call(port, "GET", "/api/installed")[0], range(16)))
            assert results == [200] * 16, results
            print("[PASS] Server survives abrupt client disconnects and concurrent requests")

            st, _, raw = call(port, "GET", "/api/github/release?url=Swordpdf%2Fps5-fgng")
            assert st == 200, (st, raw)
            rel = json.loads(raw)
            assert rel["elves"] and not rel["from_html_fallback"], rel
            asset = next((a for a in rel["elves"] if "lsfg" not in a["name"]), rel["elves"][0])
            st, _, raw = call(port, "POST", "/api/install", {
                "repo": rel["full_name"], "asset_url": asset["download_url"],
                "asset_name": asset["name"], "tag": rel["tag_name"]})
            assert st == 200, (st, raw)
            st, _, raw = call(port, "POST", "/api/check-updates", {"force": True})
            assert st == 200 and json.loads(raw)["errors"] == 0, (st, raw)
            print("[PASS] Verified HTTPS fetch, redirected download, and update check without system CAs")

            with open(trace) as f:
                entries = [line.split() for line in f if line.strip()]
            def values(name):
                return [e for e in entries if e[1] == name]
            nosignal = values("NOSIGNAL")
            ipv4 = values("IPRESOLVE")
            ca = values("CAINFO_BLOB")
            verify = values("VERIFYPEER")
            assert len(nosignal) >= 3
            assert len(nosignal) == len(ipv4) == len(ca) == len(verify), (len(nosignal), len(ipv4), len(ca), len(verify))
            assert all(e[2] == "1" and e[3] == "0" for e in nosignal + ipv4 + verify)
            assert all(int(e[2]) > 1000 and e[3] == "0" for e in ca)
            assert all(int(e[4]) >= 2 * 1024 * 1024 for e in nosignal)
            print("[PASS] Every curl handle uses embedded CA, IPv4, NOSIGNAL, and a 2 MiB worker stack")

            st, _, log = call(port, "GET", "/api/logs")
            assert st == 200
            for line in [b"HTTP request: POST /api/settings", b"HTTP response: POST /api/settings -> 200",
                         b"HTTP response: GET /missing -> 404"]:
                assert line in log, (line, log[-2000:])
            print("[PASS] Request and response status logging")

            assert call(port, "POST", "/api/shutdown")[0] == 200
            assert proc.wait(timeout=10) == 0
            print("[PASS] Clean shutdown after regression tests")
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()

if __name__ == "__main__":
    main()
