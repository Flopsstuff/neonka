#if defined(__clang__) && !defined(SERIAL_9BIT_SUPPORT)
#define SERIAL_9BIT_SUPPORT
#endif

#include <Arduino.h>

// --- Configuration ---
#define WW_SERIAL  Serial2          // Wheelwriter bus: TX=pin8, RX=pin7
#define WW_BAUD    187500
#define USPACES    10               // microspaces per char (12 cpi Elite)
#define ULINES     16               // microlines per line (12 cpi)
#define ACK_TIMEOUT_US  1000        // ACK wait timeout in microseconds
#define WORD_DELAY_US   450         // fallback delay between words (no ACK)

// --- ASCII to printwheel position (ASCII 103 printwheel) ---
// Index = ASCII code - 0x20. Space (0x20) = 0x00.
static const uint8_t ascii2wheel[96] = {
    0x00, 0x49, 0x4B, 0x38, 0x37, 0x39, 0x3F, 0x4C,  // SP ! " # $ % & '
    0x23, 0x16, 0x36, 0x3B, 0x0C, 0x0E, 0x57, 0x28,  // ( ) * + , - . /
    0x30, 0x2E, 0x2F, 0x2C, 0x32, 0x31, 0x33, 0x35,  // 0 1 2 3 4 5 6 7
    0x34, 0x2A, 0x4E, 0x50, 0x45, 0x4D, 0x46, 0x4A,  // 8 9 : ; < = > ?
    0x3D, 0x20, 0x12, 0x1B, 0x1D, 0x1E, 0x11, 0x0F,  // @ A B C D E F G
    0x14, 0x1F, 0x21, 0x2B, 0x18, 0x24, 0x1A, 0x22,  // H I J K L M N O
    0x15, 0x3E, 0x17, 0x19, 0x1C, 0x10, 0x0D, 0x29,  // P Q R S T U V W
    0x2D, 0x26, 0x13, 0x41, 0x42, 0x40, 0x3A, 0x4F,  // X Y Z [ \ ] ^ _
    0x3C, 0x01, 0x59, 0x05, 0x07, 0x60, 0x0A, 0x5A,  // ` a b c d e f g
    0x08, 0x5D, 0x56, 0x0B, 0x09, 0x04, 0x02, 0x5F,  // h i j k l m n o
    0x5C, 0x52, 0x03, 0x06, 0x5E, 0x5B, 0x53, 0x55,  // p q r s t u v w
    0x51, 0x58, 0x54, 0x48, 0x43, 0x47, 0x44, 0x00,  // x y z { | } ~ DEL
};

static uint16_t hPos = 0;          // carriage position in microspaces
static String serialBuf;

// --- Bus helpers ---

// Send 9-bit word, read response (echo + ACK). Returns ACK or 0xFFFF on timeout.
// Read one 9-bit word from bus with timeout. Returns 0xFFFF on timeout.
static uint16_t wwRead() {
    unsigned long t0 = micros();
    while (!WW_SERIAL.available()) {
        if (micros() - t0 > ACK_TIMEOUT_US) return 0xFFFF;
    }
    return WW_SERIAL.read();
}

// Send 9-bit word on shared bus, skip echo, return ACK/response.
static uint16_t wwSend(uint16_t word) {
    WW_SERIAL.write9bit(word);
    wwRead();           // discard echo (our own TX on shared bus)
    return wwRead();    // read actual ACK/response
}

// Send address + command words. Returns last ACK/response.
static uint16_t wwCmd(const uint16_t *words, uint8_t count) {
    wwSend(0x121);                  // address byte
    uint16_t resp = 0;
    for (uint8_t i = 0; i < count; i++) {
        resp = wwSend(words[i]);
    }
    return resp;
}

// --- Wheelwriter commands ---

// Type character and advance carriage
static void wwType(uint8_t wheelCode, uint8_t usteps) {
    uint16_t cmd[] = {0x003, wheelCode, usteps};
    wwCmd(cmd, 3);
    hPos += usteps;
}

// Move carriage. right=true for right, false for left.
static void wwMove(bool right, uint16_t usteps) {
    if (usteps == 0) return;
    uint8_t dirHi = right ? 0x80 : 0x00;
    dirHi |= (usteps >> 8) & 0x07;
    uint16_t cmd[] = {0x006, (uint16_t)dirHi, (uint16_t)(usteps & 0xFF)};
    wwCmd(cmd, 3);
    if (right) hPos += usteps;
    else       hPos = (hPos > usteps) ? hPos - usteps : 0;
}

// Paper up one line
static void wwLineFeed() {
    uint16_t cmd[] = {0x005, (uint16_t)(0x80u | ULINES)};
    wwCmd(cmd, 2);
}

// Carriage return (move left to column 0)
static void wwCR() {
    if (hPos > 0) wwMove(false, hPos);
    hPos = 0;
}

// --- Character processing ---

static void processChar(char c) {
    if (c >= 0x20 && c <= 0x7E) {
        uint8_t wc = ascii2wheel[c - 0x20];
        if (c == ' ') {
            // Space = move right without printing
            wwMove(true, USPACES);
        } else if (wc != 0x00) {
            wwType(wc, USPACES);
        } else {
            Serial.print("[no wheel pos for 0x");
            Serial.print((uint8_t)c, HEX);
            Serial.println("]");
        }
    } else if (c == '\r') {
        wwCR();
        wwLineFeed();
    } else if (c == '\n') {
        // ignore bare LF; we handle \r as CR+LF
    } else if (c == '\t') {
        int col = hPos / USPACES;
        int next = ((col / 8) + 1) * 8;
        wwMove(true, (next - col) * USPACES);
    } else if (c == '\b') {
        if (hPos >= USPACES) wwMove(false, USPACES);
    } else if (c == 0x07) {
        // BEL = spin printwheel
        uint16_t cmd[] = {0x007};
        wwCmd(cmd, 1);
    }
}

// --- Serial input handler ---

static void checkSerial() {
    while (Serial.available()) {
        char c = Serial.read();
        // Check for REBOOT command
        if (c == '\n' || c == '\r') {
            serialBuf.trim();
            if (serialBuf == "REBOOT") {
                Serial.println("Entering bootloader...");
                Serial.flush();
                delay(100);
                _reboot_Teensyduino_();
            }
            serialBuf = "";
        } else {
            serialBuf += c;
        }
        // Send every character directly to typewriter
        processChar(c);
    }
}

// --- Main ---

void setup() {
    pinMode(13, OUTPUT);
    Serial.begin(115200);
    WW_SERIAL.begin(WW_BAUD, SERIAL_9N1);

    while (!Serial) delay(10);
    delay(500);

    Serial.println("=== Wheelwriter TTY ===");
    Serial.println("Serial2: TX=pin8, RX=pin7, 187500 baud, 9N1");
    Serial.println("Type text and press Enter to print.");
    Serial.println();

    digitalWrite(13, HIGH);
}

void loop() {
    checkSerial();
}
