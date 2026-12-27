#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>

const char* AP_DEFAULT_SSID = "LuxRelay_D1Mini";
const char* AP_DEFAULT_PASS = "12345678"; // অন্তত ৮ অক্ষর; খোলা রাখতে চাইলে "" করো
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

String buildPage() {
  return R"LUX(
<!DOCTYPE html>
<html lang="bn">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>LuxRelay D1 Mini — AP + STA Controller</title>
<style>
  :root {
    --bg: #07060a;
    --bg-glow: radial-gradient(circle at 15% 10%, rgba(212, 175, 55, 0.16), transparent 45%),
               radial-gradient(circle at 85% 0%, rgba(255, 226, 150, 0.09), transparent 40%);
    --card: rgba(20, 17, 26, 0.86);
    --card-2: rgba(31, 26, 40, 0.9);
    --text: #f7f2e7;
    --muted: #b9ad94;
    --gold: #e6c36a;
    --gold-strong: #cfa13a;
    --ok: #4ade80;
    --warn: #fbbf24;
    --border: rgba(230, 195, 106, 0.24);
  }
  * { box-sizing: border-box; font-family: system-ui, -apple-system, sans-serif; }
  body {
    margin: 0;
    min-height: 100vh;
    background: var(--bg);
    background-image: var(--bg-glow);
    color: var(--text);
    padding: 16px;
  }
  .wrap { max-width: 900px; margin: 0 auto; }
  .hero {
    display: flex; justify-content: space-between; align-items: center; gap: 14px; flex-wrap: wrap;
    background: var(--card); border: 1px solid var(--border); border-radius: 18px; padding: 18px;
    box-shadow: 0 18px 45px rgba(0,0,0,0.45), inset 0 1px 0 rgba(255,235,185,0.18);
  }
  .brand { display: flex; align-items: center; gap: 12px; }
  .badge-ico {
    width: 44px; height: 44px; border-radius: 12px; display: grid; place-items: center;
    background: linear-gradient(135deg, rgba(230,195,106,0.22), rgba(230,195,106,0.05));
    border: 1px solid var(--border); color: var(--gold);
  }
  h1 { margin: 0; font-size: 1.25rem; letter-spacing: 0.4px; color: var(--gold); }
  .sub { color: var(--muted); font-size: 0.84rem; margin-top: 3px; }
  .actions { display: flex; gap: 8px; flex-wrap: wrap; }
  button {
    display: inline-flex; align-items: center; gap: 7px;
    border: 0; border-radius: 11px; padding: 10px 14px; font-weight: 700; cursor: pointer;
    background: linear-gradient(135deg, #f0d283, var(--gold-strong)); color: #161106;
  }
  button.ghost {
    background: var(--card-2); color: var(--gold); border: 1px solid var(--border);
  }
  .stats { display: grid; grid-template-columns: repeat(auto-fit, minmax(175px, 1fr)); gap: 12px; margin: 16px 0; }
  .stat {
    background: var(--card); border: 1px solid var(--border); border-radius: 15px; padding: 14px;
  }
  .stat-h { display: flex; align-items: center; gap: 7px; color: var(--muted); font-size: 0.78rem; text-transform: uppercase; letter-spacing: 0.6px; }
  .stat-v { font-size: 1.15rem; font-weight: 700; margin-top: 6px; word-break: break-word; }
  .ok { color: var(--ok); }
  .warn { color: var(--warn); }
  .panels { display: grid; grid-template-columns: repeat(auto-fit, minmax(290px, 1fr)); gap: 14px; margin-bottom: 16px; }
  .panel {
    background: var(--card); border: 1px solid var(--border); border-radius: 16px; padding: 16px;
  }
  .panel-title {
    display: flex; align-items: center; gap: 8px; margin: 0 0 12px; font-size: 1rem; color: var(--gold);
  }
  label { display: block; font-size: 0.8rem; color: var(--muted); margin: 9px 0 5px; }
  input {
    width: 100%; padding: 10px 12px; border-radius: 10px;
    border: 1px solid var(--border); background: var(--card-2); color: var(--text); outline: none;
  }
  input:focus { border-color: var(--gold); }
  .note { margin-top: 10px; font-size: 0.78rem; color: var(--muted); line-height: 1.45; }
  .table-wrap {
    background: var(--card); border: 1px solid var(--border); border-radius: 16px; overflow-x: auto;
  }
  table { width: 100%; border-collapse: collapse; min-width: 540px; }
  th, td { padding: 11px 13px; border-bottom: 1px solid rgba(255,255,255,0.06); text-align: left; font-size: 0.88rem; }
  th { color: var(--gold); font-size: 0.75rem; text-transform: uppercase; letter-spacing: 0.6px; }
  .pill { padding: 3px 8px; border-radius: 999px; font-size: 0.75rem; background: rgba(230,195,106,0.14); color: var(--gold); }
  .toast {
    margin-top: 12px; padding: 10px 14px; border-radius: 12px;
    background: rgba(230,195,106,0.12); border: 1px solid var(--border); color: var(--text); font-size: 0.86rem;
  }
</style>
</head>
<body>
<div class="wrap">
  <div class="hero">
    <div class="brand">
      <div class="badge-ico">
        <svg viewBox="0 0 24 24" width="22" height="22" fill="none" stroke="currentColor" stroke-width="2">
          <path d="M5 12.55a11 11 0 0 1 14.08 0"/><path d="M8.53 16.11a6 6 0 0 1 6.95 0"/><circle cx="12" cy="19" r="1.5"/>
        </svg>
      </div>
      <div>
        <h1>LuxRelay D1 Mini</h1>
        <div class="sub">AP + STA Relay Controller • 192.168.4.1</div>
      </div>
    </div>
    <div class="actions">
      <button onclick="scanNetworks()">
        <svg viewBox="0 0 24 24" width="16" height="16" fill="none" stroke="currentColor" stroke-width="2"><path d="M21 12a9 9 0 1 1-2.64-6.36"/><path d="M21 3v6h-6"/></svg>
        Scan Wi-Fi
      </button>
      <button class="ghost" onclick="refreshStatus()">Status</button>
    </div>
  </div>

  <div class="stats">
    <div class="stat">
      <div class="stat-h">
        <svg viewBox="0 0 24 24" width="15" height="15" fill="none" stroke="currentColor" stroke-width="2"><circle cx="12" cy="12" r="9"/><path d="M12 7v5l3 2"/></svg>
        Upstream (STA)
      </div>
      <div class="stat-v" id="staState">Checking...</div>
    </div>
    <div class="stat">
      <div class="stat-h">
        <svg viewBox="0 0 24 24" width="15" height="15" fill="none" stroke="currentColor" stroke-width="2"><rect x="3" y="4" width="18" height="12" rx="2"/><path d="M8 20h8M12 16v4"/></svg>
        Local AP
      </div>
      <div class="stat-v" id="apState">-</div>
    </div>
    <div class="stat">
      <div class="stat-h">
        <svg viewBox="0 0 24 24" width="15" height="15" fill="none" stroke="currentColor" stroke-width="2"><rect x="6" y="6" width="12" height="12" rx="2"/><path d="M9 1v3M15 1v3M9 20v3M15 20v3"/></svg>
        Free Heap
      </div>
      <div class="stat-v" id="heapState">-</div>
    </div>
  </div>

  <div class="toast" id="statusBar">Initializing...</div>

  <div class="panels">
    <form class="panel" onsubmit="connectUpstream(event)">
      <h2 class="panel-title">
        <svg viewBox="0 0 24 24" width="18" height="18" fill="none" stroke="currentColor" stroke-width="2"><path d="M10 13a5 5 0 0 0 7.54.54l3-3a5 5 0 0 0-7.07-7.07l-1.72 1.71"/><path d="M14 11a5 5 0 0 0-7.54-.54l-3 3a5 5 0 0 0 7.07 7.07l1.71-1.71"/></svg>
        Connect to Upstream Wi-Fi (STA)
      </h2>
      <label>Target SSID</label>
      <input id="staSsid" placeholder="Home_WiFi_SSID" required>
      <label>Password</label>
      <input id="staPass" type="password" placeholder="Wi-Fi Password">
      <div style="margin-top:12px;">
        <button type="submit">Connect Relay</button>
      </div>
      <div class="note">নোট: ESP8266-এ পূর্ণাঙ্গ রাউটার NAT সব বিল্ডে সক্রিয় থাকে না; এটি মূলত STA কানেকশন ও AP কন্ট্রোলের জন্য।</div>
    </form>

    <form class="panel" onsubmit="updateAp(event)">
      <h2 class="panel-title">
        <svg viewBox="0 0 24 24" width="18" height="18" fill="none" stroke="currentColor" stroke-width="2"><path d="M12 2v4M4.93 4.93l2.83 2.83M19.07 4.93l-2.83 2.83"/><circle cx="12" cy="14" r="5"/></svg>
        Customize Access Point (AP)
      </h2>
      <label>AP SSID</label>
      <input id="apSsid" placeholder="LuxRelay_D1Mini" required>
      <label>AP Password (8+ chars, or blank for OPEN)</label>
      <input id="apPass" type="password" placeholder="12345678">
      <div style="margin-top:12px;">
        <button type="submit" class="ghost">Apply AP Settings</button>
      </div>
    </form>
  </div>

  <div class="table-wrap">
    <table>
      <thead>
        <tr><th>SSID</th><th>Ch</th><th>Security</th><th>RSSI</th><th>Action</th></tr>
      </thead>
      <tbody id="scanRows"><tr><td colspan="5">Tap "Scan Wi-Fi" to list networks</td></tr></tbody>
    </table>
  </div>
</div>

<script>
function esc(s){
  return String(s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
}
function pickSsid(ssid){
  document.getElementById('staSsid').value = ssid;
  document.getElementById('staPass').focus();
}
async function refreshStatus(){
  const r = await fetch('/api/status');
  const d = await r.json();
  const staEl = document.getElementById('staState');
  staEl.textContent = d.sta_connected ? `${d.sta_ssid} (${d.sta_ip})` : 'Disconnected';
  staEl.className = 'stat-v ' + (d.sta_connected ? 'ok' : 'warn');
  document.getElementById('apState').textContent = `${d.ap_ssid} (${d.ap_ip})`;
  document.getElementById('heapState').textContent = (d.heap / 1024).toFixed(1) + ' KB';
  document.getElementById('statusBar').textContent = d.message;
  if (!document.getElementById('apSsid').value) document.getElementById('apSsid').value = d.ap_ssid;
}
async function scanNetworks(){
  const tb = document.getElementById('scanRows');
  tb.innerHTML = '<tr><td colspan="5">Scanning channels...</td></tr>';
  const r = await fetch('/api/scan');
  const d = await r.json();
  d.networks.sort((a,b) => b.rssi - a.rssi);
  tb.innerHTML = d.networks.map(n => `
    <tr>
      <td>${esc(n.ssid || '[Hidden]')}</td>
      <td>${n.channel}</td>
      <td><span class="pill">${esc(n.enc)}</span></td>
      <td>${n.rssi} dBm</td>
      <td><button type="button" class="ghost" onclick="pickSsid('${esc(n.ssid)}')">Use</button></td>
    </tr>
  `).join('') || '<tr><td colspan="5">No networks found</td></tr>';
}
async function connectUpstream(e){
  e.preventDefault();
  const body = new URLSearchParams({
    ssid: document.getElementById('staSsid').value,
    pass: document.getElementById('staPass').value
  });
  const r = await fetch('/api/sta', { method:'POST', body });
  const d = await r.json();
  document.getElementById('statusBar').textContent = d.message;
  setTimeout(refreshStatus, 2500);
}
async function updateAp(e){
  e.preventDefault();
  const body = new URLSearchParams({
    ssid: document.getElementById('apSsid').value,
    pass: document.getElementById('apPass').value
  });
  const r = await fetch('/api/ap', { method:'POST', body });
  const d = await r.json();
  document.getElementById('statusBar').textContent = d.message;
  setTimeout(refreshStatus, 1500);
}
refreshStatus();
scanNetworks();
setInterval(refreshStatus, 6000);
</script>
</body>
</html>
)LUX";
}

void handleRoot() {
  server.send(200, "text/html", buildPage());
}

void handleStatus() {
  bool connected = (WiFi.status() == WL_CONNECTED);
  String json = "{";
  json += "\"sta_connected\":" + String(connected ? "true" : "false") + ",";
  json += "\"sta_ssid\":\"" + escapeJson(connected ? WiFi.SSID() : targetStaSSID) + "\",";
  json += "\"sta_ip\":\"" + (connected ? WiFi.localIP().toString() : "0.0.0.0") + "\",";
  json += "\"ap_ssid\":\"" + escapeJson(currentApSSID) + "\",";
  json += "\"ap_ip\":\"" + apIP.toString() + "\",";
  json += "\"heap\":" + String(ESP.getFreeHeap()) + ",";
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
  dnsServer.processNextRequest();
  server.handleClient();

  if (staConnectPending && millis() - lastConnectTry > 10000) {
    staConnectPending = false;
    if (WiFi.status() == WL_CONNECTED) {
      statusMsg = "Connected to " + WiFi.SSID() + " (" + WiFi.localIP().toString() + ")";
    } else {
      statusMsg = "STA connection failed/timeout. Check SSID or password.";
    }
  }
}
