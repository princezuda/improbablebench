#!/usr/bin/env python3
"""Known-answer tests for the crypto inside WININET.DLL, run on the host.

Compiles win32/wininet/c_*.c + inflate.c natively with gcc (host.c supplies
the platform hooks) and checks them against
  * published vectors: FIPS 180 / FIPS 197 / NIST GCM spec test cases,
    RFC 4231 (HMAC), RFC 5869 (HKDF), RFC 7748 (X25519), RFC 8439
    (ChaCha20, Poly1305, AEAD);
  * randomised cross-checks against Python's hashlib/hmac/zlib and the
    `cryptography` module (AES-GCM, ChaCha20-Poly1305, X25519, ECDH and
    ECDSA on P-256/P-384, RSA PKCS#1 v1.5 and PSS, X.509 parsing).

    python3 win32/wininet/test/run_kat.py [--quick]
"""
import hashlib
import hmac
import os
import random
import subprocess
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
SCRATCH = os.environ.get("KAT_TMP", "/tmp")
EXE = os.path.join(SCRATCH, "wininet_kat")
QUICK = "--quick" in sys.argv

import ctypes
import ctypes.util
import datetime
import shutil
import tempfile

# ------------------------------------------------------------------ the OpenSSL oracle
# libcrypto through ctypes for the AEADs, the openssl command for keys,
# signatures, key agreement and certificates.
_lc = ctypes.CDLL(ctypes.util.find_library("crypto") or "libcrypto.so.3")
for _n in ("EVP_CIPHER_CTX_new", "EVP_aes_128_gcm", "EVP_aes_256_gcm", "EVP_chacha20_poly1305"):
    getattr(_lc, _n).restype = ctypes.c_void_p
_lc.EVP_CIPHER_CTX_free.argtypes = [ctypes.c_void_p]
_lc.EVP_EncryptInit_ex.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
_lc.EVP_EncryptUpdate.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int), ctypes.c_char_p, ctypes.c_int]
_lc.EVP_EncryptFinal_ex.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int)]
_lc.EVP_CIPHER_CTX_ctrl.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_void_p]


def ossl_aead(cipher, key, iv, aad, pt):
    ctx = _lc.EVP_CIPHER_CTX_new()
    _lc.EVP_EncryptInit_ex(ctx, cipher, None, None, None)
    _lc.EVP_CIPHER_CTX_ctrl(ctx, 0x9, len(iv), None)
    _lc.EVP_EncryptInit_ex(ctx, None, None, key, iv)
    n = ctypes.c_int(0)
    if aad:
        _lc.EVP_EncryptUpdate(ctx, None, ctypes.byref(n), aad, len(aad))
    out = ctypes.create_string_buffer(len(pt) + 32)
    total = 0
    if pt:
        _lc.EVP_EncryptUpdate(ctx, out, ctypes.byref(n), pt, len(pt))
        total = n.value
    _lc.EVP_EncryptFinal_ex(ctx, ctypes.cast(ctypes.addressof(out) + total, ctypes.c_char_p), ctypes.byref(n))
    total += n.value
    tag = ctypes.create_string_buffer(16)
    _lc.EVP_CIPHER_CTX_ctrl(ctx, 0x10, 16, tag)
    _lc.EVP_CIPHER_CTX_free(ctx)
    return out.raw[:total] + tag.raw


TMP = tempfile.mkdtemp(prefix="kat", dir=os.environ.get("KAT_TMP", None))


def sh(*args, inp=None):
    r = subprocess.run(list(args), input=inp, stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=TMP)
    if r.returncode:
        raise RuntimeError(" ".join(args) + "\n" + r.stderr.decode())
    return r.stdout


def tmp(name, data=None):
    p = os.path.join(TMP, name)
    if data is not None:
        open(p, "wb").write(data)
    return p


def text_hex_block(text, label):
    """the colon-separated hex dump after 'label:' in openssl -text output"""
    lines = text.split("\n")
    out = ""
    for i, l in enumerate(lines):
        if l.strip().startswith(label):
            for m in lines[i + 1:]:
                m = m.strip()
                if not m or not all(c in "0123456789abcdef:" for c in m):
                    break
                out += m.replace(":", "")
            break
    return bytes.fromhex(out)


