#include "RFLink.h"

#ifndef RFLINK_PORTAL_DISABLED

#include <ESPAsyncWebServer.h>
#include <AsyncJson.h>
#include <index.html.gz.h>
#include <LittleFS.h>

#include "2_Signal.h"
#include "6_MQTT.h"
#include "9_Serial2Net.h"
#include "11_Config.h"
#include "12_Portal.h"
#include "10_Wifi.h"
#include "13_OTA.h"

#if defined(ESP8266)
#include "ESP8266WiFi.h"
#include "ESPAsyncTCP.h"
#include "flash_hal.h"
#include "FS.h"
#elif defined(ESP32)
#include "AsyncTCP.h"
#include "Update.h"
#endif
#include <LittleFS.h>

namespace RFLink { namespace Portal {

        const char json_name_enabled[] = "enabled";
        const char json_name_auth_enabled[] = "auth_enabled";
        const char json_name_auth_user[] = "auth_user";
        const char json_name_auth_password[] = "auth_password";

        Config::ConfigItem configItems[] =  {
                Config::ConfigItem(json_name_enabled,      Config::SectionId::Portal_id, true, paramsUpdatedCallback),
                Config::ConfigItem(json_name_auth_enabled, Config::SectionId::Portal_id, true, paramsUpdatedCallback),
                Config::ConfigItem(json_name_auth_user,    Config::SectionId::Portal_id, RFLINK_WEBUI_DEFAULT_USER, paramsUpdatedCallback),
                Config::ConfigItem(json_name_auth_password,Config::SectionId::Portal_id, RFLINK_WEBUI_DEFAULT_PASSWORD, paramsUpdatedCallback),
                Config::ConfigItem(), // dont remove it!
        };

        namespace params {
          bool enabled = true;
          bool auth_enabled = false;
          String auth_user;
          String auth_password;
        }

        AsyncWebServer server(80);

        bool checkHttpAuthentication(AsyncWebServerRequest *request) {
          LOCK_CHANGES();
          if(!params::auth_enabled)
            return true;

          if(!request->authenticate(params::auth_user.c_str(), params::auth_password.c_str())) {
            request->requestAuthentication();
            return false;
          }
          return true;
        }

        void notFound(AsyncWebServerRequest *request) {
          request->send(404, F("text/plain"), F("Not found"));
        }

        void serverApiConfigGet(AsyncWebServerRequest *request) {
          if(!checkHttpAuthentication(request))
            return;

          String dump;
          if(! dump.reserve(2048))
          {
            Serial.println(F("Not enough memory"));
            request->send(500, F("text/plain"), F("Not enough memory"));
            return;
          }
          Config::dumpConfigToString(dump);
          request->send(200, F("application/json"), dump);
        }

        void serveApiStatusGet(AsyncWebServerRequest *request) {
          if(!checkHttpAuthentication(request))
            return;

          String buffer;
          LOCK_CHANGES(); // it holds texts of the settings
          if(!RFLink::getFullStatusJson(buffer)) {
            request->send(500, F("text/plain"), F("Not enough memory"));
            return;
          }

          request->send(200, F("application/json"), buffer);
        }

        void serveApiReboot(AsyncWebServerRequest *request) {
          if(!checkHttpAuthentication(request))
            return;

          request->send(200, F("text/plain"), F("Rebooting in 5 seconds"));
          RFLink::scheduleReboot(5);
        }

        void serveApiFirmwareHttpUpdateGetStatus(AsyncWebServerRequest *request){
          if(!checkHttpAuthentication(request))
            return;

          DynamicJsonDocument output(500);
          JsonObject && root = output.to<JsonObject>();
          OTA::getHttpUpdateStatus(root);
          String buffer;
          buffer.reserve(256);
          serializeJson(output, buffer);
          request->send(200, "application/json", buffer);
        }

