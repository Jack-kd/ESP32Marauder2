#include "LinkManager.h"

#ifdef HAS_NETBLE_LINK

#include "CommandLine.h"   // cli_obj.runCommand()
#include "WiFi.h"

extern WiFiScan wifi_scan_obj;
extern CommandLine cli_obj;
extern LinkedList<AccessPoint>* access_points;
extern LinkedList<BleDevice>* ble_devices;
extern LinkedList<Station>* stations;
extern const String PROGMEM version_number;

LinkManager link_obj;

namespace {
  DNSServer dnsServer;
  AsyncWebServer webServer(NETBLE_HTTP_PORT);
  AsyncEventSource events("/events");

  // BLE GATT handles (NimBLE 2.x server API)
  #ifdef HAS_BT
  NimBLECharacteristic* pCmdChar = nullptr;
  NimBLECharacteristic* pRespChar = nullptr;
  NimBLECharacteristic* pStatusChar = nullptr;
  #endif

  String g_escaped = "";
}

// --------------------------- helpers ----------------------------------------
String LinkManager::macToString(const uint8_t mac[6]) {
  char buf[18];
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return String(buf);
}

String LinkManager::escapeJson(const String& s) {
  String out;
  out.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n";  break;
      case '\r': out += "\\r";  break;
      case '\t': out += "\\t";  break;
      default:
        if ((uint8_t)c < 0x20) { out += ' '; }
        else out += c;
    }
  }
  return out;
}

String LinkManager::buildStatusJson() {
  StaticJsonDocument<1024> doc;
  doc["type"] = "status";
  doc["version"] = version_number;
  doc["board"] = HARDWARE_NAME;
  doc["mode"] = (int)wifi_scan_obj.currentScanMode;
  doc["scanning"] = wifi_scan_obj.scanning();
  doc["active_link"] = active == LinkChannel::BLE ? "ble" : "net";
  doc["uptime_ms"] = millis();
  doc["free_heap"] = ESP.getFreeHeap();
  doc["ap_count"] = access_points ? access_points->size() : 0;
  doc["ble_count"] = ble_devices ? ble_devices->size() : 0;
  doc["ip"] = WiFi.softAPIP().toString();
  String out;
  serializeJson(doc, out);
  return out;
}

// --------------------------- command path -----------------------------------
void LinkManager::submitCommand(const String& raw, LinkChannel source) {
  String cmd = raw;
  uint32_t id = 0;
  String t = raw;
  t.trim();

  // Accept {"id":N,"cmd":"..."} wrapper
  if (t.startsWith("{")) {
    StaticJsonDocument<1024> doc;
    if (deserializeJson(doc, t) == DeserializationError::Ok) {
      id = doc["id"] | 0;
      cmd = doc["cmd"] | "";
    }
  } else {
    // Accept "id|cmd" prefix as a lightweight alternative
    int bar = t.indexOf('|');
    if (bar > 0) {
      String prefix = t.substring(0, bar);
      if (prefix.startsWith("i")) prefix = prefix.substring(1);
      if (prefix.length() && isDigit(prefix[0])) {
        id = prefix.toInt();
        cmd = t.substring(bar + 1);
      }
    }
  }
  cmd.trim();
  if (!cmd.length()) return;

  // De-duplicate: drop replayed / stale ids
  if (id != 0) {
    if (id <= last_cmd_id) return;
    last_cmd_id = id;
  }

  // Only the active channel may execute commands; standby is read-only.
  if (source != active) {
    if (source == LinkChannel::NET) {
      // nothing to send back here; HTTP layer handles 503
    }
    Serial.println("[Link] standby channel command dropped: " + cmd);
    return;
  }

  executeCommand(cmd, source, id);
}

void LinkManager::executeCommand(const String& cmd, LinkChannel source, uint32_t id) {
  // Touch heartbeat: a valid command counts as activity on this channel.
  if (source == LinkChannel::BLE) last_ble_seen = millis();
  else if (source == LinkChannel::NET) last_net_seen = millis();

  Serial.println("[Link] exec[" + String((int)source) + "] id=" + String(id) + ": " + cmd);

  // "link" is handled locally, everything else goes to the original CLI.
  if (cmd.startsWith("link")) {
    String args = cmd.substring(4);
    args.trim();
    sendToActive(buildStatusJson());
    return;
  }

  // Commands that change the WiFi mode / channel will kill SoftAP; that is
  // expected and handled by the failover logic (BLE remains the only link).
  cli_obj.runCommand(cmd);

  // Push state + (when relevant) freshly collected target lists.
  pushStateSnapshot();
  if (cmd.startsWith("scan") || cmd.startsWith("stopscan")) pushApList();
  if (cmd.startsWith("blescan") || cmd.startsWith("btscan")) pushBleList();
}

