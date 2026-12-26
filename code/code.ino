// Waveshare ESP32-C3-Zero, SCD41 and SH1106 128x64 on one I2C bus.
// Libraries: U8g2, Sensirion I2C SCD4X and Sensirion Core.
#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <SensirionI2cScd4x.h>

constexpr uint32_t TREE_TWINKLE_MS = 350; // Time between light changes

// LED brightness for both startup and normal operation (0 = off, 100 = full).
constexpr int LED_BRIGHTNESS_PERCENT = 10;
static_assert(LED_BRIGHTNESS_PERCENT >= 0 && LED_BRIGHTNESS_PERCENT <= 100,
              "LED brightness must be between 0 and 100 percent");
constexpr int LED_DUTY = (255 * LED_BRIGHTNESS_PERCENT + 50) / 100;

// BOOT switches between live measurements and history after the first sample.
constexpr uint32_t GRAPH_TIMEOUT_MS = 15000UL; // Return to live view after 15 seconds
constexpr uint8_t BUTTON_PIN = 9;
constexpr uint32_t DEBOUNCE_MS = 50UL;

// Rolling CO2 graph. Select 30 or 60 minutes and upload again.
constexpr uint16_t HISTORY_MINUTES = 60;
static_assert(HISTORY_MINUTES == 30 || HISTORY_MINUTES == 60, "Select 30 or 60 minutes");

// Inclusive lower limits in ppm. Blue covers valid readings below GREEN_PPM.
// Zero indicates no valid reading and turns off all LEDs.
constexpr uint16_t GREEN_PPM  = 600;
constexpr uint16_t WHITE_PPM  = 1000;
constexpr uint16_t YELLOW_PPM = 1500;
constexpr uint16_t RED_PPM    = 2000;
constexpr uint16_t STARTUP_LED_MS = 500;

constexpr int SDA_PIN = 0, SCL_PIN = 1;
// Active-high LEDs, each connected through its own 330 ohm resistor.
// GPIO20 is UART0 RX. Use USB CDC for serial output. Leave GPIO20 free of other devices.
constexpr uint8_t LED_PINS[] = {20, 4, 6, 5, 7}; // Blue, green, white, yellow, red

void updateLeds(uint16_t ppm) {
    int index = ppm >= RED_PPM ? 4 :
                ppm >= YELLOW_PPM ? 3 :
                ppm >= WHITE_PPM ? 2 :
                ppm >= GREEN_PPM ? 1 : 0;
    for (uint8_t pin : LED_PINS) {
        analogWrite(pin, (ppm && pin == LED_PINS[index]) ? LED_DUTY : 0);
    }
}

U8G2_SH1106_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE, SCL_PIN, SDA_PIN);
SensirionI2cScd4x sensor;
bool hasOLED = false;
bool running = false;
uint32_t lastSample = 0;

uint32_t lastTwinkle = 0;
void drawLights(uint8_t frame) {
    // Each bulb has a dark rim and a white center when illuminated.
    const uint8_t bulbs[][2] = {
        {22,19}, {18,24}, {26,26}, {21,31}, {15,35},
        {29,36}, {23,40}, {14,45}, {31,46}, {21,49}
    };
    const uint16_t patterns[] = {0x155, 0x2B4, 0x18E, 0x269, 0x32A, 0x0D7};
    for (int i = 0; i < 10; ++i) {
        int x = bulbs[i][0], y = bulbs[i][1];
        oled.setDrawColor(0);
        oled.drawDisc(x, y, 2);
        oled.setDrawColor(1);
        if (patterns[frame % 6] & (1U << i)) oled.drawDisc(x, y, 1);
    }
}

// The greeting stays on screen until the first valid measurement.
void showChristmas() {
    if (!hasOLED) return;
    oled.clearBuffer();
    // Star, three tiers of branches, trunk and snow.
    oled.drawVLine(22, 1, 10);
    oled.drawHLine(18, 5, 9);
    oled.drawBox(21, 4, 3, 3);
    oled.drawLine(19, 8, 25, 2);
    oled.drawLine(19, 2, 25, 8);
    oled.drawTriangle(22, 11, 12, 27, 32, 27);
    oled.drawTriangle(22, 19, 7, 39, 37, 39);
    oled.drawTriangle(22, 28, 2, 52, 42, 52);
    oled.drawBox(20, 53, 5, 6);
    oled.drawHLine(6, 59, 33);
    drawLights(0);
    const uint8_t snow[][2] = {{5,6},{11,16},{3,25},{37,9},{41,22},{39,31},{4,38}};
    for (const auto& xy : snow) {
        oled.drawHLine(xy[0]-1, xy[1], 3);
        oled.drawVLine(xy[0], xy[1]-1, 3);
    }
    // Merry Christmas 2026 Tomáš
    oled.setFont(u8g2_font_9x15B_tf);
    oled.drawStr(64, 12, "Merry");
    oled.drawStr(46, 28, "Christmas");
    oled.drawStr(68, 43, "2026");
    // Draw both accents explicitly over the fixed-width 7x14
    // letters so the greeting works without a separate Czech font.
    oled.setFont(u8g2_font_7x14_tf);
    oled.drawStr(69, 61, "Tomas");
    oled.drawLine(92, 51, 94, 49); // acute over a
    oled.drawLine(98, 49, 100, 51); // caron over s
    oled.drawLine(100, 51, 102, 49);
    oled.sendBuffer();
    lastTwinkle = millis();
}

