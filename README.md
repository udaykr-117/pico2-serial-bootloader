# Pico 2 (RP2350) Serial Bootloader

A custom UART serial bootloader for the Raspberry Pi Pico 2, plus a test
application that is uploaded into it over serial: the bootloader sits at the
start of flash, receives an Intel-HEX image over UART, writes it into a
reserved flash region above itself, and jumps into it.

Targets the **plain Pico 2** (`PICO_BOARD=pico2`). The onboard LED (GP25) is
a normal GPIO on this board.

```
flash:  0x10000000  ┌─────────────────────────┐
                    │  bootloader (this repo) │   ~18 KB used
                    │  128 KiB reserved region│
        0x10020000  ├─────────────────────────┤ ← PROGRAM_OFFSET / app ORIGIN
                    │  application (uploaded  │
                    │  over serial by loader) │
        0x10400000  └─────────────────────────┘   4 MiB total
```

## Layout

```
pico2_bootloader/
├── bootloader/          standard pico2 project, lives at 0x10000000
│   ├── bootloader.c
│   └── CMakeLists.txt
└── application/         standard pico2 project, linked to 0x10020000
    ├── application.c
    ├── pico_flash_region.ld   flash ORIGIN offset override
    ├── Python_loader.py       serial uploader
    └── CMakeLists.txt
```

> **Keep in sync:** `PROGRAM_OFFSET` in `bootloader/bootloader.c` (128 KiB) must
> equal the ORIGIN offset in `application/pico_flash_region.ld`.

## Boot flow

1. RP2350 bootROM finds the bootloader's vector table at flash start and runs it.
2. Bootloader checks the **force-bootloader** conditions:
   - **GP14 held low** at reset, or
   - the application set the watchdog-scratch "return to loader" flag.
3. If not forced, and the application's vector table looks sane (SP in SRAM,
   reset vector in the app's flash region with the Thumb bit set), it sets
   VTOR, sets SP, and branches straight to the app's reset vector. This call
   never returns; if the sanity check fails, execution falls through into the
   serial download loop.
4. In the download loop it receives an Intel-HEX image over UART, writes it
   to flash (programming the first page last, so a valid-looking vector
   table only appears once the whole image is written), then does the same
   validate-and-jump live, immediately — no reset needed.

The application blinks the onboard LED (GP25, `PICO_DEFAULT_LED_PIN`) and
prints `"alive"` once a second over UART0. Pulling **GP14 low** while it runs
sets the watchdog-scratch flag and reboots back into the bootloader for
re-flashing.

## Wiring (CP2102 USB-UART ↔ Pico 2)

| CP2102 | Pico 2 |
| --- | --- |
| RX | GP0 (UART0 TX) |
| TX | GP1 (UART0 RX) |
| GND | GND |

UART: **115200 8N1**. Force-bootloader / return-to-bootloader button (optional):
a switch from **GP14 to GND**.

## Build

Both are ordinary `pico2` SDK projects. Use the Raspberry Pi Pico VS Code
extension (open each folder, "Compile"), or the command line. The commands
below use the toolchain the VS Code extension installs under `~/.pico-sdk`:

```bash
# from the Git-Bash shell; adjust versions if yours differ
export PATH="$HOME/.pico-sdk/cmake/v4.3.4/bin:$HOME/.pico-sdk/ninja/v1.13.2:$PATH"
NINJA="$HOME/.pico-sdk/ninja/v1.13.2/ninja.exe"

# bootloader
cd bootloader
cmake -S . -B build -G Ninja -DCMAKE_MAKE_PROGRAM="$NINJA"
cmake --build build      # -> build/pico2_bootloader.uf2

# application
cd ../application
cmake -S . -B build -G Ninja -DCMAKE_MAKE_PROGRAM="$NINJA"
cmake --build build      # -> build/pico2_application.hex  (+ .bin, .map)
```

> **Why the application has no `.uf2`:** `picotool`'s UF2 packaging rejects
> images whose flash ORIGIN is not `0x10000000` (a picotool limitation for
> offset images — it does not affect the flash image itself). The application
> is delivered over serial as a `.hex`, so the build intentionally produces
> only `.hex`/`.bin`/`.map` via plain `objcopy`.

## Flash the bootloader (once)

1. Hold **BOOTSEL** and plug in the Pico 2 (it appears as a USB drive), then:

   ```bash
   picotool load -x bootloader/build/pico2_bootloader.uf2
   ```

   or simply drag `pico2_bootloader.uf2` onto the `RP2350` USB drive.

## Upload the application over serial

Install pyserial once: `pip install pyserial`. Then, with the CP2102 wired up:

```bash
cd application
python Python_loader.py COM5 build/pico2_application.hex
```

Replace `COM5` with your CP2102's port (Device Manager on Windows, or
`/dev/ttyUSB0` on Linux). The loader primes the bootloader into a known state,
streams the hex file (resending each line until its checksum passes), and the
bootloader jumps into the application automatically at end-of-file. You
should see `application running` followed by `alive` once a second.

To re-flash: pull GP14 low (returns to the bootloader) and run the loader again.

## Credit

Built on [V. Hunter Adams' embedded systems course](https://ece4760.github.io/) —
ported the UART/flash-write logic and jump technique, reworked for RP2350's
different boot architecture.
