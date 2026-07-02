# STM32H7A3 Secure Bootloader — ECDSA-P256 Signed Firmware Update over UART

A minimal, production-oriented secure bootloader for the STM32H7A3ZITXQ that will only boot firmware images signed with your private key. The signature is verified **twice**: at flash time (before committing) and at every subsequent boot — so even an attacker with direct Flash write access cannot run unsigned code.

---

## What it does

- **ECDSA-P256 (secp256r1) + SHA-256** firmware authentication — the device holds only the public key; the private key never touches it
- **CRC32 integrity check** as a fast pre-filter before the cryptographic verify
- **Anti-rollback** — rejects firmware versions below the currently installed one
- **Atomic update** — the image is committed (metadata written) only after both CRC32 and signature pass; any interrupted update leaves the board safely appless rather than half-flashed
- **Dual-bank aware** — correctly erases both Flash banks on the H7A3's 2 × 1 MB layout

---

## Hardware

| Item | Detail |
|------|--------|
| MCU | STM32H7A3ZITXQ |
| Board | NUCLEO-H7A3ZI-Q (or compatible) |
| Debug / UART | ST-LINK v3 onboard, USB-VCP at **115200 baud** |
| Entry to update mode | Hold **USER button** during power-on / reset |

---

## Quick start

### 1. Install host tools

```bash
pip install pyserial ecdsa
```

### 2. Generate the signing keypair (one time only)

```bash
python tools/secure_keys.py generate
```

This creates `keys/fw_private.pem` (your root of trust — keep it secret, never commit it) and `keys/fw_public.pem`, and writes the public key into `Bootloader/Core/Crypto/bl_public_key.h`.

### 3. Build both projects in STM32CubeIDE

Open the workspace at the repo root. Build **Bootloader** first, then **Application**.

### 4. Flash the bootloader

Use STM32CubeIDE or STM32CubeProgrammer to flash `Bootloader/Debug/Bootloader.elf` once. The bootloader lives in the first 128 KB of Flash and is never overwritten by firmware updates.

### 5. Upload a signed firmware image

```bash
python flash_tool.py COM3 Application/Debug/Application.bin --fw-version 1
```

Hold the USER button and reset the board before running this command to enter update mode. Replace `COM3` with your actual port. Increment `--fw-version` on each release.

---

## Project structure

```
bootloader_test/
├── Bootloader/              # STM32CubeIDE project — the bootloader itself
│   └── Core/
│       ├── Src/bootloader.c # Validate / update / jump logic
│       └── Crypto/          # SHA-256, ECDSA-P256 (micro-ecc), public key header
├── Application/             # STM32CubeIDE project — the application being signed
├── tools/
│   ├── secure_keys.py       # Keypair generation + public-key header generation
│   └── test_tamper.py       # Negative test: verifies the board rejects tampered images
├── flash_tool.py            # Signs and uploads firmware over UART
├── docs/SECURE_BOOT.md      # Full trust model, flash layout, production hardening
├── SYSTEM_DIAGRAM.md        # Boot flow and update mode ASCII diagrams
└── keys/                    # Gitignored — your private key lives here
```

---

## Security model

The bootloader embeds only the **public key** (compiled into `bl_public_key.h`). Firmware is signed offline with `flash_tool.py` using the private key in `keys/`. See [`docs/SECURE_BOOT.md`](docs/SECURE_BOOT.md) for:

- Full trust model diagram
- Exact Flash layout (Bank 1 + Bank 2, metadata sector)
- Anti-rollback design and its limitations
- **Production hardening checklist** (RDP, WRP, password change, HSM key storage, debug fuse, watchdog)
- Key rotation procedure

> The update password (`admin123` in `bootloader.h`) is a coarse "who may attempt an update" gate — change it before deploying. The real authenticity guarantee is the ECDSA signature; an attacker who guesses the password still cannot flash unsigned firmware.

---

## Running the tamper test

Verifies that the board correctly rejects a tampered image even when the CRC32 passes (because the CRC is recomputed over the tampered bytes):

```bash
python tools/test_tamper.py COM3 Application/Debug/Application.bin
```

Expected result: `[FAIL] Signature INVALID — image NOT activated.`

---

## Memory map

```
0x08000000  ┌─────────────────────────┐  Bank 1, sectors 0-15
            │  Bootloader              │  128 KB
0x08020000  ├─────────────────────────┤  Bank 1, sectors 16-127
            │  Application code        │  896 KB
0x08100000  ├─────────────────────────┤  Bank 2, sectors 0-126
            │  Application code        │  1016 KB
0x081FE000  ├─────────────────────────┤  Bank 2, sector 127
            │  Firmware metadata        │  8 KB  (magic / ver / size / crc32 / signature)
0x081FFFFF  └─────────────────────────┘
```

---

## License

| Component | License |
|-----------|---------|
| Bootloader and host tools (this repo) | MIT |
| `Bootloader/Core/Crypto/micro-ecc/` | BSD 2-Clause |
| STM32H7xx HAL / CMSIS drivers | ST permissive license (see `Drivers/*/LICENSE.txt`) |
