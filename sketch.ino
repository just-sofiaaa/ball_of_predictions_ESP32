#include <Wire.h>
#include <Adafruit_GC9A01A.h>
#include <U8g2_for_Adafruit_GFX.h>
#include <math.h>
#include <stdio.h>

constexpr uint8_t MPU_ADDR = 0x68;
constexpr uint8_t ACCEL_CONFIG = 0x1C;
constexpr uint8_t ACCEL_XOUT_H = 0x3B;
constexpr uint8_t PWR_MGMT_1 = 0x6B;
constexpr float ACCEL_SCALE = 8192.0f;

constexpr int MPU_SDA_PIN = 21;
constexpr int MPU_SCL_PIN = 22;

constexpr int SCK1_PIN = 18;
constexpr int SCK2_PIN = 19;
constexpr int MOSI_PIN = 23;
constexpr int DC_PIN = 16;
constexpr int RST_PIN = 26;

constexpr int TOTAL_SHAKES = 18;
constexpr bool RUN_DISPLAY_TEST = false;

constexpr float SHAKE_THRESHOLD = 0.50f;
constexpr float QUIET_THRESHOLD = 0.15f;
constexpr uint32_t QUIET_MS = 300;
constexpr uint32_t SAMPLE_MS = 10;

constexpr uint16_t BLACK = 0x0000;
constexpr uint16_t WHITE = 0xFFFF;

// программный SPI, аргументы: CS, DC, MOSI, SCK, RST
// (!) оба CS подключены к GND, так как модули дисплеев битые
Adafruit_GC9A01A screen1(-1, DC_PIN, MOSI_PIN, SCK1_PIN, -1);
Adafruit_GC9A01A screen2(-1, DC_PIN, MOSI_PIN, SCK2_PIN, -1);

U8G2_FOR_ADAFRUIT_GFX text1;
U8G2_FOR_ADAFRUIT_GFX text2;

enum class ReadingStage {
    Collecting,
    PrimaryOnBoth,
    ResultShown
};

ReadingStage readingStage = ReadingStage::Collecting;

int shakes = 0;
int coinSum = 0;
uint8_t lineValues[6] = {};  // элемент 0 - нижняя черта

bool sensorReady = false;
bool armed = false;
uint32_t quietSince = 0;
uint32_t lastSample = 0;

// таблица гексаграмм
// строка - нижняя триграмма
// столбец - верхняя триграмма
// порядок индексов: земля, гром, вода, озеро, гора, огонь, ветер, небо
constexpr uint8_t KING_WEN[8][8] = {
    { 2, 16,  8, 45, 23, 35, 20, 12},
    {24, 51,  3, 17, 27, 21, 42, 25},
    { 7, 40, 29, 47,  4, 64, 59,  6},
    {19, 54, 60, 58, 41, 38, 61, 10},
    {15, 62, 39, 31, 52, 56, 53, 33},
    {36, 55, 63, 49, 22, 30, 37, 13},
    {46, 32, 48, 28, 18, 50, 57, 44},
    {11, 34,  5, 43, 26, 14,  9,  1}
};

bool writeRegister(uint8_t reg, uint8_t value) {
    Wire.beginTransmission(MPU_ADDR);
    Wire.write(reg);
    Wire.write(value);
    return Wire.endTransmission() == 0;
}

bool readMotion(float &motion) {
    Wire.beginTransmission(MPU_ADDR);
    Wire.write(ACCEL_XOUT_H);

    if (Wire.endTransmission(false) != 0) {
        return false;
    }

    if (Wire.requestFrom(MPU_ADDR, size_t(6)) != 6) {
        return false;
    }

    float sumSquares = 0.0f;

    for (int axis = 0; axis < 3; axis++) {
        const uint16_t highByte = Wire.read();
        const uint16_t lowByte = Wire.read();
        const int16_t raw = static_cast<int16_t>((highByte << 8) | lowByte);
        const float acceleration = raw / ACCEL_SCALE;
        sumSquares += acceleration * acceleration;
    }

    // по умолчанию, в состоянии покоя модуль ускорения близок к 1g при любом наклоне
    motion = fabsf(sqrtf(sumSquares) - 1.0f);
    return true;
}

bool isChangingLine(uint8_t value) {
    return value == 6 || value == 9;
}

bool isSolidLine(uint8_t value, bool transformed) {
    const bool solid = (value == 7 || value == 9);
    return transformed && isChangingLine(value) ? !solid : solid;
}

uint8_t hexagramNumber(bool transformed) {
    uint8_t pattern = 0;

    // младший бит соответствует нижней черте
    for (int i = 0; i < 6; i++) {
        if (isSolidLine(lineValues[i], transformed)) {
            pattern |= 1U << i;
        }
    }

    return KING_WEN[pattern & 0x07][pattern >> 3];
}

void initText(U8G2_FOR_ADAFRUIT_GFX &font, Adafruit_GC9A01A &screen) {
    font.begin(screen);
    font.setFont(u8g2_font_9x15_t_cyrillic);
    font.setFontMode(1);
    font.setForegroundColor(WHITE);
}

void drawCenteredText(U8G2_FOR_ADAFRUIT_GFX &font, int baselineY,
                      const char *label) {
    const int x = (240 - font.getUTF8Width(label)) / 2;
    font.drawUTF8(x, baselineY, label);
}

void showStatus(const char *label) {
    screen2.fillScreen(BLACK);
    drawCenteredText(text2, 125, label);
}

