#pragma once

#ifndef LinkManager_h
#define LinkManager_h

#include "configs.h"

#ifdef HAS_NETBLE_LINK

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <DNSServer.h>
#include <LinkedList.h>

#ifdef HAS_BT
  #include <NimBLEDevice.h>
#endif

#include "EvilPortal.h"   // AccessPoint struct
#include "WiFiScan.h"     // BleDevice struct + scan mode constants

// ---------------------------------------------------------------------------
// LinkManager
//   Primary control channel : BLE GATT (NimBLE)  -> companion Android app
//   Backup  control channel : SoftAP + HTTP/SSE  -> browser admin page
//
//   Active channel is BLE by default. Each channel sends a heartbeat; if the
//   active channel goes stale for HEARTBEAT_TIMEOUT_MS the manager fails over
//   to the other one and pushes a state snapshot so the client keeps track.
//
//   Commands are plain Marauder CLI strings, optionally wrapped as
//     {"id": <monotonic-int>, "cmd": "<cli string>"}  or  "id|cmd"
//   Duplicate / stale ids are dropped. Only the active channel may execute
//   write commands; the standby channel is read-only (HTTP 503 / BLE ignored).
// ---------------------------------------------------------------------------

#define NETBLE_SOFTAP_SSID_PREFIX "Marauder-"
#define NETBLE_SOFTAP_PASSWORD    "12345678"
#define NETBLE_AP_IP              IPAddress(192, 168, 4, 1)
#define NETBLE_AP_GATEWAY         IPAddress(192, 168, 4, 1)
#define NETBLE_AP_SUBNET          IPAddress(255, 255, 255, 0)
#define NETBLE_HTTP_PORT          80

#define HEARTBEAT_TIMEOUT_MS      3500
#define RECOVER_STABLE_MS         5000     // hysteresis before failing back to BLE
#define LINK_TICK_MS              200

enum class LinkChannel : uint8_t {
  NONE = 0,
  BLE  = 1,
  NET  = 2
};

// Global helper used by BLE GATT read callback (defined in LinkManager.cpp).
String netbleStatusJson();

class LinkManager {
 public:
  void begin();
  void main(uint32_t currentTime);
  void notifyStateChange();

  // Public wrappers (used by HTTP handlers / BLE callbacks / CLI).
  String  buildStatusJsonPublic();
  bool    activeChannelIsNet();
  void    submitCommandPublic(const String& c, LinkChannel s);
  String  handleLinkCommandPublic(const String& a);
  void    beat(LinkChannel s);   // refresh a channel heartbeat
  LinkChannel activeChannel() { return active; }

  // Exposed for the CLI "link" command.
  String handleLinkCommand(const String& args);

 private:
  LinkChannel active = LinkChannel::BLE;
  uint32_t last_ble_seen = 0;
  uint32_t last_net_seen = 0;
  uint32_t ble_stable_since = 0;
  uint32_t last_tick = 0;
  uint32_t last_snapshot = 0;
  uint32_t last_cmd_id = 0;

  bool dnsStarted = false;
  bool bleReady = false;
  bool netReady = false;

  void submitCommand(const String& raw, LinkChannel source);
  void executeCommand(const String& cmd, LinkChannel source, uint32_t id);

  void sendToActive(const String& json);
  void sendToAll(const String& json);
  void pushStateSnapshot();
  void pushApList();
  void pushBleList();

  String buildStatusJson();

  void setupSoftAp();
  void setupWeb();
  void setupBle();

  static String macToString(const uint8_t mac[6]);
  static String escapeJson(const String& s);
};

extern LinkManager link_obj;

#endif  // HAS_NETBLE_LINK
#endif  // LinkManager_h
