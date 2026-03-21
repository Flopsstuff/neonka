#if defined(__clang__) && !defined(SERIAL_9BIT_SUPPORT)
#define SERIAL_9BIT_SUPPORT
#endif

#include <Arduino.h>

// --- Configuration ---
#define WW_SERIAL  Serial2          // Wheelwriter bus: TX=pin8, RX=pin7
#define WW_BAUD    187500
#define USPACES    10               // microspaces per char (12 cpi Elite)
#define ULINES     16               // microlines per line (12 cpi)
#define ACK_TIMEOUT_US  2000        // ACK wait timeout in microseconds
#define SEND_RETRIES 3
#define CMD_RETRIES  2

// --- Input buffer (ring buffer) ---
#define BUF_SIZE 4096
static char     buf[BUF_SIZE];
static uint16_t bufHead = 0;
static uint16_t bufTail = 0;

static bool bufFull() { return ((bufHead + 1) % BUF_SIZE) == bufTail; }
static bool bufPut(char c) {
    if (bufFull()) return false;
    buf[bufHead] = c;
    bufHead = (bufHead + 1) % BUF_SIZE;
    return true;
}
static bool bufEmpty() { return bufHead == bufTail; }
static char bufGet() {
    char c = buf[bufTail];
    bufTail = (bufTail + 1) % BUF_SIZE;
    return c;
}

// --- ASCII to printwheel position (ASCII 103 printwheel) ---
static const uint8_t ascii2wheel[96] = {
    0x00, 0x49, 0x4B, 0x38, 0x37, 0x39, 0x3F, 0x4C,
    0x23, 0x16, 0x36, 0x3B, 0x0C, 0x0E, 0x57, 0x28,
    0x30, 0x2E, 0x2F, 0x2C, 0x32, 0x31, 0x33, 0x35,
    0x34, 0x2A, 0x4E, 0x50, 0x45, 0x4D, 0x46, 0x4A,
    0x3D, 0x20, 0x12, 0x1B, 0x1D, 0x1E, 0x11, 0x0F,
    0x14, 0x1F, 0x21, 0x2B, 0x18, 0x24, 0x1A, 0x22,
    0x15, 0x3E, 0x17, 0x19, 0x1C, 0x10, 0x0D, 0x29,
    0x2D, 0x26, 0x13, 0x41, 0x42, 0x40, 0x3A, 0x4F,
    0x3C, 0x01, 0x59, 0x05, 0x07, 0x60, 0x0A, 0x5A,
    0x08, 0x5D, 0x56, 0x0B, 0x09, 0x04, 0x02, 0x5F,
    0x5C, 0x52, 0x03, 0x06, 0x5E, 0x5B, 0x53, 0x55,
    0x51, 0x58, 0x54, 0x48, 0x43, 0x47, 0x44, 0x00,
};

// --- Printwheel to ASCII reverse lookup ---
static char wheel2ascii[97];  // built in setup() from ascii2wheel

static void buildWheel2Ascii() {
    for (int i = 0; i <= 96; i++) wheel2ascii[i] = 0;
    for (int i = 0; i < 96; i++) {
        uint8_t wc = ascii2wheel[i];
        if (wc > 0 && wc <= 96) {
            wheel2ascii[wc] = (char)(i + 0x20);
        }
    }
}

// --- Bus monitor state machine ---
enum BusState { BS_IDLE, BS_CMD, BS_DATA1, BS_DATA2 };
static BusState bsState = BS_IDLE;
static bool     bsSkipAck = false;
static uint8_t  bsCmd = 0;
static uint8_t  bsData1 = 0;

