/***************************************************
 Library for time keeping.

 Feel free to use the code as it is.

 Benjamin Völker, voelkerb@me.com
 Embedded Systems
 University of Freiburg, Institute of Informatik
 ****************************************************/

#include "timeHandling.h"

// _________________________________________________________________________
TimeHandler::TimeHandler(const char * ntpServerName, int locationOffset, Rtc * rtc, void (*ntpSyncCB)(void), DST dst) {
  _rtc = rtc;
  _ntpServerName = ntpServerName;
  _locationOffset = locationOffset;
  _ntpSyncCB = ntpSyncCB;
  _dst = dst;
  _ntpTime = {0, 0};
  _currentTime = {0, 0};
  _timeString[0] = '\0';
}

// _________________________________________________________________________
void TimeHandler::_begin() {
  if (_begun) return;
  _begun = true;
  // Without any other source, start at compile time (local time)
  uint32_t compiled = DateTime(F(__DATE__), F(__TIME__)).unixtime();
  _ntpTime.seconds = _localToUtc(compiled);
  _ntpTime.milliSeconds = 0;
  _ntpValidMillis = millis();
}

// _________________________________________________________________________
uint32_t TimeHandler::utc_seconds() {
  update();
  return _currentTime.seconds;
}

// _________________________________________________________________________
Timestamp TimeHandler::timestamp() {
  update();
  return _currentTime;
}

// _________________________________________________________________________
DateTime TimeHandler::datetime() {
  update();
  return timeZoneDST(_currentTime.seconds);
}

// _________________________________________________________________________
bool TimeHandler::updateNTPTime() {
  _begin();
  _lastNTPTry = millis();
  _triedNTP = true;
  if (!_getTimeNTP()) return false;
  _lastNTPSync = millis();
  _synced = true;
  _advanceInternalClock();

  // If we have an rtc connected update it
  if (_rtc != NULL && _rtc->connected) {
    DateTime dt = timeZoneDST(_currentTime.seconds);
    Serial.printf("Updating RTC with time: %s\n", _rtc->timeStr(dt));
    _rtc->setTime(dt);
  }
  _syncedNow = true;
  return true;
}

// _________________________________________________________________________
void TimeHandler::setTime(DateTime dt) {
  _begin();
  uint32_t utc = _localToUtc(dt.unixtime());
  _ntpTime.seconds = utc;
  _ntpTime.milliSeconds = 0;
  _ntpValidMillis = millis();
  _currentTime = _ntpTime;
  if (_rtc != NULL && _rtc->connected) _rtc->setTime(dt);
}

// _________________________________________________________________________
// Move the reference point of the internal clock to now, avoids millis() overflow issues
void TimeHandler::_advanceInternalClock() {
  unsigned long now = millis();
  uint32_t total = _ntpTime.milliSeconds + (uint32_t)(now - _ntpValidMillis);
  _ntpTime.seconds += total / 1000;
  _ntpTime.milliSeconds = total % 1000;
  _ntpValidMillis = now;
  _currentTime = _ntpTime;
}

// _________________________________________________________________________
void TimeHandler::update() {
  _begin();
  bool ntpDue = networkConnected && strlen(_ntpServerName) >= 3 &&
                (!_synced || (millis() - _lastNTPSync) > NTP_UPDATE_INTV) &&
                (!_triedNTP || (millis() - _lastNTPTry) > NTP_TRY_INTV);
  if (ntpDue) updateNTPTime();

  _advanceInternalClock();
  if (_rtc != NULL && _rtc->connected) {
    DateTime rtcNow = _rtc->update();
    // The RTC holds local time. Ignore it as long as it has never been read
    if (rtcNow.unixtime() > 0) {
      _currentTime.milliSeconds = 0;
      _currentTime.seconds = _localToUtc(rtcNow.unixtime());
    }
  }

  if (_syncedNow) {
    _syncedNow = false;
    if (_ntpSyncCB != NULL) _ntpSyncCB();
  }
}

