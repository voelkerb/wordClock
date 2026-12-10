/***************************************************
 Library for time keeping.

 Feel free to use the code as it is.

 Benjamin Völker, voelkerb@me.com
 Embedded Systems
 University of Freiburg, Institute of Informatik
 ****************************************************/

#ifndef TIME_HANDLING_h
#define TIME_HANDLING_h

#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <WiFiUdp.h>
// Datetime object
#include <RTClib.h>

#include "DS3231_RTC.h"

#define _MAX_TIME_STR_LENGTH 42
// NTP time stamp is in the first 48 bytes
#define PACKET_SIZE_NTP 48

// Update interval to get new NTP time
#define NTP_UPDATE_INTV 120000
// Minimum time between two NTP tries
#define NTP_TRY_INTV 30000
// Time to wait for an NTP answer
#define NTP_TIMEOUT 2000

struct DST {
  bool active;
  uint8_t startdayOfWeek; // 0 or 7 = sunday
  uint8_t startMon;
  uint8_t startAfterDay;  // first startdayOfWeek on or after this day
  uint8_t stopdayOfWeek;
  uint8_t stopMon;
  uint8_t stopAfterDay;
  uint32_t seconds;       // shift of the daylight saving time
};

struct Timestamp {
  uint32_t seconds;
  uint32_t milliSeconds;
};

class TimeHandler {
  public:
    // Default DST: Germany (last sunday of march to last sunday of october, 01:00 UTC)
    TimeHandler(const char * ntpServerName, int locationOffset,
                Rtc * rtc = NULL,
                void (*ntpSyncCB)(void) = NULL,
                DST dst = {true, 7, 3, 25, 7, 10, 25, 3600});

    // Set the time given in local time (incl. daylight saving time)
    void setTime(DateTime dt);
    // Blocking NTP request, returns true on success
    bool updateNTPTime();

    // Local time as string, e.g. "03/25 12:34:56" or "03/25/2022 12:34:56.123"
    char * timeStr(bool shortForm = false);

    Timestamp timestamp();
    // Local time incl. daylight saving
    DateTime datetime();
    // UTC seconds since 1970
    uint32_t utc_seconds();
    // Update current time from NTP/RTC/internal clock
    void update();
    // If the current time looks plausible
    bool valid();
    DateTime timeZoneDST(uint32_t utcSeconds);

    bool networkConnected = false;

  private:
    Rtc * _rtc;
    const char * _ntpServerName;
    int _locationOffset;
    DST _dst;
    WiFiUDP _udpNtp;
    bool _udpBegun = false;
    byte _ntpBuffer[PACKET_SIZE_NTP];
    char _timeString[_MAX_TIME_STR_LENGTH];

    // Internal clock: _ntpTime is valid at the millis() value _ntpValidMillis
    Timestamp _ntpTime;
    unsigned long _ntpValidMillis = 0;
    Timestamp _currentTime;
    bool _begun = false;

    bool _synced = false;
    unsigned long _lastNTPSync = 0;
    unsigned long _lastNTPTry = 0;
    bool _triedNTP = false;
    bool _syncedNow = false;

    // Daylight saving boundaries (UTC) for _dstYear
    int _dstYear = 0;
    uint32_t _tsD1 = 0;
    uint32_t _tsD2 = 0;

    void (*_ntpSyncCB)(void);

    void _begin();
    void _advanceInternalClock();
    void _ensureDST(uint32_t utcSeconds);
    bool _inDST(uint32_t utcSeconds);
    uint32_t _localToUtc(uint32_t localSeconds);
    uint32_t _dstBoundary(int year, uint8_t month, uint8_t afterDay, uint8_t dayOfWeek);
    int _dow(int y, int m, int d);
    bool _plausible(uint32_t utcSeconds);
    bool _getTimeNTP();
};

#endif
