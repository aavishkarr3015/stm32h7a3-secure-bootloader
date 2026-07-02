# STM32H7A3 Secure Bootloader — Signed Firmware

This bootloader will only boot an application image that is **authentic** (signed
by the holder of the private key) and **intact** (CRC + signature match). It is a
verify-only secure boot: the device holds the public key, the private key never
touches the device.

---

## 1. Trust model at a glance

```
   OFFLINE (secure signing host)                ON-DEVICE (bootloader)
   ─────────────────────────────                ──────────────────────
   keys/fw_private.pem  ── sign ──►  signature ──► uECC_verify(public key)
        (root of trust)                              ▲
   keys/fw_public.pem ── generate ──► bl_public_key.h ┘  (compiled in)
```

* **Algorithm:** ECDSA over NIST P-256 (secp256r1) with SHA-256.
* **Signed message:** `LE32(fw_version) || LE32(fw_size) || image_bytes`.
  Binding version and size into the signature blocks replay/rollback and
  length-extension tricks.
* **Library:** [micro-ecc](https://github.com/kmackay/micro-ecc) (BSD-2),
  vendored under `Bootloader/Core/Crypto/micro-ecc/`. SHA-256 is our own
  `bl_sha256.c` (verified against the FIPS 180-4 vectors).

A signature is verified **twice**:
1. **At flash time** — before the new image is "committed" (metadata written).
2. **At every boot** — before the bootloader jumps. This is the real guarantee:
   even an attacker who writes Flash directly (debugger, glitching the update)
   cannot run code without the private key.

---

## 2. Flash layout

STM32H7A3xxQ is **dual-bank**: two independent 1 MB banks, each with 128
sectors of 8 KB. (This is specific to the H7A3/H7B3 subfamily — verified
against this device's own CMSIS header. Other H7 parts like H743/753 use a
different geometry, 128 KB sectors with 256-bit flash words — don't assume one
applies to the other.) Sector numbering is bank-relative, so anything spanning
the bank boundary requires two separate erase calls; getting that wrong
silently leaves one bank's sectors unerased, and programming into unerased
Flash produces an uncorrectable ECC error on readback (a precise BusFault) —
this bit us once during development, see the git history for `bootloader.h`.

```
0x08000000  ┌─────────────────────────┐  Bank 1, sectors 0-15
            │  Bootloader              │  128 KB  (RDP/WRP protected in prod)
0x08020000  ├─────────────────────────┤  Bank 1, sectors 16-127
            │  Application code        │  896 KB
0x08100000  ├─────────────────────────┤  Bank 2, sectors 0-126
            │  Application code        │  1016 KB
0x081FE000  ├─────────────────────────┤  Bank 2, sector 127 (last sector)
            │  Metadata                 │  8 KB    magic/ver/size/crc/SIGNATURE
0x081FFFFF  └─────────────────────────┘
```

The metadata record (`BL_FwMetadata_t`, 96 bytes = 6 flash words) is the commit
point. It is erased at the start of every update and (re)written only after the
image passes CRC **and** signature checks. Any interruption leaves the metadata
erased → the board reports `BL_NO_APP` and refuses to boot, never a half-image.

The application linker script (`Application/STM32H7A3ZITXQ_FLASH.ld`) is capped
at 1912 KB so a build can never overlap the metadata sector.

---

## 3. One-time setup

```bash
pip install pyserial ecdsa
python tools/secure_keys.py generate     # creates keys/ + bl_public_key.h
```

This writes:
* `keys/fw_private.pem` — **the root of trust. Keep secret, never commit.**
  (`keys/` and `*.pem` are in `.gitignore`.)
* `keys/fw_public.pem`
* `Bootloader/Core/Crypto/bl_public_key.h` — the public key compiled into the
  bootloader. Rebuild + reflash the bootloader after generating/rotating keys.

The header prints a SHA-256 fingerprint of the public key; record it so you can
confirm which key a given bootloader build trusts (`python tools/secure_keys.py
fingerprint`).

---

## 4. STM32CubeIDE build integration (bootloader project)

Add the crypto sources and the required define:

1. **Source location** — Project ▸ Properties ▸ C/C++ General ▸ Paths and
   Symbols ▸ *Source Location* ▸ add `Core/Crypto` (it compiles
   `bl_sha256.c`, `bl_crypto.c`, and `micro-ecc/uECC.c`).
2. **Include paths** — add `Core/Crypto` and `Core/Crypto/micro-ecc`.
3. **Symbol** — add `uECC_PLATFORM=0` (= `uECC_arch_other`, portable C, no asm).
   Without it micro-ecc auto-selects ARM assembly; the portable C path is the
   conservative, known-good choice and verify still runs in a few ms on the M7.

> The application project needs **no** crypto changes — signing happens offline
> on the host.

---

## 5. Building and flashing an application

```bash
# 1. Build the application, produce a .bin
arm-none-eabi-objcopy -O binary Application/Debug/Application.elf \
                                Application/Debug/Application.bin

# 2. Hold USER, reset the board to enter update mode, then:
python flash_tool.py COM3 Application/Debug/Application.bin --fw-version 2
```

`flash_tool.py` signs the image with `keys/fw_private.pem` and streams
`size · version · crc32 · signature · image`. The board verifies CRC + signature
on-device and only then commits. `--fw-version` must be **>= the version already
installed** (anti-rollback) — bump it for each release.

After this change, any previously flashed (unsigned, v1-CRC-only) image will be
rejected at boot with `BL_BAD_SIG`; reflash once with the signed tool.

---

## 6. Anti-rollback

The metadata stores `fw_version`. On update the bootloader reads the installed
version *before erasing* and rejects anything lower, so a captured-but-valid old
signed image cannot be replayed to downgrade past a fixed vulnerability.

> **Limitation:** the floor lives in rewritable Flash. An attacker with physical
> Flash-write access could erase it. For hardware-strength rollback protection,
> back the counter with an **OTP word or option byte** (one-way). See §7.

---

## 7. Production hardening checklist (hardware / provisioning)

These are deliberately **not** automated here because they are one-way and can
brick a board if misapplied — do them in your provisioning step once validated:

- [ ] **RDP Level 1** (readout protection) so the bootloader/keys can't be dumped
      and so Flash is mass-erased on a debug-attach attempt. Consider **Level 2**
      (permanent, debug fused off) only for final production — it is irreversible.
- [ ] **WRP** (write protection) on bootloader sectors 0-7 so field updates can
      never overwrite the bootloader itself.
- [ ] **Secure private-key storage** — sign on an offline box or HSM; never keep
      `fw_private.pem` on a networked/dev machine for production keys.
- [ ] **OTP-backed anti-rollback counter** for true downgrade protection (§6).
- [ ] **Change the update password** (`BL_UPDATE_PASSWORD` in `bootloader.h`) —
      it is a coarse "who may attempt an update" gate; the signature is the real
      authenticity control, but don't ship the default.
- [ ] **Strip verbose UART logging** (build with a `BL_PRODUCTION` flag, or remove
      the progress/diagnostic `printf`s) to reduce attack surface and speed updates.
- [ ] **Disable / fuse the debug interface** for final units.
- [ ] **Watchdog (IWDG)** armed across the update so a hang reboots cleanly into
      the (appless) bootloader rather than wedging.

---

## 8. Key rotation

Rotating the root key means every fielded device pinned to the old public key
will reject firmware signed with the new key. Plan for it: ship a bootloader that
trusts the new key (or both) before distributing firmware signed by it. To
rotate locally: delete `keys/fw_private.pem`, re-run `secure_keys.py generate`,
rebuild + reflash the bootloader, then re-sign applications.

---

## 9. Files

| File | Role |
|------|------|
| `Bootloader/Core/Crypto/bl_sha256.{c,h}` | SHA-256 (FIPS 180-4) |
| `Bootloader/Core/Crypto/bl_crypto.{c,h}` | Verify glue: hash + `uECC_verify` |
| `Bootloader/Core/Crypto/bl_public_key.h` | **Generated** embedded public key |
| `Bootloader/Core/Crypto/micro-ecc/` | Vendored ECDSA library (BSD-2) |
| `Bootloader/Core/Src/bootloader.c` | Validate/commit logic, metadata |
| `tools/secure_keys.py` | Keygen + public-key header generation |
| `flash_tool.py` | Sign + upload over UART |
| `keys/` | Keypair (git-ignored) — **protect the private key** |
