#include <Arduino.h>

// Must be set before FastLED is included: no interrupts while writing LEDs (the WiFi NMI still fires)
#ifndef FASTLED_ALLOW_INTERRUPTS
#define FASTLED_ALLOW_INTERRUPTS 0
#endif

#include <ESP8266WiFi.h>
#include <ESP8266mDNS.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <ArduinoOTA.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <EEPROM.h>
#include <LittleFS.h>
#include <FastLED.h>

#include "ESPTemplateProcessor.h"
#include "config.h"
#include "network.h"
#include "DS3231_RTC.h"
#include "timeHandling.h"
#include "clocktwo_defines.h"

// Build with -D ROBUST_WS2812 (env d1_mini_oldleds) for very old WS2812 that shift by one pixel
#ifdef ROBUST_WS2812
#include "RobustWS2812.h"
#endif

uint32_t ledFrameResends = 0;

#define DATA_PIN D3
#define OTA_PASSWORD "clocktwo"

void mylog(const char* _log, ...) __attribute__((format(printf, 1, 2)));
void ntpUpdated();
void onWifiConnect();
void onWifiDisconnect();
void handleSerial();
void handleCaptivePortal();
void mqttCallback(char* topic, byte* message, unsigned int length);

bool updating = false;
// Time (millis) at which a pending restart happens, 0 if none
unsigned long restartAt = 0;

Rtc rtc;
Configuration conf;

#define TCP_UPDATE_INTV 200
unsigned long tcpTimer = 0;
#define MAX_CLIENTS 3
WiFiServer tcpServer(54321);
// TCP clients used as remote log, current connected state
WiFiClient client[MAX_CLIENTS];
bool clientConnected[MAX_CLIENTS] = {false};

// Web server for configuration on port 80
ESP8266WebServer webServer(80);
// Captive portal: while we run the access point every DNS name resolves to us
DNSServer dnsServer;
bool dnsRunning = false;
ESPTemplateProcessor templateProcessor(webServer);

#define MQTT_NEWTRY 30000
unsigned long mqttTimer = 0;
bool mqttTried = false;
WiFiClient pubClient;
PubSubClient mqttClient(pubClient);
bool mqttConnected = false;

#define COMMAND_MAX_SIZE 300
char command[COMMAND_MAX_SIZE] = {'\0'};
JsonDocument docRcv;

#define MAX_TOPIC_LEN 50
char pubSubTopic[MAX_TOPIC_LEN] = {'\0'};
char pubOnTopic[MAX_TOPIC_LEN] = {'\0'};
char pubColorTopic[MAX_TOPIC_LEN] = {'\0'};

// Time zone offset to UTC without daylight saving (CET), see TimeHandler for DST rules
TimeHandler myTime(conf.myConf.timeServer, 1 * 3600, &rtc, &ntpUpdated);

CRGB leds[NUM_LEDS_ALL];
// Word color currently used
CRGB wordColor;

uint8_t lastMinute = 255;

void printConfig() {
  mylog("Name: %s", conf.myConf.name);
  mylog("mqttServer: %s", conf.myConf.mqttServer);
  mylog("mqttUser: %s", conf.myConf.mqttUser);
  mylog("mqttPort: %u", conf.myConf.mqttPort);
  mylog("timeServer: %s", conf.myConf.timeServer);
  mylog("Brightness: %u", conf.myConf.brightness);
  mylog("Night: %lu-%lu", (unsigned long)conf.myConf.secondsNightStart, (unsigned long)conf.myConf.secondsNightStop);
  mylog("DayColor: %u,%u,%u", conf.myConf.fgColor.red, conf.myConf.fgColor.green, conf.myConf.fgColor.blue);
  mylog("BackColor: %u,%u,%u", conf.myConf.bgColor.red, conf.myConf.bgColor.green, conf.myConf.bgColor.blue);
  mylog("NightColor: %u,%u,%u", conf.myConf.nightColor.red, conf.myConf.nightColor.green, conf.myConf.nightColor.blue);
}

void initLEDs() {
#ifdef ROBUST_WS2812
  // A FastLED controller registers itself on construction: only create the one in use
  switch (conf.myConf.colorOrder) {
    case ORDER_VALUE_GRB: FastLED.addLeds(new RobustWS2812<DATA_PIN, GRB>(), leds, NUM_LEDS_ALL); break;
    case ORDER_VALUE_BRG: FastLED.addLeds(new RobustWS2812<DATA_PIN, BRG>(), leds, NUM_LEDS_ALL); break;
    default:  FastLED.addLeds(new RobustWS2812<DATA_PIN, RGB>(), leds, NUM_LEDS_ALL); break;
  }
#else
  switch (conf.myConf.colorOrder) {
    case ORDER_VALUE_GRB: FastLED.addLeds<WS2812B, DATA_PIN, GRB>(leds, NUM_LEDS_ALL); break;
    case ORDER_VALUE_BRG: FastLED.addLeds<WS2812B, DATA_PIN, BRG>(leds, NUM_LEDS_ALL); break;
    default:  FastLED.addLeds<WS2812B, DATA_PIN, RGB>(leds, NUM_LEDS_ALL); break;
  }
#endif
}

