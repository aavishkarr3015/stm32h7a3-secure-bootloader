"""
flash_tool.py — Signed firmware uploader for the STM32H7A3 secure bootloader.

Signs the firmware with the ECDSA-P256 private key (keys/fw_private.pem) and
streams it to the bootloader, which verifies the signature on-device before it
will ever boot the image.

Usage:
    python flash_tool.py <COM_PORT> <firmware.bin> [--fw-version N]
                         [--key keys/fw_private.pem] [--password PW]

Example:
    python flash_tool.py COM3 Application/Debug/Application.bin --fw-version 2

First-time setup (generates the signing keypair + bootloader public-key header):
    python tools/secure_keys.py generate

Requirements:
    pip install pyserial ecdsa
"""

import sys
import struct
import time
import zlib
import hashlib
import argparse
from pathlib import Path

try:
    import serial
except ImportError:
    print("[!] pyserial not installed. Run: pip install pyserial")
    sys.exit(1)

try:
    from ecdsa import SigningKey
    from ecdsa.util import sigencode_string
except ImportError:
    print("[!] 'ecdsa' not installed. Run: pip install ecdsa")
    sys.exit(1)

ROOT         = Path(__file__).resolve().parent
DEFAULT_KEY  = ROOT / "keys" / "fw_private.pem"


def read_password(prompt="Password: ") -> str:
    """Read password from terminal (visible — PowerShell compatible)."""
    return input(prompt)


def sign_image(image: bytes, fw_version: int, key_path: Path) -> bytes:
    """ECDSA-P256 sign SHA256(LE32(version) || LE32(size) || image).
    Returns the raw 64-byte r||s signature the bootloader's uECC_verify expects.
    The signed message MUST match Bootloader BL_Crypto_HashStart() byte-for-byte."""
    if not key_path.exists():
        print(f"[!] Signing key not found: {key_path}")
        print("    Generate it once with: python tools/secure_keys.py generate")
        sys.exit(1)
    sk = SigningKey.from_pem(key_path.read_text())
    msg = struct.pack("<II", fw_version, len(image)) + image
    sig = sk.sign_deterministic(msg, hashfunc=hashlib.sha256, sigencode=sigencode_string)
    assert len(sig) == 64, f"unexpected signature length {len(sig)}"
    return sig


