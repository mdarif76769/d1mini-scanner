#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <lwip/napt.h>
#include <lwip/dns.h>
extern "C" {
  #include "user_interface.h"
}

#define NAPT 1024
#define NAPT_PORT 64

const char* AP_DEFAULT_SSID = "LuxRelay_D1Mini";
const char* AP_DEFAULT_PASS = "12345678";
const byte DNS_PORT = 53;

IPAddress apIP(192, 168, 4, 1);
IPAddress netMsk(255, 255, 255, 0);

DNSServer dnsServer;
ESP8266WebServer server(80);

String currentApSSID = AP_DEFAULT_SSID;
String currentApPass = AP_DEFAULT_PASS;
String targetStaSSID = "";
String targetStaPass = "";
String statusMsg = "Ready in AP+STA Relay Mode";
unsigned long lastConnectTry = 0;
bool staConnectPending = false;
bool dnsActive = false;
bool naptEnabled = false;
bool naptInitDone = false;

const char PAGE_HTML[] PROGMEM = R"=====(
<!DOCTYPE html>
<html lang="bn">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>LuxRelay D1 Mini — Analyzer</title>
<style>
  :root {
    --bg: #07060a;
    --card: #14111a;
    --card-2: #1f1a28;
    --text: #f7f2e7;
    --muted: #b9ad94;
    --gold: #e6c36a;
    --ok: #4ade80;
    --warn: #fbbf24;
    --border: rgba(230, 195, 106, 0.28);
  }
  * { box-sizing: border-box; font-family: system-ui, -apple-system, sans-serif; }
  body {
    margin: 0;
    background: radial-gradient(circle at 15% 10%, rgba(230,195,106,0.16), transparent 45%), var(--bg);
    color: var(--text);
    padding: 16px;
  }
  .wrap { max-width: 960px; margin: 0 auto; }
  .card {
    background: var(--card);
    border: 1px solid var(--border);
    border-radius: 16px;
    padding: 16px;
    margin-bottom: 14px;
    box-shadow: 0 14px 32px rgba(0,0,0,0.38);
  }
  .head { display: flex; justify-content: space-between; align-items: center; gap: 10px; flex-wrap: wrap; }
  .title-row { display: flex; align-items: center; gap: 10px; }
  h1 { margin: 0; font-size: 1.25rem; color: var(--gold); }
  h3 { margin: 0 0 10px; font-size: 1rem; color: var(--gold); display: flex; align-items: center; gap: 8px; }
  .muted { color: var(--muted); font-size: 0.84rem; }
  .kpis { display: grid; grid-template-columns: repeat(auto-fit, minmax(160px, 1fr)); gap: 10px; margin-top: 12px; }
  .kpi { background: var(--card-2); border: 1px solid var(--border); border-radius: 12px; padding: 11px; }
  .kpi-l { font-size: 0.74rem; color: var(--muted); text-transform: uppercase; }
  .kpi-v { font-size: 1.08rem; font-weight: 700; margin-top: 4px; color: var(--gold); }
  .grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(270px, 1fr)); gap: 14px; }
  label { display: block; font-size: 0.8rem; color: var(--muted); margin: 8px 0 4px; }
  input {
    width: 100%; padding: 10px 12px; border-radius: 10px;
    border: 1px solid var(--border); background: var(--card-2); color: var(--text);
  }
  button {
    display: inline-flex; align-items: center; gap: 6px;
    background: linear-gradient(135deg, #f2d586, #c99a34);
    color: #151006; border: 0; border-radius: 10px; padding: 9px 13px;
    font-weight: 700; cursor: pointer;
  }
  button.ghost { background: var(--card-2); color: var(--gold); border: 1px solid var(--border); }
  .table-wrap { overflow-x: auto; }
  table { width: 100%; border-collapse: collapse; min-width: 520px; }
  th, td { padding: 10px; border-bottom: 1px solid rgba(255,255,255,0.08); text-align: left; font-size: 0.86rem; }
  th { color: var(--gold); font-size: 0.75rem; text-transform: uppercase; }
  .bar-bg { width: 100%; height: 10px; background: rgba(255,255,255,0.08); border-radius: 999px; overflow: hidden; }
  .bar-fill { height: 100%; background: linear-gradient(90deg, #c99a34, #f5dc95); }
  .status-box {
    margin-top: 10px; padding: 10px 12px; border-radius: 10px;
    background: rgba(230,195,106,0.1); border: 1px solid var(--border); font-size: 0.86rem;
  }
  .note { margin-top: 8px; font-size: 0.78rem; color: var(--muted); }
</style>
</head>
<body>
<div class="wrap">
  <div class="card">
    <div class="head">
      <div class="title-row">
        <svg viewBox="0 0 24 24" width="24" height="24" fill="none" stroke="#e6c36a" stroke-width="2">
          <path d="M5 12.55a11 11 0 0 1 14.08 0"/><path d="M8.53 16.11a6 6 0 0 1 6.95 0"/><circle cx="12" cy="19" r="1.5"/>
        </svg>
        <div>
          <h1>LuxRelay D1 Mini</h1>
          <div class="muted">AP + STA Relay & Signal Analyzer • 192.168.4.1</div>
        </div>
      </div>
      <div style="display:flex;gap:8px;flex-wrap:wrap">
        <button onclick="scanNetworks()">Scan Wi-Fi</button>
        <button class="ghost" onclick="refreshStatus()">Refresh</button>
      </div>
    </div>
    <div class="kpis">
      <div class="kpi"><div class="kpi-l">Upstream (STA)</div><div class="kpi-v" id="kSta">-</div></div>
      <div class="kpi"><div class="kpi-l">NAPT Relay</div><div class="kpi-v" id="kNapt">-</div></div>
      <div class="kpi"><div class="kpi-l">Connected Clients</div><div class="kpi-v" id="kClients">0</div></div>
      <div class="kpi"><div class="kpi-l">Free Heap</div><div class="kpi-v" id="kHeap">-</div></div>
    </div>
    <div class="status-box" id="status">Loading...</div>
  </div>

  <div class="grid">
    <div class="card">
      <h3>Connect Upstream (STA)</h3>
      <label>Target SSID</label>
      <input id="staSsid" placeholder="Home_WiFi_SSID">
      <label>Password</label>
      <input id="staPass" type="password" placeholder="Wi-Fi Password">
      <div style="margin-top:10px"><button onclick="connectUpstream()">Connect & Relay</button></div>
    </div>

    <div class="card">
      <h3>Customize Access Point (AP)</h3>
      <label>AP SSID</label>
      <input id="apSsid" placeholder="LuxRelay_D1Mini">
      <label>AP Password (8+ chars or blank)</label>
      <input id="apPass" type="password" placeholder="12345678">
      <div style="margin-top:10px"><button class="ghost" onclick="updateAp()">Save AP</button></div>
    </div>
  </div>

  <div class="card">
    <h3>Connected Clients (AP)</h3>
    <div class="table-wrap">
      <table>
        <thead><tr><th>#</th><th>MAC Address</th><th>Watchlist</th></tr></thead>
        <tbody id="clientRows"><tr><td colspan="3">No clients connected</td></tr></tbody>
      </table>
    </div>
    <div class="note">নোট: ESP8266-এ প্রতি ডিভাইসের লাইভ Mbps কাউন্টার বা হার্ডওয়্যার MAC ব্লকিং সাপোর্ট নেই; Watchlist শুধু প্যানেলে চিহ্নিত করার জন্য।</div>
  </div>

  <div class="card">
    <h3>Network Analyzer (RSSI & Channels)</h3>
    <div class="table-wrap">
      <table>
        <thead><tr><th>SSID</th><th>Ch</th><th>Security</th><th>RSSI</th><th>Signal</th><th>Action</th></tr></thead>
        <tbody id="rows"><tr><td colspan="6">Scanning...</td></tr></tbody>
      </table>
    </div>
  </div>
</div>

<script>
var watchSet = {};
function esc(s) {
  return String(s).replace(/[&<>"']/g, function(c) {
    return ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'})[c];
  });
}
function rssiPct(rssi) {
  var p = Math.max(5, Math.min(100, (rssi + 95) * 2));
  return Math.round(p);
}
function toggleWatch(mac) {
  watchSet[mac] = !watchSet[mac];
  refreshStatus();
}
function pickSsid(encoded) {
  document.getElementById('staSsid').value = decodeURIComponent(encoded);
  document.getElementById('staPass').focus();
}
function refreshStatus() {
  fetch('/api/status').then(function(r){ return r.json(); }).then(function(d) {
    document.getElementById('kSta').textContent = d.sta_connected ? d.sta_ip : 'Offline';
    document.getElementById('kNapt').textContent = d.napt_enabled ? 'ON' : 'OFF';
    document.getElementById('kClients').textContent = d.clients.length;
    document.getElementById('kHeap').textContent = (d.heap / 1024).toFixed(1) + ' KB';
    document.getElementById('status').textContent =
      'STA: ' + (d.sta_connected ? (d.sta_ssid + ' (' + d.sta_ip + ')') : 'Disconnected') +
      ' | AP: ' + d.ap_ssid + ' | ' + d.message;
    var apInput = document.getElementById('apSsid');
    if (!apInput.value) apInput.value = d.ap_ssid;

    var ctb = document.getElementById('clientRows');
    if (!d.clients.length) {
      ctb.innerHTML = '<tr><td colspan="3">No clients connected</td></tr>';
    } else {
      var ch = '';
      for (var i = 0; i < d.clients.length; i++) {
        var mac = d.clients[i];
        var flagged = watchSet[mac] ? 'Flagged' : 'Normal';
        ch += '<tr><td>' + (i + 1) + '</td><td>' + esc(mac) + '</td><td>' +
          '<button class="ghost" onclick="toggleWatch(\'' + esc(mac) + '\')">' + flagged + '</button></td></tr>';
      }
      ctb.innerHTML = ch;
    }
  });
}
function scanNetworks() {
  var tb = document.getElementById('rows');
  tb.innerHTML = '<tr><td colspan="6">Scanning channels...</td></tr>';
  fetch('/api/scan').then(function(r){ return r.json(); }).then(function(d) {
    d.networks.sort(function(a, b){ return b.rssi - a.rssi; });
    if (!d.networks.length) {
      tb.innerHTML = '<tr><td colspan="6">No networks found</td></tr>';
      return;
    }
    var html = '';
    for (var i = 0; i < d.networks.length; i++) {
      var n = d.networks[i];
      var label = n.ssid ? n.ssid : '[Hidden]';
      var pct = rssiPct(n.rssi);
      html += '<tr>' +
        '<td>' + esc(label) + '</td>' +
        '<td>' + n.channel + '</td>' +
        '<td>' + esc(n.enc) + '</td>' +
        '<td>' + n.rssi + ' dBm</td>' +
        '<td style="min-width:110px"><div class="bar-bg"><div class="bar-fill" style="width:' + pct + '%"></div></div></td>' +
        '<td><button class="ghost" onclick="pickSsid(\'' + encodeURIComponent(n.ssid || '') + '\')">Use</button></td>' +
      '</tr>';
    }
    tb.innerHTML = html;
  });
}
function connectUpstream() {
  var body = new URLSearchParams({
    ssid: document.getElementById('staSsid').value,
    pass: document.getElementById('staPass').value
  });
  fetch('/api/sta', { method: 'POST', body: body })
    .then(function(r){ return r.json(); })
    .then(function(d){ document.getElementById('status').textContent = d.message; setTimeout(refreshStatus, 2500); });
}
function updateAp() {
  var body = new URLSearchParams({
    ssid: document.getElementById('apSsid').value,
    pass: document.getElementById('apPass').value
  });
  fetch('/api/ap', { method: 'POST', body: body })
    .then(function(r){ return r.json(); })
    .then(function(d){ document.getElementById('status').textContent = d.message; setTimeout(refreshStatus, 1500); });
}
refreshStatus();
scanNetworks();
setInterval(refreshStatus, 6000);
</script>
</body>
</html>
)=====";

String encTypeToText(uint8_t enc) {
  switch (enc) {
    case ENC_TYPE_NONE: return "OPEN";
    case ENC_TYPE_WEP:  return "WEP";
    case ENC_TYPE_TKIP: return "WPA/TKIP";
    case ENC_TYPE_CCMP: return "WPA2/CCMP";
    case ENC_TYPE_AUTO: return "AUTO";
    default: return "UNKNOWN";
  }
}

String escapeJson(const String& s) {
  String out = s;
  out.replace("\\", "\\\\");
  out.replace("\"", "\\\"");
  out.replace("\n", "\\n");
  out.replace("\r", "");
  return out;
}

String macToString(const uint8_t* mac) {
  char buf[18];
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return String(buf);
}

void enableNatRelay() {
  if (WiFi.status() != WL_CONNECTED || naptEnabled) return;
  if (!naptInitDone) {
    if (ip_napt_init(NAPT, NAPT_PORT) == ERR_OK) {
      naptInitDone = true;
    } else {
      statusMsg = "NAPT init failed";
      return;
    }
  }
  ip_napt_enable_no(SOFTAP_IF, 1);
  if (dnsActive) {
    dnsServer.stop();
    dnsActive = false;
  }
  naptEnabled = true;
  statusMsg = "Relay NAPT Active via " + WiFi.SSID();
}

void disableNatRelay() {
  if (naptEnabled) {
    ip_napt_enable_no(SOFTAP_IF, 0);
    naptEnabled = false;
  }
  if (!dnsActive) {
    dnsServer.start(DNS_PORT, "*", apIP);
    dnsActive = true;
  }
}

void handleRoot() {
  server.send_P(200, "text/html", PAGE_HTML);
}

void handleStatus() {
  bool connected = (WiFi.status() == WL_CONNECTED);
  struct station_info* info = wifi_softap_get_station_info();
  String clientsJson = "[";
  bool first = true;
  while (info != nullptr) {
    if (!first) clientsJson += ",";
    clientsJson += "\"" + macToString(info->bssid) + "\"";
    first = false;
    info = STAILQ_NEXT(info, next);
  }
  clientsJson += "]";
  wifi_softap_free_station_info();

  String json = "{";
  json += "\"sta_connected\":" + String(connected ? "true" : "false") + ",";
  json += "\"sta_ssid\":\"" + escapeJson(connected ? WiFi.SSID() : targetStaSSID) + "\",";
  json += "\"sta_ip\":\"" + (connected ? WiFi.localIP().toString() : "0.0.0.0") + "\",";
  json += "\"ap_ssid\":\"" + escapeJson(currentApSSID) + "\",";
  json += "\"ap_ip\":\"" + apIP.toString() + "\",";
  json += "\"napt_enabled\":" + String(naptEnabled ? "true" : "false") + ",";
  json += "\"heap\":" + String(ESP.getFreeHeap()) + ",";
  json += "\"clients\":" + clientsJson + ",";
  json += "\"message\":\"" + escapeJson(statusMsg) + "\"";
  json += "}";
  server.send(200, "application/json", json);
}

void handleScan() {
  int n = WiFi.scanNetworks(false, true);
  String json = "{\"networks\":[";
  for (int i = 0; i < n; ++i) {
    if (i > 0) json += ",";
    json += "{\"ssid\":\"" + escapeJson(WiFi.SSID(i)) + "\"";
    json += ",\"channel\":" + String(WiFi.channel(i));
    json += ",\"rssi\":" + String(WiFi.RSSI(i));
    json += ",\"enc\":\"" + encTypeToText(WiFi.encryptionType(i)) + "\"}";
  }
  json += "]}";
  WiFi.scanDelete();
  server.send(200, "application/json", json);
}

void handleStaConnect() {
  if (!server.hasArg("ssid")) {
    server.send(400, "application/json", "{\"message\":\"SSID missing\"}");
    return;
  }
  targetStaSSID = server.arg("ssid");
  targetStaPass = server.arg("pass");
  disableNatRelay();
  WiFi.disconnect();
  WiFi.begin(targetStaSSID.c_str(), targetStaPass.c_str());
  staConnectPending = true;
  lastConnectTry = millis();
  statusMsg = "Connecting STA to " + targetStaSSID + "...";
  server.send(200, "application/json", "{\"message\":\"" + escapeJson(statusMsg) + "\"}");
}

void handleApUpdate() {
  String newSsid = server.arg("ssid");
  String newPass = server.arg("pass");
  newSsid.trim();
  if (newSsid.length() < 1) {
    server.send(400, "application/json", "{\"message\":\"AP SSID cannot be empty\"}");
    return;
  }
  currentApSSID = newSsid;
  currentApPass = newPass;
  WiFi.softAPConfig(apIP, apIP, netMsk);
  if (currentApPass.length() >= 8) {
    WiFi.softAP(currentApSSID.c_str(), currentApPass.c_str());
  } else {
    currentApPass = "";
    WiFi.softAP(currentApSSID.c_str());
  }
  if (WiFi.status() == WL_CONNECTED) {
    ip_napt_enable_no(SOFTAP_IF, 1);
    naptEnabled = true;
  }
  statusMsg = "AP updated to " + currentApSSID;
  server.send(200, "application/json", "{\"message\":\"" + escapeJson(statusMsg) + "\"}");
}

void setup() {
  Serial.begin(115200);
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAPConfig(apIP, apIP, netMsk);
  WiFi.softAP(currentApSSID.c_str(), currentApPass.c_str());

  dnsServer.start(DNS_PORT, "*", apIP);
  dnsActive = true;

  server.on("/", handleRoot);
  server.on("/api/status", handleStatus);
  server.on("/api/scan", handleScan);
  server.on("/api/sta", HTTP_POST, handleStaConnect);
  server.on("/api/ap", HTTP_POST, handleApUpdate);
  server.on("/generate_204", handleRoot);
  server.on("/hotspot-detect.html", handleRoot);
  server.on("/ncsi.txt", handleRoot);
  server.onNotFound(handleRoot);

  server.begin();
}

void loop() {
  if (dnsActive) {
    dnsServer.processNextRequest();
  }
  server.handleClient();

  if (WiFi.status() == WL_CONNECTED) {
    enableNatRelay();
  } else if (naptEnabled) {
    disableNatRelay();
  }

  if (staConnectPending && millis() - lastConnectTry > 10000) {
    staConnectPending = false;
    if (WiFi.status() == WL_CONNECTED) {
      enableNatRelay();
    } else {
      statusMsg = "STA connection failed/timeout. Check SSID or password.";
    }
  }
}