static void busProcess(uint16_t word) {
    // Every real word is followed by an ACK — skip it
    if (bsSkipAck) {
        bsSkipAck = false;
        return;
    }
    bsSkipAck = true;

    switch (bsState) {
    case BS_IDLE:
        if (word == 0x121) bsState = BS_CMD;
        break;
    case BS_CMD:
        bsCmd = word & 0xFF;
        if (bsCmd == 0x03 || bsCmd == 0x06 || bsCmd == 0x05) {
            bsState = BS_DATA1;
        } else {
            bsState = BS_IDLE;
        }
        break;
    case BS_DATA1:
        bsData1 = word & 0xFF;
        if (bsCmd == 0x03 || bsCmd == 0x06) {
            bsState = BS_DATA2;
        } else if (bsCmd == 0x05) {
            if ((bsData1 & 0x80) && (bsData1 & 0x7F) == ULINES) {
                Serial.println();
            }
            bsState = BS_IDLE;
        } else {
            bsState = BS_IDLE;
        }
        break;
    case BS_DATA2: {
        uint8_t data2 = word & 0xFF;
        if (bsCmd == 0x03) {
            if (bsData1 <= 96) {
                char ch = wheel2ascii[bsData1];
                if (ch) Serial.print(ch);
            }
        } else if (bsCmd == 0x06) {
            bool right = bsData1 & 0x80;
            if (right) {
                uint16_t usteps = ((bsData1 & 0x07) << 8) | data2;
                if (usteps == USPACES) Serial.print(' ');
            } else {
                Serial.print('\r');
            }
        }
        bsState = BS_IDLE;
        break;
    }
    }
}

static uint16_t hPos = 0;
static String rebootBuf;
static uint32_t droppedUsbChars = 0;

// --- Drain USB serial into buffer ---
static void drainUSB() {
    while (Serial.available() && !bufFull()) {
        if (!bufPut(Serial.read())) droppedUsbChars++;
    }
}

// --- Bus helpers ---

#define BUS_PIN 9   // GPIO to monitor BUS state (via level shifter CH4)

// Read one 9-bit word from bus UART, with timeout
static uint16_t wwRead(unsigned long timeout_us = 5000) {
    unsigned long t0 = micros();
    while (!WW_SERIAL.available()) {
        if (micros() - t0 > timeout_us) return 0xFFFF;
    }
    return WW_SERIAL.read();
}

// Send 9-bit word, read echo + ACK (like wheelwriter-interface approach)
// 1. Wait bus idle (HIGH)
// 2. Flush stale RX data (prevents desync cascade from previous timeouts)
// 3. Send word, wait TX complete
// 4. Read echo (our own transmission on shared bus, discard)
// 5. Read ACK/response from Motor Control Board
static uint16_t wwSend(uint16_t word) {
    // Wait for bus idle before transmitting
    unsigned long t0 = micros();
    while (digitalRead(BUS_PIN) == LOW) {
        if (micros() - t0 > 5000) break;
    }
    // Flush stale RX data — breaks desync cascade
    while (WW_SERIAL.available()) WW_SERIAL.read();
    // Send word and wait for TX to fully complete
    WW_SERIAL.write9bit(word);
    WW_SERIAL.flush();
    // Read echo (available immediately after TX — same shared bus)
    wwRead();
    // Read ACK/response from MCB
    return wwRead();
}

static bool wwSendReliable(uint16_t word, uint16_t &resp) {
    for (uint8_t attempt = 0; attempt < SEND_RETRIES; attempt++) {
        resp = wwSend(word);
        if (resp != 0xFFFF) return true;
        drainUSB();
        delayMicroseconds(300);
    }
    return false;
}

// Poll Motor Control Board until ready (status 0x00)
static bool wwWaitReady(unsigned long timeout_ms = 1000) {
    unsigned long t0 = millis();
    do {
        wwSend(0x121);
        uint16_t st = wwSend(0x0B);
        if (st == 0x00) return true;
        drainUSB();
        delay(1);
    } while (millis() - t0 < timeout_ms);
    return false;
}

static bool wwCmd(const uint16_t *words, uint8_t count) {
    for (uint8_t cmdAttempt = 0; cmdAttempt < CMD_RETRIES; cmdAttempt++) {
        if (!wwWaitReady()) continue;

        uint16_t resp = 0;
        if (!wwSendReliable(0x121, resp)) continue;

        bool ok = true;
        for (uint8_t i = 0; i < count; i++) {
            if (!wwSendReliable(words[i], resp)) {
                ok = false;
                break;
            }
        }
        if (ok) return true;

        drainUSB();
        delay(1);
    }
    return false;
}

// Drain USB + brief pause; actual ready-wait is in wwWaitReady()
static void wwWait() {
    drainUSB();
}

