/***************************************************
 Library for Configuration handling.

 Feel free to use the code as it is.

 Benjamin Voelker, voelkerb@me.com
 Embedded Systems
 University of Freiburg, Institute of Computer Science
 ****************************************************/

#include "config.h"

// Copy string and always terminate it
static void copyStr(char * dst, size_t size, const char * src) {
  snprintf(dst, size, "%s", src ? src : "");
}

Configuration::Configuration() {
  makeDefault();
}

void Configuration::init() {
  static_assert(EEPROM_SIZE <= 512, "Max eeprom size is 512");
  EEPROM.begin(EEPROM_SIZE);
}

void Configuration::makeDefault(bool resetName) {
  // We can do a reset but keep the name
  if (resetName) copyStr(myConf.name, sizeof(myConf.name), "clockTwo");
  myConf.SSID[0] = '\0';
  myConf.PWD[0] = '\0';
  copyStr(myConf.mqttServer, sizeof(myConf.mqttServer), NO_SERVER);
  copyStr(myConf.timeServer, sizeof(myConf.timeServer), "time.google.com");
  myConf.mqttUser[0] = '\0';
  myConf.mqttPwd[0] = '\0';
  myConf.mqttPort = 1883;
  myConf.brightness = 64;
  myConf.fgColor = CRGB(100, 100, 100);
  myConf.bgColor = CRGB(0, 0, 0);
  myConf.nightColor = CRGB(5, 5, 5);
  myConf.secondsNightStart = 0;
  myConf.secondsNightStop = 6*60*60;
  myConf.colorOrder = ORDER_VALUE_RGB;
  myConf.valid = CONFIG_VALID_MAGIC;
}

void Configuration::load() {
  EEPROM.get(NAME_START_ADDRESS, myConf);
  if (myConf.valid != CONFIG_VALID_MAGIC) {
    Serial.printf("\nConfig not valid, making default\n");
    makeDefault();
    store();
  }
  // Never trust flash content to be terminated
  myConf.name[sizeof(myConf.name) - 1] = '\0';
  myConf.SSID[sizeof(myConf.SSID) - 1] = '\0';
  myConf.PWD[sizeof(myConf.PWD) - 1] = '\0';
  myConf.mqttServer[sizeof(myConf.mqttServer) - 1] = '\0';
  myConf.timeServer[sizeof(myConf.timeServer) - 1] = '\0';
  myConf.mqttUser[sizeof(myConf.mqttUser) - 1] = '\0';
  myConf.mqttPwd[sizeof(myConf.mqttPwd) - 1] = '\0';
}

void Configuration::store() {
  myConf.valid = CONFIG_VALID_MAGIC;
  EEPROM.put(NAME_START_ADDRESS, myConf);
  EEPROM.commit();
}

void Configuration::setMQTTServer(const char * serverAddress, uint16_t port, const char * user, const char * pwd) {
  copyStr(myConf.mqttServer, sizeof(myConf.mqttServer), serverAddress);
  copyStr(myConf.mqttUser, sizeof(myConf.mqttUser), user);
  copyStr(myConf.mqttPwd, sizeof(myConf.mqttPwd), pwd);
  myConf.mqttPort = port;
  store();
}

void Configuration::setTimeServerAddress(const char * serverAddress) {
  copyStr(myConf.timeServer, sizeof(myConf.timeServer), serverAddress);
  store();
}

void Configuration::setName(const char * newName) {
  copyStr(myConf.name, sizeof(myConf.name), newName);
  store();
}

void Configuration::setNetwork(const char * ssid, const char * pwd) {
  copyStr(myConf.SSID, sizeof(myConf.SSID), ssid);
  copyStr(myConf.PWD, sizeof(myConf.PWD), pwd);
  store();
}