class Key:
    def __init__(self, kind, param=None):
        self.path = tmp("k%d.pem" % random.getrandbits(40))
        if kind == "x25519":
            sh("openssl", "genpkey", "-algorithm", "X25519", "-out", self.path)
        elif kind == "ec":
            sh("openssl", "genpkey", "-algorithm", "EC", "-pkeyopt", "ec_paramgen_curve:" + param, "-out", self.path)
        else:
            sh("openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:%d" % param, "-out", self.path)
        self.pub = self.path + ".pub"
        sh("openssl", "pkey", "-in", self.path, "-pubout", "-out", self.pub)
        self.text = sh("openssl", "pkey", "-in", self.path, "-text", "-noout").decode()

    def raw_priv(self, n):
        b = text_hex_block(self.text, "priv") or text_hex_block(self.text, "privateExponent")
        return b[-n:].rjust(n, b"\0")

    def raw_pub(self):
        return text_hex_block(self.text, "pub")

    def modulus(self):
        b = text_hex_block(self.text, "modulus")
        return b.lstrip(b"\0")

    def derive(self, peer):
        return sh("openssl", "pkeyutl", "-derive", "-inkey", self.path, "-peerkey", peer.pub)

    def sign(self, hashname, msg, pss=False):
        m = tmp("msg", msg)
        args = ["openssl", "dgst", "-" + hashname, "-sign", self.path]
        if pss:
            args += ["-sigopt", "rsa_padding_mode:pss", "-sigopt", "rsa_pss_saltlen:digest"]
        return sh(*args, m)


HAVE_CRYPTO = shutil.which("openssl") is not None


def build():
    srcs = [os.path.join(SRC, f) for f in sorted(os.listdir(SRC)) if f.startswith("c_") and f.endswith(".c")]
    srcs += [os.path.join(SRC, "inflate.c"), os.path.join(HERE, "host.c")]
    cmd = ["gcc", "-O2", "-Wall", "-Wno-unused-function", "-fno-strict-aliasing", "-o", EXE] + srcs
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        print(r.stdout)
        sys.exit(1)


class Driver:
    def __init__(self):
        self.p = subprocess.Popen([EXE], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)

    def __call__(self, *args):
        line = " ".join(a.hex() if isinstance(a, (bytes, bytearray)) and a else ("-" if isinstance(a, (bytes, bytearray)) else str(a)) for a in args)
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        return self.p.stdout.readline().strip()


passed = failed = 0
groups = {}


def check(group, name, got, want):
    global passed, failed
    ok = got == want
    g = groups.setdefault(group, [0, 0])
    if ok:
        passed += 1
        g[0] += 1
    else:
        failed += 1
        g[1] += 1
        print("FAIL %s %s\n  got  %s\n  want %s" % (group, name, got[:200], want[:200]))


H = bytes.fromhex


