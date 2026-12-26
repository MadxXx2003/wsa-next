# PN532 hardware diagnostic

This test bypasses the PN32 host protocol and Android bridge. It prints directly
to the Blue Pill USB CDC serial console. Only one diagnostic environment should
be flashed at a time.

## I2C test (test this first)

Set the PN532 interface switches to I2C. Wiring:

| PN532 | Blue Pill |
|---|---|
| SDA | PB7 |
| SCL | PB6 |
| GND | GND |
| VCC | Board-supported supply voltage |

Build and flash from this directory:

```powershell
pio run -e bluepill_f103c8_diag_i2c
pio run -e bluepill_f103c8_diag_i2c -t upload --upload-port COMx
```

Open the Blue Pill USB CDC COM port at 115200 baud with a serial terminal.
Do not run the PN32 Python monitor at the same time.

Expected I2C address is 7-bit `0x24`. The diagnostic reports the I2C scan,
a fresh GetFirmwareVersion transaction, SAMConfig, repeated firmware probes,
and raw InListPassiveTarget response frames.

Interpretation:
- No I2C ACK: electrical/wiring/power/mode/pull-up problem, before PN532 commands.
- ACK at 0x24 but firmware probe fails: I2C electrical layer works, but PN532
  command/ready/ACK/response handling or module state is failing.
- Firmware probe passes but SAMConfig fails: command transport works; inspect
  PN532 response handling, IRQ/SAM configuration and library compatibility.
- Health probes pass but RF polls never return a target: interface is alive;
  investigate antenna, card technology, RF field and card placement.
- Target response appears: PN532 RF detection works; remaining problem is in
  target parsing or the bridge integration.

## UART cross-check (only if I2C remains suspect)

Switch the PN532 module to HSU/UART mode. Disconnect SDA/SCL and wire:

| PN532 | Blue Pill |
|---|---|
| TX | PA10 (USART1 RX) |
| RX | PA9 (USART1 TX) |
| GND | GND |

Build and flash:

```powershell
pio run -e bluepill_f103c8_diag_uart
pio run -e bluepill_f103c8_diag_uart -t upload --upload-port COMx
```

Open the USB CDC console again at 115200. Do not connect the PN532 UART pins
to the Blue Pill USB serial pins; the test uses USART1 on PA9/PA10.

UART is a separate diagnostic path, not a change to the production bridge.
Return the module switches to I2C after the test if you want to resume the
existing PN32 firmware.