bool present(uint8_t addr) {
    Wire.beginTransmission(addr);
    return Wire.endTransmission() == 0;
}

bool haveFirstReading = false;
bool showGraph = false;
uint16_t currentPpm = 0;

void statusLine(const char* msg) {
    currentPpm = 0;
    showGraph = false;
    Serial.println(msg);
    // Keep diagnostics on serial only until the greeting gives way to live data.
    if (!hasOLED || !haveFirstReading) return;
    oled.clearBuffer();
    oled.setFont(u8g2_font_6x12_tf);
    oled.drawStr(4, 23, "SCD41  /  CO2 monitor");
    oled.drawStr(4, 46, msg);
    oled.sendBuffer();
}

// Keep roughly 67 minutes at the SCD41's nominal five-second cadence.
// Use elapsed time rather than sample count so outages leave blank columns.
constexpr int HISTORY_SIZE = 800;
constexpr int GRAPH_WIDTH = 100;
constexpr uint32_t WINDOW_MS = HISTORY_MINUTES * 60000UL;
uint32_t sampleTimes[HISTORY_SIZE];
uint16_t sampleValues[HISTORY_SIZE];
int nextSlot = 0, usedSlots = 0;

void addSample(uint32_t stamp, uint16_t ppm) {
    while (usedSlots > 0) {
        int oldest = (nextSlot + HISTORY_SIZE - usedSlots) % HISTORY_SIZE;
        if (stamp - sampleTimes[oldest] < WINDOW_MS) break;
        --usedSlots;
    }
    sampleTimes[nextSlot] = stamp;
    sampleValues[nextSlot] = ppm;
    nextSlot = (nextSlot + 1) % HISTORY_SIZE;
    if (usedSlots < HISTORY_SIZE) ++usedSlots;
}

void drawHistory(uint32_t stamp) {
    // Keep each column's extremes so even a brief peak remains visible.
    uint16_t lows[GRAPH_WIDTH] = {}, highs[GRAPH_WIDTH] = {};
    uint32_t bottom = 400, top = 1000;
    for (int i = 0; i < usedSlots; ++i) {
        int slot = (nextSlot + HISTORY_SIZE - 1 - i) % HISTORY_SIZE;
        uint32_t age = stamp - sampleTimes[slot];
        if (age >= WINDOW_MS) break;
        int col = GRAPH_WIDTH - 1 - int(age / (WINDOW_MS / GRAPH_WIDTH));
        uint16_t v = sampleValues[slot];
        if (!lows[col] || v < lows[col]) lows[col] = v;
        if (v > highs[col]) highs[col] = v;
        if (v < bottom) bottom = 0;
        if (v > top) top = ((uint32_t(v) + 499) / 500) * 500;
    }
    // Scale labels at left, time from left to right, newest value at right.
    char label[12];
    oled.setFont(u8g2_font_5x8_tf);
    snprintf(label, sizeof label, "%lu", (unsigned long)top);
    oled.drawStr(25 - oled.getStrWidth(label), 8, label);
    snprintf(label, sizeof label, "%lu", (unsigned long)bottom);
    oled.drawStr(25 - oled.getStrWidth(label), 53, label);
    oled.drawStr(5, 24, "CO2");
    oled.drawStr(5, 34, "ppm");
    oled.drawVLine(26, 1, 54);
    oled.drawHLine(26, 54, 102);
    snprintf(label, sizeof label, "-%um", unsigned(HISTORY_MINUTES));
    oled.drawStr(27, 63, label);
    snprintf(label, sizeof label, "-%um", unsigned(HISTORY_MINUTES / 2));
    oled.drawStr(68, 63, label);
    oled.drawStr(112, 63, "now");
    int previousTop = -1, previousBottom = -1;
    for (int col = 0; col < GRAPH_WIDTH; ++col) {
        if (!highs[col]) {
            previousTop = -1;
            continue;
        }
        int x = 28 + col;
        int y1 = 52 - (highs[col] - bottom) * 50 / (top - bottom);
        int y2 = 52 - (lows[col] - bottom) * 50 / (top - bottom);
        oled.drawVLine(x, y1, y2 - y1 + 1);
        if (previousTop >= 0) {
            if (previousBottom < y1) oled.drawLine(x-1, previousBottom, x, y1);
            if (previousTop > y2) oled.drawLine(x-1, previousTop, x, y2);
        }
        previousTop = y1;
        previousBottom = y2;
    }
}


float currentTemp = 0, currentRH = 0;
uint32_t graphOpened = 0;