// --------------------------- outbound path ----------------------------------
void LinkManager::sendToActive(const String& json) {
  if (active == LinkChannel::BLE) {
    #ifdef HAS_BT
    if (pRespChar && bleReady) {
      pRespChar->setValue(json.c_str());
      pRespChar->notify();
    }
    #endif
  } else if (active == LinkChannel::NET) {
    events.send(json.c_str(), "msg", millis());
  }
}

void LinkManager::sendToAll(const String& json) {
  events.send(json.c_str(), "msg", millis());
  #ifdef HAS_BT
  if (pRespChar && bleReady) {
    pRespChar->setValue(json.c_str());
    pRespChar->notify();
  }
  #endif
}

void LinkManager::pushStateSnapshot() {
  sendToActive(buildStatusJson());
}

void LinkManager::notifyStateChange() {
  if (millis() - last_snapshot > 150) {
    pushStateSnapshot();
    last_snapshot = millis();
  }
}

void LinkManager::pushApList() {
  StaticJsonDocument<2048> doc;
  doc["type"] = "aplist";
  JsonArray arr = doc.createNestedArray("aps");
  if (access_points) {
    for (int i = 0; i < access_points->size() && i < 80; i++) {
      AccessPoint* ap = access_points->get(i);
      if (!ap) continue;
      JsonObject o = arr.createNestedObject();
      o["i"] = i;
      o["ssid"] = escapeJson(ap->essid);
      o["bssid"] = macToString(ap->bssid);
      o["ch"] = ap->channel;
      o["rssi"] = ap->rssi;
      o["sel"] = ap->selected;
    }
  }
  String out;
  serializeJson(doc, out);
  sendToActive(out);
}

void LinkManager::pushBleList() {
  StaticJsonDocument<2048> doc;
  doc["type"] = "blelist";
  JsonArray arr = doc.createNestedArray("devices");
  if (ble_devices) {
    for (int i = 0; i < ble_devices->size() && i < 80; i++) {
      BleDevice* d = ble_devices->get(i);
      if (!d) continue;
      JsonObject o = arr.createNestedObject();
      o["i"] = i;
      o["name"] = escapeJson(d->name);
      o["bssid"] = macToString(d->mac);
      o["rssi"] = d->rssi;
      o["sel"] = d->selected;
    }
  }
  String out;
  serializeJson(doc, out);
  sendToActive(out);
}

// --------------------------- BLE setup --------------------------------------
#ifdef HAS_BT
class NetbleCmdCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    String v = pChar->getValue().c_str();
    link_obj.submitCommandPublic(v, LinkChannel::BLE);
  }
};

class NetbleStatusCallbacks : public NimBLECharacteristicCallbacks {
  void onRead(NimBLECharacteristic* pChar, NimBLEConnInfo& connInfo) override {
    pChar->setValue(netbleStatusJson().c_str());
  }
};

class NetbleServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
    // Connection itself is the first heartbeat.
  }
  void onDisconnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo, int reason) override {
    // Let the watchdog detect staleness; do not force a channel flap here.
  }
};
#endif

// Global helper used by the BLE status-read callback.
String netbleStatusJson() {
  return link_obj.buildStatusJsonPublic();
}