// --- Wheelwriter commands ---

static void wwType(uint8_t wheelCode, uint8_t usteps) {
    uint16_t cmd[] = {0x003, wheelCode, usteps};
    wwCmd(cmd, 3);
    hPos += usteps;
    wwWait();
}

static void wwMove(bool right, uint16_t usteps) {
    if (usteps == 0) return;
    uint8_t dirHi = right ? 0x80 : 0x00;
    dirHi |= (usteps >> 8) & 0x07;
    uint16_t cmd[] = {0x006, (uint16_t)dirHi, (uint16_t)(usteps & 0xFF)};
    wwCmd(cmd, 3);
    if (right) hPos += usteps;
    else       hPos = (hPos > usteps) ? hPos - usteps : 0;
    wwWait();
}

static void wwLineFeed() {
    uint16_t cmd[] = {0x005, (uint16_t)(0x80u | ULINES)};
    wwCmd(cmd, 2);
    wwWait();
}

static void wwCR() {
    // Replicate real C Rtn sequence: 0x0D,0x07 then move left
    uint16_t crNotify[] = {0x00D, 0x007};
    wwCmd(crNotify, 2);
    if (hPos > 0) {
        wwMove(false, hPos);
    } else {
        // Real typewriter sends RIGHT 0 when already at left margin
        wwMove(true, 0);
    }
    hPos = 0;
}

// --- Character processing ---

static void processChar(char c) {
    if (c >= 0x20 && c <= 0x7E) {
        uint8_t wc = ascii2wheel[c - 0x20];
        if (c == ' ') {
            wwMove(true, USPACES);
        } else if (wc != 0x00) {
            wwType(wc, USPACES);
        }
        Serial.print(c);  // echo to terminal
    } else if (c == '\r') {
        wwCR();
        wwLineFeed();
        Serial.println();  // echo CR+LF
    } else if (c == '\n') {
        // ignore; \r handles CR+LF
    } else if (c == '\t') {
        int col = hPos / USPACES;
        int next = ((col / 8) + 1) * 8;
        wwMove(true, (next - col) * USPACES);
        Serial.print('\t');  // echo tab
    } else if (c == '\b') {
        if (hPos >= USPACES) {
            wwMove(false, USPACES);
            Serial.print("\b \b");  // echo backspace
        }
    } else if (c == 0x07) {
        uint16_t cmd[] = {0x007};
        wwCmd(cmd, 1);
        wwWait();
    }
}

// --- Main ---

void setup() {
    pinMode(13, OUTPUT);
    pinMode(BUS_PIN, INPUT);
    Serial.begin(115200);
    WW_SERIAL.begin(WW_BAUD, SERIAL_9N1);
    buildWheel2Ascii();

    while (!Serial) delay(10);
    delay(500);

    Serial.println("=== Wheelwriter TTY ===");
    Serial.println("Serial2: TX=pin8, RX=pin7, 187500 baud, 9N1");
    Serial.println("Ready.");

    digitalWrite(13, HIGH);
}

void loop() {
    // Drain USB serial into buffer + check REBOOT
    while (Serial.available() && !bufFull()) {
        char c = Serial.read();
        if (c == '\n' || c == '\r') {
            rebootBuf.trim();
            if (rebootBuf == "REBOOT") {
                Serial.println("Entering bootloader...");
                Serial.flush();
                delay(100);
                _reboot_Teensyduino_();
            }
            rebootBuf = "";
        } else {
            rebootBuf += c;
        }
        if (!bufPut(c)) droppedUsbChars++;
    }

    // Process one buffered character (send to typewriter + echo)
    if (!bufEmpty()) {
        bsState = BS_IDLE;   // reset bus monitor before sending
        bsSkipAck = false;
        processChar(bufGet());
    } else {
        // Idle — monitor bus traffic from typewriter keyboard
        while (WW_SERIAL.available()) {
            busProcess(WW_SERIAL.read());
        }
        if (droppedUsbChars > 0) {
            Serial.print("\n[WARN] Dropped USB chars: ");
            Serial.println(droppedUsbChars);
            droppedUsbChars = 0;
        }
    }
}
