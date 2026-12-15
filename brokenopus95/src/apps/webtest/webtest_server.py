#!/usr/bin/env python3
"""Host-side web server for the TLS/WININET/browser tests.

    webtest_server.py DIR BASEPORT        (serves until killed)
    webtest_server.py DIR --certs-only    (just make the certificates)

On first use it makes test certificates in DIR with the openssl command
(nothing is downloaded; these are test artefacts):
    root.der / root.pem      "Infinity Test Root" (RSA-2048, self-signed CA)
    inter.pem                "Infinity Test EC CA" (P-384), signed by the root with RSA-PSS
    rsa.pem / rsa.key        leaf for 10.0.2.2, 127.0.0.1, localhost (RSA-2048), signed by the root
    ec.pem / ec.key          leaf (P-256) signed by the EC intermediate (chain sent)
    self.pem / self.key      a self-signed RSA leaf nobody trusts

Ports (the guest sees the host as 10.0.2.2):
    BASE+0  plain HTTP
    BASE+1  HTTPS, RSA leaf, TLS 1.2 and 1.3, every group
    BASE+2  HTTPS, EC leaf + intermediate, TLS 1.2 and 1.3
    BASE+3  HTTPS, RSA leaf, only P-384 key exchange (forces a HelloRetryRequest in 1.3)
    BASE+4  HTTPS, self-signed untrusted leaf
    BASE+5  HTTPS, RSA leaf, TLS 1.2 only, server cipher preference off

Every port serves the same pages:
    /  /page.html   the browser test page       /img/logo.png  /img/dots.gif
    /chunked        chunked body                /gzip  /deflate  compressed bodies
    /big?n=N        N bytes of text             /redirect?to=URL  302
    /setcookie      Set-Cookie: session=...     /showcookie   echoes the Cookie header
    /echo           method, path and headers    /slow         answers after 3 s
    /status/NNN     that status
"""
import gzip
import http.server
import os
import socketserver
import ssl
import struct
import subprocess
import sys
import threading
import time
import zlib


