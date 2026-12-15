#!/usr/bin/env python3
"""Handshake tests of the WININET TLS client against Python's ssl module
(OpenSSL) on the host, before the same code runs inside the guest.

Builds test/tlsclient (the TLS sources plus a BSD-socket shim), starts
apps/webtest/webtest_server.py and connects to it once per case: every
cipher suite in TLS 1.2 and 1.3 with RSA and ECDSA certificates, each key
exchange group, HelloRetryRequest, both RSA signature paddings, trusted and
untrusted chains and host name checks.

    python3 win32/wininet/test/run_tls.py [--port 9443] [--external]
"""
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
ROOT = os.path.dirname(os.path.dirname(SRC))
SCRATCH = os.environ.get("KAT_TMP", "/tmp")
EXE = os.path.join(SCRATCH, "tlsclient")
CERTS = os.path.join(SCRATCH, "webtest_certs")
PORT = int(sys.argv[sys.argv.index("--port") + 1]) if "--port" in sys.argv else 9440


def build():
    srcs = [os.path.join(SRC, f) for f in sorted(os.listdir(SRC)) if f.startswith("c_") and f.endswith(".c")]
    srcs += [os.path.join(SRC, "inflate.c"), os.path.join(SRC, "tls.c"), os.path.join(HERE, "host.c"),
             os.path.join(HERE, "tlsclient.c")]
    r = subprocess.run(["gcc", "-O2", "-Wall", "-Wno-unused-function", "-DNO_KAT_MAIN", "-o", EXE] + srcs,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        print(r.stdout)
        sys.exit(1)


def run(port, *opts, host="127.0.0.1"):
    r = subprocess.run([EXE, host, str(port)] + list(opts), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True, timeout=60)
    return r.stdout.strip()


def main():
    build()
    srv = subprocess.Popen([sys.executable, os.path.join(ROOT, "apps", "webtest", "webtest_server.py"), CERTS, str(PORT)],
                           stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    srv.stdout.readline()
    root = os.path.join(CERTS, "root.der")
    passed = failed = 0

    def case(name, out, *wants):
        nonlocal passed, failed
        ok = out.startswith("OK") and all(w in out for w in wants)
        print("%-4s %-58s %s" % ("ok" if ok else "FAIL", name, out[:150]))
        if ok:
            passed += 1
        else:
            failed += 1

    try:
        for port, cert in ((PORT + 1, "RSA"), (PORT + 2, "ECDSA")):
            for v, vname in (("-v13", "TLS1.3"), ("-v12", "TLS1.2")):
                for s, sname in (("aes128", "AES_128_GCM"), ("aes256", "AES_256_GCM"), ("chacha", "CHACHA20_POLY1305")):
                    case("%s %s %s" % (vname, cert, sname), run(port, v, "-s", s, "-root", root, "/page.html"),
                         vname, sname, "verify=0", "alpn=http/1.1", "200 OK")
        for v, vname in (("-v13", "TLS1.3"), ("-v12", "TLS1.2")):
            for g, gname in (("x25519", "X25519"), ("p256", "P-256"), ("p384", "P-384")):
                case("%s group %s" % (vname, gname), run(PORT + 1, v, "-g", g, "-root", root), vname, " %s " % gname)
        case("TLS1.3 HelloRetryRequest to P-384", run(PORT + 3, "-v13", "-root", root), "TLS1.3", "P-384", "hrr=1")
        case("TLS1.2 server insists on P-384", run(PORT + 3, "-v12", "-root", root), "TLS1.2", "P-384")
        case("TLS1.2 RSA PKCS#1 v1.5 key exchange signature", run(PORT + 1, "-v12", "-sig", "pkcs1", "-root", root),
             "sig=0401")
        case("TLS1.2 RSA-PSS key exchange signature", run(PORT + 1, "-v12", "-sig", "pss", "-root", root), "sig=0804")
        case("TLS1.3 RSA-PSS CertificateVerify", run(PORT + 1, "-v13", "-root", root), "sig=0804")
        case("TLS1.3 ECDSA P-256 CertificateVerify", run(PORT + 2, "-v13", "-root", root), "sig=0403")
        case("TLS1.2-only server, client offers 1.3", run(PORT + 5, "-root", root), "TLS1.2", "verify=0")
        case("default: best version", run(PORT + 1, "-root", root), "TLS1.3", "verify=0")
        case("no trusted root -> verify=1 (unknown CA)", run(PORT + 1), "verify=1")
        case("SNI name in SAN verifies", run(PORT + 1, "-sni", "webtest.infinity", "-root", root), "verify=0")
        case("wrong name -> verify=2", run(PORT + 1, "-sni", "wrong.example", "-root", root), "verify=2")
        case("self-signed untrusted -> verify=3", run(PORT + 4, "-root", root), "verify=3")
        case("1 MB body over TLS", run(PORT + 1, "-root", root, "/big?n=1000000"), "bytes=10001")
        if "--external" in sys.argv:
            print("external:", run(443, host="example.com"))
    finally:
        srv.kill()
    print("TLS host tests: %d passed, %d failed" % (passed, failed))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
