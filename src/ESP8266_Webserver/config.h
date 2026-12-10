/***************************************************
 Library for persistent configuration handling.

 Feel free to use the code as it is.

 Benjamin Völker, voelkerb@me.com
 Embedded Systems
 University of Freiburg, Institute of Informatik
 ****************************************************/

#ifndef CONFIG_h
#define CONFIG_h

#include <Arduino.h>
#include <EEPROM.h>
#include <FastLED.h>

// If you change any of these values, the stored config of all devices is reset
#define MAX_STRING_LEN 25
#define MAX_DNS_LEN 25
#define MAX_NAME_LEN MAX_STRING_LEN

// WPA2 limits are 32 chars for the SSID and 63 for the passphrase (plus '\0')
#define MAX_NETWORK_LEN 33
#define MAX_PWD_LEN 64

#define NAME_START_ADDRESS 0
#define NO_SERVER "-"
#define CONFIG_VALID_MAGIC 0x1235

#define EEPROM_SIZE (sizeof(Config_t) + 2)

// FastLED's EOrder values as stored in the EEPROM
#define ORDER_VALUE_RGB static_cast<uint8_t>(RGB)
#define ORDER_VALUE_GRB static_cast<uint8_t>(GRB)
#define ORDER_VALUE_BRG static_cast<uint8_t>(BRG)

// packed required to store in EEPROM efficiently
struct __attribute__((__packed__)) Config_t {
  uint16_t valid = CONFIG_VALID_MAGIC;
  char name[MAX_NAME_LEN] = {'\0'};
  char SSID[MAX_NETWORK_LEN] = {'\0'};
  char PWD[MAX_PWD_LEN] = {'\0'};
  char mqttServer[MAX_DNS_LEN] = {'\0'};
  char timeServer[MAX_DNS_LEN] = {'\0'};
  char mqttUser[MAX_STRING_LEN] = {'\0'};
  char mqttPwd[MAX_STRING_LEN] = {'\0'};
  uint16_t mqttPort = 0;
  uint8_t brightness = 0;
  CRGB fgColor;
  CRGB bgColor;
  CRGB nightColor;
  uint32_t secondsNightStart = 0;
  uint32_t secondsNightStop = 6*60*60;
  uint8_t colorOrder = ORDER_VALUE_RGB;
};

class Configuration {
  public:
    Configuration();
    void init();
    void load();
    void store();
    void makeDefault(bool resetName=true);

    void setName(const char * newName);
    void setMQTTServer(const char * serverAddress, uint16_t port, const char * user, const char * pwd);
    void setTimeServerAddress(const char * serverAddress);
    void setNetwork(const char * ssid, const char * pwd);

    Config_t myConf;
};

#endif
