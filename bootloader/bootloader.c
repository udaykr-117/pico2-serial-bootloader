/**
 * Serial bootloader for the Raspberry Pi Pico 2 (RP2350).
 *
 * Sits at the start of flash, receives an Intel-HEX image over UART, writes
 * it into a reserved flash region above itself, and jumps into it.
 *
 *   - No second-stage bootloader (boot2): the application's flash origin is
 *     offset by PROGRAM_OFFSET instead of a 256-byte boot2 slot.
 *   - The jump is a hand-written VTOR-set/SP-set/branch sequence using the
 *     Cortex-M33 VTOR alias (M33_VTOR_OFFSET). VTOR physically lives at the
 *     same 0xE000ED08 address on every Cortex-M core.
 *   - Since there's no bootROM validation, this bootloader does its own
 *     lightweight sanity check on the application's vector table before
 *     jumping: the initial stack pointer must point into SRAM, and the
 *     reset vector must point into the application's flash region with the
 *     Thumb bit set. This isn't a cryptographic check -- it exists only to
 *     avoid vectoring into blank/erased flash (reads back as an SP of
 *     0xFFFFFFFF, which fails the check).
 *
 * Wiring (CP2102 USB-UART <-> Pico 2):
 *     Pico GP0 (UART0 TX) -> CP2102 RX
 *     Pico GP1 (UART0 RX) -> CP2102 TX
 *     GND                 -> GND
 * Hold GP14 low at reset to force the download loop even when a valid
 * application is already present.
 */

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/dma.h"
#include "hardware/uart.h"
#include "hardware/flash.h"
#include "hardware/watchdog.h"
#include "hardware/regs/m33.h"   // M33_VTOR_OFFSET

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

// Force-bootloader input: hold low at reset to stay in the download loop.
#define BOOTLOAD_PIN 14

// UART configuration (wired CP2102: 115200 8N1)
#define UART_ID     uart0
#define BAUD_RATE   115200
#define DATA_BITS   8
#define STOP_BITS   1
#define PARITY      UART_PARITY_NONE
#define UART_TX_PIN 0
#define UART_RX_PIN 1

// Length of our line buffer (bytes)
#define BUFFER_LEN 44

// Flash geometry
#define SECTOR_SIZE FLASH_SECTOR_SIZE   // 4096
#define PAGE_SIZE   FLASH_PAGE_SIZE     // 256

// Reserved bootloader region.  The application is placed at this offset in
// flash.  This MUST match ORIGIN in the application's pico_flash_region.ld
// (0x10000000 + PROGRAM_OFFSET).  128 KiB reserved for the bootloader.
#define PROGRAM_OFFSET (128u * 1024u)

// Absolute flash address of the application's vector table (start of image).
#define APP_START_ADDR (XIP_BASE + PROGRAM_OFFSET)
#define APP_END_ADDR   (XIP_BASE + PICO_FLASH_SIZE_BYTES)

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------

// For keeping track of where we are in programming/erasing flash
uint32_t programming_address;
uint32_t erasure_address;

// Line buffers
char line_buffer[BUFFER_LEN] = {0x00};
char dest_buffer[BUFFER_LEN] = {0x00};

// DMA channels
int dma_chan_1;   // Performs checksum
int dma_chan_2;   // Clears ascii buffer
int dma_chan_3;   // Clears flashbuffer
int dma_chan_4;   // Copies flashbuffer to first_page_buffer

// For counting characters received
int char_count;

// For zeroing-out receive buffer
char zeroval = 0x00;

// Parsed hexline fields
unsigned char num_bytes;
unsigned short address;
unsigned char hextype;
char data_buffer[16] = {0};
unsigned char checksum;

// Flash memory buffer and index
unsigned char flashbuffer[PAGE_SIZE] = {0};
unsigned char flashdex = 0;

// We program the first page LAST so the vector table (and thus a "valid"
// result from applicationLooksValid()) only appears once the whole
// application has actually been written.
unsigned char first_page = 0;
unsigned char first_page_buffer[PAGE_SIZE] = {0};

// Set once we've seen the first Extended-Linear-Address record.  A large
// image crosses several 64 KiB boundaries, so objcopy emits multiple type-04
// records; only the first marks the start of the file.  We ignore the address
// they carry (writes are sequential and the image is gap-free), so subsequent
// type-04 records must NOT reset the programming pointer.
unsigned char file_started = 0;