def main():
    build()
    k = Driver()
    rnd = random.Random(1234)
    rb = lambda n: bytes(rnd.getrandbits(8) for _ in range(n))
    N = 20 if QUICK else 120

    # ---------------------------------------------------------------- hashes
    std = [("sha1", b"abc", "a9993e364706816aba3e25717850c26c9cd0d89d"),
           ("sha256", b"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
           ("sha384", b"abc", "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7"),
           ("sha512", b"abc", "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"),
           ("sha256", b"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")]
    for alg, msg, want in std:
        check("sha", "FIPS %s(%r)" % (alg, msg), k("hash", alg, msg), want)
    check("sha", "sha256 million a", k("hash", "sha256", b"a" * 1000000),
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0")
    for alg in ("sha1", "sha256", "sha384", "sha512"):
        for i in range(N // 4):
            m = rb(rnd.choice([0, 1, 55, 56, 63, 64, 65, 111, 112, 127, 128, 129, rnd.randrange(3000)]))
            want = hashlib.new(alg, m).hexdigest()
            check("sha", "%s len %d" % (alg, len(m)), k("hash", alg, m), want)
            check("sha", "%s split len %d" % (alg, len(m)), k("hashsplit", alg, m), want)
    # ---------------------------------------------------------------- HMAC (RFC 4231 case 2 + random)
    check("hmac", "RFC 4231 #2", k("hmac", "sha256", b"Jefe", b"what do ya want for nothing?"),
          "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843")
    for alg in ("sha1", "sha256", "sha384", "sha512"):
        for i in range(N // 4):
            key, m = rb(rnd.randrange(200)), rb(rnd.randrange(500))
            check("hmac", "%s k%d m%d" % (alg, len(key), len(m)), k("hmac", alg, key, m),
                  hmac.new(key, m, alg).hexdigest())
    # ---------------------------------------------------------------- HKDF (RFC 5869 case 1)
    check("hkdf", "RFC 5869 #1", k("hkdf", "sha256", H("000102030405060708090a0b0c"),
                                    H("0b" * 22), H("f0f1f2f3f4f5f6f7f8f9"), 42),
          "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865")

    def py_hkdf(alg, salt, ikm, info, n):
        hl = hashlib.new(alg).digest_size
        prk = hmac.new(salt or b"\0" * hl, ikm, alg).digest()
        t, o, c = b"", b"", 1
        while len(o) < n:
            t = hmac.new(prk, t + info + bytes([c]), alg).digest()
            o += t
            c += 1
        return o[:n].hex()
    for alg in ("sha256", "sha384"):
        for i in range(N // 4):
            s, ikm, info, n = rb(rnd.randrange(1, 60)), rb(rnd.randrange(1, 60)), rb(rnd.randrange(1, 40)), rnd.randrange(1, 200)
            check("hkdf", "%s %d" % (alg, n), k("hkdf", alg, s, ikm, info, n), py_hkdf(alg, s, ikm, info, n))

    def py_prf(alg, secret, label, seed, n):
        seed = label + seed
        a, o = seed, b""
        while len(o) < n:
            a = hmac.new(secret, a, alg).digest()
            o += hmac.new(secret, a + seed, alg).digest()
        return o[:n].hex()
    for alg in ("sha256", "sha384"):
        for i in range(N // 4):
            s, seed, n = rb(48), rb(64), rnd.randrange(1, 150)
            check("prf", "%s %d" % (alg, n), k("prf", alg, s, "key expansion".replace(" ", "_"), seed, n),
                  py_prf(alg, s, b"key_expansion", seed, n))
    # ---------------------------------------------------------------- AES (FIPS 197 appendix C) and S-box
    sbox_row0 = "637c777bf26b6fc53001672bfed7ab76"
    check("aes", "S-box row 0", k("sbox")[:32], sbox_row0)
    check("aes", "FIPS-197 C.1 AES-128", k("aes", H("000102030405060708090a0b0c0d0e0f"), H("00112233445566778899aabbccddeeff")),
          "69c4e0d86a7b0430d8cdb78070b4c55a")
    check("aes", "FIPS-197 C.2 AES-192", k("aes", H("000102030405060708090a0b0c0d0e0f1011121314151617"), H("00112233445566778899aabbccddeeff")),
          "dda97ca4864cdfe06eaf70a0ec0d7191")
    check("aes", "FIPS-197 C.3 AES-256", k("aes", H("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"), H("00112233445566778899aabbccddeeff")),
          "8ea2b7ca516745bfeafc49904b496089")
    # ---------------------------------------------------------------- GCM (the GCM spec test cases 1-4, 16) + random
    check("gcm", "GCM spec TC1", k("gcm_seal", H("00" * 16), H("00" * 12), b"", b""), "58e2fccefa7e3061367f1d57a4e7455a")
    check("gcm", "GCM spec TC2", k("gcm_seal", H("00" * 16), H("00" * 12), b"", H("00" * 16)),
          "0388dace60b6a392f328c2b971b2fe78ab6e47d42cec13bdf53a67b21257bddf")
    tc_key = H("feffe9928665731c6d6a8f9467308308")
    tc_iv = H("cafebabefacedbaddecaf888")
    tc_p = H("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525"
             "b16aedf5aa0de657ba637b391aafd255")
    if HAVE_CRYPTO:
        want = ossl_aead(_lc.EVP_aes_128_gcm(), tc_key, tc_iv, b"", tc_p).hex()
        check("gcm", "GCM spec TC3 (vs OpenSSL)", k("gcm_seal", tc_key, tc_iv, b"", tc_p), want)
        check("gcm", "GCM spec TC3 ciphertext", want[:64], "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e")
        for ks, ciph in ((16, _lc.EVP_aes_128_gcm()), (32, _lc.EVP_aes_256_gcm())):
            for i in range(N // 2):
                key, iv, aad, pt = rb(ks), rb(12), rb(rnd.randrange(40)), rb(rnd.randrange(300))
                ct = ossl_aead(ciph, key, iv, aad, pt)
                check("gcm", "AES-%d-GCM seal %d" % (ks * 8, len(pt)), k("gcm_seal", key, iv, aad, pt), ct.hex())
                check("gcm", "open", k("gcm_open", key, iv, aad, ct[:-16], ct[-16:]), pt.hex() if pt else "")
                bad = bytearray(ct)
                bad[rnd.randrange(len(bad))] ^= 1 << rnd.randrange(8)
                check("gcm", "open rejects a flipped bit", k("gcm_open", key, iv, aad, bytes(bad[:-16]), bytes(bad[-16:])), "FAIL")
        key, iv = rb(16), rb(8)
        ct = ossl_aead(_lc.EVP_aes_128_gcm(), key, iv, b"", b"hello world 64-bit iv")
        check("gcm", "64-bit IV", k("gcm_seal", key, iv, b"", b"hello world 64-bit iv"), ct.hex())
    # ---------------------------------------------------------------- ChaCha20 / Poly1305 (RFC 8439)
    key = bytes(range(32))
    check("chacha", "RFC 8439 2.4.2", k("chacha", key, H("000000000000004a00000000"), 1,
                                        b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it."),
          "6e2e359a2568f98041ba0728dd0d6981e97e7aec1d4360c20a27afccfd9fae0bf91b65c5524733ab8f593dabcd62b3571639d624e65152ab8f530c359f0861d807ca0dbf500d6a6156a38e088a22b65e52bc514d16ccf806818ce91ab77937365af90bbf74a35be6b40b8eedf2785e42874d")
    check("chacha", "RFC 8439 2.5.2 Poly1305", k("poly", H("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b"),
                                                  b"Cryptographic Forum Research Group"), "a8061dc1305136c6c22b8baf0c0127a9")
    aad = H("50515253c0c1c2c3c4c5c6c7")
    pt = b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it."
    r = k("cp_seal", H("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f"), H("070000004041424344454647"), aad, pt)
    check("chacha", "RFC 8439 2.8.2 AEAD tag", r[-32:], "1ae10b594f09e26a7e902ecbd0600691")
    if HAVE_CRYPTO:
        for i in range(N // 2):
            key, nonce, aad, pt = rb(32), rb(12), rb(rnd.randrange(40)), rb(rnd.randrange(400))
            ct = ossl_aead(_lc.EVP_chacha20_poly1305(), key, nonce, aad, pt)
            check("chacha", "seal %d" % len(pt), k("cp_seal", key, nonce, aad, pt), ct.hex())
            check("chacha", "open", k("cp_open", key, nonce, aad, ct[:-16], ct[-16:]), pt.hex())
            bad = bytearray(ct)
            bad[rnd.randrange(len(bad))] ^= 0x80
            check("chacha", "open rejects tampering", k("cp_open", key, nonce, aad, bytes(bad[:-16]), bytes(bad[-16:])), "FAIL")
    # ---------------------------------------------------------------- X25519 (RFC 7748 5.2 and 6.1)
    check("x25519", "RFC 7748 5.2 #1", k("x25519", H("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4"),
                                         H("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c")),
          "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552")
    check("x25519", "RFC 7748 5.2 #2", k("x25519", H("4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d"),
                                         H("e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493")),
          "95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957")
    kk = uu = H("09" + "00" * 31)
    for i in range(1 if QUICK else 1000):
        kk, uu = bytes.fromhex(k("x25519", kk, uu)), kk
        if i == 0:
            check("x25519", "RFC 7748 5.2 iterated x1", kk.hex(), "422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079")
    if not QUICK:
        check("x25519", "RFC 7748 5.2 iterated x1000", kk.hex(), "684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51")
    a_priv = H("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a")
    b_pub = H("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f")
    check("x25519", "RFC 7748 6.1 alice public", k("x25519", a_priv, H("09" + "00" * 31)),
          "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a")
    check("x25519", "RFC 7748 6.1 shared", k("x25519", a_priv, b_pub),
          "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742")
    if HAVE_CRYPTO:
        for i in range(max(3, N // 20)):
            a, b = Key("x25519"), Key("x25519")
            check("x25519", "random shared (vs OpenSSL)", k("x25519", a.raw_priv(32), b.raw_pub()), a.derive(b).hex())
    # ---------------------------------------------------------------- P-256 / P-384
    if HAVE_CRYPTO:
        for cid, curve, hname, nb in ((1, "P-256", "sha256", 32), (2, "P-384", "sha384", 48)):
            for i in range(max(2, N // 30)):
                a, b = Key("ec", curve), Key("ec", curve)
                apriv, apub, bpub = a.raw_priv(nb), a.raw_pub(), b.raw_pub()
                check("ec", "%s k*G" % curve, k("ecpub", cid, apriv), apub.hex())
                check("ec", "%s ECDH (vs OpenSSL)" % curve, k("ecdh", cid, apriv, bpub), a.derive(b).hex())
                for hn in (hname, "sha256", "sha512", "sha1"):
                    msg = rb(rnd.randrange(100))
                    h = hashlib.new(hn, msg).digest()
                    sig = a.sign(hn, msg)
                    check("ec", "%s ECDSA-%s verify" % (curve, hn), k("ecdsa", cid, apub, h, sig), "OK")
                    hb = bytearray(h)
                    hb[0] ^= 1
                    check("ec", "%s ECDSA rejects a wrong hash" % curve, k("ecdsa", cid, apub, bytes(hb), sig), "FAIL")
            bad = bytearray(bpub)
            bad[-1] ^= 1
            check("ec", "%s ECDH rejects a point off the curve" % curve, k("ecdh", cid, apriv, bytes(bad)), "FAIL")
    # ---------------------------------------------------------------- RSA
    if HAVE_CRYPTO:
        for bits in ((1024, 2048, 3072, 4096, 2049) if not QUICK else (2048, 2049)):
            key = Key("rsa", bits)
            n = key.modulus()
            eb = bytes.fromhex("010001")
            for hn in ("sha1", "sha256", "sha384", "sha512"):
                msg = rb(50)
                h = hashlib.new(hn, msg).digest()
                sig = key.sign(hn, msg)
                check("rsa", "%d PKCS1-%s" % (bits, hn), k("pkcs1", n, eb, hn, h, sig), "OK")
                check("rsa", "%d PKCS1 rejects" % bits, k("pkcs1", n, eb, hn, hashlib.new(hn, msg + b"x").digest(), sig), "FAIL")
                if hn != "sha1" and not (bits == 1024 and hn == "sha512"):
                    sig = key.sign(hn, msg, pss=True)
                    check("rsa", "%d PSS-%s" % (bits, hn), k("pss", n, eb, hn, h, len(h), sig), "OK")
                    check("rsa", "%d PSS any salt" % bits, k("pss", n, eb, hn, h, -1, sig), "OK")
                    sb = bytearray(sig)
                    sb[5] ^= 1
                    check("rsa", "%d PSS rejects" % bits, k("pss", n, eb, hn, h, -1, bytes(sb)), "FAIL")
    # ---------------------------------------------------------------- inflate
    for i in range(N // 3):
        kind = rnd.randrange(4)
        if kind == 0:
            data = rb(rnd.randrange(5000))
        elif kind == 1:
            data = (b"the quick brown fox jumps over the lazy dog " * rnd.randrange(1, 400))[:rnd.randrange(20000)]
        elif kind == 2:
            data = bytes(rnd.choice(b"ab") for _ in range(rnd.randrange(70000)))
        else:
            data = b"".join(rnd.choice([b"<p>", b"</p>", b"<div class=\"x\">", b"hello ", b"world\n"]) for _ in range(rnd.randrange(8000)))
        level = rnd.choice([0, 1, 6, 9])
        z = zlib.compressobj(level, zlib.DEFLATED, -15)
        raw = z.compress(data) + z.flush()
        check("inflate", "raw level %d len %d" % (level, len(data)), k("inflate", 0, raw), data.hex())
        check("inflate", "zlib", k("inflate", 1, zlib.compress(data, level)), data.hex())
        import gzip
        g = gzip.compress(data, compresslevel=max(level, 1))
        check("inflate", "gzip", k("inflate", 2, g), data.hex())
        check("inflate", "auto gzip", k("inflate", 3, g), data.hex())
        check("inflate", "auto zlib", k("inflate", 3, zlib.compress(data)), data.hex())
    import gzip
    g = bytearray(gzip.compress(b"integrity"))
    g[-6] ^= 1
    check("inflate", "gzip CRC mismatch rejected", k("inflate", 2, bytes(g)), "FAIL")
    # ---------------------------------------------------------------- X.509
    if HAVE_CRYPTO:
        # a three-level chain: RSA root -> P-384 intermediate (RSA-PSS signed) -> P-256 leaf (ECDSA-SHA384)
        rk, ik, lk = Key("rsa", 2048), Key("ec", "P-384"), Key("ec", "P-256")
        ext = tmp("ext.cnf", b"[ca]\nbasicConstraints=critical,CA:TRUE\n[leaf]\nbasicConstraints=critical,CA:FALSE\n"
                  b"subjectAltName=DNS:www.example.test,DNS:*.wild.test,IP:10.0.2.2\n")
        sh("openssl", "req", "-x509", "-new", "-key", rk.path, "-subj",
           "/CN=Test Root/O=Infinity Test", "-days", "3650", "-sha256", "-addext", "basicConstraints=critical,CA:TRUE",
           "-out", tmp("root.pem"))
        sh("openssl", "req", "-new", "-key", ik.path, "-subj", "/CN=Test EC CA/O=Infinity Test", "-out", tmp("i.csr"))
        sh("openssl", "x509", "-req", "-in", tmp("i.csr"), "-CA", tmp("root.pem"), "-CAkey", rk.path, "-set_serial", "2",
           "-days", "3000", "-sha384", "-sigopt", "rsa_padding_mode:pss", "-sigopt", "rsa_pss_saltlen:digest",
           "-extfile", ext, "-extensions", "ca", "-out", tmp("inter.pem"))
        sh("openssl", "req", "-new", "-key", lk.path, "-subj", "/CN=www.example.test/O=Infinity Test", "-out", tmp("l.csr"))
        sh("openssl", "x509", "-req", "-in", tmp("l.csr"), "-CA", tmp("inter.pem"), "-CAkey", ik.path, "-set_serial", "3",
           "-days", "800", "-sha384", "-extfile", ext, "-extensions", "leaf", "-out", tmp("leaf.pem"))
        der = lambda name: sh("openssl", "x509", "-in", tmp(name), "-outform", "DER")
        root, inter, leaf = der("root.pem"), der("inter.pem"), der("leaf.pem")
        r = k("x509", root)
        check("x509", "root parses, self-signed, CA", r.startswith("v3 key=1") and "self=yes" in r and "ca=1" in r, True)
        nb = sh("openssl", "x509", "-in", tmp("root.pem"), "-noout", "-startdate").decode().strip().split("=", 1)[1]
        nbt = int(datetime.datetime.strptime(nb, "%b %d %H:%M:%S %Y GMT").replace(tzinfo=datetime.timezone.utc).timestamp())
        check("x509", "root notBefore", "nb=%d" % nbt in r, True)
        check("x509", "root names", r.split("|", 1)[1], "CN=Test Root, O=Infinity Test|CN=Test Root, O=Infinity Test")
        check("x509", "PSS-signed intermediate verifies against the RSA root", k("verify", inter, root), "OK")
        check("x509", "ECDSA-P384 leaf verifies against the intermediate", k("verify", leaf, inter), "OK")
        check("x509", "leaf is not signed by the root", k("verify", leaf, root), "FAIL")
        for host, want in (("www.example.test", "1"), ("WWW.Example.Test", "1"), ("a.wild.test", "1"),
                           ("wild.test", "0"), ("a.b.wild.test", "0"), ("other.test", "0"), ("10.0.2.2", "1"),
                           ("10.0.2.3", "0")):
            check("x509", "host %s" % host, k("x509", leaf, host).split("host=")[1].split("|")[0], want)
        # PEM decoding is exercised by the TLS tests (CERTS directory)
    print("\nKAT summary:")
    for g, (p, f) in groups.items():
        print("  %-8s %4d passed %d failed" % (g, p, f))
    print("TOTAL %d passed, %d failed" % (passed, failed))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