void refreshScreen() {
    if (!hasOLED || !currentPpm) return;
    oled.clearBuffer();
    if (showGraph) {
        drawHistory(millis());
    } else {
        char buf[32];
        oled.setFont(u8g2_font_6x12_tf);
        oled.drawStr(0, 20, "CO2");
        oled.drawStr(108, 20, "ppm");
        oled.setFont(u8g2_font_helvB18_tf);
        snprintf(buf, sizeof buf, "%u", unsigned(currentPpm));
        oled.drawStr((128 - int(oled.getStrWidth(buf))) / 2, 23, buf);
        oled.drawHLine(0, 29, 128);
        oled.setFont(u8g2_font_7x14_tf);
        snprintf(buf, sizeof buf, "Temp     %5.1f C", currentTemp);
        oled.drawStr(3, 45, buf);
        snprintf(buf, sizeof buf, "Humidity %5.1f %%", currentRH);
        oled.drawStr(3, 61, buf);
    }
    oled.sendBuffer();
}

void pollButton() {
    static bool rawPressed = false, stablePressed = false;
    static uint32_t changedAt = 0;
    uint32_t now = millis();
    bool pressed = digitalRead(BUTTON_PIN) == LOW;
    if (pressed != rawPressed) {
        rawPressed = pressed;
        changedAt = now;
    }
    if (rawPressed != stablePressed && now - changedAt >= DEBOUNCE_MS) {
        stablePressed = rawPressed;
        if (stablePressed && currentPpm) {
            showGraph = !showGraph;
            graphOpened = now;
            refreshScreen();
            return;
        }
    }
    if (showGraph && now - graphOpened >= GRAPH_TIMEOUT_MS) {
        showGraph = false;
        refreshScreen();
    }
}

void showSample(uint16_t ppm, float temp, float rh) {
    haveFirstReading = true;
    addSample(lastSample, ppm);
    currentPpm = ppm;
    currentTemp = temp;
    currentRH = rh;
    Serial.printf("CO2 %u ppm | Temp %.1f C | RH %.1f %%\n", unsigned(ppm), temp, rh);
    refreshScreen();
}

void twinkleTree() {
    static uint8_t frame = 0;
    if (!hasOLED || haveFirstReading || millis() - lastTwinkle < TREE_TWINKLE_MS) return;
    lastTwinkle = millis();
    frame = (frame + 1) % 6;
    drawLights(frame);
    // Refresh only the 8x8 tiles covering the ornaments.
    oled.updateDisplayArea(1, 2, 4, 5);
}

void startupWait(uint32_t duration) {
    uint32_t start = millis();
    while (millis() - start < duration) {
        twinkleTree();
        delay(5);
    }
}

void setup() {
    pinMode(BUTTON_PIN, INPUT_PULLUP);
    Serial.begin(115200);
    for (uint8_t pin : LED_PINS) pinMode(pin, OUTPUT);
    updateLeds(0);
    Wire.begin(SDA_PIN, SCL_PIN, 100000);
    uint8_t addr = present(0x3C) ? 0x3C : (present(0x3D) ? 0x3D : 0);
    if (addr) {
        oled.setI2CAddress(addr << 1);
        oled.setBusClock(100000);
        oled.begin();
        hasOLED = true;
    } else {
        Serial.println("OLED missing at 0x3C/0x3D. LEDs and serial only.");
    }
    showChristmas();
    for (uint8_t pin : LED_PINS) {
        analogWrite(pin, LED_DUTY);
        startupWait(STARTUP_LED_MS);
        analogWrite(pin, 0);
    }
    sensor.begin(Wire, SCD41_I2C_ADDR_62);
}

void loop() {
    twinkleTree();
    pollButton();
    if (!running) {
        statusLine("Starting sensor...");
        // Wake can return a NACK. Stop any measurement left active after reset.
        sensor.wakeUp();
        sensor.stopPeriodicMeasurement();
        startupWait(500);
        int16_t err = sensor.startPeriodicMeasurement();
        if (err) {
            Serial.printf("Start error %d\n", int(err));
            statusLine("Check SCD41 at 0x62");
            startupWait(3000);
            return;
        }
        running = true;
        lastSample = millis();
        statusLine("Waiting for data...");
    }
    static uint32_t lastPoll = 0;
    if (millis() - lastPoll < 500UL) {
        delay(5);
        return;
    }
    lastPoll = millis();
    bool ready = false;
    int16_t err = sensor.getDataReadyStatus(ready);
    if (!err && ready) {
        uint16_t ppm = 0;
        float temp = 0, rh = 0;
        err = sensor.readMeasurement(ppm, temp, rh);
        if (!err && ppm != 0) {
            lastSample = millis();
            updateLeds(ppm);
            showSample(ppm, temp, rh);
            return;
        }
    }
    if (err || millis() - lastSample > 15000UL) {
        updateLeds(0);
        if (err) Serial.printf("I2C read error %d\n", int(err));
        statusLine(err ? "SCD41 read error" : "SCD41 timeout");
        running = false;
        startupWait(2000);
    }
}
