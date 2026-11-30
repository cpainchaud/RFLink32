#ifndef _10_WiFi_H
#define _10_WiFi_H

#include "RFLink.h"

#ifdef RFLINK_WIFI_ENABLED
#ifdef ESP8266
#include "ESP8266WiFi.h"
#else
#include "WiFi.h"
#endif
#endif

#if defined(ESP32) || defined(ESP8266)
#include <WiFiClient.h>
#endif
#ifdef ESP32
#include <errno.h>
#endif

#include "11_Config.h"

namespace RFLink {
    namespace Wifi {

        extern Config::ConfigItem configItems[];

        void setup();
        void mainLoop();
        
        void stop_WIFI();
        void start_WIFI();

        void resetClientWifi(); // to connect/reconnect client wifi after settings have changed

        void clientParamsUpdatedCallback();
        void accessPointParamsUpdatedCallback();
        void reconnectServices();

        bool clientNetworkIsUp();
        bool ntpIsSynchronized();

        void getStatusJsonString(JsonObject &output);

#ifdef ESP32
        // WiFiClient::connected() of the ESP32 Arduino core calls recv() with a zero length, then reads errno. When data
        // is waiting, lwIP returns 0 without writing errno, so connected() reads the errno left by an earlier socket call
        // of the same task: the ENOTCONN of a Serial2Net client that has just closed makes the MQTT connection look
        // closed. Clearing errno first keeps the answer to this socket; a closed or reset socket still sets errno itself.
        class FreshErrnoWiFiClient : public WiFiClient {
        public:
            FreshErrnoWiFiClient() = default;
            FreshErrnoWiFiClient(const WiFiClient &other) : WiFiClient(other) {}

            uint8_t connected() override {
                errno = 0;
                return WiFiClient::connected();
            }
        };
#elif defined(ESP8266)
        using FreshErrnoWiFiClient = WiFiClient;
#endif
    }

    namespace AutoOTA {
        void checkForUpdateAndApply();
    }
}

#endif //_10_WiFi_H