void drawHexagram(Adafruit_GC9A01A &screen, U8G2_FOR_ADAFRUIT_GFX &font,
                  const char *title, bool transformed, bool showMarks) {
    constexpr int centerX = 120;

    screen.fillScreen(BLACK);
    drawCenteredText(font, 36, title);

    for (int i = 0; i < 6; i++) {
        const uint8_t value = lineValues[i];
        const int y = 178 - i * 24;
        const int centerY = y + 4;

        if (isSolidLine(value, transformed)) {
            screen.fillRect(56, y, 128, 8, WHITE);
        } else {
            screen.fillRect(56, y, 54, 8, WHITE);
            screen.fillRect(130, y, 54, 8, WHITE);
        }

        if (showMarks && value == 6) {
            for (int offset = -2; offset <= 2; offset++) {
                screen.drawLine(
                    centerX - 6 + offset, centerY - 6,
                    centerX + 6 + offset, centerY + 6, WHITE
                );
                screen.drawLine(
                    centerX + 6 + offset, centerY - 6,
                    centerX - 6 + offset, centerY + 6, WHITE
                );
            }
        } else if (showMarks && value == 9) {
            screen.fillCircle(centerX, centerY, 10, WHITE);
            screen.fillCircle(centerX, centerY, 6, BLACK);
        }
    }

    char numberLabel[5];
    snprintf(numberLabel, sizeof(numberLabel), "%u.",
             static_cast<unsigned>(hexagramNumber(transformed)));
    drawCenteredText(font, 216, numberLabel);
}

void showReading() {
    drawHexagram(screen1, text1, "первичная", false, false);

    for (uint8_t value : lineValues) {
        if (isChangingLine(value)) {
            drawHexagram(screen2, text2, "вторичная", true, false);
            return;
        }
    }

    showStatus("Без");
}

void startNewReading() {
    shakes = 0;
    coinSum = 0;

    for (uint8_t &value : lineValues) {
        value = 0;
    }

    readingStage = ReadingStage::Collecting;

    screen1.fillScreen(BLACK);
    for (int i = 0; i < TOTAL_SHAKES; i++) {
        screen1.drawCircle(
            88 + (i % 3) * 32,
            185 - (i / 3) * 26,
            8,
            WHITE
        );
    }

    if (sensorReady) {
      screen2.fillScreen(BLACK);
      drawCenteredText(text2, 105, "Подбросьте");
      drawCenteredText(text2, 125, "монетку!");
      drawCenteredText(text2, 145, ":)");
  } else {
      showStatus("MPU ERROR");
  }

    armed = false;
    quietSince = millis();
}

void setup() {
    Serial.begin(115200);

    Wire.begin(MPU_SDA_PIN, MPU_SCL_PIN, 100000);
    sensorReady = writeRegister(PWR_MGMT_1, 0x01) &&
                  writeRegister(ACCEL_CONFIG, 0x08);

    pinMode(SCK1_PIN, OUTPUT);
    pinMode(SCK2_PIN, OUTPUT);
    digitalWrite(SCK1_PIN, LOW);
    digitalWrite(SCK2_PIN, LOW);

    pinMode(RST_PIN, OUTPUT);
    digitalWrite(RST_PIN, LOW);
    delay(20);
    digitalWrite(RST_PIN, HIGH);
    delay(150);

    screen1.begin();
    screen2.begin();
    initText(text1, screen1);
    initText(text2, screen2);

    if (RUN_DISPLAY_TEST) {
        screen1.fillScreen(0xF800);
        delay(1500);
        screen2.fillScreen(0x001F);
        delay(1500);
    }

    startNewReading();
}

void loop() {
    if (!sensorReady) {
        delay(10);
        return;
    }

    const uint32_t now = millis();

    if (now - lastSample < SAMPLE_MS) {
        return;
    }
    lastSample = now;

    float motion;
    if (!readMotion(motion)) {
        armed = false;
        quietSince = now;
        return;
    }

    if (!armed) {
        if (motion > QUIET_THRESHOLD) {
            quietSince = now;
        }

        if (now - quietSince >= QUIET_MS) {
            armed = true;
        }

        return;
    }

    if (motion < SHAKE_THRESHOLD) {
        return;
    }

    armed = false;
    quietSince = now;

    if (readingStage == ReadingStage::PrimaryOnBoth) {
        showReading();
        readingStage = ReadingStage::ResultShown;
        quietSince = millis();
        Serial.println("Result shown. Shake once more to restart.");
        return;
    }

    if (readingStage == ReadingStage::ResultShown) {
        startNewReading();
        Serial.println("New reading ready.");
        return;
    }

    const int index = shakes++;

    screen1.fillCircle(
        88 + (index % 3) * 32,
        185 - (index / 3) * 26,
        7,
        WHITE
    );

    Serial.printf("Shake %d/%d | deviation %.2f g\n",
                  shakes, TOTAL_SHAKES, motion);

    const int coin = random(2, 4);
    coinSum += coin;
    Serial.printf("Coin %d/%d = %d\n", shakes, TOTAL_SHAKES, coin);

    if (shakes % 3 == 0) {
        const int line = shakes / 3 - 1;
        lineValues[line] = coinSum;
        Serial.printf("Line %d (from bottom) = %d\n",
                      line + 1, coinSum);
        coinSum = 0;
    }

    if (shakes == TOTAL_SHAKES) {
        drawHexagram(screen1, text1, "исходная", false, true);
        drawHexagram(screen2, text2, "исходная", false, true);

        readingStage = ReadingStage::PrimaryOnBoth;
        quietSince = millis();
        Serial.println("Original shown on both screens. Shake once more.");
    }
}