        #ifndef FIRMWARE_UPGRADE_VIA_WEBSERVER_DISABLED
        void serveApiFirmwareUpdateFromUrl(AsyncWebServerRequest *request, JsonVariant &json)
        {
          if(!checkHttpAuthentication(request))
            return;

          if (not json.is<JsonObject>()) {
            request->send(400, F("text/plain"), F("Not an object"));
            return;
          }

          JsonVariant url = json["url"];

          if(url.isUndefined()) {
            request->send(400, F("text/plain"), F("malformed request data"));
            return;
          }

          if(!url.is<const char *>()) {
            request->send(400, F("text/plain"), F("malformed request data"));
            return;
          }

          const char *url_str = url.as<const char *>();
          int url_length = strlen(url_str);

          if(url_length < 7)  {
            request->send(400, F("text/plain"), F("malformed url provided"));
            return;
          }

          String errmsg;
          errmsg.reserve(256);

          if(!RFLink::OTA::scheduleHttpUpdate(url, errmsg)) {
            request->send(400, F("text/plain"), errmsg.c_str());
            return;
          }

          request->send(200, F("text/plain"), F("HTTP OTA scheduled"));
        }
        #endif // FIRMWARE_UPGRADE_VIA_WEBSERVER_DISABLED

        void serverApiConfigPush(AsyncWebServerRequest *request, JsonVariant &json) {
          if(!checkHttpAuthentication(request))
            return;

          if (not json.is<JsonObject>()) {
            Serial.println(F("API Config push requested but invalid JSON was received!"));
            request->send(400, F("text/plain"), F("Not an object"));
            return;
          }

          JsonObject && data = json.as<JsonObject>();

          String message;
          message.reserve(256); // reserve 256 to avoid fragmentation

          StaticJsonDocument<JSON_OBJECT_SIZE(2)> output;
          output["success"] = Config::pushNewConfiguration(data, message, false);
          if( message.length() > 0 )
            output["message"] = message.c_str(); // not copied, message outlives output
          else
            output["message"] = nullptr;

          String response;
          response.reserve(256);
          serializeJson(output, response);

          request->send(200, F("application/json"), response);
        }

        #ifndef FIRMWARE_UPGRADE_VIA_WEBSERVER_DISABLED
        const uint32_t FIRMWARE_UPLOAD_TIMEOUT_S = 30;
        AsyncWebServerRequest *firmwareUpdateRequest = nullptr; // the only request allowed to write the firmware

        // Why the firmware sent by this request was not installed
        const char *firmwareUpdateError(AsyncWebServerRequest *request) {
          if(request != firmwareUpdateRequest && Update.isRunning())
            return "Another update is running";
          if(!Update.hasError())
            return "No complete firmware received";
#ifdef ESP32
          return Update.errorString();
#else
          return "Invalid firmware";
#endif
        }

        // Taken from of https://github.com/ayushsharma82/AsyncElegantOTA
        void handleFirmwareUpdateFinalResponse(AsyncWebServerRequest *request) {
          if(!checkHttpAuthentication(request))
            return;

          // the request handler is triggered after the upload has finished...
          // create the response, add header, and send response
          bool success = request == firmwareUpdateRequest && !Update.isRunning() && !Update.hasError();
          AsyncWebServerResponse *response = request->beginResponse(
                  success ? 200 : 500, "text/plain",
                  success ? "OK" : firmwareUpdateError(request)
          );
          response->addHeader(F("Connection"), F("close"));
          response->addHeader(F("Access-Control-Allow-Origin"), "*");
          request->send(response);
          //restartRequired = true;
        }

