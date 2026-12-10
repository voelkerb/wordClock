/***************************************************
 Library for network stuff, connection, AP and so on.
 
 License: Creative Common V1. 

 Benjamin Völker, voelkerb@me.com
 Embedded Systems Engineer
 ****************************************************/

#include "network.h"

namespace Network {
  bool connected = false;
  bool apMode = false;

  // The pointers refer to the (mutable) configuration strings
  static const char * hostName;
  static const char * netSSID;
  static const char * netPWD;

  static NetworkLogFunc _logFunc = NULL;
  static void (*_onConnect)(void) = NULL;
  static void (*_onDisconnect)(void) = NULL;

  static WiFiEventHandler stationModeConnectedHandler;
  static WiFiEventHandler stationModeDisconnectedHandler;
  static WiFiEventHandler stationModeGotIPHandler;

  static unsigned long connectTimer = 0;
  static bool recheck = false;
  static bool forceJoin = false;
  static unsigned long attemptStart = 0;
  #define JOIN_TIMEOUT_MS 20000

  // WiFi events run in the system context: only flag them here and handle them in update()
  static volatile bool pendingConnect = false;
  static volatile bool pendingDisconnect = false;
  static volatile bool pendingLog[3] = {false};
  static const char * const eventNames[3] = {"STA_CONNECTED", "STA_GOT_IP", "STA_DISCONNECTED"};

  static void onStationModeConnected(const WiFiEventStationModeConnected&) {
    pendingLog[0] = true;
  }

  static void onStationModeGotIP(const WiFiEventStationModeGotIP&) {
    connected = true;
    apMode = false;
    pendingLog[1] = true;
    pendingConnect = true;
  }

  static volatile int pendingReason = -1;

  static void onStationModeDisconnected(const WiFiEventStationModeDisconnected& ev) {
    pendingReason = (int)ev.reason;
    // Only report a station drop, not the failed attempts while running the AP
    if (!connected || apMode) return;
    connected = false;
    connectTimer = millis() + CHECK_PERIODE_MS;
    pendingLog[2] = true;
    pendingDisconnect = true;
  }

  void init(const char * name, const char * SSID, const char * pwd,
            void (*onConnect)(void), void (*onDisconnect)(void),
            NetworkLogFunc logFunc) {
    hostName = name;
    netSSID = SSID;
    netPWD = pwd;
    _onConnect = onConnect;
    _onDisconnect = onDisconnect;
    _logFunc = logFunc;
    connected = false;
    apMode = false;

    stationModeConnectedHandler    = WiFi.onStationModeConnected(&onStationModeConnected);
    stationModeDisconnectedHandler = WiFi.onStationModeDisconnected(&onStationModeDisconnected);
    stationModeGotIPHandler        = WiFi.onStationModeGotIP(&onStationModeGotIP);

    WiFi.persistent(false);
    WiFi.disconnect();
    WiFi.hostname(hostName);
    // Disable wifi power saving
    WiFi.setSleepMode(WIFI_NONE_SLEEP);
    recheck = true;
    connectTimer = millis();
  }

  void checkNetwork() {
    recheck = true;
    // New credentials: join now even if someone is connected to our access point
    forceJoin = true;
  }

  // Several access points can share one SSID (mesh, repeater): try each in turn
  #define MAX_CANDIDATES 4
  static uint8_t candBssid[MAX_CANDIDATES][6];
  static int32_t candChannel[MAX_CANDIDATES];
  static uint8_t candCount = 0;
  static uint8_t candNext = 0;

  static bool knownNetworkAvailable() {
    if (netSSID == NULL || netSSID[0] == '\0') return false;
    // blocking call
    WiFi.mode(WIFI_AP_STA);
    int n = WiFi.scanNetworks();
    if (_logFunc != NULL) _logFunc("Scan done, %i networks found", n);
    bool found = false;
    candCount = 0;
    for (int i = 0; i < n; ++i) {
      if (WiFi.SSID(i) == netSSID) {
        found = true;
        if (candCount < MAX_CANDIDATES) {
          memcpy(candBssid[candCount], WiFi.BSSID(i), 6);
          candChannel[candCount] = WiFi.channel(i);
          candCount++;
        }
        if (_logFunc != NULL) _logFunc("AP \"%s\": rssi %i, channel %i, enc %i (2=TKIP 4=CCMP 5=WEP 7=none 8=auto)",
                                       netSSID, (int)WiFi.RSSI(i), (int)WiFi.channel(i), (int)WiFi.encryptionType(i));
      }
    }
    WiFi.scanDelete();
    return found;
  }

  static void scanAndConnect() {
    if (knownNetworkAvailable()) {
      if (_logFunc != NULL) _logFunc("Network found: %s", netSSID);
      connected = apMode ? connected : false;
      if (!apMode) WiFi.mode(WIFI_STA);
      uint8_t c = candNext++ % candCount;
      if (_logFunc != NULL) _logFunc("Join \"%s\", pwd length %u, channel %i", netSSID, (unsigned)strlen(netPWD), (int)candChannel[c]);
      WiFi.begin(netSSID, netPWD, candChannel[c], candBssid[c]);
      attemptStart = millis();
    } else {
      if (_logFunc != NULL) _logFunc("No known network");
      if (!apMode) setupAP();
    }
  }

  void update() {
    for (size_t i = 0; i < 3; i++) {
      if (pendingLog[i]) {
        pendingLog[i] = false;
        if (_logFunc != NULL) _logFunc("%s", eventNames[i]);
      }
    }
    if (pendingReason >= 0) {
      int reason = pendingReason;
      pendingReason = -1;
      if (_logFunc != NULL) _logFunc("WiFi disconnect reason: %i", reason);
    }
    if (pendingDisconnect) {
      pendingDisconnect = false;
      if (_onDisconnect) _onDisconnect();
    }
    if (pendingConnect) {
      pendingConnect = false;
      attemptStart = 0;
      // Joined the network, the access point is no longer needed
      if (WiFi.getMode() & WIFI_AP) {
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_STA);
      }
      if (_onConnect) _onConnect();
    }

    if (WiFi.status() == WL_CONNECTED) {
      recheck = false;
      return;
    }
    // Joining failed (e.g. wrong password): open the access point so the clock stays configurable
    if (!apMode && attemptStart != 0 && millis() - attemptStart > JOIN_TIMEOUT_MS) {
      attemptStart = 0;
      if (_logFunc != NULL) _logFunc("Join failed");
      setupAP();
      return;
    }
    bool due = (long)(millis() - connectTimer) >= 0;
    if (!due && !recheck) return;
    recheck = false;
    connectTimer = millis() + CHECK_PERIODE_MS;
    // Do not kick someone configuring the clock over our access point
    if (apMode && WiFi.softAPgetStationNum() > 0 && !forceJoin) return;
    forceJoin = false;
    scanAndConnect();
  }

  void setupAP() {
    WiFi.mode(WIFI_AP_STA);
    if (_logFunc != NULL) _logFunc("Setting up AP: %s", hostName);
    WiFi.softAP(hostName);
    apMode = true;
    connected = true;
    if (_onConnect) _onConnect();
  }

  IPAddress localIP() {
    return apMode ? WiFi.softAPIP() : WiFi.localIP();
  }
}