void LinkManager::setupBle() {
  #ifdef HAS_BT
  // WiFiScan::RunSetup() may have init'd/deinit'd NimBLE already; re-init is safe.
  NimBLEDevice::init(NETBLE_SOFTAP_SSID_PREFIX "BLE");
  NimBLEDevice::setPower(20);
  NimBLEServer* pServer = NimBLEDevice::createServer();
  pServer->setCallbacks(new NetbleServerCallbacks());

  NimBLEService* pService = pServer->createService("ABAB0001-1234-5678-9ABC-DEF012345678");

  pCmdChar = pService->createCharacteristic(
      "ABAB0002-1234-5678-9ABC-DEF012345678",
      NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  pCmdChar->setCallbacks(new NetbleCmdCallbacks());

  pRespChar = pService->createCharacteristic(
      "ABAB0003-1234-5678-9ABC-DEF012345678",
      NIMBLE_PROPERTY::NOTIFY);

  pStatusChar = pService->createCharacteristic(
      "ABAB0004-1234-5678-9ABC-DEF012345678",
      NIMBLE_PROPERTY::READ);
  pStatusChar->setCallbacks(new NetbleStatusCallbacks());
  pStatusChar->setValue("{\"type\":\"status\",\"ready\":true}");

  pService->start();

  NimBLEAdvertising* pAdv = NimBLEDevice::getAdvertising();
  pAdv->addServiceUUID("ABAB0001-1234-5678-9ABC-DEF012345678");
  pAdv->setName(NETBLE_SOFTAP_SSID_PREFIX "BLE");
  pAdv->start();

  bleReady = true;
  Serial.println("[Link] BLE GATT service started");
  #endif
}

// --------------------------- SoftAP + Web -----------------------------------
void LinkManager::setupSoftAp() {
  WiFi.mode(WIFI_AP);
  String ssid = String(NETBLE_SOFTAP_SSID_PREFIX) + String((uint32_t)(ESP.getEfuseMac() & 0xFFFFFF), HEX);
  ssid.toUpperCase();
  WiFi.softAPConfig(NETBLE_AP_IP, NETBLE_AP_GATEWAY, NETBLE_AP_SUBNET);
  WiFi.softAP(ssid.c_str(), NETBLE_SOFTAP_PASSWORD);
  netReady = true;
  Serial.println("[Link] SoftAP started: " + ssid);
}

void LinkManager::setupWeb() {
  // Captive-portal style: redirect all unknown requests to the admin page.
  events.onConnect([](AsyncEventSourceClient* client) {
    if (client->lastId() != 0xFFFFFFFF) {
      client->send("{\"type\":\"hello\"}", "msg", millis());
    }
  });
  webServer.addHandler(&events);

  webServer.on("/", HTTP_GET, [](AsyncWebServerRequest* req) {
    link_obj.beat(LinkChannel::NET);
    const char* html = R"HTML(<!doctype html><html lang="zh"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Marauder NetBLE</title>
<style>body{font-family:system-ui;margin:0;background:#0b1020;color:#e8eefc;padding:16px}
h1{font-size:20px}.card{background:#151d38;border-radius:12px;padding:16px;margin:12px 0}
button{background:#3b7cff;color:#fff;border:0;border-radius:8px;padding:10px 14px;margin:4px;font-size:15px}
input,select{background:#0b1020;color:#e8eefc;border:1px solid #33406b;border-radius:6px;padding:8px}
pre{white-space:pre-wrap;word-break:break-all;background:#080d1c;padding:10px;border-radius:8px;height:260px;overflow:auto}
small{color:#93a4cc}</style></head><body>
<h1>Marauder NetBLE · 网页控制台</h1>
<div class="card" id="status">状态加载中…</div>
<div class="card"><b>命令</b><br><input id="cmd" size="30" value="scan -c 6"><button onclick="sendCmd()">发送</button>
<br><small>例：scan / scan -c 6 / stopscan / attack deauth / settings</small></div>
<div class="card"><button onclick="quick('scan')">扫描AP</button><button onclick="quick('stopscan')">停止</button>
<button onclick="quick('status')">状态</button></div>
<div class="card"><b>事件流</b><pre id="log"></pre></div>
<script>
var es=new EventSource('/events');
es.onmessage=function(e){var log=document.getElementById('log');log.textContent+=e.data+'\n';log.scrollTop=log.scrollHeight;
 try{var d=JSON.parse(e.data);if(d.type==='status')document.getElementById('status').innerHTML='<b>在线 · '+d.active_link+'</b> · v'+d.version+' · mode='+d.mode+' · AP='+d.ap_count+' · 堆='+d.free_heap;}catch(x){}};
function sendCmd(){var c=document.getElementById('cmd').value;fetch('/api/cmd?c='+encodeURIComponent(c));}
function quick(c){document.getElementById('cmd').value=c;sendCmd();}
</script></body></html>)HTML";
    req->send(200, "text/html", html);
  });

  webServer.on("/api/status", HTTP_GET, [](AsyncWebServerRequest* req) {
    link_obj.beat(LinkChannel::NET);
    req->send(200, "application/json", link_obj.buildStatusJsonPublic());
  });

  webServer.on("/api/cmd", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!req->hasParam("c")) { req->send(400, "text/plain", "missing c"); return; }
    String c = req->getParam("c")->value();
    if (link_obj.activeChannelIsNet()) {
      link_obj.submitCommandPublic(c, LinkChannel::NET);
      req->send(200, "text/plain", "ok");
    } else {
      req->send(503, "text/plain", "standby: BLE is the active control channel");
    }
  });

  webServer.on("/api/channel", HTTP_GET, [](AsyncWebServerRequest* req) {
    if (!req->hasParam("to")) { req->send(400, "text/plain", "missing to"); return; }
    String to = req->getParam("to")->value();
    req->send(200, "text/plain", link_obj.handleLinkCommandPublic("force " + to));
  });

  webServer.begin();
  Serial.println("[Link] HTTP server started");
}

// --------------------------- public wrappers --------------------------------
String LinkManager::buildStatusJsonPublic() { return buildStatusJson(); }
bool LinkManager::activeChannelIsNet() { return active == LinkChannel::NET; }
void LinkManager::submitCommandPublic(const String& c, LinkChannel s) { submitCommand(c, s); }
void LinkManager::beat(LinkChannel s) {
  if (s == LinkChannel::BLE) last_ble_seen = millis();
  else if (s == LinkChannel::NET) last_net_seen = millis();
}
String LinkManager::handleLinkCommandPublic(const String& a) { return handleLinkCommand(a); }

// --------------------------- lifecycle --------------------------------------
void LinkManager::begin() {
  last_ble_seen = millis();
  last_net_seen = millis();
  setupBle();
  setupSoftAp();
  setupWeb();
  Serial.println("[Link] LinkManager ready. active=BLE, backup=NET");
}

void LinkManager::main(uint32_t currentTime) {
  if (currentTime - last_tick < LINK_TICK_MS) return;
  last_tick = currentTime;

  // Captive portal DNS
  if (netReady && dnsStarted) dnsServer.processNextRequest();

  // Activity from either channel refreshes its heartbeat. For BLE, the
  // command/status characteristic writes refresh last_ble_seen; for NET,
  // HTTP requests refresh last_net_seen through submitCommand/heartbeat.
  bool bleAlive = (millis() - last_ble_seen < HEARTBEAT_TIMEOUT_MS);
  bool netAlive = (millis() - last_net_seen < HEARTBEAT_TIMEOUT_MS);

  if (active == LinkChannel::BLE) {
    if (!bleAlive && netAlive) {
      active = LinkChannel::NET;
      Serial.println("[Link] FAILOVER BLE -> NET");
      pushStateSnapshot();
    }
  } else if (active == LinkChannel::NET) {
    if (bleAlive && (millis() - ble_stable_since > RECOVER_STABLE_MS)) {
      active = LinkChannel::BLE;
      Serial.println("[Link] RECOVER NET -> BLE");
      pushStateSnapshot();
    } else if (!netAlive && bleAlive) {
      active = LinkChannel::BLE;
      Serial.println("[Link] FAILOVER NET -> BLE");
      pushStateSnapshot();
    }
    if (bleAlive && ble_stable_since == 0) ble_stable_since = millis();
    if (!bleAlive) ble_stable_since = 0;
  }

  // Periodic status broadcast on the active channel (every ~2s).
  if (currentTime - last_snapshot > 2000) {
    pushStateSnapshot();
    last_snapshot = currentTime;
  }
}

String LinkManager::handleLinkCommand(const String& args) {
  String a = args;
  a.trim();
  if (a.startsWith("force")) {
    String to = a.substring(5); to.trim();
    if (to == "ble") active = LinkChannel::BLE;
    else if (to == "net") active = LinkChannel::NET;
    return active == LinkChannel::BLE ? "link=ble" : "link=net";
  }
  return String("active=") + (active == LinkChannel::BLE ? "ble" : "net") +
         " ble_alive=" + (millis() - last_ble_seen < HEARTBEAT_TIMEOUT_MS ? "1" : "0") +
         " net_alive=" + (millis() - last_net_seen < HEARTBEAT_TIMEOUT_MS ? "1" : "0");
}

#endif  // HAS_NETBLE_LINK