// Wipe colors in LED by LED: switching all LEDs at once causes a current step that can brown out the ESP
void testLEDs() {
  const CRGB colors[] = {CRGB(50, 0, 0), CRGB(0, 50, 0), CRGB(0, 0, 50), CRGB(50, 50, 50)};
  for (const CRGB& c : colors) {
    for (int i = 0; i < NUM_LEDS_ALL; i++) {
      leds[i] = c;
      FastLED.show();
      delayMicroseconds(200);
    }
    delay(100);
  }
}

// Boot loop guard: count fast consecutive resets in RTC memory (survives resets, not power loss)
#define BOOT_MAGIC 0xC10C7A0Eu
#define SAFE_MODE_BOOTS 3
#define BOOT_OK_MS 300000
struct BootInfo { uint32_t magic; uint32_t count; };
BootInfo bootInfo;
bool safeMode = false;
bool bootMarkedOk = false;

void checkBootLoop() {
  ESP.rtcUserMemoryRead(64, (uint32_t*)&bootInfo, sizeof(bootInfo));
  if (bootInfo.magic != BOOT_MAGIC || ESP.getResetInfoPtr()->reason == REASON_DEFAULT_RST) {
    bootInfo.magic = BOOT_MAGIC;
    bootInfo.count = 0;
  }
  bootInfo.count++;
  ESP.rtcUserMemoryWrite(64, (uint32_t*)&bootInfo, sizeof(bootInfo));
  safeMode = bootInfo.count > SAFE_MODE_BOOTS;
}

void markBootOk() {
  if (bootMarkedOk || millis() < BOOT_OK_MS) return;
  bootMarkedOk = true;
  bootInfo.count = 0;
  ESP.rtcUserMemoryWrite(64, (uint32_t*)&bootInfo, sizeof(bootInfo));
}

void setup() {
  Serial.begin(115200);
  delay(500);
  checkBootLoop();
  mylog("Reset: %s, boot %lu%s", ESP.getResetReason().c_str(), (unsigned long)bootInfo.count, safeMode ? " -> SAFE MODE" : "");
  if (ESP.getResetInfoPtr()->reason == REASON_EXCEPTION_RST) mylog("%s", ESP.getResetInfo().c_str());
  LittleFS.begin();
  conf.init();
  conf.load();

  rtc.init();
  mylog("RTC: %s", rtc.connected ? "connected" : "not found");
  if (rtc.connected) mylog("RTC Time: %s", rtc.timeStr());
  printConfig();

  if (conf.myConf.colorOrder != ORDER_VALUE_RGB && conf.myConf.colorOrder != ORDER_VALUE_GRB && conf.myConf.colorOrder != ORDER_VALUE_BRG) {
    conf.myConf.colorOrder = ORDER_VALUE_RGB;
  }
  initLEDs();
  FastLED.setBrightness(conf.myConf.brightness);
  FastLED.setMaxPowerInVoltsAndMilliamps(5, 1500);
  if (!safeMode) testLEDs();

  Network::init(conf.myConf.name, conf.myConf.SSID, conf.myConf.PWD, onWifiConnect, onWifiDisconnect, &mylog);

  webServer.on("/", handleRoot);
  webServer.on("/wifi", handleWifi);
  webServer.on("/color", handleColor);
  webServer.on("/general", handleGeneral);
  webServer.onNotFound([]() {
    // Captive portal probes (generate_204, hotspot-detect.html, ...) end up here: send them to the page
    if (Network::apMode) {
      webServer.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
      webServer.send(302, "text/plain", "");
    } else {
      webServer.send(404, "text/plain", "Not found");
    }
  });
  webServer.begin();

  setupOTA();
  // PubSubClient busy-waits without yield for the broker answer: keep it well below the 3 s soft WDT
  pubClient.setTimeout(1000);
  mqttClient.setSocketTimeout(1);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setServer(conf.myConf.mqttServer, conf.myConf.mqttPort);
  updateDisplay();

  mylog("Setup done");
}

void loop() {
  Network::update();
  MDNS.update();
  ArduinoOTA.handle();
  // Do not do anything on ota update
  if (updating) return;

  if (restartAt != 0 && (long)(millis() - restartAt) >= 0) ESP.restart();
  markBootOk();

  if (!safeMode) handleMQTTConnect();
  handleTCPClients();
  webServer.handleClient();
  handleSerial();
  handleCaptivePortal();

  // Redraw as soon as the minute changes
  DateTime now = myTime.datetime();
  if (now.minute() != lastMinute) updateDisplay();
}

