#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Сторона ПК для apps/secure_udp: формат записи TA tee_cipher
(tee/include/tee_cipher_ta.h).

  record = hdr(8) | nonce | ciphertext | tag,   AAD = hdr || AAD клиента
  hdr    = 'T' 'C' version alg nonce_len tag_len 0 0

  tc_peer.py send "hello" [--host 192.168.7.2] [--alg aes-256-gcm]
  tc_peer.py selftest

Новый алгоритм в TA = новая строка в ALGS (тот же идентификатор TC_ALG_*).
"""
import argparse
import os
import socket
import struct
import sys

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.ciphers.aead import AESCCM, AESGCM

VERSION = 1
HDR = struct.Struct("<2sBBBBH")

# TEST key: совпадает с test_key в apps/secure_udp/src/main.c
TEST_KEY = bytes(range(64))

# имя: (TC_ALG_*, длина ключа, nonce, tag, конструктор AEAD)
ALGS = {
    "aes-256-gcm": (0x01, 32, 12, 16, lambda k: AESGCM(k)),
    "aes-256-ccm": (0x02, 32, 12, 16, lambda k: AESCCM(k, tag_length=16)),
}
BY_ID = {v[0]: k for k, v in ALGS.items()}


class Peer:
    def __init__(self, alg, key=TEST_KEY):
        self.alg_id, key_len, self.nonce_len, self.tag_len, make = ALGS[alg]
        self.aead = make(key[:key_len])
        self.salt = os.urandom(self.nonce_len - 8)
        self.ctr = 0

    def hdr(self):
        return HDR.pack(b"TC", VERSION, self.alg_id, self.nonce_len, self.tag_len, 0)

    def seal(self, pt, aad=b""):
        h = self.hdr()
        nonce = self.salt + struct.pack(">Q", self.ctr)
        self.ctr += 1
        # cryptography возвращает ciphertext || tag
        return h + nonce + self.aead.encrypt(nonce, pt, h + aad)

    def open(self, rec, aad=b""):
        h, n, t = rec[:HDR.size], self.nonce_len, self.tag_len
        if len(rec) < HDR.size + n + t:
            raise ValueError("record too short")
        magic, ver, alg, nl, tl, _ = HDR.unpack(h)
        if magic != b"TC" or ver != VERSION:
            raise ValueError("not a tee_cipher record")
        if (alg, nl, tl) != (self.alg_id, n, t):
            raise ValueError(f"record uses {BY_ID.get(alg, hex(alg))}, expected {BY_ID[self.alg_id]}")
        nonce = rec[HDR.size:HDR.size + n]
        return self.aead.decrypt(nonce, rec[HDR.size + n:], h + aad)


def selftest():
    for alg in ALGS:
        p = Peer(alg)
        rec = p.seal(b"hello")
        assert p.open(rec) == b"hello"
        bad = bytearray(rec)
        bad[-1] ^= 1
        try:
            p.open(bytes(bad))
            raise AssertionError("tampered record accepted")
        except InvalidTag:
            pass
        print(f"{alg}: OK ({len(rec) - 5} bytes overhead)")


def send(args):
    p = Peer(args.alg)
    rec = p.seal(args.message.encode())
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.settimeout(args.timeout)
        s.sendto(rec, (args.host, args.port))
        print(f"-> {args.host}:{args.port} {len(rec)} bytes: {rec.hex()}")
        try:
            reply, _ = s.recvfrom(2048)
        except socket.timeout:
            sys.exit("no reply")
    print(f"<- {len(reply)} bytes: {reply.hex()}")
    try:
        print("plaintext:", p.open(reply).decode(errors="replace"))
    except InvalidTag:
        sys.exit("reply failed authentication")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("send")
    s.add_argument("message")
    s.add_argument("--host", default="192.168.7.2")
    s.add_argument("--port", type=int, default=4242)
    s.add_argument("--alg", choices=ALGS, default="aes-256-gcm")
    s.add_argument("--timeout", type=float, default=3.0)
    sub.add_parser("selftest")
    args = ap.parse_args()
    selftest() if args.cmd == "selftest" else send(args)


if __name__ == "__main__":
    main()