        // Taken from of https://github.com/ayushsharma82/AsyncElegantOTA
        void handleFirmwareUpdateChunksReception(AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final) {
          //Upload handler chunks in data

          // chunks are received before the final response handler is called: the password must be checked here too
          if(!checkHttpAuthentication(request))
            return;

          if (!index) {
            Serial.println(F("OTA via Portal Requested"));

            //if(!request->hasParam("MD5", true)) {
            //    return request->send(400, "text/plain", "MD5 parameter missing");
            //}

            //if(!Update.setMD5(request->getParam("MD5", true)->value().c_str())) {
            //    return request->send(400, "text/plain", "MD5 parameter invalid");
            //}

#if defined(ESP8266)
            int cmd = (filename == "filesystem") ? U_FS : U_FLASH;
            Update.runAsync(true);
            size_t fsSize = ((size_t) &_FS_end - (size_t) &_FS_start);
            uint32_t maxSketchSpace = (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000;
            if (!Update.begin((cmd == U_FS)?fsSize:maxSketchSpace, cmd)){ // Start with max available size
#elif defined(ESP32)
              int cmd = (filename == "filesystem") ? U_SPIFFS : U_FLASH;
        if (!Update.begin(UPDATE_SIZE_UNKNOWN, cmd)) { // Start with max available size
#endif
              Update.printError(Serial);
              return;
            }

            firmwareUpdateRequest = request;
            // the web server closes a connection silent for 3 seconds, a browser in the background can pause longer
            request->client()->setRxTimeout(FIRMWARE_UPLOAD_TIMEOUT_S);
            request->onDisconnect([]() {
              firmwareUpdateRequest = nullptr;
              if (Update.isRunning()) // interrupted upload: without this, any other update is refused until next reboot
                Update.end();
            });
          }

          if (request != firmwareUpdateRequest) // this upload could not begin
            return;

          // Write chunked data to the free sketch space
          if(len){
            if (Update.write(data, len) != len)
              return;
          }

          if (final) { // if the final flag is set then this is the last frame of data
            if (!Update.end(true)) { //true to set the size to the current progress
              Update.printError(Serial);
              return;
            }
            Serial.println(F("OTA via Portal is a success. You are one reboot away your new shiny release! See you in 5 seconds..."));
            RFLink::scheduleReboot(5);
          }
        }
        #endif // FIRMWARE_UPGRADE_VIA_WEBSERVER_DISABLED


        void handleFileUploadFinalResponse(AsyncWebServerRequest *request) {
          if(!checkHttpAuthentication(request))
            return;

          if(!request->hasParam(F("filename"), false))
            return request->send(400, F("text/plain"), F("missing 'filename' parameter"));

          if(!request->_tempFile) // closed as soon as something goes wrong
            return request->send(500, F("text/plain"), F("failed to write file"));

          request->_tempFile.close();

          #if !defined(RFLINK_MQTT_DISABLED) && !defined(RFLINK_MQTT_CLIENT_SSL_DISABLED)
          if('/' + request->getParam(F("filename"), false)->value() == Mqtt::mqtt_ca_cert_filename)
            RFLink::Mqtt::triggerParamsHaveChanged();
          #endif

          AsyncWebServerResponse *response = request->beginResponse(
                  200, "text/plain",
                  "OK"
          );
          response->addHeader(F("Connection"), F("close"));
          response->addHeader(F("Access-Control-Allow-Origin"), "*");
          request->send(response);
        }

        void handleFileUploadChunksReception(AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final) {
        //Upload handler chunks in data

          if(!checkHttpAuthentication(request))
            return;

          if (!index) {
            Serial.print(F("File upload via API requested... "));
            if(!request->hasParam(F("filename"), false)) {
              Serial.println(F("missing 'filename' parameter"));
              return;
            }
            String desiredFilename = request->getParam(F("filename"), false)->value();
            Serial.println(desiredFilename);
            #ifdef ESP32
            request->_tempFile = LittleFS.open(String('/' + desiredFilename), "w", true);
            #else
            request->_tempFile = LittleFS.open(String('/' + desiredFilename), "w");
            #endif
          }

          if (len && request->_tempFile) {
            // stream the incoming chunk to the opened file
            auto written_bytes_count = request->_tempFile.write(data, len);
            if(written_bytes_count != len) {
              request->_tempFile.close();
              Serial.println(F("failed to write chunk to file"));
            }
          }
        }

        void serveIndexHtml(AsyncWebServerRequest *request) {
          if(!checkHttpAuthentication(request))
            return;
          AsyncWebServerResponse *response = request->beginResponse(200, F("text/html"), index_html_gz_start, index_html_gz_size);
          response->addHeader(F("Content-Encoding"), F("gzip"));
          response->addHeader(F("Cache-Control"), F("no-store")); // a new firmware brings a new page
          request->send(response);
        }


        void init() {

          refreshParametersFromConfig(false);

          server.onNotFound(notFound);
          server.on(PSTR("/"), HTTP_GET, serveIndexHtml);
          server.on(PSTR("/index.html"), HTTP_GET, serveIndexHtml);
          server.on(PSTR("/wifi"), HTTP_GET, serveIndexHtml);
          server.on(PSTR("/home"), HTTP_GET, serveIndexHtml);
          server.on(PSTR("/radio"), HTTP_GET, serveIndexHtml);
          server.on(PSTR("/signal"), HTTP_GET, serveIndexHtml);
          #ifndef FIRMWARE_UPGRADE_VIA_WEBSERVER_DISABLED
          server.on(PSTR("/firmware"), HTTP_GET, serveIndexHtml);
          #endif
          server.on(PSTR("/services"), HTTP_GET, serveIndexHtml);

          server.on(PSTR("/api/config"), HTTP_GET, serverApiConfigGet);
          server.on(PSTR("/api/status"), HTTP_GET, serveApiStatusGet);

          server.on(PSTR("/api/reboot"), HTTP_GET, serveApiReboot);
          #ifndef FIRMWARE_UPGRADE_VIA_WEBSERVER_DISABLED
          server.on(PSTR("/api/firmware/update"), HTTP_POST, handleFirmwareUpdateFinalResponse,
                    handleFirmwareUpdateChunksReception);
          #endif
          server.on(PSTR("/upload"), HTTP_POST, handleFileUploadFinalResponse,
                    handleFileUploadChunksReception);

          server.on(PSTR("/api/firmware/http_update_status"), HTTP_GET, serveApiFirmwareHttpUpdateGetStatus);

          AsyncCallbackJsonWebHandler* handler = new AsyncCallbackJsonWebHandler(PSTR("/api/config"), serverApiConfigPush, 4000);
          server.addHandler(handler);

          #ifndef FIRMWARE_UPGRADE_VIA_WEBSERVER_DISABLED
          handler = new AsyncCallbackJsonWebHandler(PSTR("/api/firmware/update_from_url"), serveApiFirmwareUpdateFromUrl, 1000);
          server.addHandler(handler);
          #endif

        }

        void start() {
          if(params::enabled) {
            Serial.print(F("Starting WebServer... "));
            server.begin();
            Serial.println(F("OK"));
          }
        }

        void stop() {
          Serial.print(F("Stopping WebServer... "));
          server.end();
          Serial.println(F("OK"));
        }

      void paramsUpdatedCallback() {
        refreshParametersFromConfig();
      }

      void refreshParametersFromConfig(bool triggerChanges) {
        Config::ConfigItem *item;
        bool changesDetected = false;

        item = Config::findConfigItem(json_name_enabled, Config::SectionId::Portal_id);
        if (item->getBoolValue() != params::enabled) {
          changesDetected = true;
          params::enabled = item->getBoolValue();
        }

        item = Config::findConfigItem(json_name_auth_enabled, Config::SectionId::Portal_id);
        if (item->getBoolValue() != params::auth_enabled) {
          //changesDetected = true; // no need to trigger an update cycle
          params::auth_enabled = item->getBoolValue();
        }

        item = Config::findConfigItem(json_name_auth_user, Config::SectionId::Portal_id);
        if( params::auth_user != item->getCharValue() ) {
          //changesDetected = true; // no need to trigger an update cycle
          params::auth_user = item->getCharValue();
        }

        item = Config::findConfigItem(json_name_auth_password, Config::SectionId::Portal_id);
        if( params::auth_password != item->getCharValue() ) {
          //changesDetected = true; // no need to trigger an update cycle
          params::auth_password = item->getCharValue();
        }

        if (triggerChanges && changesDetected) {
          if(params::enabled)
            server.begin();
          else
            server.end();
        }
      }

    } // end of Portal namespace
} // end of RFLink namespace

#endif // RFLINK_PORTAL_DISABLED