void handleCaptivePortal() {
  if (Network::apMode && !dnsRunning) {
    dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
    dnsRunning = dnsServer.start(53, "*", WiFi.softAPIP());
  } else if (!Network::apMode && dnsRunning) {
    dnsServer.stop();
    dnsRunning = false;
  }
  if (dnsRunning) dnsServer.processNextRequest();
}

// Restart shortly after the current web request has been answered
void scheduleRestart() {
  restartAt = millis() + 500;
  if (restartAt == 0) restartAt = 1;
}

//===============================================================
// Web server
//===============================================================
String color2String(const CRGB& color) {
  char str[7] = {'\0'};
  snprintf(str, sizeof(str), "%02X%02X%02X", color.red, color.green, color.blue);
  return String(str);
}

String secondsToTime(uint32_t seconds) {
  char str[6] = {'\0'};
  snprintf(str, sizeof(str), "%02u:%02u", (unsigned)(seconds / 3600 % 24), (unsigned)(seconds / 60 % 60));
  return String(str);
}

String indexProcessor(const String& key) {
  if (key == "NAME") return String(conf.myConf.name);
  if (key == "TIMES") return String(conf.myConf.timeServer);
  if (key == "MQTT") return String(conf.myConf.mqttServer);
  if (key == "SSID") return String(conf.myConf.SSID);
  if (key == "BRIGHTNESS") return String((conf.myConf.brightness * 100 + 127) / 255);
  if (key == "FGCOLOR") return color2String(conf.myConf.fgColor);
  if (key == "BGCOLOR") return color2String(conf.myConf.bgColor);
  if (key == "NIGHTCOLOR") return color2String(conf.myConf.nightColor);
  if (key == "NIGHTSTART") return secondsToTime(conf.myConf.secondsNightStart);
  if (key == "NIGHTSTOP") return secondsToTime(conf.myConf.secondsNightStop);
  if (key == "ORDER_RGB") return conf.myConf.colorOrder == ORDER_VALUE_RGB ? "checked" : "";
  if (key == "ORDER_GRB") return conf.myConf.colorOrder == ORDER_VALUE_GRB ? "checked" : "";
  if (key == "ORDER_BRG") return conf.myConf.colorOrder == ORDER_VALUE_BRG ? "checked" : "";
  return "";
}

void handleRoot() {
  if (!templateProcessor.send("/index.html", indexProcessor)) {
    webServer.send(500, "text/plain", "index.html missing, upload the filesystem image (pio run -t uploadfs)");
  }
}

void redirectHome() {
  webServer.sendHeader("Location", "/");
  webServer.send(303);
}

// Parse "HH:MM" into seconds of the day
bool parseTimeOfDay(const String& str, uint32_t &seconds) {
  unsigned hour, minute;
  if (sscanf(str.c_str(), "%u:%u", &hour, &minute) != 2 || hour > 23 || minute > 59) return false;
  seconds = hour * 3600 + minute * 60;
  return true;
}

// Only letters, digits and '-' are allowed in host names
bool validName(const String& name) {
  if (name.length() < 1 || name.length() >= MAX_NAME_LEN) return false;
  for (size_t i = 0; i < name.length(); i++) {
    if (!isAlphaNumeric(name[i]) && name[i] != '-') return false;
  }
  return true;
}

// Parse "RRGGBB" with optional leading '#'
bool hexToCRGB(const String& hex, CRGB &color) {
  const char * pos = hex.c_str();
  if (pos[0] == '#') pos++;
  if (strlen(pos) != 6) return false;
  char * end = NULL;
  uint32_t value = strtoul(pos, &end, 16);
  if (*end != '\0') return false;
  color = CRGB((value >> 16) & 0xFF, (value >> 8) & 0xFF, value & 0xFF);
  return true;
}

