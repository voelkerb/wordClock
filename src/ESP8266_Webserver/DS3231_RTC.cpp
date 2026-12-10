/***************************************************
 Library for rtc time handling.

 License: Creative Common V1. 

 Benjamin Völker, voelkerb@me.com
 Embedded Systems Engineer
 ****************************************************/

#include "DS3231_RTC.h"

static RTC_DS3231 ds3231;

Rtc::Rtc(int8_t sda, int8_t scl) : _SDA(sda), _SCL(scl) {
  lost = true;
  connected = false;
  _lastRequest = 0;
  _lastInit = 0;
  _now = DateTime((uint32_t)0);
  _timeStr[0] = '\0';
}

// A reset in the middle of a transfer can leave the DS3231 holding SDA low.
// Clock it out with up to 9 pulses on SCL and finish with a stop condition.
static void i2cBusRecover(uint8_t sda, uint8_t scl) {
  pinMode(sda, INPUT_PULLUP);
  pinMode(scl, INPUT_PULLUP);
  delayMicroseconds(10);
  Serial.printf("I2C idle levels: SDA %d, SCL %d\n", digitalRead(sda), digitalRead(scl));
  for (uint8_t i = 0; i < 9 && digitalRead(sda) == LOW; i++) {
    pinMode(scl, OUTPUT);
    digitalWrite(scl, LOW);
    delayMicroseconds(10);
    pinMode(scl, INPUT_PULLUP);
    delayMicroseconds(10);
  }
  pinMode(sda, OUTPUT);
  digitalWrite(sda, LOW);
  delayMicroseconds(10);
  pinMode(scl, INPUT_PULLUP);
  delayMicroseconds(10);
  pinMode(sda, INPUT_PULLUP);
  delayMicroseconds(10);
}

bool Rtc::init() {
  _lastInit = millis();
  uint8_t sda = _SDA != -1 ? _SDA : SDA;
  uint8_t scl = _SCL != -1 ? _SCL : SCL;
  i2cBusRecover(sda, scl);
  Wire.begin(sda, scl);

  // begin() fails if no device answers on the bus
  connected = ds3231.begin(&Wire);
  if (!connected) {
    Serial.printf("No RTC connected\n");
    return false;
  }
  lost = ds3231.lostPower();
  if (lost) {
    // Start with the compile time, a better time follows from NTP or the user
    ds3231.adjust(DateTime(F(__DATE__), F(__TIME__)));
  }
  // The mode is battery backed: a leftover 1 Hz mode makes the SQW pin (and any LED on it) blink
  Ds3231SqwPinMode sqw = ds3231.readSqwPinMode();
  Serial.printf("RTC SQW mode: 0x%02x\n", (unsigned)sqw);
  if (sqw != DS3231_OFF) {
    ds3231.writeSqwPinMode(DS3231_OFF);
    Serial.printf("RTC SQW output disabled\n");
  }
  Serial.printf("RTC temperature: %.2f\n", ds3231.getTemperature());
  return true;
}

void Rtc::setTime(DateTime dt) {
  if (!connected) return;
  ds3231.adjust(dt);
  _now = dt;
  _lastRequest = millis();
  // Indicate time can be trusted now
  lost = false;
}

DateTime Rtc::update() {
  if (!connected) {
    // Try again from time to time, a failing bus must not slow down the loop
    if (millis() - _lastInit > RTC_RETRY_INTV) init();
    if (!connected) return _now;
  }
  // The RTC requires some idle time before another now request is allowed
  if ((millis() - _lastRequest) < MAX_UPDATE_SPEED) return _now;
  _now = ds3231.now();
  _lastRequest = millis();
  return _now;
}

char * Rtc::timeStr() {
  return timeStr(update());
}

char * Rtc::timeStr(DateTime dt) {
  snprintf(_timeStr, _MAX_RTC_TIME_STR_LENGTH, "%02u/%02u/%04u %02u:%02u:%02u",
           dt.month(), dt.day(), dt.year(), dt.hour(), dt.minute(), dt.second());
  return _timeStr;
}
