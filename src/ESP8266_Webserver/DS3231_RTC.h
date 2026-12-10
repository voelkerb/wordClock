/***************************************************
 Library for rtc time handling.
 
 License: Creative Common V1. 

 Benjamin Völker, voelkerb@me.com
 Embedded Systems Engineer
 ****************************************************/

#ifndef RTC_h
#define RTC_h

#include <Arduino.h>
#include <Wire.h>
#include <RTClib.h>

#define _MAX_RTC_TIME_STR_LENGTH 24
// Minimum time between two reads of the RTC in ms
#define MAX_UPDATE_SPEED 10
// Time between two attempts to find a missing RTC in ms
#define RTC_RETRY_INTV 30000

class Rtc {
  public:
    // Pass sda/scl = -1 to use the default I2C pins
    Rtc(int8_t sda = -1, int8_t scl = -1);
    bool init();
    DateTime update();
    void setTime(DateTime dt);
    char * timeStr(DateTime dt);
    char * timeStr();

    bool connected;
    // True if the RTC lost power, i.e. its time cannot be trusted
    bool lost;
    DateTime _now;

  private:
    const int8_t _SDA;
    const int8_t _SCL;
    char _timeStr[_MAX_RTC_TIME_STR_LENGTH];
    unsigned long _lastRequest;
    unsigned long _lastInit;
};

#endif