void handleGeneral() {
  String mqtt = webServer.arg("MQTT");
  String name = webServer.arg("Name");
  String time = webServer.arg("Time");
  String timeServer = webServer.arg("TimeS");
  mqtt.trim();
  name.trim();
  timeServer.trim();

  uint32_t seconds;
  if (parseTimeOfDay(webServer.arg("NightStart"), seconds)) conf.myConf.secondsNightStart = seconds;
  if (parseTimeOfDay(webServer.arg("NightStop"), seconds)) conf.myConf.secondsNightStop = seconds;

  if (mqtt.length() > 2 && mqtt.length() < MAX_DNS_LEN) {
    mylog("MQTT: %s", mqtt.c_str());
    conf.setMQTTServer(mqtt.c_str(), 1883, "", "");
    // Need to reconnect mqtt
    mqttClient.disconnect();
    mqttClient.setServer(conf.myConf.mqttServer, conf.myConf.mqttPort);
  }
  if (timeServer.length() > 2 && timeServer.length() < MAX_DNS_LEN) {
    mylog("TimeS: %s", timeServer.c_str());
    conf.setTimeServerAddress(timeServer.c_str());
  }
  bool nameChanged = false;
  if (validName(name) && name != conf.myConf.name) {
    mylog("Name: %s", name.c_str());
    conf.setName(name.c_str());
    nameChanged = true;
  }
  // "YYYY-MM-DDTHH:MM[:SS]"
  unsigned year, month, day, hour, minute, second = 0;
  if (sscanf(time.c_str(), "%u-%u-%uT%u:%u:%u", &year, &month, &day, &hour, &minute, &second) >= 5 &&
      year >= 2018 && year <= 2099 && month >= 1 && month <= 12 && day >= 1 && day <= 31 &&
      hour < 24 && minute < 60 && second < 60) {
    myTime.setTime(DateTime(year, month, day, hour, minute, second));
    mylog("New Time: %s", myTime.timeStr());
  }
  conf.store();
  updateDisplay();
  redirectHome();
  // The name is used for host name, mDNS, access point and mqtt topics
  if (nameChanged) scheduleRestart();
}

void handleWifi() {
  String ssid = webServer.arg("SSID");
  String pwd = webServer.arg("PWD");
  if (ssid.length() < 1 || ssid.length() >= MAX_NETWORK_LEN || pwd.length() >= MAX_PWD_LEN) {
    webServer.send(400, "text/plain", "Invalid SSID or password");
    return;
  }
  mylog("WiFi submit: SSID \"%s\" (%u), pwd length %u", ssid.c_str(), (unsigned)ssid.length(), (unsigned)pwd.length());
  conf.setNetwork(ssid.c_str(), pwd.c_str());
  // Answer first, the connect attempt might drop the access point
  redirectHome();
  Network::checkNetwork();
}

void handleColor() {
  CRGB color;
  if (webServer.hasArg("fgColor") && hexToCRGB(webServer.arg("fgColor"), color)) conf.myConf.fgColor = color;
  if (webServer.hasArg("bgColor") && hexToCRGB(webServer.arg("bgColor"), color)) conf.myConf.bgColor = color;
  if (webServer.hasArg("nightColor") && hexToCRGB(webServer.arg("nightColor"), color)) conf.myConf.nightColor = color;
  if (webServer.hasArg("brightness")) {
    int percent = constrain(webServer.arg("brightness").toInt(), 0, 100);
    conf.myConf.brightness = (uint8_t)((percent * 255 + 50) / 100);
    FastLED.setBrightness(conf.myConf.brightness);
  }

  bool restart = false;
  String order = webServer.arg("order");
  uint8_t newOrder = conf.myConf.colorOrder;
  if (order == "RGB") newOrder = ORDER_VALUE_RGB;
  else if (order == "GRB") newOrder = ORDER_VALUE_GRB;
  else if (order == "BRG") newOrder = ORDER_VALUE_BRG;
  if (newOrder != conf.myConf.colorOrder) {
    conf.myConf.colorOrder = newOrder;
    mylog("Color order: %s", order.c_str());
    // The LED driver is set up at compile time, this needs a restart
    restart = true;
  }

  conf.store();
  updateDisplay();
  redirectHome();
  if (restart) scheduleRestart();
}

//===============================================================
// Clock face
//===============================================================
// Per five minute interval: {minute word, preposition, extra word}, -1 if unused
static const int8_t intervalWords[12][3] = {
  {-1,              UHR,  -1},
  {FUENF_MINUTE,    NACH, -1},
  {ZEHN_MINUTE,     NACH, -1},
  {VIERTEL_MINUTE,  NACH, -1},
  {ZWANZIG_MINUTE,  NACH, -1},
  {FUENF_MINUTE,    VOR,  HALB},
  {HALB,            -1,   -1},
  {FUENF_MINUTE,    NACH, HALB},
  {ZWANZIG_MINUTE,  VOR,  -1},
  {DREIVIER_MINUTE, -1,   -1},
  {ZEHN_MINUTE,     VOR,  -1},
  {FUENF_MINUTE,    VOR,  -1},
};

// Hour words, index is hour % 12
static const int8_t hourWords[12] = {
  ZWOELF_HOUR, EINS_HOUR, ZWEI_HOUR, DREI_HOUR, VIER_HOUR, FUENF_HOUR,
  SECHS_HOUR, SIEBEN_HOUR, ACHT_HOUR, NEUN_HOUR, ZEHN_HOUR, ELF_HOUR
};

// LED index of a column in a row. The LEDs are wired as snake starting at the last LED
int ledIndex(int row, int col) {
  if (row % 2 == 0) return NUM_LEDS - 1 - row * NUM_LEDS_ROW - col;
  return NUM_LEDS - 1 - row * NUM_LEDS_ROW - (NUM_LEDS_COL - col);
}

