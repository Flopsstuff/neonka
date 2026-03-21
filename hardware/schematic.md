# TKB Wiring Schematic

## Level Shifter

KAmod Level Shift x4 (BSS138-based, bidirectional, non-inverting).

4 channels connected to Teensy pins 6-9:

```
Teensy 4.0          KAmod Level Shift x4      Wheelwriter
                     (3.3V <-> 5V)
Pin 6  (GPIO) ----> CH1_LV   CH1_HV ---->     (spare)
Pin 7  (RX2)  <---- CH2_LV   CH2_HV <----     \
Pin 8  (TX2)  ----> CH3_LV   CH3_HV ---->      > BUS (pin 5)
Pin 9  (GPIO) <---- CH4_LV   CH4_HV <----     /
3.3V ------------>  LV
GND  ------------>  GND       GND  <--------  GND
                               HV  <--------  +5V
```

Pin 9 (BUS_PIN) is used as GPIO input to monitor bus idle/busy state for bus arbitration.

## Wheelwriter Option Interface Connector

10-pin Molex SL (mating connector: 50-57-9210):

```
Pin 1:  +5V
Pin 2:  +5V
Pin 3:  GND
Pin 4:  GND
Pin 5:  BUS (serial data, 5V open-collector)
Pin 6-10: unused for this project
```

## Current Configuration: Option Interface

Connect to the Option Interface connector. All three level shifter channels (CH2, CH3, CH4) connect to the same BUS line. Separate TX/RX pins — no single-wire mode needed.

- **Pin 8 (TX2)** → CH3 → BUS: transmit commands to Motor Control Board
- **Pin 7 (RX2)** ← CH2 ← BUS: receive ACKs, responses, and keyboard traffic
- **Pin 9 (GPIO)** ← CH4 ← BUS: monitor bus idle/busy state (digitalRead)

```cpp
Serial2.begin(187500, SERIAL_9N1);
pinMode(9, INPUT);  // BUS_PIN for bus monitoring
```

On a shared bus, the sender sees its own transmission on RX (echo). The firmware handles this by reading two words after each send: first the echo (discarded), then the ACK/response.

Keyboard input is successfully read via the Option Interface — the bus monitor state machine decodes typewriter keystrokes into ASCII.

## Serial Configuration

- **Port:** Serial2 (LPUART4)
- **TX:** Pin 8, **RX:** Pin 7
- **Baud:** 187500, 9-bit, no parity, 1 stop (`SERIAL_9N1`)
- **Inversion:** not needed — the bus has standard UART polarity (idle HIGH = 1,
  start bit = LOW). BSS138 level shifter preserves polarity. The `wheelwriter-interface`
  reference project uses inverted TX only because it drives the bus through a 2N7002
  N-MOSFET which hardware-inverts the signal (MCU HIGH → MOSFET ON → bus LOW).
  We connect through a level shifter directly, so no inversion.
