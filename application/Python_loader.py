"""
Serial loader for the Pico 2 bootloader.

Streams an Intel-HEX firmware image to the bootloader over UART. Generic
UART/hex protocol, not chip specific:

  * The bootloader sends 'A' when it wants (another copy of) the current line.
  * We (re)send the current line until the bootloader replies 'B', meaning the
    line's checksum passed and it has advanced -- then we move to the next line.

Usage:
    python Python_loader.py [COM_PORT] [HEX_FILE]

Defaults are set below; override them on the command line, e.g.:
    python Python_loader.py COM5 build/pico2_application.hex

Wiring (CP2102 <-> Pico 2):
    CP2102 RX <- Pico GP0 (UART0 TX)
    CP2102 TX -> Pico GP1 (UART0 RX)
    GND       -- GND
"""

import sys
import time
import serial

# ---- Defaults (override via argv) -----------------------------------------
DEFAULT_PORT = "COM5"                              # e.g. COM5 on Windows
DEFAULT_HEX = "build/pico2_application.hex"        # built application image
BAUD_RATE = 115200                                 # wired CP2102

port = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_PORT
hex_path = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_HEX

# ---- Load the hex file ----------------------------------------------------
with open(hex_path, "r") as f:
    Lines = f.readlines()

# ---- Open the serial port -------------------------------------------------
ser = serial.Serial(
    port=port,
    baudrate=BAUD_RATE,
    parity=serial.PARITY_NONE,
    stopbits=serial.STOPBITS_ONE,
    bytesize=serial.EIGHTBITS,
    timeout=None,
)

print(f"Loading {hex_path} to {port} at {BAUD_RATE} baud")

# Send some hexlines with bad checksums to get into a known bootloader state.
for _ in range(10):
    ser.write(b":020000041000EB\r")
    time.sleep(0.1)
    ser.read(1)

# We've accumulated junk in the UART input buffer, clear it.
ser.reset_input_buffer()

# Send one final bad checksum, which puts a single char in our input buffer.
ser.write(b":020000041000EB\r")
time.sleep(0.1)

# How many lines do we have to send?
counter = 1
total_lines = float(len(Lines))

# For each line in the hexfile . . .
for line in Lines:

    percent_finished = int((counter / total_lines) * 100)
    counter += 1

    # ser.read(1) only returns when a character arrives ('A' or 'B').
    # For as long as it's 'A' (65), resend the same line.
    while ord(ser.read(1)) == 65:
        print(" Progress: " + str(percent_finished) + " percent ", end="\r")
        ser.write(line.encode())

print("\nDone sending. Device output:")

# Give the device a moment, then print whatever it sends back.
time.sleep(1)
while ser.inWaiting() > 0:
    sys.stdout.write(ser.read(1).decode(errors="replace"))
    sys.stdout.flush()

ser.close()