void setWord(int word) {
  if (word < 0) return;
  for (int j = 0; j < timeArray[word][LENGTH]; j++) {
    leds[ledIndex(timeArray[word][ROW], timeArray[word][COL] + j)] = wordColor;
  }
}

void setDot(int dot) {
  if (dot >= 1) leds[DOT_ONE] = wordColor;
  if (dot >= 2) leds[DOT_TWO] = wordColor;
  if (dot >= 3) leds[DOT_THREE] = wordColor;
  if (dot >= 4) leds[DOT_FOUR] = wordColor;
}

bool isNight(uint32_t secondsOfDay) {
  uint32_t start = conf.myConf.secondsNightStart;
  uint32_t stop = conf.myConf.secondsNightStop;
  if (start == stop) return false;
  if (start < stop) return start <= secondsOfDay && secondsOfDay < stop;
  // Night spans midnight
  return secondsOfDay >= start || secondsOfDay < stop;
}

void updateDisplay() {
  DateTime now = myTime.datetime();
  int hour = now.hour();
  int minute = now.minute();
  lastMinute = minute;

  bool night = isNight(hour * 3600UL + minute * 60UL);
  if (night) {
    wordColor = conf.myConf.nightColor;
    fill_solid(leds, NUM_LEDS_ALL, CRGB::Black);
  } else {
    wordColor = conf.myConf.fgColor;
    fill_solid(leds, NUM_LEDS_ALL, conf.myConf.bgColor);
  }
  mylog("%02d:%02d Uhr, Night: %s", hour, minute, night ? "yes" : "no");

  setWord(ES);
  setWord(IST);
  setDot(minute % 5);

  int interval = minute / 5;
  for (int i = 0; i < 3; i++) setWord(intervalWords[interval][i]);

  // From "fünf vor halb" on the next hour is named
  int hourIndex = (hour + (interval >= 5 ? 1 : 0)) % 12;
  int hourWord = hourWords[hourIndex];
  if (hourIndex == 1 && interval == 0) hourWord = EIN_HOUR;
  setWord(hourWord);

  FastLED.show();
  static uint32_t loggedResends = 0;
  if (ledFrameResends != loggedResends) {
    loggedResends = ledFrameResends;
    mylog("LED frame resends: %lu", (unsigned long)ledFrameResends);
  }
}

void ntpUpdated() {
  updateDisplay();
}

//===============================================================
// MQTT and JSON commands
//===============================================================
// Read [r,g,b]
bool readColor(JsonVariantConst variant, CRGB &color) {
  JsonArrayConst array = variant.as<JsonArrayConst>();
  if (array.size() < 3) return false;
  color = CRGB((uint8_t)array[0].as<int>(), (uint8_t)array[1].as<int>(), (uint8_t)array[2].as<int>());
  return true;
}

// Read [hour, minute]
bool readTimeOfDay(JsonVariantConst variant, uint32_t &seconds) {
  JsonArrayConst array = variant.as<JsonArrayConst>();
  if (array.size() < 2) return false;
  int hour = array[0].as<int>();
  int minute = array[1].as<int>();
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return false;
  seconds = hour * 3600UL + minute * 60UL;
  return true;
}

void publishColor() {
  if (!mqttClient.connected()) return;
  char colors[12] = {'\0'};
  snprintf(colors, sizeof(colors), "%u,%u,%u", conf.myConf.fgColor.red, conf.myConf.fgColor.green, conf.myConf.fgColor.blue);
  mqttClient.publish(pubColorTopic, colors);
}

// All commands look like: {"color":[r,g,b], "bgColor":[r,g,b], "nightColor":[r,g,b],
//                          "nightStart":[h,m], "nightStop":[h,m]}
void handleJSON() {
  bool validCmd = false;
  CRGB color;
  uint32_t seconds;
  if (readColor(docRcv["color"], color)) {
    conf.myConf.fgColor = color;
    validCmd = true;
  }
  if (readColor(docRcv["bgColor"], color)) {
    conf.myConf.bgColor = color;
    validCmd = true;
  }
  if (readColor(docRcv["nightColor"], color)) {
    conf.myConf.nightColor = color;
    validCmd = true;
  }
  if (readTimeOfDay(docRcv["nightStart"], seconds)) {
    conf.myConf.secondsNightStart = seconds;
    validCmd = true;
  }
  if (readTimeOfDay(docRcv["nightStop"], seconds)) {
    conf.myConf.secondsNightStop = seconds;
    validCmd = true;
  }

  if (validCmd) {
    conf.store();
    printConfig();
    updateDisplay();
  } else {
    mylog("unknown cmd");
  }
  publishColor();
}