def wait_for(ser, needle, timeout, fail_msg):
    """Read lines until one contains `needle`. Returns True, or prints fail_msg
    and returns False on timeout. Echoes board output as it arrives."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        line = ser.readline().decode(errors="ignore").strip()
        if line:
            print(f"    Board: {line}")
        if needle in line:
            return True
    print(fail_msg)
    return False


def main():
    ap = argparse.ArgumentParser(description="Signed firmware uploader for the STM32H7A3 secure bootloader.")
    ap.add_argument("port", help="serial port, e.g. COM3")
    ap.add_argument("firmware", type=Path, help="path to firmware .bin")
    ap.add_argument("--fw-version", type=int, default=1,
                    help="monotonic firmware version for anti-rollback (default 1)")
    ap.add_argument("--key", type=Path, default=DEFAULT_KEY,
                    help=f"ECDSA private key PEM (default {DEFAULT_KEY})")
    ap.add_argument("--password", default=None,
                    help="update password (prompted if omitted)")
    args = ap.parse_args()

    if not args.firmware.exists():
        print(f"[!] File not found: {args.firmware}")
        sys.exit(1)
    if args.fw_version < 0 or args.fw_version > 0xFFFFFFFF:
        print("[!] --fw-version must fit in a uint32.")
        sys.exit(1)

    firmware = args.firmware.read_bytes()
    fw_size  = len(firmware)
    fw_crc32 = zlib.crc32(firmware) & 0xFFFFFFFF
    signature = sign_image(firmware, args.fw_version, args.key)

    print(f"[*] Firmware : {args.firmware.name}  ({fw_size} bytes)")
    print(f"[*] Version  : {args.fw_version}")
    print(f"[*] CRC32    : 0x{fw_crc32:08X}")
    print(f"[*] Signature: {signature[:8].hex()}…{signature[-8:].hex()}  (ECDSA-P256, 64 bytes)")
    print(f"[*] Port     : {args.port}")
    print()

    # Step 1 — connect
    print(f"[*] Connecting to {args.port}...")
    try:
        ser = serial.Serial(args.port, baudrate=115200, timeout=5)
    except serial.SerialException as e:
        print(f"[!] Cannot open port: {e}")
        sys.exit(1)

    time.sleep(0.5)   # let port settle

    # Step 2 — wait for the password prompt from bootloader
    print("[*] Waiting for bootloader password prompt...")
    print("    (Hold the USER button on the board now if not already held)\n")
    if not wait_for(ser, "Enter password", 60,
                    "[!] Timed out waiting for password prompt. Hold USER during boot."):
        ser.close(); sys.exit(1)

    # Step 3 — send password
    password = args.password if args.password is not None else read_password("[*] Enter password: ")
    ser.write((password + "\r\n").encode())

    # Step 4 — wait for auth result
    deadline = time.time() + 10
    authenticated = False
    while time.time() < deadline:
        line = ser.readline().decode(errors="ignore").strip()
        if line:
            print(f"    Board: {line}")
        if "[OK] Password accepted" in line:
            authenticated = True
            break
        if "[FAIL]" in line or "denied" in line:
            print("[!] Authentication failed. Check password.")
            ser.close(); sys.exit(1)

    if not authenticated:
        print("[!] No response after password. Check serial connection.")
        ser.close(); sys.exit(1)
    print("[+] Authenticated!\n")

    # Header is prompt-gated: the board's UART has no usable RX FIFO, so a byte
    # arriving while it is transmitting a line is lost to an overrun. We send
    # each field ONLY after seeing the board's exact "Waiting for X" request.

    # Step 5 — firmware size
    if not wait_for(ser, "Waiting for firmware size", 10,
                    "[!] Board never requested the firmware size."):
        ser.close(); sys.exit(1)
    ser.write(struct.pack("<I", fw_size))

    # Step 6 — firmware version
    if not wait_for(ser, "Waiting for version", 10,
                    "[!] Board never requested the version."):
        ser.close(); sys.exit(1)
    ser.write(struct.pack("<I", args.fw_version))

    # Step 7 — CRC32
    if not wait_for(ser, "Waiting for CRC32", 10,
                    "[!] Board never requested the CRC32."):
        ser.close(); sys.exit(1)
    ser.write(struct.pack("<I", fw_crc32))

    # Step 8 — signature (64 raw bytes)
    if not wait_for(ser, "Waiting for signature", 10,
                    "[!] Board never requested the signature."):
        ser.close(); sys.exit(1)
    ser.write(signature)

    # Step 9 — wait for READY (bootloader finished anti-rollback check + erase)
    print("[*] Waiting for rollback check + Flash erase...")
    if not wait_for(ser, "READY", 60,
                    "[!] Bootloader did not signal READY (rejected before erase?)."):
        ser.close(); sys.exit(1)

    # Step 10 — stream firmware
    print(f"[*] Sending {fw_size} bytes...")
    chunk_size = 256
    sent = 0
    while sent < fw_size:
        chunk = firmware[sent : sent + chunk_size]
        ser.write(chunk)
        sent += len(chunk)
        line = ser.readline().decode(errors="ignore").strip()
        pct  = int(sent * 100 / fw_size)
        print(f"\r    [{pct:3d}%]  {sent}/{fw_size} bytes   {line}", end="", flush=True)
    print()

    # Step 11 — wait for completion. Check [FAIL] first: the board also reboots
    # after a CRC/signature rejection, so "Rebooting" alone is not success.
    print("[*] Waiting for verification + flash confirmation...")
    deadline = time.time() + 15
    verified = False
    failed   = False
    while time.time() < deadline:
        line = ser.readline().decode(errors="ignore").strip()
        if line:
            print(f"    Board: {line}")
        if "[FAIL]" in line:
            failed = True
            break
        if "successfully" in line:
            verified = True
            break

    ser.close()

    if failed:
        print("\n[!] Board REJECTED the image (see [FAIL] above). The application "
              "Flash was already erased, so the board has no bootable app — fix "
              "the cause and retry. Common causes: wrong signing key vs. the public "
              "key compiled into the bootloader, or a version below the installed one.")
        sys.exit(1)
    if not verified:
        print("\n[!] No confirmation received — verify manually before assuming success.")
        sys.exit(1)

    print("\n[+] Done! Signature verified on-device. The board is rebooting with the new firmware.")


if __name__ == "__main__":
    main()
