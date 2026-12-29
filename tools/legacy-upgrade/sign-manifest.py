#!/usr/bin/env python3
"""Sign looppad-upgrade/manifest.txt for the stage-1 upgrader.

    sign-manifest.py PRIVATE_KEY_DER MANIFEST [SIG_OUT]

RSA-PSS, SHA-256, MGF1-SHA-256, salt length 8, over the SHA-256 of the file -
what libtomcrypt's rsa_sign_hash(..., hash_idx, saltlen=8, ...) produces and
rsa_verify_hash() checks, i.e. the scheme of pusalp1's upgradesign and of
lpupgrade.c's verify_signature(). The key is Looperlative's private key
(PKCS#1 DER), the pair of the public key built into pusalp1 and lpupgrade.
"""
import hashlib
import sys

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, utils


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    key_path, manifest = sys.argv[1], sys.argv[2]
    out = sys.argv[3] if len(sys.argv) == 4 else manifest.rsplit('.', 1)[0] + '.sig'

    with open(key_path, 'rb') as f:
        key = serialization.load_der_private_key(f.read(), password=None)
    with open(manifest, 'rb') as f:
        digest = hashlib.sha256(f.read()).digest()

    sig = key.sign(
        digest,
        padding.PSS(mgf=padding.MGF1(hashes.SHA256()), salt_length=8),
        utils.Prehashed(hashes.SHA256()),
    )
    with open(out, 'wb') as f:
        f.write(sig)
    print(f'signed {manifest} -> {out} ({len(sig)} bytes)')


if __name__ == '__main__':
    main()
