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

// --- Input buffer (ring buffer) ---
#define BUF_SIZE 256
static char     buf[BUF_SIZE];
static uint8_t  bufHead = 0;
static uint8_t  bufTail = 0;

static bool bufPut(char c) {
    uint8_t next = (bufHead + 1) % BUF_SIZE;
    if (next == bufTail) return false;
    buf[bufHead] = c;
    bufHead = next;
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

// --- Drain USB serial into buffer ---
static void drainUSB() {
    while (Serial.available()) {
        bufPut(Serial.read());
    }
}

// --- Bus helpers ---

static uint16_t wwRead() {
    unsigned long t0 = micros();
    while (!WW_SERIAL.available()) {
        if (micros() - t0 > ACK_TIMEOUT_US) return 0xFFFF;
    }
    return WW_SERIAL.read();
}

// Send 9-bit word: flush stale RX, send, read echo + ACK.
static uint16_t wwSend(uint16_t word) {
    while (WW_SERIAL.available()) WW_SERIAL.read();
    WW_SERIAL.write9bit(word);
    wwRead();           // echo
    return wwRead();    // ACK/response
}

static uint16_t wwCmd(const uint16_t *words, uint8_t count) {
    wwSend(0x121);
    uint16_t resp = 0;
    for (uint8_t i = 0; i < count; i++) {
        resp = wwSend(words[i]);
    }
    return resp;
}

static uint16_t wwStatus() {
    uint16_t cmd[] = {0x00B};
    return wwCmd(cmd, 1);
}

static void wwWaitReady() {
    for (int i = 0; i < 100; i++) {
        drainUSB();
        uint16_t s = wwStatus();
        if (s == 0x00) return;
        delayMicroseconds(500);
    }
}

// --- Wheelwriter commands ---

static void wwType(uint8_t wheelCode, uint8_t usteps) {
    wwWaitReady();
    uint16_t cmd[] = {0x003, wheelCode, usteps};
    wwCmd(cmd, 3);
    hPos += usteps;
}

static void wwMove(bool right, uint16_t usteps) {
    if (usteps == 0) return;
    wwWaitReady();
    uint8_t dirHi = right ? 0x80 : 0x00;
    dirHi |= (usteps >> 8) & 0x07;
    uint16_t cmd[] = {0x006, (uint16_t)dirHi, (uint16_t)(usteps & 0xFF)};
    wwCmd(cmd, 3);
    if (right) hPos += usteps;
    else       hPos = (hPos > usteps) ? hPos - usteps : 0;
}

static void wwLineFeed() {
    wwWaitReady();
    uint16_t cmd[] = {0x005, (uint16_t)(0x80u | ULINES)};
    wwCmd(cmd, 2);
}

static void wwCR() {
    // Replicate real C Rtn sequence: 0x0D,0x07 then move left
    wwWaitReady();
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
        wwWaitReady();
        uint16_t cmd[] = {0x007};
        wwCmd(cmd, 1);
    }
}

// --- Main ---

void setup() {
    pinMode(13, OUTPUT);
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
    while (Serial.available()) {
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
        bufPut(c);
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
    }
}
