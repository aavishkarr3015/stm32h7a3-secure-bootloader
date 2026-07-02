"""
secure_keys.py — Key management for the STM32H7A3 secure bootloader.

Generates / manages the ECDSA-P256 (secp256r1) signing keypair and emits the
public-key C header that gets compiled into the bootloader.

    python tools/secure_keys.py generate     # create keypair (won't overwrite)
    python tools/secure_keys.py header        # regenerate bl_public_key.h
    python tools/secure_keys.py fingerprint   # print public key fingerprint

SECURITY:
  * keys/fw_private.pem is the ROOT OF TRUST. Never commit it, never put it on
    a networked dev box for production. Use an HSM / offline signing box for
    real product keys. The keys/ directory is .gitignored.
  * Only the public key ever ships on the device.

Requires:  pip install ecdsa
"""
import sys
import hashlib
from pathlib import Path

try:
    from ecdsa import SigningKey, VerifyingKey, NIST256p
except ImportError:
    print("[!] 'ecdsa' not installed. Run: pip install ecdsa")
    sys.exit(1)

ROOT      = Path(__file__).resolve().parent.parent
KEYS_DIR  = ROOT / "keys"
PRIV_PEM  = KEYS_DIR / "fw_private.pem"
PUB_PEM   = KEYS_DIR / "fw_public.pem"
HEADER    = ROOT / "Bootloader" / "Core" / "Crypto" / "bl_public_key.h"


def _load_public() -> VerifyingKey:
    if not PUB_PEM.exists():
        print(f"[!] {PUB_PEM} not found. Run: python tools/secure_keys.py generate")
        sys.exit(1)
    return VerifyingKey.from_pem(PUB_PEM.read_text())


def generate():
    KEYS_DIR.mkdir(exist_ok=True)
    if PRIV_PEM.exists():
        print(f"[!] {PRIV_PEM} already exists — refusing to overwrite.")
        print("    Delete it manually only if you intend to rotate the root key")
        print("    (every shipped device pinned to the old key will reject new firmware).")
        sys.exit(1)

    sk = SigningKey.generate(curve=NIST256p)
    vk = sk.get_verifying_key()
    PRIV_PEM.write_text(sk.to_pem().decode())
    PUB_PEM.write_text(vk.to_pem().decode())
    try:
        PRIV_PEM.chmod(0o600)
    except Exception:
        pass

    print(f"[+] Private key : {PRIV_PEM}  (KEEP SECRET — do not commit)")
    print(f"[+] Public key  : {PUB_PEM}")
    write_header(vk)


def write_header(vk: VerifyingKey | None = None):
    if vk is None:
        vk = _load_public()
    raw = vk.to_string()  # 64 bytes: X(32) || Y(32), big-endian, no 0x04 prefix
    assert len(raw) == 64, f"unexpected pubkey length {len(raw)}"

    fp = hashlib.sha256(raw).hexdigest()
    rows = []
    for i in range(0, 64, 8):
        rows.append("    " + ", ".join(f"0x{b:02X}" for b in raw[i:i + 8]) + ",")
    body = "\n".join(rows)

    HEADER.parent.mkdir(parents=True, exist_ok=True)
    HEADER.write_text(f"""\
/**
 ******************************************************************************
 * @file    bl_public_key.h
 * @brief   AUTO-GENERATED — do not edit by hand.
 *
 * ECDSA-P256 (secp256r1) public key, X||Y big-endian (64 bytes), used by the
 * bootloader to verify firmware signatures. Regenerate with:
 *     python tools/secure_keys.py header
 *
 * Public key SHA-256 fingerprint:
 *   {fp}
 ******************************************************************************
 */
#ifndef __BL_PUBLIC_KEY_H
#define __BL_PUBLIC_KEY_H

#include <stdint.h>

static const uint8_t BL_PUBLIC_KEY[64] = {{
{body}
}};

#endif /* __BL_PUBLIC_KEY_H */
""")
    print(f"[+] Wrote {HEADER}")
    print(f"    Public key fingerprint (SHA-256): {fp}")


def fingerprint():
    vk = _load_public()
    print(hashlib.sha256(vk.to_string()).hexdigest())


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "generate":
        generate()
    elif cmd == "header":
        write_header()
    elif cmd == "fingerprint":
        fingerprint()
    else:
        print(__doc__)
        sys.exit(1)


if __name__ == "__main__":
    main()