// ---------------------------------------------------------------------------
// UART line acquisition (the only place UART input happens)
// ---------------------------------------------------------------------------

// Retrieve and buffer a line (ASCII).
void getLine(char *buffer) {

    // Clear the buffer (DMA for speed)
    dma_channel_set_write_addr(dma_chan_2, buffer, true);
    dma_channel_wait_for_finish_blocking(dma_chan_2);

    // Count characters as we receive them
    char_count = 0;

    // Buffer a single character at a time (the first one is a colon,
    // throw it away).
    char ch;
    do {
        ch = uart_getc(UART_ID);
    } while (ch != ':');

    // For as long as we don't see a newline or carriage return . . .
    do {
        ch = uart_getc(UART_ID);
        *buffer++ = ch;
        char_count += 1;
    } while ((ch != '\n') && (ch != '\r'));

    // Null-terminate the string
    *buffer++ = 0;
}

// Transforms line from ASCII to binary representation.
void transformLine(char *buffer) {

    int i;
    char top;
    char bottom;

    // Each character is a nibble, so loop to half the number of characters
    // that we counted.
    for (i = 0; i < (char_count >> 1); i++) {

        if (buffer[i << 1] < 'A') top = buffer[i << 1] - '0';
        else top = buffer[i << 1] - 'A' + 10;

        if (buffer[(i << 1) + 1] < 'A') bottom = buffer[(i << 1) + 1] - '0';
        else bottom = buffer[(i << 1) + 1] - 'A' + 10;

        buffer[i] = (top << 4) | bottom;
    }

    // Zero-out the rest of the buffer
    while (i < BUFFER_LEN) {
        buffer[i] = 0x00;
        i += 1;
    }
}

// Performs a checksum on the received hex line using the DMA sniffer.
int checkLine(char *source_buffer, char *destination_buffer) {

    // Reset the sniff register to zero
    dma_sniffer_set_data_accumulator(0x00000000);

    // Reset DMA read and write addresses, trigger and wait for finish
    dma_channel_set_read_addr(dma_chan_1, source_buffer, false);
    dma_channel_set_write_addr(dma_chan_1, destination_buffer, true);
    dma_channel_wait_for_finish_blocking(dma_chan_1);

    // Return 2's complement of LSB of checksum. If zero, check passed.
    return ((~(dma_hw->sniff_data) + 0x1) & 0x000000FF);
}

// Parse the verified line into length, address, type, data, and checksum.
void parseLine(char *buffer) {

    int i;

    num_bytes = buffer[0];
    address = (buffer[1] << 8) | buffer[2];
    hextype = buffer[3];

    for (i = 0; i < num_bytes; i++) {
        data_buffer[i] = buffer[i + 4];
    }

    checksum = buffer[num_bytes + 4];
}

// Acquire a single hexline. Return 1 if valid, 0 if checksum failed.
int acquireLine(char *source_buffer, char *destination_buffer) {

    int valid;

    // "Please send me a line"
    uart_putc(UART_ID, 'A');

    getLine(source_buffer);
    transformLine(source_buffer);
    valid = checkLine(source_buffer, destination_buffer);

    if (!valid) {
        // "Advance your line counter"
        uart_putc(UART_ID, 'B');
        parseLine(destination_buffer);
        return 1;
    } else {
        return 0;
    }
}

// ---------------------------------------------------------------------------
// Flash programming state machine
// ---------------------------------------------------------------------------

// Initializes erasure/programming addresses, clears the flashbuffer, and
// erases the first sector of the application region.
static inline void handleFileStart() {

    erasure_address = PROGRAM_OFFSET;
    programming_address = PROGRAM_OFFSET;

    // Clear the flashbuffer
    dma_channel_set_write_addr(dma_chan_3, flashbuffer, true);
    dma_channel_wait_for_finish_blocking(dma_chan_3);

    flashdex = 0;

    // Erase the first sector (4096 bytes)
    flash_range_erase(erasure_address, SECTOR_SIZE);
    erasure_address += SECTOR_SIZE;
}