void mqttCallback(char* topic, byte* message, unsigned int length) {
  if (length >= COMMAND_MAX_SIZE) {
    mylog("MQTT msg too long: %u", length);
    return;
  }
  memcpy(command, message, length);
  command[length] = '\0';
  mylog("MQTT msg on topic: %s: %s", topic, command);

  // The last topic level is the command
  const char * topicEnd = strrchr(topic, '/');
  topicEnd = topicEnd == NULL ? topic : topicEnd + 1;

  if (strcmp(topicEnd, "cmd") == 0) {
    DeserializationError error = deserializeJson(docRcv, command);
    if (error) {
      mylog("deserializeJson() failed: %s", error.c_str());
    } else {
      handleJSON();
    }
  } else if (strcmp(topicEnd, "on") == 0) {
    if (mqttClient.connected()) mqttClient.publish(pubOnTopic, "1");
  } else if (strcmp(topicEnd, "color") == 0) {
    publishColor();
  }
}

void onMqttConnect() {
  mylog("MQTT server %s connected", conf.myConf.mqttServer);
  snprintf(pubSubTopic, MAX_TOPIC_LEN, "%s/set/+", conf.myConf.name);
  snprintf(pubOnTopic, MAX_TOPIC_LEN, "%s/get/on", conf.myConf.name);
  snprintf(pubColorTopic, MAX_TOPIC_LEN, "%s/get/color", conf.myConf.name);
  mqttClient.subscribe(pubSubTopic);
  mylog("MQTT subscribed to: %s", pubSubTopic);
}

void handleMQTTConnect() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (mqttClient.connected()) {
    mqttClient.loop();
    return;
  }
  if (mqttConnected) {
    mqttConnected = false;
    mylog("MQTT Disconnected");
  }
  // No MQTT setting
  if (strlen(conf.myConf.mqttServer) < 3) return;
  if (mqttTried && (millis() - mqttTimer) < MQTT_NEWTRY) return;
  mqttTried = true;
  mqttTimer = millis();

  mqttClient.setServer(conf.myConf.mqttServer, conf.myConf.mqttPort);
  mylog("MQTT connect to %s:%u", conf.myConf.mqttServer, conf.myConf.mqttPort);
  ESP.wdtFeed();
  bool conn;
  if (strlen(conf.myConf.mqttUser) > 1 && strlen(conf.myConf.mqttPwd) > 1) {
    conn = mqttClient.connect(conf.myConf.name, conf.myConf.mqttUser, conf.myConf.mqttPwd);
  } else {
    conn = mqttClient.connect(conf.myConf.name);
  }
  if (conn) {
    mqttConnected = true;
    onMqttConnect();
  } else {
    mylog("cannot connect to mqtt server %s, state %d", conf.myConf.mqttServer, mqttClient.state());
  }
}

//===============================================================
// Network
//===============================================================
void initMDNS() {
  if (!MDNS.begin(conf.myConf.name)) {
    mylog("Error Setting up MDNS responder!");
    return;
  }
  MDNS.addService("http", "tcp", 80);
  MDNS.addService("_clocktwo", "_tcp", 54321);
}

void onWifiDisconnect() {
  mylog("Wifi Disconnected");
  myTime.networkConnected = false;
}

void onWifiConnect() {
  if (!Network::apMode) {
    mylog("Connection to Wifi successful");
    mylog("IP: %s", WiFi.localIP().toString().c_str());
    myTime.networkConnected = true;
    myTime.updateNTPTime();
  } else {
    mylog("Soft AP opened, IP: %s", WiFi.softAPIP().toString().c_str());
    myTime.networkConnected = false;
  }
  initMDNS();
  tcpServer.stop();
  tcpServer.begin();
}

void setupOTA() {
  // Same name as mdns
  ArduinoOTA.setHostname(conf.myConf.name);
  ArduinoOTA.setPassword(OTA_PASSWORD);

  ArduinoOTA.onStart([]() {
    mylog("Start updating");
    updating = true;
    for (size_t i = 0; i < MAX_CLIENTS; i++) {
      if (clientConnected[i]) {
        client[i].stop();
        clientConnected[i] = false;
      }
    }
    tcpServer.stop();
  });

  ArduinoOTA.onEnd([]() {
    Serial.println("End");
  });

  // To display only full percent updates
  static unsigned int oldPercent = 0;
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    unsigned int percent = progress / (total / 100);
    if (percent != oldPercent) {
      Serial.printf("Progress: %u%%\r\n", percent);
      oldPercent = percent;
    }
  });

  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("Error[%u]: ", error);
    if (error == OTA_AUTH_ERROR) Serial.println("Auth Failed");
    else if (error == OTA_BEGIN_ERROR) Serial.println("Begin Failed");
    else if (error == OTA_CONNECT_ERROR) Serial.println("Connect Failed");
    else if (error == OTA_RECEIVE_ERROR) Serial.println("Receive Failed");
    else if (error == OTA_END_ERROR) Serial.println("End Failed");
    // No matter what happened, simply restart
    ESP.restart();
  });
  // mDNS is handled by initMDNS
  ArduinoOTA.begin(false);
}