// _________________________________________________________________________
bool TimeHandler::_getTimeNTP() {
  if (strlen(_ntpServerName) < 3) return false;
  if (!_udpBegun) {
    _udpBegun = _udpNtp.begin(2390);
    if (!_udpBegun) return false;
  }

  IPAddress serverIP;
  if (!WiFi.hostByName(_ntpServerName, serverIP)) {
    Serial.printf("Cannot resolve NTP server %s\n", _ntpServerName);
    return false;
  }
  // Drop outdated answers
  while (_udpNtp.parsePacket() > 0) _udpNtp.flush();

  memset(_ntpBuffer, 0, PACKET_SIZE_NTP);
  _ntpBuffer[0] = 0b11100011; // LI, Version, Mode
  _ntpBuffer[1] = 0;          // Stratum, or type of clock
  _ntpBuffer[2] = 6;          // Polling Interval
  _ntpBuffer[3] = 0xEC;       // Peer Clock Precision
  _ntpBuffer[12] = 49;
  _ntpBuffer[13] = 0x4E;
  _ntpBuffer[14] = 49;
  _ntpBuffer[15] = 52;

  unsigned long start = millis();
  _udpNtp.beginPacket(serverIP, 123);
  _udpNtp.write(_ntpBuffer, PACKET_SIZE_NTP);
  _udpNtp.endPacket();

  int cb = _udpNtp.parsePacket();
  while (cb < PACKET_SIZE_NTP) {
    if (millis() - start > NTP_TIMEOUT) {
      Serial.printf("No NTP response\n");
      return false;
    }
    // yield() alone does not reset the soft WDT, this loop may follow other blocking calls
    ESP.wdtFeed();
    delay(1);
    cb = _udpNtp.parsePacket();
  }

  unsigned long received = millis();
  // Assume symmetric delay
  unsigned long tripDelayMs = (received - start) / 2;
  _udpNtp.read(_ntpBuffer, PACKET_SIZE_NTP);

  // Transmit timestamp: seconds since 1900 and fraction
  uint32_t secsSince1900 = (uint32_t)_ntpBuffer[40] << 24 | (uint32_t)_ntpBuffer[41] << 16 |
                           (uint32_t)_ntpBuffer[42] << 8  | (uint32_t)_ntpBuffer[43];
  uint32_t frac = (uint32_t)_ntpBuffer[44] << 24 | (uint32_t)_ntpBuffer[45] << 16 |
                  (uint32_t)_ntpBuffer[46] << 8  | (uint32_t)_ntpBuffer[47];
  uint32_t ms = ((uint64_t)frac * 1000) >> 32;
  // Unix time starts on Jan 1 1970, that are 2208988800 seconds after 1900
  uint32_t epoch = secsSince1900 - 2208988800UL;

  if (!_plausible(epoch)) {
    Serial.printf("Implausible NTP time %lu\n", (unsigned long)epoch);
    return false;
  }
  _ntpTime.seconds = epoch;
  _ntpTime.milliSeconds = ms;
  _ntpValidMillis = received - tripDelayMs;
  return true;
}

// _________________________________________________________________________
bool TimeHandler::_plausible(uint32_t utcSeconds) {
  int year = DateTime(utcSeconds).year();
  return year >= 2018 && year <= 2100;
}

// _________________________________________________________________________
bool TimeHandler::valid() {
  if (_currentTime.seconds == 0) return false;
  return _plausible(_currentTime.seconds);
}

// _________________________________________________________________________
char * TimeHandler::timeStr(bool shortForm) {
  update();
  DateTime dt = timeZoneDST(_currentTime.seconds);
  if (shortForm) {
    snprintf(_timeString, _MAX_TIME_STR_LENGTH, "%02u/%02u %02u:%02u:%02u", dt.month(), dt.day(),
             dt.hour(), dt.minute(), dt.second());
  } else {
    snprintf(_timeString, _MAX_TIME_STR_LENGTH, "%02u/%02u/%04u %02u:%02u:%02u.%03u", dt.month(), dt.day(), dt.year(),
             dt.hour(), dt.minute(), dt.second(), (unsigned int)_currentTime.milliSeconds);
  }
  return _timeString;
}

// _________________________________________________________________________
// Day of week, 0 = sunday ... 6 = saturday
int TimeHandler::_dow(int y, int m, int d) {
  static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  y -= m < 3;
  return (y + y/4 - y/100 + y/400 + t[m-1] + d) % 7;
}

// _________________________________________________________________________
// UTC timestamp 01:00 of the first dayOfWeek on or after afterDay
uint32_t TimeHandler::_dstBoundary(int year, uint8_t month, uint8_t afterDay, uint8_t dayOfWeek) {
  int day = afterDay + (7 + dayOfWeek - _dow(year, month, afterDay)) % 7;
  return DateTime(year, month, day, 1, 0, 0).unixtime();
}

// _________________________________________________________________________
void TimeHandler::_ensureDST(uint32_t utcSeconds) {
  int year = DateTime(utcSeconds).year();
  if (year == _dstYear) return;
  _dstYear = year;
  _tsD1 = _dstBoundary(year, _dst.startMon, _dst.startAfterDay, _dst.startdayOfWeek);
  _tsD2 = _dstBoundary(year, _dst.stopMon, _dst.stopAfterDay, _dst.stopdayOfWeek);
}

// _________________________________________________________________________
bool TimeHandler::_inDST(uint32_t utcSeconds) {
  if (!_dst.active) return false;
  _ensureDST(utcSeconds);
  return utcSeconds >= _tsD1 && utcSeconds < _tsD2;
}

// _________________________________________________________________________
uint32_t TimeHandler::_localToUtc(uint32_t localSeconds) {
  uint32_t candidate = localSeconds - _locationOffset - _dst.seconds;
  if (_inDST(candidate)) return candidate;
  return localSeconds - _locationOffset;
}

// _________________________________________________________________________
DateTime TimeHandler::timeZoneDST(uint32_t utcSeconds) {
  uint32_t local = utcSeconds + _locationOffset;
  if (_inDST(utcSeconds)) local += _dst.seconds;
  return DateTime(local);
}