// Buffer received data into the flashbuffer.  When a page fills, program it
// to flash, erasing the next sector first if we have run past the erased
// region.  The very first page is stashed and written last.
static inline void handleData() {

    for (int i = 0; i < num_bytes; i++) {

        // Store a byte; flashdex overflows 255->0 to signal a full page.
        flashbuffer[flashdex++] = data_buffer[i];

        if (!flashdex) {

            if (programming_address < erasure_address) {

                if (first_page) {
                    // Stash the first page; program it last.
                    dma_channel_set_read_addr(dma_chan_4, flashbuffer, false);
                    dma_channel_set_write_addr(dma_chan_4, first_page_buffer, true);
                    dma_channel_wait_for_finish_blocking(dma_chan_4);
                    first_page = 0;
                } else {
                    flash_range_program(programming_address, flashbuffer, PAGE_SIZE);
                }

                programming_address += PAGE_SIZE;

                dma_channel_set_write_addr(dma_chan_3, flashbuffer, true);
                dma_channel_wait_for_finish_blocking(dma_chan_3);

            } else {
                // Need to erase the next sector before programming.
                flash_range_erase(erasure_address, SECTOR_SIZE);
                erasure_address += SECTOR_SIZE;

                flash_range_program(programming_address, flashbuffer, PAGE_SIZE);
                programming_address += PAGE_SIZE;

                dma_channel_set_write_addr(dma_chan_3, flashbuffer, true);
                dma_channel_wait_for_finish_blocking(dma_chan_3);
            }
        }
    }
}

// Write a partially-full final buffer at end-of-file.
static inline void writeLastBuffer() {

    if (programming_address < erasure_address) {
        flash_range_program(programming_address, flashbuffer, PAGE_SIZE);
    } else {
        flash_range_erase(erasure_address, SECTOR_SIZE);
        flash_range_program(programming_address, flashbuffer, PAGE_SIZE);
    }
}

// Program the stashed first page last.
static inline void writeFirstPage() {
    flash_range_program(PROGRAM_OFFSET, first_page_buffer, PAGE_SIZE);
}

// Lightweight sanity check on the application's vector table: initial SP
// must point into SRAM, and the reset vector must point into the
// application's flash region with the Thumb bit set.  Not a cryptographic
// check -- just enough to avoid vectoring into blank/erased flash (which
// reads back as an SP of 0xFFFFFFFF and fails this check).
static inline bool applicationLooksValid() {
    const uint32_t *app_vtable = (const uint32_t *) APP_START_ADDR;
    uint32_t app_sp = app_vtable[0];
    uint32_t app_reset = app_vtable[1];

    bool sp_ok = (app_sp >= SRAM_BASE) && (app_sp <= SRAM_END);
    bool reset_ok = (app_reset >= APP_START_ADDR) && (app_reset < APP_END_ADDR)
                    && (app_reset & 1u);   // Thumb bit must be set

    return sp_ok && reset_ok;
}

// Release resources before handing control to the application: disable
// interrupts and free up everything the bootloader claimed so the
// application starts from a clean slate.
static inline void cleanUp() {

    // Turn off interrupts (NVIC ICER, NVIC ICPR)
    hw_set_bits((io_rw_32 *) 0xe000e180, 0xFFFFFFFF);
    hw_set_bits((io_rw_32 *) 0xe000e280, 0xFFFFFFFF);

    dma_channel_cleanup(dma_chan_1);
    dma_channel_unclaim(dma_chan_1);
    dma_channel_cleanup(dma_chan_2);
    dma_channel_unclaim(dma_chan_2);
    dma_channel_cleanup(dma_chan_3);
    dma_channel_unclaim(dma_chan_3);
    dma_channel_cleanup(dma_chan_4);
    dma_channel_unclaim(dma_chan_4);

    dma_sniffer_disable();

    uart_puts(UART_ID, "Branching to application\r\n");
    uart_tx_wait_blocking(UART_ID);
    uart_deinit(UART_ID);
    gpio_deinit(BOOTLOAD_PIN);
}

// Set VTOR register, set stack pointer, and jump to the reset vector in the
// application.  Never returns.
static inline void handleBranch() {
    asm volatile (
    "mov r0, %[start]\n"
    "ldr r1, =%[vtable]\n"
    "str r0, [r1]\n"
    "ldmia r0, {r0, r1}\n"
    "msr msp, r0\n"
    "bx r1\n"
    :
    : [start] "r" (APP_START_ADDR), [vtable] "X" (PPB_BASE + M33_VTOR_OFFSET)
    :
    );
}

// ---------------------------------------------------------------------------
// DMA setup for the serial receive/checksum path
// ---------------------------------------------------------------------------