//===============================================================
// Remote logging over TCP
//===============================================================
void handleTCPClients() {
  if (millis() - tcpTimer < TCP_UPDATE_INTV) return;
  tcpTimer = millis();

  WiFiClient newClient = tcpServer.accept();
  if (newClient) {
    bool added = false;
    for (size_t i = 0; i < MAX_CLIENTS; i++) {
      if (!clientConnected[i]) {
        client[i] = newClient;
        clientConnected[i] = true;
        added = true;
        mylog("Client with IP %s connected on port %u", newClient.remoteIP().toString().c_str(), newClient.remotePort());
        break;
      }
    }
    if (!added) {
      mylog("Too many clients, could not add %s", newClient.remoteIP().toString().c_str());
      newClient.stop();
    }
  }

  for (size_t i = 0; i < MAX_CLIENTS; i++) {
    if (clientConnected[i] && !client[i].connected()) {
      mylog("Client disconnected");
      client[i].stop();
      clientConnected[i] = false;
    }
  }
}

//===============================================================
// Logging
//===============================================================
#define MAX_LOG_TEXT_LENGTH 256

void mylog(const char* _log, ...) {
  char text[MAX_LOG_TEXT_LENGTH];
  int len = snprintf(text, sizeof(text), "%s: ", myTime.timeStr(true));
  va_list args;
  va_start(args, _log);
  vsnprintf(text + len, sizeof(text) - len, _log, args);
  va_end(args);

  Serial.println(text);
  for (size_t i = 0; i < MAX_CLIENTS; i++) {
    if (clientConnected[i] && client[i].connected()) client[i].println(text);
  }
}

//===============================================================
// Serial commands: type "help" in the serial monitor (115200, newline)
//===============================================================
static void serialHelp() {
  Serial.println(F("Commands:\n"
    " status                  network, time, rtc, heap\n"
    " config                  print stored configuration\n"
    " scan                    list WiFi networks\n"
    " wifi <ssid> <password>  store network and reconnect\n"
    " ap                      open the access point\n"
    " color fg|bg|night RRGGBB\n"
    " bright 0-100            brightness in percent\n"
    " order RGB|GRB|BRG       LED color order (restarts)\n"
    " name <name>             clock name (restarts)\n"
    " night HH:MM HH:MM       night start and stop\n"
    " timeserver <host>\n"
    " mqtt <host>\n"
    " time                    show time\n"
    " settime YYYY-MM-DD HH:MM[:SS]  local time\n"
    " ntp                     sync with the time server now\n"
    " rtc                     I2C scan and RTC state\n"
    " leds                    run the LED test\n"
    " restart | factory       reboot | reset config and reboot"));
}

static void serialStatus() {
  Serial.printf("Network: %s, apMode %d, ip %s, rssi %d\n", Network::connected ? "up" : "down", Network::apMode,
                Network::localIP().toString().c_str(), WiFi.RSSI());
  Serial.printf("Time: %s (valid %d)\n", myTime.timeStr(), myTime.valid());
  Serial.printf("RTC: %s", rtc.connected ? "connected" : "not found");
  if (rtc.connected) Serial.printf(", lost %d, %s", rtc.lost, rtc.timeStr());
  Serial.printf("\nMQTT: %s\n", mqttClient.connected() ? "connected" : "disconnected");
  Serial.printf("Heap: %u free, uptime %lu s\n", (unsigned)ESP.getFreeHeap(), millis() / 1000);
  Serial.printf("LED frame resends: %lu\n", (unsigned long)ledFrameResends);
}

static void serialScan() {
  int n = WiFi.scanNetworks();
  for (int i = 0; i < n; i++) {
    Serial.printf("%-32s rssi %d ch %d enc %d %s\n", WiFi.SSID(i).c_str(), (int)WiFi.RSSI(i), (int)WiFi.channel(i),
                  (int)WiFi.encryptionType(i), WiFi.BSSIDstr(i).c_str());
  }
  WiFi.scanDelete();
}

static void serialRtc() {
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) Serial.printf("I2C device at 0x%02X%s\n", addr, addr == 0x68 ? " (DS3231)" : "");
  }
  bool ok = rtc.init();
  Serial.printf("RTC init: %s\n", ok ? "ok" : "failed");
}

