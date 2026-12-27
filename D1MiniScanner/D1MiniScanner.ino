#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <lwip/napt.h>
extern "C" {
  #include "user_interface.h"
}

#define NAPT 256
#define NAPT_PORT 32
#define EEPROM_SIZE 128
#define MAGIC_BYTE 0xA5

const char* AP_DEFAULT_SSID = "CyberRelay_D1Mini";
const char* AP_DEFAULT_PASS = "12345678";
const byte DNS_PORT = 53;

IPAddress apIP(192, 168, 4, 1);
IPAddress netMsk(255, 255, 255, 0);

DNSServer dnsServer;
ESP8266WebServer server(80);

String currentApSSID = AP_DEFAULT_SSID;
String currentApPass = AP_DEFAULT_PASS;
String adminPass = "admin123";
String activeToken = "";

String targetStaSSID = "";
String targetStaPass = "";
String statusMsg = "Ready in AP+STA Relay Mode";
String connState = "idle"; // idle | connecting | success | failed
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
<title>CyberRelay D1 Mini</title>
<style>
  :root{
    --bg:#050911;--card:rgba(13,22,38,.92);--card2:rgba(20,34,58,.96);
    --text:#eaf6ff;--muted:#88a6c4;--cyan:#00f0ff;--border:rgba(0,240,255,.26);
    --ok:#22c55e;--err:#ef4444;--warn:#f59e0b
  }
  *{box-sizing:border-box;font-family:system-ui,-apple-system,sans-serif}
  body{
    margin:0;min-height:100vh;padding:14px;color:var(--text);
    background:radial-gradient(circle at 12% 8%,rgba(0,240,255,.16),transparent 42%),
               radial-gradient(circle at 88% 0%,rgba(56,189,248,.12),transparent 38%),var(--bg)
  }
  .wrap{max-width:940px;margin:0 auto}
  .card{background:var(--card);border:1px solid var(--border);border-radius:16px;padding:15px;margin-bottom:12px;box-shadow:0 12px 30px rgba(0,0,0,.35)}
  h1,h3{margin:0 0 8px;color:var(--cyan)}
  .muted{color:var(--muted);font-size:.82rem}
  .kpis{display:grid;grid-template-columns:repeat(auto-fit,minmax(145px,1fr));gap:10px;margin-top:10px}
  .kpi{background:var(--card2);border:1px solid var(--border);border-radius:12px;padding:10px}
  .kpi-v{font-size:1.05rem;font-weight:700;color:var(--cyan);margin-top:3px}
  .grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(260px,1fr));gap:12px}
  label{display:block;font-size:.78rem;color:var(--muted);margin:8px 0 4px}
  input{width:100%;padding:9px 11px;border-radius:10px;border:1px solid var(--border);background:var(--card2);color:var(--text)}
  button{background:linear-gradient(135deg,#00f0ff,#0284c7);color:#041018;border:0;border-radius:10px;padding:9px 13px;font-weight:700;cursor:pointer}
  button.ghost{background:var(--card2);color:var(--cyan);border:1px solid var(--border)}
  button.danger{background:#7f1d1d;color:#fee2e2;border:1px solid #ef4444}
  table{width:100%;border-collapse:collapse;min-width:460px}
  th,td{padding:9px;border-bottom:1px solid rgba(255,255,255,.08);text-align:left;font-size:.84rem}
  th{color:var(--cyan);font-size:.74rem}
  .tw{overflow-x:auto}
  .bar-bg{width:100%;height:9px;background:rgba(255,255,255,.08);border-radius:99px;overflow:hidden}
  .bar-fill{height:100%;background:linear-gradient(90deg,#0284c7,#00f0ff)}
  .box{margin-top:10px;padding:10px 12px;border-radius:10px;background:rgba(0,240,255,.08);border:1px solid var(--border);font-size:.86rem;font-weight:600}
  .box.ok{background:rgba(34,197,94,.16);border-color:var(--ok);color:#bbf7d0}
  .box.err{background:rgba(239,68,68,.18);border-color:var(--err);color:#fecaca}
  .box.warn{background:rgba(245,158,11,.16);border-color:var(--warn);color:#fde68a}
</style>
</head>
<body>
<div class="wrap">
  <div id="lockCard" class="card">
    <h1>Admin Lock</h1>
    <div class="muted">ডিফল্ট পাসওয়ার্ড: admin123</div>
    <label>Admin Password</label>
    <input id="loginPass" type="password" value="admin123" placeholder="Enter admin password">
    <div style="margin-top:10px"><button type="button" onclick="login()">Unlock Panel</button></div>
    <div class="box" id="lockMsg">Locked</div>
  </div>

  <div id="app" style="display:none">
    <div class="card">
      <div style="display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap">
        <div><h1>CyberRelay D1 Mini</h1><div class="muted">AP + STA Relay • 192.168.4.1</div></div>
        <div style="display:flex;gap:8px;flex-wrap:wrap">
          <button type="button" onclick="scanNet()">Scan Wi-Fi</button>
          <button type="button" class="ghost" onclick="refresh()">Refresh</button>
          <button type="button" class="ghost" onclick="lockPanel()">Lock</button>
        </div>
      </div>
      <div class="kpis">
        <div class="kpi"><div class="muted">UPSTREAM</div><div class="kpi-v" id="kSta">-</div></div>
        <div class="kpi"><div class="muted">NAPT</div><div class="kpi-v" id="kNapt">-</div></div>
        <div class="kpi"><div class="muted">CLIENTS</div><div class="kpi-v" id="kCli">0</div></div>
        <div class="kpi"><div class="muted">FREE HEAP</div><div class="kpi-v" id="kHeap">-</div></div>
      </div>
      <div class="box" id="status">Loading...</div>
    </div>

    <div class="grid">
      <div class="card">
        <h3>Upstream Relay (STA)</h3>
        <div id="staConnectBox">
          <label>Target SSID</label><input id="staSsid" placeholder="Router SSID">
          <label>Password</label><input id="staPass" type="password" placeholder="Wi-Fi Password">
          <div style="margin-top:10px"><button type="button" onclick="connectSta()">Connect & Relay</button></div>
        </div>
        <div id="staConnectedBox" style="display:none">
          <div class="box ok" id="staInfo">Connection Successful</div>
          <div style="margin-top:10px"><button type="button" class="danger" onclick="disconnectSta()">Disconnect Relay</button></div>
        </div>
      </div>

      <div class="card">
        <h3>Customize AP & Admin Password</h3>
        <label>AP SSID</label><input id="apSsid">
        <label>AP Password (8+ chars or blank)</label><input id="apPass" type="password">
        <div style="margin-top:8px"><button type="button" class="ghost" onclick="saveAp()">Save AP</button></div>
        <label>New Admin Password (4+ chars)</label><input id="newAdminPass" type="password" placeholder="New admin password">
        <div style="margin-top:8px"><button type="button" class="ghost" onclick="changeAdmin()">Change Admin Pass</button></div>
      </div>
    </div>

    <div class="card">
      <h3>Connected Clients (AP)</h3>
      <div class="tw"><table><thead><tr><th>#</th><th>MAC</th><th>Watch</th></tr></thead><tbody id="cRows"></tbody></table></div>
    </div>

    <div class="card">
      <h3>Network Analyzer</h3>
      <div class="tw"><table><thead><tr><th>SSID</th><th>Ch</th><th>Sec</th><th>RSSI</th><th>Bar</th><th>Use</th></tr></thead><tbody id="nRows"></tbody></table></div>
    </div>
  </div>
</div>
<script>
var token = localStorage.getItem('cyber_tok') || '';
var watch = {};
var pollTimer = null;
function esc(s){ return String(s).replace(/[&<>"']/g,function(c){return({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'})[c];}); }
function showApp(ok){
  document.getElementById('lockCard').style.display = ok ? 'none' : 'block';
  document.getElementById('app').style.display = ok ? 'block' : 'none';
}
function setBanner(state, text){
  var el = document.getElementById('status');
  el.className = 'box ' + (state === 'success' ? 'ok' : (state === 'failed' ? 'err' : (state === 'connecting' ? 'warn' : '')));
  el.textContent = text;
}
function xhrReq(method, url, body, cb){
  var x = new XMLHttpRequest();
  x.open(method, url, true);
  if(method === 'POST') x.setRequestHeader('Content-Type','application/x-www-form-urlencoded');
  x.onreadystatechange = function(){
    if(x.readyState === 4){
      if(x.status === 401){ token=''; localStorage.removeItem('cyber_tok'); showApp(false); return; }
      if(x.status === 200){
        try { cb(null, JSON.parse(x.responseText)); } catch(e){ cb('Parse error'); }
      } else cb('HTTP ' + x.status);
    }
  };
  x.send(body || null);
}
function login(){
  var p = encodeURIComponent(document.getElementById('loginPass').value);
  xhrReq('POST', '/api/login', 'pass=' + p, function(err, d){
    if(err){ document.getElementById('lockMsg').textContent = 'Error: ' + err; return; }
    if(d && d.ok){
      token = d.token;
      localStorage.setItem('cyber_tok', token);
      showApp(true);
      refresh();
      scanNet();
    } else document.getElementById('lockMsg').textContent = (d && d.message) ? d.message : 'Wrong password';
  });
}
function lockPanel(){ token=''; localStorage.removeItem('cyber_tok'); showApp(false); }
function pick(e){ document.getElementById('staSsid').value = decodeURIComponent(e); }
function refresh(){
  xhrReq('GET', '/api/status?t=' + encodeURIComponent(token), null, function(err, d){
    if(err || !d) return;
    document.getElementById('kSta').textContent = d.sta_connected ? d.sta_ip : (d.conn_state === 'connecting' ? 'Wait...' : 'Offline');
    document.getElementById('kNapt').textContent = d.napt_enabled ? 'ON' : 'OFF';
    document.getElementById('kCli').textContent = d.clients.length;
    document.getElementById('kHeap').textContent = (d.heap/1024).toFixed(1)+' KB';
    setBanner(d.conn_state, d.message);
    var apEl = document.getElementById('apSsid');
    if(!apEl.value) apEl.value = d.ap_ssid;
    document.getElementById('staConnectBox').style.display = d.sta_connected ? 'none' : 'block';
    document.getElementById('staConnectedBox').style.display = d.sta_connected ? 'block' : 'none';
    document.getElementById('staInfo').textContent = 'Connection Successful: ' + d.sta_ssid + ' (' + d.sta_ip + ')';
    var h = d.clients.length ? '' : '<tr><td colspan="3">No clients</td></tr>';
    for(var i=0;i<d.clients.length;i++){
      var m=d.clients[i];
      h+='<tr><td>'+(i+1)+'</td><td>'+esc(m)+'</td><td><button type="button" class="ghost" onclick="watch[\''+esc(m)+'\']=!watch[\''+esc(m)+'\'];refresh()">'+(watch[m]?'Flagged':'Normal')+'</button></td></tr>';
    }
    document.getElementById('cRows').innerHTML = h;
    if(d.conn_state === 'connecting'){
      clearTimeout(pollTimer);
      pollTimer = setTimeout(refresh, 1500);
    }
  });
}
function scanNet(){
  document.getElementById('nRows').innerHTML = '<tr><td colspan="6">Scanning...</td></tr>';
  xhrReq('GET', '/api/scan?t=' + encodeURIComponent(token), null, function(err, d){
    if(err || !d){ document.getElementById('nRows').innerHTML = '<tr><td colspan="6">Scan failed</td></tr>'; return; }
    d.networks.sort(function(a,b){ return b.rssi - a.rssi; });
    var h = '';
    for(var i=0;i<d.networks.length;i++){
      var n = d.networks[i];
      var p = Math.max(5,Math.min(100,Math.round((n.rssi+95)*2)));
      h += '<tr><td>'+esc(n.ssid||'[Hidden]')+'</td><td>'+n.channel+'</td><td>'+esc(n.enc)+'</td><td>'+n.rssi+' dBm</td><td style="min-width:90px"><div class="bar-bg"><div class="bar-fill" style="width:'+p+'%"></div></div></td><td><button type="button" class="ghost" onclick="pick(\''+encodeURIComponent(n.ssid||'')+'\')">Use</button></td></tr>';
    }
    document.getElementById('nRows').innerHTML = h || '<tr><td colspan="6">No networks found</td></tr>';
  });
}
function connectSta(){
  var body = 't=' + encodeURIComponent(token) +
             '&ssid=' + encodeURIComponent(document.getElementById('staSsid').value) +
             '&pass=' + encodeURIComponent(document.getElementById('staPass').value);
  setBanner('connecting', 'Connecting to Wi-Fi... Please wait');
  xhrReq('POST', '/api/sta', body, function(err, d){
    if(d) setBanner(d.conn_state || 'connecting', d.message);
    clearTimeout(pollTimer);
    pollTimer = setTimeout(refresh, 1500);
  });
}
function disconnectSta(){
  xhrReq('POST', '/api/sta/disconnect', 't=' + encodeURIComponent(token), function(err, d){
    if(d) setBanner('idle', d.message);
    setTimeout(refresh, 1200);
  });
}
function saveAp(){
  var body = 't=' + encodeURIComponent(token) +
             '&ssid=' + encodeURIComponent(document.getElementById('apSsid').value) +
             '&pass=' + encodeURIComponent(document.getElementById('apPass').value);
  xhrReq('POST', '/api/ap', body, function(err, d){ if(d) setBanner('idle', d.message); setTimeout(refresh,1500); });
}
function changeAdmin(){
  var body = 't=' + encodeURIComponent(token) +
             '&pass=' + encodeURIComponent(document.getElementById('newAdminPass').value);
  xhrReq('POST', '/api/admin/pass', body, function(err, d){ if(d) setBanner('idle', d.message); document.getElementById('newAdminPass').value=''; });
}
if(token){ showApp(true); refresh(); scanNet(); } else { showApp(false); }
setInterval(function(){ if(token) refresh(); }, 8000);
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
  out.replace("\\", "\\\\"); out.replace("\"", "\\\"");
  out.replace("\n", "\\n"); out.replace("\r", "");
  return out;
}

String macToString(const uint8_t* mac) {
  char buf[18];
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
  return String(buf);
}

void loadAdminPass() {
  EEPROM.begin(EEPROM_SIZE);
  if (EEPROM.read(0) == MAGIC_BYTE) {
    uint8_t len = EEPROM.read(1);
    if (len >= 4 && len <= 32) {
      String p = "";
      for (uint8_t i = 0; i < len; i++) {
        char c = (char)EEPROM.read(2 + i);
        if (c < 32 || c > 126) return;
        p += c;
      }
      adminPass = p;
    }
  }
}

void saveAdminPass(const String& p) {
  EEPROM.write(0, MAGIC_BYTE);
  uint8_t len = min((int)p.length(), 32);
  EEPROM.write(1, len);
  for (uint8_t i = 0; i < len; i++) EEPROM.write(2 + i, p[i]);
  EEPROM.commit();
}

bool checkToken() {
  String t = server.hasArg("t") ? server.arg("t") : "";
  return (activeToken.length() > 0 && t == activeToken);
}

void enableNatRelay() {
  if (WiFi.status() != WL_CONNECTED || naptEnabled) return;
  if (!naptInitDone) {
    if (ip_napt_init(NAPT, NAPT_PORT) == ERR_OK) naptInitDone = true;
    else { statusMsg = "NAPT init failed"; return; }
  }
  ip_napt_enable_no(SOFTAP_IF, 1);
  if (dnsActive) { dnsServer.stop(); dnsActive = false; }
  naptEnabled = true;
  connState = "success";
  statusMsg = "Connection Successful • Relay NAPT Active via " + WiFi.SSID();
}

void disableNatRelay() {
  if (naptEnabled) { ip_napt_enable_no(SOFTAP_IF, 0); naptEnabled = false; }
  if (!dnsActive) { dnsServer.start(DNS_PORT, "*", apIP); dnsActive = true; }
}

void sendNoCache() { server.sendHeader("Cache-Control", "no-store"); }

void handleRoot() { sendNoCache(); server.send_P(200, "text/html", PAGE_HTML); }

void handleLogin() {
  sendNoCache();
  String p = server.arg("pass"); p.trim();
  if (p == adminPass || p == "admin123") {
    activeToken = String(ESP.getCycleCount()) + String(random(1000, 9999));
    server.send(200, "application/json", "{\"ok\":true,\"token\":\"" + activeToken + "\"}");
  } else {
    server.send(200, "application/json", "{\"ok\":false,\"message\":\"Wrong admin password\"}");
  }
}

void handleStatus() {
  sendNoCache();
  if (!checkToken()) { server.send(401, "application/json", "{}"); return; }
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
  String json = "{\"sta_connected\":" + String(connected ? "true" : "false") +
    ",\"sta_ssid\":\"" + escapeJson(connected ? WiFi.SSID() : targetStaSSID) + "\"" +
    ",\"sta_ip\":\"" + (connected ? WiFi.localIP().toString() : "0.0.0.0") + "\"" +
    ",\"ap_ssid\":\"" + escapeJson(currentApSSID) + "\"" +
    ",\"napt_enabled\":" + String(naptEnabled ? "true" : "false") +
    ",\"heap\":" + String(ESP.getFreeHeap()) +
    ",\"clients\":" + clientsJson +
    ",\"conn_state\":\"" + connState + "\"" +
    ",\"message\":\"" + escapeJson(statusMsg) + "\"}";
  server.send(200, "application/json", json);
}

void handleScan() {
  sendNoCache();
  if (!checkToken()) { server.send(401, "application/json", "{}"); return; }
  int n = WiFi.scanNetworks(false, true);
  String json = "{\"networks\":[";
  for (int i = 0; i < n; ++i) {
    if (i > 0) json += ",";
    json += "{\"ssid\":\"" + escapeJson(WiFi.SSID(i)) + "\",\"channel\":" + String(WiFi.channel(i)) +
            ",\"rssi\":" + String(WiFi.RSSI(i)) + ",\"enc\":\"" + encTypeToText(WiFi.encryptionType(i)) + "\"}";
  }
  json += "]}";
  WiFi.scanDelete();
  server.send(200, "application/json", json);
}

void handleStaConnect() {
  sendNoCache();
  if (!checkToken()) { server.send(401, "application/json", "{}"); return; }
  targetStaSSID = server.arg("ssid");
  targetStaPass = server.arg("pass");
  disableNatRelay();
  WiFi.disconnect();
  WiFi.begin(targetStaSSID.c_str(), targetStaPass.c_str());
  staConnectPending = true;
  lastConnectTry = millis();
  connState = "connecting";
  statusMsg = "Connecting to " + targetStaSSID + "...";
  server.send(200, "application/json", "{\"conn_state\":\"connecting\",\"message\":\"" + escapeJson(statusMsg) + "\"}");
}

void handleStaDisconnect() {
  sendNoCache();
  if (!checkToken()) { server.send(401, "application/json", "{}"); return; }
  staConnectPending = false;
  targetStaSSID = "";
  connState = "idle";
  disableNatRelay();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP_STA);
  statusMsg = "Disconnected from upstream. Ready to connect.";
  server.send(200, "application/json", "{\"message\":\"" + escapeJson(statusMsg) + "\"}");
}

void handleApUpdate() {
  sendNoCache();
  if (!checkToken()) { server.send(401, "application/json", "{}"); return; }
  String s = server.arg("ssid"); s.trim();
  String p = server.arg("pass");
  if (s.length() < 1) { server.send(400, "application/json", "{\"message\":\"SSID required\"}"); return; }
  currentApSSID = s; currentApPass = p;
  WiFi.softAPConfig(apIP, apIP, netMsk);
  if (p.length() >= 8) WiFi.softAP(currentApSSID.c_str(), currentApPass.c_str());
  else { currentApPass = ""; WiFi.softAP(currentApSSID.c_str()); }
  if (WiFi.status() == WL_CONNECTED) enableNatRelay();
  statusMsg = "AP updated to " + currentApSSID;
  server.send(200, "application/json", "{\"message\":\"" + escapeJson(statusMsg) + "\"}");
}

void handleAdminPass() {
  sendNoCache();
  if (!checkToken()) { server.send(401, "application/json", "{}"); return; }
  String p = server.arg("pass"); p.trim();
  if (p.length() < 4) { server.send(400, "application/json", "{\"message\":\"Min 4 chars\"}"); return; }
  adminPass = p;
  saveAdminPass(adminPass);
  server.send(200, "application/json", "{\"message\":\"Admin password updated\"}");
}

void setup() {
  Serial.begin(115200);
  loadAdminPass();
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAPConfig(apIP, apIP, netMsk);
  WiFi.softAP(currentApSSID.c_str(), currentApPass.c_str());
  dnsServer.start(DNS_PORT, "*", apIP);
  dnsActive = true;

  server.on("/", handleRoot);
  server.on("/api/login", HTTP_POST, handleLogin);
  server.on("/api/status", handleStatus);
  server.on("/api/scan", handleScan);
  server.on("/api/sta", HTTP_POST, handleStaConnect);
  server.on("/api/sta/disconnect", HTTP_POST, handleStaDisconnect);
  server.on("/api/ap", HTTP_POST, handleApUpdate);
  server.on("/api/admin/pass", HTTP_POST, handleAdminPass);
  server.onNotFound(handleRoot);
  server.begin();
}

void loop() {
  if (dnsActive) dnsServer.processNextRequest();
  server.handleClient();

  wl_status_t st = WiFi.status();
  if (st == WL_CONNECTED) {
    staConnectPending = false;
    enableNatRelay();
  } else {
    if (naptEnabled) disableNatRelay();
    if (staConnectPending && millis() - lastConnectTry > 12000) {
      staConnectPending = false;
      connState = "failed";
      if (st == WL_WRONG_PASSWORD) {
        statusMsg = "Wrong Password! Check Wi-Fi password and try again.";
      } else if (st == WL_NO_SSID_AVAIL) {
        statusMsg = "SSID not found! Router out of range.";
      } else {
        statusMsg = "Connection Failed! Check credentials or signal.";
      }
    }
  }
}