static void setupDma() {

    dma_chan_1 = dma_claim_unused_channel(true);
    dma_chan_2 = dma_claim_unused_channel(true);
    dma_chan_3 = dma_claim_unused_channel(true);
    dma_chan_4 = dma_claim_unused_channel(true);

    // Channel 1: copies line_buffer -> dest_buffer while the sniffer sums it.
    dma_channel_config c1 = dma_channel_get_default_config(dma_chan_1);
    channel_config_set_transfer_data_size(&c1, DMA_SIZE_8);
    channel_config_set_read_increment(&c1, true);
    channel_config_set_write_increment(&c1, true);
    dma_channel_configure(dma_chan_1, &c1, dest_buffer, line_buffer, BUFFER_LEN, false);

    // Channel 2: clears the ascii line buffer.
    dma_channel_config c2 = dma_channel_get_default_config(dma_chan_2);
    channel_config_set_transfer_data_size(&c2, DMA_SIZE_8);
    channel_config_set_read_increment(&c2, false);
    channel_config_set_write_increment(&c2, true);
    dma_channel_configure(dma_chan_2, &c2, line_buffer, &zeroval, BUFFER_LEN, false);

    // Sniffer performs a simple byte sum over channel 1.
    dma_sniffer_enable(dma_chan_1, 0x0F, true);
    hw_set_bits(&dma_hw->sniff_data, 0x0);

    // Channel 3: clears the flashbuffer.
    dma_channel_config c3 = dma_channel_get_default_config(dma_chan_3);
    channel_config_set_transfer_data_size(&c3, DMA_SIZE_8);
    channel_config_set_read_increment(&c3, false);
    channel_config_set_write_increment(&c3, true);
    dma_channel_configure(dma_chan_3, &c3, flashbuffer, &zeroval, PAGE_SIZE, false);

    // Channel 4: copies flashbuffer -> first_page_buffer.
    dma_channel_config c4 = dma_channel_get_default_config(dma_chan_4);
    channel_config_set_transfer_data_size(&c4, DMA_SIZE_8);
    channel_config_set_read_increment(&c4, true);
    channel_config_set_write_increment(&c4, true);
    dma_channel_configure(dma_chan_4, &c4, first_page_buffer, flashbuffer, PAGE_SIZE, false);
}

static void setupUart() {

    uart_init(UART_ID, BAUD_RATE);
    uart_set_format(UART_ID, DATA_BITS, STOP_BITS, PARITY);
    uart_set_fifo_enabled(UART_ID, false);   // character by character

    gpio_set_function(UART_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(UART_RX_PIN, GPIO_FUNC_UART);
    gpio_pull_up(UART_RX_PIN);
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

int main() {

    // Force-bootloader input.
    gpio_init(BOOTLOAD_PIN);
    gpio_pull_up(BOOTLOAD_PIN);

    // Small settle time for the pull-up.
    sleep_ms(1);

    bool force_bootloader = !gpio_get(BOOTLOAD_PIN);

    // Did the application ask to return to the bootloader?
    if (watchdog_hw->scratch[0]) {
        watchdog_hw->scratch[0] = 0;
        force_bootloader = true;
    }

    // If we're not being forced into download mode and there's a
    // plausible-looking application in flash, jump to it.  handleBranch()
    // never returns; if applicationLooksValid() is false we fall through to
    // the download loop below.
    if (!force_bootloader && applicationLooksValid()) {
        handleBranch();
    }

    // ---- Download mode ----
    setupUart();
    setupDma();

    uart_puts(UART_ID, "RP2350 serial bootloader ready\r\n");

    while (true) {

        if (acquireLine(line_buffer, dest_buffer)) {

            switch (hextype) {

                // DATA
                case 0x00:
                    handleData();
                    break;

                // END OF FILE
                case 0x01:
                    writeLastBuffer();
                    writeFirstPage();

                    if (applicationLooksValid()) {
                        cleanUp();
                        handleBranch();   // never returns
                    }

                    // The freshly-written image failed the sanity check;
                    // report it and reboot back into the bootloader to try
                    // again.
                    uart_puts(UART_ID, "Application failed sanity check\r\n");
                    uart_tx_wait_blocking(UART_ID);
                    watchdog_reboot(0, 0, 0);
                    break;

                // EXTENDED LINEAR ADDRESS.  The first one marks start-of-file;
                // later ones only advance the (ignored) linear address as the
                // image crosses 64 KiB boundaries -- do not reset on those.
                case 0x04:
                    if (!file_started) {
                        file_started = 1;
                        first_page = 1;
                        handleFileStart();
                    }
                    break;

                default:
                    break;
            }
        }
    }
}