static void runCommand(char * line) {
  char * cmd = strtok(line, " ");
  if (cmd == NULL) return;
  char * a1 = strtok(NULL, " ");
  char * a2 = strtok(NULL, "");
  CRGB color;

  if (!strcmp(cmd, "help")) serialHelp();
  else if (!strcmp(cmd, "status")) serialStatus();
  else if (!strcmp(cmd, "config")) printConfig();
  else if (!strcmp(cmd, "scan")) serialScan();
  else if (!strcmp(cmd, "rtc")) serialRtc();
  else if (!strcmp(cmd, "time")) Serial.printf("%s\n", myTime.timeStr());
  else if (!strcmp(cmd, "ntp")) Serial.printf("NTP: %s\n", myTime.updateNTPTime() ? "ok" : "failed");
  else if (!strcmp(cmd, "leds")) testLEDs(), updateDisplay();
  else if (!strcmp(cmd, "ap")) Network::setupAP();
  else if (!strcmp(cmd, "restart")) scheduleRestart();
  else if (!strcmp(cmd, "factory")) {
    conf.makeDefault(false);
    conf.store();
    scheduleRestart();
  } else if (!strcmp(cmd, "wifi") && a1 != NULL) {
    const char * pwd = a2 != NULL ? a2 : "";
    if (strlen(a1) >= MAX_NETWORK_LEN || strlen(pwd) >= MAX_PWD_LEN) Serial.println(F("SSID or password too long"));
    else {
      conf.setNetwork(a1, pwd);
      Network::checkNetwork();
    }
  } else if (!strcmp(cmd, "color") && a1 != NULL && a2 != NULL && hexToCRGB(a2, color)) {
    if (!strcmp(a1, "fg")) conf.myConf.fgColor = color;
    else if (!strcmp(a1, "bg")) conf.myConf.bgColor = color;
    else if (!strcmp(a1, "night")) conf.myConf.nightColor = color;
    else { Serial.println(F("use fg, bg or night")); return; }
    conf.store();
    updateDisplay();
  } else if (!strcmp(cmd, "bright") && a1 != NULL) {
    conf.myConf.brightness = (uint8_t)((constrain(atoi(a1), 0, 100) * 255 + 50) / 100);
    FastLED.setBrightness(conf.myConf.brightness);
    conf.store();
    updateDisplay();
  } else if (!strcmp(cmd, "order") && a1 != NULL) {
    if (!strcmp(a1, "RGB")) conf.myConf.colorOrder = ORDER_VALUE_RGB;
    else if (!strcmp(a1, "GRB")) conf.myConf.colorOrder = ORDER_VALUE_GRB;
    else if (!strcmp(a1, "BRG")) conf.myConf.colorOrder = ORDER_VALUE_BRG;
    else { Serial.println(F("use RGB, GRB or BRG")); return; }
    conf.store();
    scheduleRestart();
  } else if (!strcmp(cmd, "name") && a1 != NULL && validName(a1)) {
    conf.setName(a1);
    scheduleRestart();
  } else if (!strcmp(cmd, "night") && a1 != NULL && a2 != NULL) {
    uint32_t start, stop;
    if (parseTimeOfDay(a1, start) && parseTimeOfDay(a2, stop)) {
      conf.myConf.secondsNightStart = start;
      conf.myConf.secondsNightStop = stop;
      conf.store();
      updateDisplay();
    } else Serial.println(F("use HH:MM HH:MM"));
  } else if (!strcmp(cmd, "timeserver") && a1 != NULL && strlen(a1) < MAX_DNS_LEN) {
    conf.setTimeServerAddress(a1);
  } else if (!strcmp(cmd, "mqtt") && a1 != NULL && strlen(a1) < MAX_DNS_LEN) {
    conf.setMQTTServer(a1, 1883, "", "");
    mqttClient.disconnect();
    mqttClient.setServer(conf.myConf.mqttServer, conf.myConf.mqttPort);
  } else if (!strcmp(cmd, "settime") && a1 != NULL && a2 != NULL) {
    unsigned y, mo, d, h, mi, sec = 0;
    if (sscanf(a1, "%u-%u-%u", &y, &mo, &d) == 3 && sscanf(a2, "%u:%u:%u", &h, &mi, &sec) >= 2 &&
        y >= 2018 && y <= 2099 && mo >= 1 && mo <= 12 && d >= 1 && d <= 31 && h < 24 && mi < 60 && sec < 60) {
      myTime.setTime(DateTime(y, mo, d, h, mi, sec));
      updateDisplay();
    } else Serial.println(F("use YYYY-MM-DD HH:MM[:SS]"));
  } else {
    Serial.println(F("unknown or incomplete command, try help"));
    return;
  }
  Serial.println(F("ok"));
}

void handleSerial() {
  static char buf[128];
  static size_t len = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (len > 0) {
        buf[len] = '\0';
        len = 0;
        runCommand(buf);
      }
    } else if (len < sizeof(buf) - 1) {
      buf[len++] = c;
    }
  }
}
