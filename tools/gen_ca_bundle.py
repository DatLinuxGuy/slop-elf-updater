#!/usr/bin/env python3
"""Extract major public root CAs (GitHub, Fastly, AWS, Let's Encrypt, DigiCert, Sectigo, GlobalSign, Google)
from system ca-certificates.crt into a C header for libcurl CURLOPT_CAINFO_BLOB."""
import subprocess, sys, re

BUNDLE_PATH = sys.argv[1] if len(sys.argv) > 1 else "/etc/ssl/certs/ca-certificates.crt"
OUT_PATH = sys.argv[2] if len(sys.argv) > 2 else "src/ca_bundle.h"

KEYWORDS = [
    "ISRG Root X1",
    "ISRG Root X2",
    "DigiCert Global Root CA",
    "DigiCert Global Root G2",
    "DigiCert Global Root G3",
    "DigiCert High Assurance EV Root CA",
    "DigiCert Assured ID Root CA",
    "DigiCert Trusted Root G4",
    "USERTrust RSA Certification Authority",
    "USERTrust ECC Certification Authority",
    "Sectigo Public Server Authentication Root R46",
    "Sectigo Public Server Authentication Root E46",
    "GlobalSign Root CA",
    "GlobalSign Root R3",
    "GlobalSign Root R46",
    "Baltimore CyberTrust Root",
    "Amazon Root CA 1",
    "GTS Root R1",
    "GTS Root R4",
]

with open(BUNDLE_PATH, "r", encoding="utf-8") as f:
    text = f.read()

certs = re.findall(r"-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----", text, re.S)
selected = []
names = []

for pem in certs:
    p = subprocess.run(
        ["openssl", "x509", "-noout", "-subject"],
        input=pem.encode(),
        capture_output=True,
        check=True,
    )
    subj = p.stdout.decode("utf-8", "replace").strip()
    if any(k in subj for k in KEYWORDS):
        selected.append(pem)
        names.append(subj)

combined = "\n".join(selected) + "\n"
data = combined.encode("utf-8")

with open(OUT_PATH, "w", encoding="utf-8") as out:
    out.write("/* Auto-generated embedded Root CA bundle for PS5 libcurl CURLOPT_CAINFO_BLOB */\n")
    out.write("#ifndef CA_BUNDLE_H\n#define CA_BUNDLE_H\n\n")
    out.write("#include <stddef.h>\n\n")
    out.write(f"/* Contains {len(selected)} root certificates ({len(data)} bytes):\n")
    for n in names:
        out.write(f" *  - {n}\n")
    out.write(" */\n")
    out.write("static const unsigned char EMBEDDED_CA_BUNDLE[] = {\n")
    for i in range(0, len(data), 16):
        chunk = data[i:i+16]
        out.write("  " + ", ".join(f"0x{b:02x}" for b in chunk) + ",\n")
    out.write("  0x00\n};\n")
    out.write(f"static const size_t EMBEDDED_CA_BUNDLE_LEN = {len(data)};\n\n")
    out.write("#endif /* CA_BUNDLE_H */\n")

print(f"Generated {OUT_PATH}: {len(selected)} certs, {len(data)} bytes")
for n in names:
    print("  -", n)
