/*
 * Flash-region override for the bootloader-hosted application.
 *
 * The RP2350 SDK's default linker script pulls the flash MEMORY region from a
 * generated file named "pico_flash_region.ld".  We override just that one
 * file (via pico_add_linker_script_override_path in CMakeLists.txt) so the
 * rest of the modern modular linker script stays intact.
 *
 * ORIGIN is shifted up by the bootloader's reserved region (128 KiB), so this
 * image is linked to run from 0x10020000.  This MUST match PROGRAM_OFFSET in
 * the bootloader (bootloader.c).
 *
 *   0x10000000            start of flash (bootloader lives here)
 *   0x10000000 + 128 KiB  start of application  <-- ORIGIN below
 *   Pico 2 flash size     4 MiB total
 */

FLASH(rx) : ORIGIN = 0x10000000 + 128k, LENGTH = 4096k - 128k
