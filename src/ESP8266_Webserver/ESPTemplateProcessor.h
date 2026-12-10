#ifndef ESP_TEMPLATE_PROCESSOR_H
#define ESP_TEMPLATE_PROCESSOR_H

#include <Arduino.h>
#include <ESP8266WebServer.h>
#include <LittleFS.h>

typedef String (*ProcessorCallback)(const String& key);

// Streams a file from LittleFS and replaces every {{KEY}} with the (HTML escaped)
// result of the processor callback.
class ESPTemplateProcessor {
  public:
    explicit ESPTemplateProcessor(ESP8266WebServer& _server) : server(_server) {}

    bool send(const char * filePath, ProcessorCallback processor) {
      File file = LittleFS.open(filePath, "r");
      if (!file) {
        Serial.printf("Cannot process %s: failed to open\n", filePath);
        return false;
      }

      server.setContentLength(CONTENT_LENGTH_UNKNOWN);
      server.sendHeader("Cache-Control", "no-cache");
      server.send(200, "text/html", "");

      String buffer;
      buffer.reserve(CHUNK + 1);
      String key;
      bool inKey = false;
      int prev = -1;
      while (file.available()) {
        char ch = (char)file.read();
        if (inKey) {
          if (ch == '}' && prev == '}') {
            key.remove(key.length() - 1);
            buffer += escape(processor(key));
            inKey = false;
            prev = -1;
            continue;
          }
          key += ch;
        } else if (ch == '{' && prev == '{') {
          // The first brace was already buffered
          buffer.remove(buffer.length() - 1);
          key = "";
          inKey = true;
          prev = -1;
          continue;
        } else {
          buffer += ch;
        }
        prev = ch;
        // Never flush between the two braces of an opening {{
        if (buffer.length() >= CHUNK && ch != '{') {
          server.sendContent(buffer);
          buffer = "";
        }
      }
      file.close();
      if (buffer.length()) server.sendContent(buffer);
      // Empty chunk terminates the response
      server.sendContent("");
      return true;
    }

  private:
    static const size_t CHUNK = 512;
    ESP8266WebServer &server;

    static String escape(const String& in) {
      String out;
      out.reserve(in.length());
      for (size_t i = 0; i < in.length(); i++) {
        switch (in[i]) {
          case '&': out += F("&amp;"); break;
          case '<': out += F("&lt;"); break;
          case '>': out += F("&gt;"); break;
          case '"': out += F("&quot;"); break;
          case '\'': out += F("&#39;"); break;
          default: out += in[i];
        }
      }
      return out;
    }
};

#endif
