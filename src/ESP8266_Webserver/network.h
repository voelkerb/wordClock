/***************************************************
 Library for network stuff, connection, AP and so on.

 License: Creative Common V1. 

 Benjamin Völker, voelkerb@me.com
 Embedded Systems Engineer
 ****************************************************/

#ifndef NETWORK_h
#define NETWORK_h

#include <Arduino.h>
#include <ESP8266WiFi.h>

#define CHECK_PERIODE_MS 30000

typedef void (*NetworkLogFunc)(const char * msg, ...);

namespace Network {
    // True if connected to a station or the access point is up
    extern bool connected;
    // True if we run our own access point instead of being connected to a network
    extern bool apMode;

    void init(const char * name, const char * SSID, const char * pwd,
              void (*onConnect)(void), void (*onDisconnect)(void),
              NetworkLogFunc logFunc = NULL);
    // Call regularly from loop(), runs callbacks and the periodic network check
    void update();
    // Request a rescan of the networks as soon as possible (on next update())
    void checkNetwork();
    void setupAP();
    IPAddress localIP();
}

#endif
