"""
test_tamper.py — ONE-OFF negative test: send a genuine signature for the
ORIGINAL image, but actually transmit a TAMPERED image.

This is the scenario the signature exists to catch: CRC32 alone only checks
"did the bytes that arrived match what was claimed to be sent" — it says
nothing about authenticity. Here the CRC32 is recomputed over the tampered
bytes that are actually sent, so it WILL match (CRC32 passes). The signature,
however, was computed over the original (different) bytes, so SHA256(header +
tampered_bytes) != SHA256(header + original_bytes), and BL_Crypto_VerifyDigest
must reject it.

Expected board output: CRC32 matches, then "[FAIL] Signature INVALID — image
NOT activated."

Usage:
    python tools/test_tamper.py COM3 Application/Debug/Application.bin
"""
import sys
import struct
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from flash_tool import sign_image, wait_for, read_password
import serial

DEFAULT_KEY = Path(__file__).resolve().parent.parent / "keys" / "fw_private.pem"


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        sys.exit(1)
    port, fw_path = sys.argv[1], Path(sys.argv[2])

    original = fw_path.read_bytes()
    fw_version = 1

    # Sign the ORIGINAL bytes (this is the "genuine signature").
    signature = sign_image(original, fw_version, DEFAULT_KEY)

    # But actually SEND a tampered copy (one bit flipped well inside the image).
    tampered = bytearray(original)
    tampered[1234] ^= 0x01
    tampered = bytes(tampered)

    fw_size  = len(tampered)
    fw_crc32 = zlib.crc32(tampered) & 0xFFFFFFFF  # CRC of what we ACTUALLY send

    print(f"[*] Original size={len(original)} tampered size={fw_size}")
    print(f"[*] Signature is genuine, computed over the ORIGINAL bytes.")
    print(f"[*] CRC32 (of tampered bytes, what we actually send): 0x{fw_crc32:08X}")
    print("[*] Expect: CRC32 passes (matches what we sent), signature FAILS.\n")

    ser = serial.Serial(port, baudrate=115200, timeout=5)
    time.sleep(0.5)

    if not wait_for(ser, "Enter password", 60, "[!] no password prompt"):
        sys.exit(1)
    password = read_password("[*] Enter password: ")
    ser.write((password + "\r\n").encode())

    deadline = time.time() + 10
    while time.time() < deadline:
        line = ser.readline().decode(errors="ignore").strip()
        if line: print(f"    Board: {line}")
        if "[OK] Password accepted" in line: break
        if "[FAIL]" in line: ser.close(); sys.exit(1)

    if not wait_for(ser, "Waiting for firmware size", 10, "[!] no size prompt"): sys.exit(1)
    ser.write(struct.pack("<I", fw_size))
    if not wait_for(ser, "Waiting for version", 10, "[!] no version prompt"): sys.exit(1)
    ser.write(struct.pack("<I", fw_version))
    if not wait_for(ser, "Waiting for CRC32", 10, "[!] no crc prompt"): sys.exit(1)
    ser.write(struct.pack("<I", fw_crc32))
    if not wait_for(ser, "Waiting for signature", 10, "[!] no sig prompt"): sys.exit(1)
    ser.write(signature)

    if not wait_for(ser, "READY", 60, "[!] board never said READY"): sys.exit(1)

    print(f"[*] Sending {fw_size} TAMPERED bytes...")
    sent = 0
    while sent < fw_size:
        chunk = tampered[sent:sent + 256]
        ser.write(chunk)
        sent += len(chunk)
        line = ser.readline().decode(errors="ignore").strip()
        print(f"\r    {sent}/{fw_size}   {line}", end="", flush=True)
    print()

    print("[*] Waiting for verification result...")
    deadline = time.time() + 15
    while time.time() < deadline:
        line = ser.readline().decode(errors="ignore").strip()
        if line: print(f"    Board: {line}")
        if "[FAIL]" in line:
            print("\n[+] EXPECTED RESULT: board rejected the tampered image.")
            ser.close(); return
        if "successfully" in line:
            print("\n[!] UNEXPECTED: board accepted a tampered image! This is a bug.")
            ser.close(); sys.exit(1)

    print("\n[!] No clear result observed — check board output above.")
    ser.close()


if __name__ == "__main__":
    main()
