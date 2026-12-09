#!/usr/bin/env python3
"""Interop for test_rsa: validate our DER with `cryptography` and encrypt with RSA-OAEP-SHA256 to our public key."""
import base64, hashlib, sys
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa

d = sys.argv[1]
pub = serialization.load_der_public_key(base64.b64decode(open(d + "/pub.b64").read()))   # our SubjectPublicKeyInfo
assert isinstance(pub, rsa.RSAPublicKey) and pub.key_size == 2048, "not an RSA-2048 public key"
priv = serialization.load_der_private_key(open(d + "/priv.der", "rb").read(), None)       # our PKCS#1 private key
assert priv.public_key().public_numbers() == pub.public_numbers(), "private and public key differ"
oaep = padding.OAEP(mgf=padding.MGF1(hashes.SHA256()), algorithm=hashes.SHA256(), label=None)
def enc(key, m): return base64.b64encode(key.encrypt(m, oaep)).decode()
der = pub.public_bytes(serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo)
open(d + "/fp.txt", "w").write(base64.urlsafe_b64encode(hashlib.sha256(der).digest()).decode().rstrip("="))
open(d + "/msg1.b64", "w").write(enc(pub, b"42:0:abcdef:Test Alt"))
open(d + "/msg2.b64", "w").write(enc(pub, b"a-fairly-long-token.with.dots_and-dashes-0123456789abcdefghijklmnopqrstuvwxyz"))
dpub = serialization.load_der_public_key(base64.b64decode(open(d + "/default_pub.b64").read()))
assert dpub.key_size == 2048
open(d + "/msg3.b64", "w").write(enc(dpub, b"ticket-for-the-built-in-key"))
sha1 = padding.OAEP(mgf=padding.MGF1(hashes.SHA1()), algorithm=hashes.SHA1(), label=None)
open(d + "/msg4.b64", "w").write(base64.b64encode(pub.encrypt(b"sha1-flavoured", sha1)).decode())
other = rsa.generate_private_key(65537, 2048)
open(d + "/wrongkey.b64", "w").write(enc(other.public_key(), b"not for you"))
print("rsa_check: public/private DER accepted by cryptography, test messages written")
