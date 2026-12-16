# Copyright (c) 2026 The DeFCoN Core developers
# Distributed under the MIT software license, see the accompanying
# file COPYING or http://www.opensource.org/licenses/mit-license.php.
"""Check a message signed with the node's signmessage, with Python's standard library only.

It works on public data: nothing here signs, holds a private key or runs in constant time.
"""

import base64
import hashlib

from ripemd160 import ripemd160

MESSAGE_MAGIC = b'DarkCoin Signed Message:\n'
P2PKH_VERSION = {'main': 30, 'test': 30, 'devnet': 55, 'regtest': 140}
BASE58 = '123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz'

# The curve secp256k1: the field, the order of the group and its generator.
P = 2**256 - 2**32 - 977
N = 0xfffffffffffffffffffffffffffffffebaaedce6af48a03bbfd25e8cd0364141
G = (0x79be667ef9dcbbac55a06295ce870b07029bfcdb2dce28d959f2815b16f81798,
     0x483ada7726a3c4655da4fbfc0e1108a8fd17b448a68554199c47d08ffb10d4b8)


class BadSignature(Exception):
    """The signature was not made with the key of an address on the message."""


def sha256d(data):
    return hashlib.sha256(hashlib.sha256(data).digest()).digest()


def point_add(a, b):
    """The sum of two points of the curve; None is the point at infinity."""
    if a is None:
        return b
    if b is None:
        return a
    if a[0] == b[0]:
        if (a[1] + b[1]) % P == 0:
            return None
        slope = 3 * a[0] * a[0] * pow(2 * a[1], -1, P) % P
    else:
        slope = (b[1] - a[1]) * pow(b[0] - a[0], -1, P) % P
    x = (slope * slope - a[0] - b[0]) % P
    return x, (slope * (a[0] - x) - a[1]) % P


def point_mul(k, point):
    result = None
    while k:
        if k & 1:
            result = point_add(result, point)
        point = point_add(point, point)
        k >>= 1
    return result


def message_hash(message):
    """The hash signmessage signs: each string is preceded by its length, as the node serializes it."""
    def with_length(data):
        if len(data) >= 0xfd:
            raise ValueError('the message is too long')
        return bytes([len(data)]) + data
    return sha256d(with_length(MESSAGE_MAGIC) + with_length(message.encode('utf-8')))


def recover_public_key(digest, signature):
    """The serialized public key that a 65-byte compact signature of the digest belongs to."""
    if len(signature) != 65:
        raise BadSignature('a signature is 65 bytes')
    header = signature[0] - 27
    r = int.from_bytes(signature[1:33], 'big')
    s = int.from_bytes(signature[33:], 'big')
    if not 0 <= header < 8 or not 0 < r < N or not 0 < s < N:
        raise BadSignature('the signature is out of range')
    x = r + N if header & 2 else r
    if x >= P:
        raise BadSignature('the signature is out of range')
    square = (x * x * x + 7) % P
    y = pow(square, (P + 1) // 4, P)
    if y * y % P != square:
        raise BadSignature('the signature has no public key')
    if (y & 1) != (header & 1):
        y = P - y
    inverse = pow(r, -1, N)
    key = point_add(point_mul(s * inverse % N, (x, y)), point_mul(-int.from_bytes(digest, 'big') * inverse % N, G))
    if key is None:
        raise BadSignature('the signature has no public key')
    if header & 4:
        return bytes([2 + (key[1] & 1)]) + key[0].to_bytes(32, 'big')
    return b'\x04' + key[0].to_bytes(32, 'big') + key[1].to_bytes(32, 'big')


def address_of(public_key, network):
    """The pay-to-public-key-hash address of a serialized public key."""
    payload = bytes([P2PKH_VERSION[network]]) + ripemd160(hashlib.sha256(public_key).digest())
    payload += sha256d(payload)[:4]
    number, digits = int.from_bytes(payload, 'big'), ''
    while number:
        number, digit = divmod(number, 58)
        digits = BASE58[digit] + digits
    return '1' * (len(payload) - len(payload.lstrip(b'\0'))) + digits


def verify_message(address, signature, message, network):
    """Raise BadSignature unless the base64 signature of the message was made with the key of the address."""
    try:
        compact = base64.b64decode(signature)
    except ValueError as e:
        raise BadSignature('the signature is not base64') from e
    if base64.b64encode(compact).decode() != signature:  # a stray character, or unused bits that are not zero: the node refuses both
        raise BadSignature('the signature is not base64')
    signer = address_of(recover_public_key(message_hash(message), compact), network)
    if signer != address:
        raise BadSignature(f'the signature is not of {address}')
