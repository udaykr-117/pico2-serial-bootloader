/**
 * Test application for the Pico 2 serial bootloader.
 *
 * This is a normal pico2 program.  The only thing that makes it an
 * "application" rather than a standalone image is its linker script
 * (pico_flash_region.ld), which places it above the bootloader's reserved
 * 128 KiB region in flash.  The bootloader validates the application's
 * vector table and jumps straight to it (see bootloader.c).
 *
 * Behaviour: blink the onboard LED (GP25, PICO_DEFAULT_LED_PIN -- a plain
 * GPIO on this board, not routed through a wireless chip the way it is on
 * Pico 2 W), and also print "alive" once a second over UART0, reusing the
 * exact GP0/GP1 <-> CP2102 wiring already used for the bootloader's serial
 * protocol.
 *
 * Pull GP14 low to hand control back to the bootloader (it sets a
 * watchdog-scratch flag and reboots).
 */

#include "pico/stdlib.h"
#include "hardware/uart.h"
#include "hardware/watchdog.h"

#define LED_PIN      PICO_DEFAULT_LED_PIN
#define BOOTLOAD_PIN 14

#define UART_ID   uart0
#define BAUD_RATE 115200

// GPIO ISR: request a return to the bootloader on the next boot.
void gpio_callback(uint gpio, uint32_t events) {
    watchdog_hw->scratch[0] = 1;
    watchdog_reboot(0, 0, 1);
}

int main() {

    uart_init(UART_ID, BAUD_RATE);
    gpio_set_function(0, GPIO_FUNC_UART);
    gpio_set_function(1, GPIO_FUNC_UART);

    gpio_init(LED_PIN);
    gpio_set_dir(LED_PIN, GPIO_OUT);

    // "Return to bootloader" input.
    gpio_init(BOOTLOAD_PIN);
    gpio_pull_up(BOOTLOAD_PIN);
    gpio_set_irq_enabled_with_callback(BOOTLOAD_PIN, GPIO_IRQ_EDGE_FALL, true, &gpio_callback);

    uart_puts(UART_ID, "application running\r\n");

    while (true) {
        gpio_put(LED_PIN, 1);
        uart_puts(UART_ID, "alive\r\n");
        sleep_ms(500);
        gpio_put(LED_PIN, 0);
        sleep_ms(500);
    }
}