def sh(*a, cwd):
    subprocess.run(list(a), cwd=cwd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def make_certs(d):
    os.makedirs(d, exist_ok=True)
    if os.path.exists(os.path.join(d, "done")):
        return
    ext = os.path.join(d, "ext.cnf")
    with open(ext, "w") as f:
        f.write("[ca]\nbasicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\n"
                "[leaf]\nbasicConstraints=critical,CA:FALSE\n"
                "subjectAltName=IP:10.0.2.2,IP:127.0.0.1,DNS:localhost,DNS:webtest.infinity\n")
    sh("openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048", "-out", "root.key", cwd=d)
    sh("openssl", "req", "-x509", "-new", "-key", "root.key", "-subj", "/CN=Infinity Test Root/O=Infinity 95 tests",
       "-days", "3650", "-sha256", "-addext", "basicConstraints=critical,CA:TRUE",
       "-addext", "keyUsage=critical,keyCertSign,cRLSign", "-out", "root.pem", cwd=d)
    sh("openssl", "x509", "-in", "root.pem", "-outform", "DER", "-out", "root.der", cwd=d)
    # EC intermediate, signed by the RSA root with PSS
    sh("openssl", "genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-384", "-out", "inter.key", cwd=d)
    sh("openssl", "req", "-new", "-key", "inter.key", "-subj", "/CN=Infinity Test EC CA/O=Infinity 95 tests",
       "-out", "inter.csr", cwd=d)
    sh("openssl", "x509", "-req", "-in", "inter.csr", "-CA", "root.pem", "-CAkey", "root.key", "-set_serial", "2",
       "-days", "3000", "-sha256", "-sigopt", "rsa_padding_mode:pss", "-sigopt", "rsa_pss_saltlen:digest",
       "-extfile", "ext.cnf", "-extensions", "ca", "-out", "inter.pem", cwd=d)
    # RSA leaf signed by the root (PKCS#1 v1.5)
    sh("openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048", "-out", "rsa.key", cwd=d)
    sh("openssl", "req", "-new", "-key", "rsa.key", "-subj", "/CN=10.0.2.2/O=Infinity 95 tests", "-out", "rsa.csr", cwd=d)
    sh("openssl", "x509", "-req", "-in", "rsa.csr", "-CA", "root.pem", "-CAkey", "root.key", "-set_serial", "3",
       "-days", "800", "-sha256", "-extfile", "ext.cnf", "-extensions", "leaf", "-out", "rsa.pem", cwd=d)
    # EC leaf signed by the EC intermediate (ECDSA-SHA384), served with the intermediate
    sh("openssl", "genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:P-256", "-out", "ec.key", cwd=d)
    sh("openssl", "req", "-new", "-key", "ec.key", "-subj", "/CN=10.0.2.2/O=Infinity 95 tests", "-out", "ec.csr", cwd=d)
    sh("openssl", "x509", "-req", "-in", "ec.csr", "-CA", "inter.pem", "-CAkey", "inter.key", "-set_serial", "4",
       "-days", "800", "-sha384", "-extfile", "ext.cnf", "-extensions", "leaf", "-out", "ec_leaf.pem", cwd=d)
    with open(os.path.join(d, "ec.pem"), "w") as f:
        f.write(open(os.path.join(d, "ec_leaf.pem")).read() + open(os.path.join(d, "inter.pem")).read())
    # self-signed, untrusted
    sh("openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "self.key", "-subj",
       "/CN=untrusted.example/O=Nobody", "-days", "30", "-sha256", "-out", "self.pem", cwd=d)
    open(os.path.join(d, "done"), "w").write("ok\n")


# ------------------------------------------------------------------ test images, made here
def png(w, h, pixel):
    raw = b"".join(b"\0" + b"".join(bytes(pixel(x, y)) for x in range(w)) for y in range(h))
    def chunk(t, data):
        return struct.pack(">I", len(data)) + t + data + struct.pack(">I", zlib.crc32(t + data) & 0xffffffff)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def gif(w, h, index, palette):
    """a GIF87a with an uncompressed-style LZW stream (a clear code every 250 pixels)"""
    bits = 8
    clear, end = 256, 257
    codes = []
    px = [index(x, y) for y in range(h) for x in range(w)]
    for i, p in enumerate(px):
        if i % 250 == 0:
            codes.append(clear)
        codes.append(p)
    codes.append(end)
    # every code 9 bits wide: after a clear the table grows by one per code, and 250 codes stay below 512
    out, acc, n = bytearray(), 0, 0
    for c in codes:
        acc |= c << n
        n += 9
        while n >= 8:
            out.append(acc & 0xff)
            acc >>= 8
            n -= 8
    if n:
        out.append(acc & 0xff)
    blocks = b"".join(bytes([len(out[i:i + 255])]) + bytes(out[i:i + 255]) for i in range(0, len(out), 255))
    pal = b"".join(bytes(c) for c in palette) + b"\0" * (768 - 3 * len(palette))
    return (b"GIF87a" + struct.pack("<HHBBB", w, h, 0xF7, 0, 0) + pal +
            b"," + struct.pack("<HHHHB", 0, 0, w, h, 0) + bytes([bits]) + blocks + b"\0;")


def logo_png():
    def px(x, y):
        # a blue-to-teal gradient with an orange ring
        cx, cy = x - 48, y - 24
        r2 = cx * cx / 2.2 + cy * cy
        if 260 < r2 < 420:
            return (255, 140, 0)
        return (0, 60 + y * 3, 120 + x)
    return png(96, 48, px)


def dots_gif():
    pal = [(255, 255, 255), (200, 0, 0), (0, 128, 0), (0, 0, 200)]
    return gif(64, 32, lambda x, y: 1 + ((x // 8 + y // 8) % 3) if (x % 8 < 6 and y % 8 < 6) else 0, pal)


PAGE = """<!DOCTYPE html>
<html><head><meta charset="utf-8"><title>Infinity Web test page</title>
<style>body { font-family: sans-serif } .hidden { display: none }</style>
<script>document.write("SCRIPT TEXT MUST NOT SHOW");</script>
</head>
<body bgcolor="#FFFFF0" text="#202020" link="#0000CC">
<h1>Infinity Web test page</h1>
<p>This paragraph is long enough that it has to wrap across several lines in the browser window, so the layout
engine's word wrapping with the proportional font can be checked by eye. It continues with a
<a href="/page2.html">link to page two</a>, some <b>bold</b>, <i>italic</i>, <u>underlined</u> and
<code>fixed width</code> words, and entities: caf&eacute; &amp; cr&egrave;me br&ucirc;l&eacute;e &mdash; &copy; 2026 &lt;ok&gt; &#8364;5 &hellip;</p>
<p>UTF-8 text: naïve résumé, “quotes”, ½ and the infinity sign ∞.</p>
<h2>Images</h2>
<p><img src="/img/logo.png" width="96" height="48" alt="PNG logo"> <img src="/img/dots.gif" alt="GIF dots"> <img src="/img/missing.png" alt="missing image"></p>
<h2>Lists and a table</h2>
<ul><li>First item<li>Second item with a <a href="https://10.0.2.2:{https}/page.html">secure link</a></li><li>Third</ul>
<ol><li>One</li><li>Two</li><li>Three</li></ol>
<table border="1" cellpadding="3"><tr><th>Name</th><th>Value</th><th>Notes</th></tr>
<tr><td>alpha</td><td align="right">1</td><td>the first row</td></tr>
<tr bgcolor="#E0E0FF"><td>beta</td><td align="right">22</td><td>a second, longer row of text</td></tr></table>
<blockquote>A quoted block, indented from both sides.</blockquote>
<pre>preformatted   text
    keeps   its spaces</pre>
<div class="hidden">HIDDEN TEXT MUST NOT SHOW</div>
<center><font color="red" size="+1">Centred red text</font></center>
<hr>
<p>End of the test page.</p>
</body></html>
"""

PAGE2 = """<html><head><title>Page two</title></head><body>
<h1>Page two</h1><p>You followed the link. <a href="/page.html">Back to the test page</a>.</p>
<p>Link colours: <a href="/">home</a> | <a href="#bottom">anchor</a></p>
""" + "".join("<p>Filler paragraph %d so the page scrolls.</p>\n" % i for i in range(60)) + \
    """<p><a name="bottom">The bottom anchor.</a></p></body></html>"""


def make_handler(https_port):
    page = PAGE.replace("{https}", str(https_port)).encode("utf-8")

    class H(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *a):
            sys.stderr.write("webtest_server: %s %s\n" % (self.address_string(), fmt % a))

        def send(self, code, body, ctype="text/html; charset=utf-8", headers=()):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            for k, v in headers:
                self.send_header(k, v)
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(body)

        def do_HEAD(self):
            self.do_GET()

        def do_POST(self):
            n = int(self.headers.get("Content-Length", "0"))
            data = self.rfile.read(n)
            self.send(200, b"POST " + self.path.encode() + b" " + data, "text/plain")

        def do_GET(self):
            p = self.path
            if p in ("/", "/page.html", "/index.html"):
                self.send(200, page)
            elif p == "/page2.html":
                self.send(200, PAGE2.encode())
            elif p == "/img/logo.png":
                self.send(200, logo_png(), "image/png")
            elif p == "/img/dots.gif":
                self.send(200, dots_gif(), "image/gif")
            elif p == "/chunked":
                self.send_response(200)
                self.send_header("Content-Type", "text/html")
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                for i in range(0, len(page), 700):
                    part = page[i:i + 700]
                    self.wfile.write(b"%x\r\n%s\r\n" % (len(part), part))
                self.wfile.write(b"0\r\n\r\n")
            elif p == "/gzip":
                body = gzip.compress(page)
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Encoding", "gzip")
                self.send_header("Transfer-Encoding", "chunked")
                self.end_headers()
                for i in range(0, len(body), 500):
                    part = body[i:i + 500]
                    self.wfile.write(b"%x\r\n%s\r\n" % (len(part), part))
                self.wfile.write(b"0\r\n\r\n")
            elif p == "/deflate":
                self.send(200, zlib.compress(page), headers=[("Content-Encoding", "deflate")])
            elif p.startswith("/big"):
                n = int(p.split("n=")[1]) if "n=" in p else 1000000
                line = b"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ++++\n"
                body = (line * (n // len(line) + 1))[:n]
                self.send(200, body, "text/plain")
            elif p.startswith("/redirect"):
                to = p.split("to=", 1)[1] if "to=" in p else "/page.html"
                self.send(302, b"moved", headers=[("Location", to)])
            elif p == "/setcookie":
                self.send(200, b"cookie set", "text/plain",
                          headers=[("Set-Cookie", "session=abc123; Path=/"), ("Set-Cookie", "theme=dark; Path=/; Max-Age=3600")])
            elif p == "/showcookie":
                self.send(200, ("Cookie: %s" % self.headers.get("Cookie", "")).encode(), "text/plain")
            elif p == "/echo":
                self.send(200, ("%s %s\n%s" % (self.command, self.path, self.headers)).encode(), "text/plain")
            elif p == "/slow":
                time.sleep(3)
                self.send(200, b"slow answer", "text/plain")
            elif p.startswith("/status/"):
                code = int(p.split("/")[2])
                self.send(code, ("<html><body><h1>Status %d</h1></body></html>" % code).encode())
            else:
                self.send(404, b"<html><head><title>Not found</title></head><body><h1>404 Not Found</h1></body></html>")
    return H


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def serve(port, handler, ctx=None):
    srv = Server(("0.0.0.0", port), handler)
    if ctx:
        srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv


def tls_ctx(d, cert, key, groups=None, v12_only=False):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(os.path.join(d, cert), os.path.join(d, key))
    ctx.set_alpn_protocols(["http/1.1"])
    ctx.set_ciphers("ECDHE+AESGCM:ECDHE+CHACHA20")
    if groups:
        ctx.set_ecdh_curve(groups)
    if v12_only:
        ctx.maximum_version = ssl.TLSVersion.TLSv1_2
    ctx.options &= ~ssl.OP_CIPHER_SERVER_PREFERENCE
    return ctx


def main():
    d = sys.argv[1]
    make_certs(d)
    if "--certs-only" in sys.argv:
        return
    base = int(sys.argv[2])
    h = make_handler(base + 1)
    serve(base, h)
    serve(base + 1, h, tls_ctx(d, "rsa.pem", "rsa.key"))
    serve(base + 2, h, tls_ctx(d, "ec.pem", "ec.key"))
    serve(base + 3, h, tls_ctx(d, "rsa.pem", "rsa.key", groups="secp384r1"))
    serve(base + 4, h, tls_ctx(d, "self.pem", "self.key"))
    serve(base + 5, h, tls_ctx(d, "rsa.pem", "rsa.key", v12_only=True))
    print("webtest_server: ports %d-%d ready" % (base, base + 5), flush=True)
    while True:
        time.sleep(3600)


if __name__ == "__main__":
    main()
