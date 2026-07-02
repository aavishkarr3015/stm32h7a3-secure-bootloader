# System Block Diagram — Bootloader + Application + Flash Tool

## 1. Memory Map (STM32H7A3ZITXQ, 2MB Flash)

```
0x08000000 +----------------------------------+
           |   BOOTLOADER  (128 KB)          |  ← Bootloader project
           |   sectors 0-7  (16KB each)       |     never changes
0x08020000 +----------------------------------+
           |   APPLICATION (1920 KB)          |  ← Application project
           |   sectors 8-127                  |     gets reflashed
0x081FFFFF +----------------------------------+
```

---

## 2. Power-On / Reset Flow (the big picture)

```
                    ┌─────────────┐
                    │  Power on / │
                    │   RESET     │
                    └──────┬──────┘
                           ▼
                ┌─────────────────────┐
                │   BOOTLOADER runs    │
                │   (0x08000000)       │
                └──────────┬──────────┘
                           ▼
                ┌─────────────────────────┐
                │ BSP_LED_Init, BSP_PB_Init│
                │ BSP_COM_Init (UART 115200)│
                └──────────┬──────────────┘
                           ▼
                ┌─────────────────────────┐
                │      BL_Run()            │
                │  print banner, blink LED │
                │  3 sec countdown         │
                └──────────┬──────────────┘
                           ▼
                  ┌────────────────┐
                  │ USER button     │
                  │ held during     │
                  │ countdown?      │
                  └───┬─────────┬───┘
                 NO   │         │  YES
          ┌───────────┘         └────────────┐
          ▼                                   ▼
┌──────────────────────┐          ┌─────────────────────────┐
│  BL_ValidateApp()      │          │     BL_UpdateMode()      │
│  check SP + reset addr │          │  password → receive fw   │
│  at 0x08020000         │          │  verify → flash → reboot │
└──────────┬─────────────┘          └────────────┬────────────┘
           ▼                                      ▼
   ┌───────────────┐                    ┌──────────────────┐
   │ valid app?     │                    │ See section 3     │
   └───┬───────┬───┘                    │ below              │
  YES  │       │ NO                     └──────────────────┘
       ▼       ▼
┌────────────┐ ┌──────────────────┐
│BL_JumpToApp()│ │ blink LED_RED     │
│ VTOR=0x08020000│ forever          │
│ jump to app  │ │ (no valid app)    │
└──────┬───────┘ └──────────────────┘
       ▼
┌──────────────────────┐
│   APPLICATION runs     │
│   (0x08020000)         │
│   SCB->VTOR set again  │
│   blinks LED_GREEN      │
│   prints over UART      │
└──────────────────────┘
```

---

## 3. Update Mode Flow

```
┌─────────────────────────────┐
│      BL_UpdateMode()          │
│  printf "FIRMWARE UPDATE MODE"│
│  printf "Enter password: "    │
└──────────────┬───────────────┘
               ▼
┌─────────────────────────────────────┐
│        BL_ReadPassword()              │
│                                        │
│  1. Drain stale RX FIFO bytes          │
│  2. Loop: poll RXNE register bit       │
│     wait for byte from UART            │
│  3. Read byte from RDR register        │
│  4. If '\r'/'\n' → stop, else store    │
└──────────────┬─────────────────────────┘
               ▼
     ┌───────────────────┐
     │ strcmp(pw, "admin123")│
     └────┬───────────┬────┘
     MATCH│           │NO MATCH
          ▼           ▼
┌──────────────┐  ┌─────────────────┐
│ "OK accepted" │  │ "FAIL" → reboot  │
│ proceed to     │  │                  │
│ receive firmware│  └─────────────────┘
└──────┬─────────┘
       ▼
┌──────────────────────────┐
│  BL_ReceiveAndFlash()            │
│  1. recv size/ver/crc32/sig(64B) │
│  2. anti-rollback check          │
│  3. BL_EraseApp() Bank1+Bank2    │
│  4. print "READY"                │
│  5. loop: recv 256B chunks       │
│     → HAL_FLASH_Program()        │
│  6. verify CRC32 + ECDSA sig     │
│  7. write metadata → reboot      │
└────────────────────────────┘
```

---

## 4. PC Side — `flash_tool.py`

```
┌────────────────────────────┐
│   python flash_tool.py        │
│   COM3 Application.bin        │
└──────────────┬────────────────┘
               ▼
   ┌────────────────────────┐
   │ open serial port COM3    │
   │ readline() loop           │
   │ wait for "Enter password" │
   └──────────────┬────────────┘
                  ▼
        [YOU hold button + RESET]
                  ▼
   ┌────────────────────────┐
   │ found "Enter password"   │
   │ → input() prompts you     │
   └──────────────┬────────────┘
                  ▼
   ┌────────────────────────┐
   │ ser.write(pw + "\r\n")    │  ← sends bytes over UART
   └──────────────┬────────────┘
                  ▼
   ┌────────────────────────┐
   │ wait for "[OK]" or       │
   │ "[FAIL]" in board output │
   └──────────────┬────────────┘
                  ▼
   ┌────────────────────────┐
   │ send 4-byte size          │
   │ wait "READY"              │
   │ send 256B chunks           │
   │ wait "successfully"       │
   └────────────────────────┘
```

