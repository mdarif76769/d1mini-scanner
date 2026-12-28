#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <lwip/napt.h>
#include <vector>
#include <map>
#include <utility>

extern "C" {
  #include "user_interface.h"
}

// ============================================================================
// Hardware & Firmware Configuration (WeMos D1 Mini / ESP8266 Core 3.1.2)
// ============================================================================
#define NAPT 256
#define NAPT_PORT 32
#define EEPROM_SIZE 256
#define EEPROM_MAGIC 0xA5
#define EEPROM_ADDR_MAGIC 0
#define EEPROM_ADDR_ADMIN_LEN 1
#define EEPROM_ADDR_ADMIN_PASS 2
#define EEPROM_ADDR_AP_MAGIC 40
#define EEPROM_ADDR_AP_SSID_LEN 41
#define EEPROM_ADDR_AP_SSID 42
#define EEPROM_ADDR_AP_PASS_LEN 80
#define EEPROM_ADDR_AP_PASS 81

#ifndef LED_R
  #define LED_R LED_BUILTIN
#endif
#ifndef LED_G
  #define LED_G LED_BUILTIN
#endif
#ifndef LED_B
  #define LED_B LED_BUILTIN
#endif

const byte DNS_PORT = 53;
const char* DEFAULT_AP_SSID = "ExtenderLab_D1Mini";
const char* DEFAULT_AP_PASS = "12345678";
const char* DEFAULT_ADMIN_PASS = "admin123";

IPAddress apIP(192, 168, 4, 1);
IPAddress apGW(192, 168, 4, 1);
IPAddress apMask(255, 255, 255, 0);

DNSServer dnsServer;
ESP8266WebServer server(80);

// ============================================================================
// Runtime State & Telemetry Structures
// ============================================================================
struct ScanEntry {
  String ssid;
  String bssid;
  int32_t rssi;
  uint8_t channel;
  uint8_t enc;
};

struct WatchEntry {
  String mac;
  bool flagged;
};

std::vector<ScanEntry> lastScan;
std::vector<WatchEntry> watchlist;
std::map<int, uint32_t> channelCounts;
std::vector<int> hopChannels;

String apSSID = DEFAULT_AP_SSID;
String apPass = DEFAULT_AP_PASS;
String adminPass = DEFAULT_ADMIN_PASS;
String activeToken = "";

String staTargetSSID = "";
String staTargetPass = "";
bool staPending = false;
uint32_t staTryStartMs = 0;

bool dnsRunning = false;
bool naptEnabled = false;
bool naptInitialized = false;

bool monitorMode = false;
bool captureMode = false;
bool secondaryPortal = false;
bool ledEnabled = true;
bool isResting = false;

int hopIndex = 0;
int sampleBatch = 5;
int hopDelayMs = 25;
uint32_t lastHopMs = 0;
uint32_t rxTotalPackets = 0;
uint32_t rxMgmtPackets = 0;
uint32_t rxCtrlPackets = 0;
uint32_t rxDataPackets = 0;
uint32_t lastHeartbeatMs = 0;

String bannerText = "Ready in AP+STA 2.4 GHz Lab Mode";
String bannerState = "idle"; // idle | connecting | success | failed
String lastPortalNote = "No acknowledgement yet";
String lastPortalDevice = "None";

// ============================================================================
// Promiscuous Packet Counter (Defensive Telemetry Only)
// ============================================================================
void ICACHE_RAM_ATTR snifferCallback(uint8_t* buf, uint16_t len) {
  (void)len;
  if (!captureMode || buf == nullptr) return;
  rxTotalPackets++;
  uint8_t frameType = (buf[0] >> 2) & 0x03;
  if (frameType == 0) rxMgmtPackets++;
  else if (frameType == 1) rxCtrlPackets++;
  else if (frameType == 2) rxDataPackets++;
}

// ============================================================================
// Helper Utilities
// ============================================================================
String escapeJson(const String& s) {
  String out;
  out.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '\\') out += "\\\\";
    else if (c == '"') out += "\\\"";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else out += c;
  }
  return out;
}

String escapeHtml(const String& s) {
  String out = s;
  out.replace("&", "&amp;");
  out.replace("<", "&lt;");
  out.replace(">", "&gt;");
  out.replace("\"", "&quot;");
  out.replace("'", "&#39;");
  return out;
}

String encToText(uint8_t enc) {
  switch (enc) {
    case ENC_TYPE_NONE: return "OPEN";
    case ENC_TYPE_WEP:  return "WEP";
    case ENC_TYPE_TKIP: return "WPA/TKIP";
    case ENC_TYPE_CCMP: return "WPA2/CCMP";
    case ENC_TYPE_AUTO: return "AUTO";
    default: return "UNKNOWN";
  }
}

String macToText(const uint8_t* mac) {
  char buf[18];
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return String(buf);
}

void setLed(uint8_t pin, bool on) {
  if (!ledEnabled) {
    digitalWrite(pin, HIGH);
    return;
  }
  digitalWrite(pin, on ? LOW : HIGH);
}

void sendNoCache() {
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate");
  server.sendHeader("Pragma", "no-cache");
}

bool isAuthorized() {
  String t = server.hasArg("t") ? server.arg("t") : "";
  return (activeToken.length() > 0 && t == activeToken);
}

// ============================================================================
// EEPROM Persistence (Admin Password & Custom AP Config)
// ============================================================================
bool isPrintableAscii(const String& s) {
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    if (c < 32 || c > 126) return false;
  }
  return true;
}

void loadConfigFromEEPROM() {
  EEPROM.begin(EEPROM_SIZE);

  if (EEPROM.read(EEPROM_ADDR_MAGIC) == EEPROM_MAGIC) {
    uint8_t len = EEPROM.read(EEPROM_ADDR_ADMIN_LEN);
    if (len >= 4 && len <= 32) {
      String p;
      for (uint8_t i = 0; i < len; i++) p += (char)EEPROM.read(EEPROM_ADDR_ADMIN_PASS + i);
      if (isPrintableAscii(p)) adminPass = p;
    }
  }

  if (EEPROM.read(EEPROM_ADDR_AP_MAGIC) == EEPROM_MAGIC) {
    uint8_t sLen = EEPROM.read(EEPROM_ADDR_AP_SSID_LEN);
    uint8_t pLen = EEPROM.read(EEPROM_ADDR_AP_PASS_LEN);
    if (sLen >= 1 && sLen <= 32) {
      String s;
      for (uint8_t i = 0; i < sLen; i++) s += (char)EEPROM.read(EEPROM_ADDR_AP_SSID + i);
      if (isPrintableAscii(s)) apSSID = s;
    }
    if (pLen <= 32) {
      String p;
      for (uint8_t i = 0; i < pLen; i++) p += (char)EEPROM.read(EEPROM_ADDR_AP_PASS + i);
      if (pLen == 0 || (pLen >= 8 && isPrintableAscii(p))) apPass = p;
    }
  }
}

void saveAdminPassToEEPROM(const String& p) {
  EEPROM.write(EEPROM_ADDR_MAGIC, EEPROM_MAGIC);
  uint8_t len = (uint8_t)min((int)p.length(), 32);
  EEPROM.write(EEPROM_ADDR_ADMIN_LEN, len);
  for (uint8_t i = 0; i < len; i++) EEPROM.write(EEPROM_ADDR_ADMIN_PASS + i, p[i]);
  EEPROM.commit();
}

void saveApConfigToEEPROM(const String& s, const String& p) {
  EEPROM.write(EEPROM_ADDR_AP_MAGIC, EEPROM_MAGIC);
  uint8_t sLen = (uint8_t)min((int)s.length(), 32);
  uint8_t pLen = (uint8_t)min((int)p.length(), 32);
  EEPROM.write(EEPROM_ADDR_AP_SSID_LEN, sLen);
  EEPROM.write(EEPROM_ADDR_AP_PASS_LEN, pLen);
  for (uint8_t i = 0; i < sLen; i++) EEPROM.write(EEPROM_ADDR_AP_SSID + i, s[i]);
  for (uint8_t i = 0; i < pLen; i++) EEPROM.write(EEPROM_ADDR_AP_PASS + i, p[i]);
  EEPROM.commit();
}

// ============================================================================
// SoftAP, DNS Portal & NAPT Relay Management
// ============================================================================
void startSoftAP() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAPConfig(apIP, apGW, apMask);
  if (apPass.length() >= 8) {
    WiFi.softAP(apSSID.c_str(), apPass.c_str());
  } else {
    apPass = "";
    WiFi.softAP(apSSID.c_str());
  }
  wifi_softap_dhcps_start();
}

void startDnsPortal() {
  if (!dnsRunning) {
    dnsServer.start(DNS_PORT, "*", apIP);
    dnsRunning = true;
  }
}

void stopDnsPortal() {
  if (dnsRunning) {
    dnsServer.stop();
    dnsRunning = false;
  }
}

void syncPortalAndRelayState() {
  bool staConnected = (WiFi.status() == WL_CONNECTED);
  bool labActive = (monitorMode || captureMode);
  secondaryPortal = labActive;

  if (staConnected) {
    stopDnsPortal();
    if (!naptInitialized) {
      if (ip_napt_init(NAPT, NAPT_PORT) == ERR_OK) naptInitialized = true;
    }
    if (naptInitialized && !naptEnabled) {
      ip_napt_enable_no(SOFTAP_IF, 1);
      naptEnabled = true;
    }
  } else {
    if (naptEnabled) {
      ip_napt_enable_no(SOFTAP_IF, 0);
      naptEnabled = false;
    }
    if (labActive) {
      stopDnsPortal();
    } else {
      startDnsPortal();
    }
  }
}

void setCaptureState(bool enable) {
  captureMode = enable;
  wifi_promiscuous_enable(0);
  if (enable) {
    wifi_set_promiscuous_rx_cb(snifferCallback);
    wifi_promiscuous_enable(1);
    bannerState = "idle";
    bannerText = "Packet Capture ON (Main Portal Paused, Secondary Portal ON)";
  } else {
    bannerText = monitorMode ? "Packet Capture OFF (Monitor Still ON)" : "Packet Capture OFF (Main Portal Restored)";
  }
  syncPortalAndRelayState();
}

void setMonitorState(bool enable) {
  monitorMode = enable;
  isResting = false;
  hopIndex = 0;
  lastHopMs = millis();
  if (enable) {
    bannerState = "idle";
    bannerText = "Monitor Mode ON (Main Portal Paused, Secondary Portal ON)";
  } else {
    bannerText = captureMode ? "Monitor Mode OFF (Capture Still ON)" : "Monitor Mode OFF (Main Portal Restored)";
  }
  syncPortalAndRelayState();
}

// ============================================================================
// 2.4 GHz Network Scanner & Channel Analytics
// ============================================================================
void performScan24() {
  bool prevCapture = captureMode;
  if (prevCapture) {
    wifi_promiscuous_enable(0);
    captureMode = false;
  }

  lastScan.clear();
  channelCounts.clear();

  int n = WiFi.scanNetworks(false, true);
  if (n > 0) {
    for (int i = 0; i < n; i++) {
      uint8_t ch = (uint8_t)WiFi.channel(i);
      if (ch == 0 || ch > 14) continue; // Strictly 2.4 GHz band
      ScanEntry e;
      e.ssid = WiFi.SSID(i);
      uint8_t* mac = WiFi.BSSID(i);
      e.bssid = mac ? macToText(mac) : "00:00:00:00:00:00";
      e.rssi = WiFi.RSSI(i);
      e.channel = ch;
      e.enc = WiFi.encryptionType(i);
      lastScan.push_back(e);
      channelCounts[ch]++;
    }
  }
  WiFi.scanDelete();

  if (prevCapture) {
    setCaptureState(true);
  } else {
    syncPortalAndRelayState();
  }
}

bool isWatchFlagged(const String& mac) {
  for (const auto& w : watchlist) {
    if (w.mac == mac) return w.flagged;
  }
  return false;
}

void toggleWatchMac(const String& mac) {
  for (auto& w : watchlist) {
    if (w.mac == mac) {
      w.flagged = !w.flagged;
      return;
    }
  }
  watchlist.push_back({mac, true});
}

// ============================================================================
// Embedded Web UIs (Main Control Panel & Secondary Lab Portal)
// ============================================================================
const char SECONDARY_PORTAL_HTML[] PROGMEM = R"=====(
<!DOCTYPE html>
<html lang="bn">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>Secondary Lab Portal</title>
<style>
  body{margin:0;padding:20px;background:#080d16;color:#e6f1ff;font-family:system-ui,-apple-system,sans-serif}
  .box{max-width:460px;margin:28px auto;background:#111b2e;border:1px solid #f59e0b;border-radius:16px;padding:20px}
  h2{margin:0 0 8px;color:#fbbf24}
  p{color:#b6c6dc;font-size:.9rem;line-height:1.5}
  label{display:block;font-size:.82rem;color:#93a8c4;margin-top:10px}
  input{width:100%;padding:10px;border-radius:10px;border:1px solid #2b3d5c;background:#0a1120;color:#fff;margin-top:4px;box-sizing:border-box}
  button{width:100%;padding:11px;border:0;border-radius:10px;font-weight:700;cursor:pointer;margin-top:12px}
  .warn{background:#f59e0b;color:#111}
  .ghost{background:#1e293b;color:#e2e8f0;border:1px solid #334155}
</style>
</head>
<body>
  <div class="box">
    <h2>Secondary Portal Active</h2>
    <p>Monitor অথবা Packet Capture সক্রিয় থাকায় Main Captive Portal সাময়িকভাবে বন্ধ আছে।</p>
    <form method="POST" action="/portal/ack">
      <label>Device / Lab Label</label>
      <input name="device" placeholder="Example: Test-Phone-01" required>
      <label>Observation Note</label>
      <input name="note" placeholder="Authorized lab check-in">
      <button class="warn" type="submit">Acknowledge & Log</button>
    </form>
    <form method="POST" action="/mode/reset_portal">
      <button class="ghost" type="submit">Stop Lab Modes & Restore Main Panel</button>
    </form>
  </div>
</body>
</html>
)=====";

const char MAIN_PANEL_HTML[] PROGMEM = R"=====(
<!DOCTYPE html>
<html lang="bn">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>ExtenderLab D1 Mini — 2.4 GHz</title>
<style>
  :root{
    --bg:#060b14;--card:#0e1726;--card2:#152238;--text:#eaf4ff;--muted:#8aa4c2;
    --cyan:#00e5ff;--border:rgba(0,229,255,.26);--ok:#22c55e;--err:#ef4444;--warn:#f59e0b
  }
  *{box-sizing:border-box;font-family:system-ui,-apple-system,sans-serif}
  body{margin:0;padding:14px;color:var(--text);background:radial-gradient(circle at 15% 5%,rgba(0,229,255,.15),transparent 42%),var(--bg)}
  .wrap{max-width:1020px;margin:0 auto}
  .card{background:var(--card);border:1px solid var(--border);border-radius:16px;padding:15px;margin-bottom:12px}
  h1,h2,h3{margin:0 0 8px;color:var(--cyan)}
  .muted{color:var(--muted);font-size:.82rem}
  .row{display:flex;gap:8px;flex-wrap:wrap;align-items:center}
  .kpis{display:grid;grid-template-columns:repeat(auto-fit,minmax(145px,1fr));gap:10px;margin-top:10px}
  .kpi{background:var(--card2);border:1px solid var(--border);border-radius:12px;padding:10px}
  .kpi-v{font-size:1.05rem;font-weight:700;color:var(--cyan);margin-top:3px}
  .grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(280px,1fr));gap:12px}
  label{display:block;font-size:.78rem;color:var(--muted);margin:8px 0 4px}
  input{width:100%;padding:9px 11px;border-radius:10px;border:1px solid var(--border);background:var(--card2);color:var(--text)}
  button{background:linear-gradient(135deg,#00e5ff,#0284c7);color:#041018;border:0;border-radius:10px;padding:8px 12px;font-weight:700;cursor:pointer}
  button.ghost{background:var(--card2);color:var(--cyan);border:1px solid var(--border)}
  button.warn{background:#f59e0b;color:#111}
  button.danger{background:#7f1d1d;color:#fee2e2;border:1px solid #ef4444}
  .banner{margin-top:10px;padding:10px 12px;border-radius:10px;background:rgba(0,229,255,.1);border:1px solid var(--border);font-weight:600;font-size:.86rem}
  .banner.success{background:rgba(34,197,94,.16);border-color:var(--ok);color:#bbf7d0}
  .banner.failed{background:rgba(239,68,68,.18);border-color:var(--err);color:#fecaca}
  .banner.connecting{background:rgba(245,158,11,.16);border-color:var(--warn);color:#fde68a}
  .tw{overflow-x:auto}
  table{width:100%;border-collapse:collapse;min-width:560px}
  th,td{padding:9px;border-bottom:1px solid rgba(255,255,255,.08);text-align:left;font-size:.84rem}
  th{color:var(--cyan);font-size:.74rem}
  .bar-bg{width:100%;height:9px;background:rgba(255,255,255,.08);border-radius:99px;overflow:hidden}
  .bar-fill{height:100%;background:linear-gradient(90deg,#0284c7,#00e5ff)}
  .ch-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(62px,1fr));gap:6px;margin-top:8px}
  .ch-box{background:var(--card2);border:1px solid var(--border);border-radius:8px;padding:6px;text-align:center;font-size:.78rem}
</style>
</head>
<body>
<div class="wrap">
  <div id="lockCard" class="card" style="max-width:460px;margin:28px auto">
    <h2>Admin Panel Lock</h2>
    <div class="muted">ডিফল্ট পাসওয়ার্ড: admin123 (প্যানেল থেকে বদলানো যাবে)</div>
    <label>Admin Password</label>
    <input id="loginPass" type="password" value="admin123" placeholder="Enter admin password">
    <div class="row" style="margin-top:12px">
      <button type="button" onclick="login()">Unlock Panel</button>
    </div>
    <div id="lockMsg" class="banner">Locked</div>
  </div>

  <div id="app" style="display:none">
    <div class="card">
      <div class="row" style="justify-content:space-between">
        <div>
          <h1>ExtenderLab D1 Mini</h1>
          <div class="muted">2.4 GHz Scanner • AP+STA Extender & NAPT • Dual Portal • EEPROM Lock</div>
        </div>
        <div class="row">
          <button type="button" onclick="scanNet()">Scan 2.4 GHz</button>
          <button type="button" class="ghost" onclick="refresh()">Refresh</button>
          <button type="button" class="ghost" onclick="lockPanel()">Lock</button>
        </div>
      </div>

      <div class="row" style="margin-top:10px">
        <button type="button" class="warn" onclick="postCmd('/mode/monitor_on')">Monitor ON</button>
        <button type="button" class="ghost" onclick="postCmd('/mode/monitor_off')">Monitor OFF</button>
        <button type="button" class="warn" onclick="postCmd('/mode/capture_on')">Capture ON</button>
        <button type="button" class="ghost" onclick="postCmd('/mode/capture_off')">Capture OFF</button>
        <button type="button" class="danger" onclick="postCmd('/mode/reset_portal')">Reset All Modes</button>
        <button type="button" class="ghost" onclick="postCmd('/led/on')">LED ON</button>
        <button type="button" class="ghost" onclick="postCmd('/led/off')">LED OFF</button>
      </div>

      <div class="kpis">
        <div class="kpi"><div class="muted">STA EXTENDER</div><div class="kpi-v" id="kSta">Offline</div></div>
        <div class="kpi"><div class="muted">NAPT RELAY</div><div class="kpi-v" id="kNapt">OFF</div></div>
        <div class="kpi"><div class="muted">PORTAL</div><div class="kpi-v" id="kPortal">MAIN</div></div>
        <div class="kpi"><div class="muted">RX PACKETS</div><div class="kpi-v" id="kRx">0</div></div>
        <div class="kpi"><div class="muted">CLIENTS</div><div class="kpi-v" id="kCli">0</div></div>
        <div class="kpi"><div class="muted">FREE HEAP</div><div class="kpi-v" id="kHeap">-</div></div>
      </div>
      <div id="banner" class="banner">Loading...</div>
    </div>

    <div class="grid">
      <div class="card">
        <h3>Extender / Upstream Relay (STA)</h3>
        <div id="staConnectBox">
          <label>Target SSID</label>
          <input id="staSsid" placeholder="Click Connect on any network below">
          <label>Wi-Fi Password</label>
          <input id="staPass" type="password" placeholder="Enter Wi-Fi password">
          <div class="row" style="margin-top:10px">
            <button type="button" onclick="connectSta()">Connect & Relay</button>
          </div>
        </div>
        <div id="staConnectedBox" style="display:none">
          <div id="staInfo" class="banner success">Connected</div>
          <div class="row" style="margin-top:10px">
            <button type="button" class="danger" onclick="disconnectSta()">Disconnect Extender</button>
          </div>
        </div>
        <div class="muted" style="margin-top:8px">Last Portal Note: <span id="portalNote">-</span></div>
      </div>

      <div class="card">
        <h3>AP Config & Admin Password</h3>
        <label>AP SSID</label>
        <input id="apSsid" placeholder="ExtenderLab_D1Mini">
        <label>AP Password (8+ chars or blank for open)</label>
        <input id="apPass" type="password" placeholder="12345678">
        <div class="row" style="margin-top:8px">
          <button type="button" class="ghost" onclick="saveAp()">Save AP</button>
        </div>
        <label>New Admin Password (4+ chars)</label>
        <input id="newAdminPass" type="password" placeholder="New admin password">
        <div class="row" style="margin-top:8px">
          <button type="button" class="ghost" onclick="changeAdmin()">Update Admin Pass</button>
        </div>
      </div>
    </div>

    <div class="card">
      <h3>2.4 GHz Channel Density (Ch 1–14)</h3>
      <div id="chGrid" class="ch-grid"></div>
    </div>

    <div class="card">
      <h3>Connected AP Clients & Watchlist</h3>
      <div class="tw">
        <table>
          <thead><tr><th>#</th><th>MAC Address</th><th>Status</th><th>Action</th></tr></thead>
          <tbody id="clientRows"><tr><td colspan="4">No clients</td></tr></tbody>
        </table>
      </div>
    </div>

    <div class="card">
      <h3>Nearby 2.4 GHz Networks</h3>
      <div class="tw">
        <table>
          <thead><tr><th>SSID</th><th>BSSID</th><th>Ch</th><th>Sec</th><th>RSSI</th><th>Signal</th><th>Connect</th></tr></thead>
          <tbody id="netRows"><tr><td colspan="7">Scanning...</td></tr></tbody>
        </table>
      </div>
    </div>
  </div>
</div>

<script>
var tok = localStorage.getItem('elab_tok') || '';
var pollTimer = null;

function esc(s){
  return String(s).replace(/[&<>"']/g,function(c){
    return({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'})[c];
  });
}

function showApp(ok){
  document.getElementById('lockCard').style.display = ok ? 'none' : 'block';
  document.getElementById('app').style.display = ok ? 'block' : 'none';
}

function xhr(method, url, body, cb){
  var x = new XMLHttpRequest();
  x.open(method, url, true);
  if(method === 'POST') x.setRequestHeader('Content-Type','application/x-www-form-urlencoded');
  x.onreadystatechange = function(){
    if(x.readyState === 4){
      if(x.status === 401){ tok=''; localStorage.removeItem('elab_tok'); showApp(false); return; }
      if(x.status === 200){
        try { cb(null, JSON.parse(x.responseText)); }
        catch(e){ cb(null, {ok:true, message:x.responseText}); }
      } else cb('HTTP ' + x.status);
    }
  };
  x.send(body || null);
}

function login(){
  var p = encodeURIComponent(document.getElementById('loginPass').value);
  xhr('POST', '/api/login', 'pass=' + p, function(err, d){
    if(err){ document.getElementById('lockMsg').textContent = 'Error: ' + err; return; }
    if(d && d.ok){
      tok = d.token;
      localStorage.setItem('elab_tok', tok);
      showApp(true);
      refresh();
      scanNet();
    } else {
      document.getElementById('lockMsg').textContent = (d && d.message) ? d.message : 'Wrong password';
    }
  });
}

function lockPanel(){ tok=''; localStorage.removeItem('elab_tok'); showApp(false); }

function postCmd(url){
  xhr('POST', url, 't=' + encodeURIComponent(tok), function(err, d){
    if(d && d.message) setBanner(d.state || 'idle', d.message);
    setTimeout(refresh, 500);
  });
}

function setBanner(state, text){
  var b = document.getElementById('banner');
  b.className = 'banner ' + (state || 'idle');
  b.textContent = text;
}

function pickConnect(ssid){
  var p = prompt('Enter Wi-Fi password for ' + ssid + ' (leave blank for OPEN):', '');
  if(p === null) return;
  document.getElementById('staSsid').value = ssid;
  document.getElementById('staPass').value = p;
  connectSta();
}

function connectSta(){
  var body = 't=' + encodeURIComponent(tok) +
             '&ssid=' + encodeURIComponent(document.getElementById('staSsid').value) +
             '&pass=' + encodeURIComponent(document.getElementById('staPass').value);
  setBanner('connecting', 'Connecting to upstream Wi-Fi...');
  xhr('POST', '/api/sta/connect', body, function(err, d){
    if(d && d.message) setBanner(d.state || 'connecting', d.message);
    clearTimeout(pollTimer);
    pollTimer = setTimeout(refresh, 1500);
  });
}

function disconnectSta(){
  xhr('POST', '/api/sta/disconnect', 't=' + encodeURIComponent(tok), function(err, d){
    if(d && d.message) setBanner('idle', d.message);
    setTimeout(refresh, 1000);
  });
}

function saveAp(){
  var body = 't=' + encodeURIComponent(tok) +
             '&ssid=' + encodeURIComponent(document.getElementById('apSsid').value) +
             '&pass=' + encodeURIComponent(document.getElementById('apPass').value);
  xhr('POST', '/api/ap', body, function(err, d){
    if(d && d.message) setBanner('idle', d.message);
  });
}

function changeAdmin(){
  var body = 't=' + encodeURIComponent(tok) +
             '&pass=' + encodeURIComponent(document.getElementById('newAdminPass').value);
  xhr('POST', '/api/admin/pass', body, function(err, d){
    if(d && d.message) setBanner('idle', d.message);
    document.getElementById('newAdminPass').value = '';
  });
}

function toggleWatch(mac){
  xhr('POST', '/api/watch/toggle', 't=' + encodeURIComponent(tok) + '&mac=' + encodeURIComponent(mac), function(){
    refresh();
  });
}

function refresh(){
  xhr('GET', '/api/status?t=' + encodeURIComponent(tok), null, function(err, d){
    if(err || !d) return;
    document.getElementById('kSta').textContent = d.sta_connected ? d.sta_ip : (d.state === 'connecting' ? 'Wait...' : 'Offline');
    document.getElementById('kNapt').textContent = d.napt ? 'ON' : 'OFF';
    document.getElementById('kPortal').textContent = d.secondary ? 'SECONDARY' : 'MAIN';
    document.getElementById('kRx').textContent = d.rx_total;
    document.getElementById('kCli').textContent = d.clients.length;
    document.getElementById('kHeap').textContent = (d.heap / 1024).toFixed(1) + ' KB';
    document.getElementById('portalNote').textContent = d.portal_device + ' — ' + d.portal_note;
    setBanner(d.state, d.message);

    var apEl = document.getElementById('apSsid');
    if(!apEl.value) apEl.value = d.ap_ssid;

    document.getElementById('staConnectBox').style.display = d.sta_connected ? 'none' : 'block';
    document.getElementById('staConnectedBox').style.display = d.sta_connected ? 'block' : 'none';
    document.getElementById('staInfo').textContent = 'Connected: ' + d.sta_ssid + ' (' + d.sta_ip + ')';

    var cHtml = '';
    if(!d.clients.length){
      cHtml = '<tr><td colspan="4">No clients connected</td></tr>';
    } else {
      for(var i=0;i<d.clients.length;i++){
        var c = d.clients[i];
        cHtml += '<tr><td>'+(i+1)+'</td><td>'+esc(c.mac)+'</td><td>'+(c.flagged?'Flagged':'Normal')+'</td>' +
                 '<td><button type="button" class="ghost" onclick="toggleWatch(\''+esc(c.mac)+'\')">Toggle Watch</button></td></tr>';
      }
    }
    document.getElementById('clientRows').innerHTML = cHtml;

    if(d.state === 'connecting'){
      clearTimeout(pollTimer);
      pollTimer = setTimeout(refresh, 1500);
    }
  });
}

function scanNet(){
  document.getElementById('netRows').innerHTML = '<tr><td colspan="7">Scanning 2.4 GHz channels...</td></tr>';
  xhr('GET', '/api/scan?t=' + encodeURIComponent(tok), null, function(err, d){
    if(err || !d){ document.getElementById('netRows').innerHTML = '<tr><td colspan="7">Scan failed</td></tr>'; return; }

    var chHtml = '';
    for(var ch=1; ch<=14; ch++){
      var cnt = (d.channels && d.channels[ch]) ? d.channels[ch] : 0;
      chHtml += '<div class="ch-box"><div>Ch '+ch+'</div><b>'+cnt+'</b></div>';
    }
    document.getElementById('chGrid').innerHTML = chHtml;

    d.networks.sort(function(a,b){ return b.rssi - a.rssi; });
    var nHtml = '';
    for(var i=0;i<d.networks.length;i++){
      var n = d.networks[i];
      var label = n.ssid ? n.ssid : '[Hidden]';
      var pct = Math.max(5, Math.min(100, Math.round((n.rssi + 95) * 2)));
      nHtml += '<tr>' +
        '<td>'+esc(label)+'</td>' +
        '<td>'+esc(n.bssid)+'</td>' +
        '<td>'+n.channel+'</td>' +
        '<td>'+esc(n.enc)+'</td>' +
        '<td>'+n.rssi+' dBm</td>' +
        '<td style="min-width:95px"><div class="bar-bg"><div class="bar-fill" style="width:'+pct+'%"></div></div></td>' +
        '<td><button type="button" class="ghost" onclick="pickConnect(\''+esc(n.ssid||'')+'\')">Connect</button></td>' +
      '</tr>';
    }
    document.getElementById('netRows').innerHTML = nHtml || '<tr><td colspan="7">No 2.4 GHz networks found</td></tr>';
  });
}

if(tok){ showApp(true); refresh(); scanNet(); } else { showApp(false); }
setInterval(function(){ if(tok) refresh(); }, 7000);
</script>
</body>
</html>
)=====";

// ============================================================================
// HTTP Route Handlers
// ============================================================================
void handleRoot() {
  sendNoCache();
  if (secondaryPortal) server.send_P(200, "text/html", SECONDARY_PORTAL_HTML);
  else server.send_P(200, "text/html", MAIN_PANEL_HTML);
}

void handlePortalAck() {
  sendNoCache();
  String dev = server.hasArg("device") ? server.arg("device") : "Unknown";
  String note = server.hasArg("note") ? server.arg("note") : "";
  dev.trim();
  note.trim();
  if (dev.length() > 0) lastPortalDevice = dev;
  if (note.length() > 0) lastPortalNote = note;
  server.sendHeader("Location", "/");
  server.send(302, "text/plain", "");
}

void handleLogin() {
  sendNoCache();
  String p = server.hasArg("pass") ? server.arg("pass") : "";
  p.trim();
  if (p == adminPass) {
    activeToken = String(ESP.getCycleCount()) + "_" + String(random(100000, 999999));
    server.send(200, "application/json", "{\"ok\":true,\"token\":\"" + activeToken + "\"}");
  } else {
    server.send(200, "application/json", "{\"ok\":false,\"message\":\"Wrong admin password\"}");
  }
}

void handleStatus() {
  sendNoCache();
  if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }

  bool staOk = (WiFi.status() == WL_CONNECTED);
  struct station_info* info = wifi_softap_get_station_info();
  String clientsJson = "[";
  bool first = true;
  while (info != nullptr) {
    String mac = macToText(info->bssid);
    if (!first) clientsJson += ",";
    clientsJson += "{\"mac\":\"" + mac + "\",\"flagged\":" + (isWatchFlagged(mac) ? "true" : "false") + "}";
    first = false;
    info = STAILQ_NEXT(info, next);
  }
  clientsJson += "]";
  wifi_softap_free_station_info();

  String json = "{";
  json += "\"sta_connected\":" + String(staOk ? "true" : "false") + ",";
  json += "\"sta_ssid\":\"" + escapeJson(staOk ? WiFi.SSID() : staTargetSSID) + "\",";
  json += "\"sta_ip\":\"" + (staOk ? WiFi.localIP().toString() : "0.0.0.0") + "\",";
  json += "\"ap_ssid\":\"" + escapeJson(apSSID) + "\",";
  json += "\"napt\":" + String(naptEnabled ? "true" : "false") + ",";
  json += "\"secondary\":" + String(secondaryPortal ? "true" : "false") + ",";
  json += "\"monitor\":" + String(monitorMode ? "true" : "false") + ",";
  json += "\"capture\":" + String(captureMode ? "true" : "false") + ",";
  json += "\"rx_total\":" + String(rxTotalPackets) + ",";
  json += "\"rx_mgmt\":" + String(rxMgmtPackets) + ",";
  json += "\"rx_ctrl\":" + String(rxCtrlPackets) + ",";
  json += "\"rx_data\":" + String(rxDataPackets) + ",";
  json += "\"heap\":" + String(ESP.getFreeHeap()) + ",";
  json += "\"state\":\"" + bannerState + "\",";
  json += "\"message\":\"" + escapeJson(bannerText) + "\",";
  json += "\"portal_device\":\"" + escapeJson(lastPortalDevice) + "\",";
  json += "\"portal_note\":\"" + escapeJson(lastPortalNote) + "\",";
  json += "\"clients\":" + clientsJson;
  json += "}";
  server.send(200, "application/json", json);
}

void handleScan() {
  sendNoCache();
  if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
  performScan24();

  String chJson = "{";
  bool firstCh = true;
  for (int ch = 1; ch <= 14; ch++) {
    if (!firstCh) chJson += ",";
    chJson += "\"" + String(ch) + "\":" + String(channelCounts[ch]);
    firstCh = false;
  }
  chJson += "}";

  String netJson = "[";
  for (size_t i = 0; i < lastScan.size(); i++) {
    if (i > 0) netJson += ",";
    const auto& e = lastScan[i];
    netJson += "{\"ssid\":\"" + escapeJson(e.ssid) + "\",";
    netJson += "\"bssid\":\"" + e.bssid + "\",";
    netJson += "\"channel\":" + String(e.channel) + ",";
    netJson += "\"rssi\":" + String(e.rssi) + ",";
    netJson += "\"enc\":\"" + encToText(e.enc) + "\"}";
  }
  netJson += "]";

  server.send(200, "application/json", "{\"channels\":" + chJson + ",\"networks\":" + netJson + "}");
}

void handleStaConnect() {
  sendNoCache();
  if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
  staTargetSSID = server.hasArg("ssid") ? server.arg("ssid") : "";
  staTargetPass = server.hasArg("pass") ? server.arg("pass") : "";
  staTargetSSID.trim();
  if (staTargetSSID.length() == 0) {
    server.send(400, "application/json", "{\"state\":\"failed\",\"message\":\"Target SSID is required\"}");
    return;
  }

  if (naptEnabled) {
    ip_napt_enable_no(SOFTAP_IF, 0);
    naptEnabled = false;
  }
  WiFi.disconnect();
  if (staTargetPass.length() > 0) WiFi.begin(staTargetSSID.c_str(), staTargetPass.c_str());
  else WiFi.begin(staTargetSSID.c_str());

  staPending = true;
  staTryStartMs = millis();
  bannerState = "connecting";
  bannerText = "Connecting to " + staTargetSSID + "...";
  server.send(200, "application/json", "{\"state\":\"connecting\",\"message\":\"" + escapeJson(bannerText) + "\"}");
}

void handleStaDisconnect() {
  sendNoCache();
  if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
  staPending = false;
  staTargetSSID = "";
  if (naptEnabled) {
    ip_napt_enable_no(SOFTAP_IF, 0);
    naptEnabled = false;
  }
  WiFi.disconnect(true);
  startSoftAP();
  syncPortalAndRelayState();
  bannerState = "idle";
  bannerText = "Extender disconnected. Ready to connect.";
  server.send(200, "application/json", "{\"state\":\"idle\",\"message\":\"" + escapeJson(bannerText) + "\"}");
}

void handleApUpdate() {
  sendNoCache();
  if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
  String s = server.hasArg("ssid") ? server.arg("ssid") : "";
  String p = server.hasArg("pass") ? server.arg("pass") : "";
  s.trim();
  if (s.length() < 1) {
    server.send(400, "application/json", "{\"message\":\"AP SSID cannot be empty\"}");
    return;
  }
  apSSID = s;
  apPass = (p.length() >= 8) ? p : "";
  saveApConfigToEEPROM(apSSID, apPass);
  startSoftAP();
  syncPortalAndRelayState();
  bannerState = "idle";
  bannerText = "AP settings saved: " + apSSID;
  server.send(200, "application/json", "{\"message\":\"" + escapeJson(bannerText) + "\"}");
}

void handleAdminPass() {
  sendNoCache();
  if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
  String p = server.hasArg("pass") ? server.arg("pass") : "";
  p.trim();
  if (p.length() < 4) {
    server.send(400, "application/json", "{\"message\":\"Admin password must be at least 4 characters\"}");
    return;
  }
  adminPass = p;
  saveAdminPassToEEPROM(adminPass);
  bannerState = "idle";
  bannerText = "Admin password updated and saved to EEPROM";
  server.send(200, "application/json", "{\"message\":\"" + escapeJson(bannerText) + "\"}");
}

void handleWatchToggle() {
  sendNoCache();
  if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
  String mac = server.hasArg("mac") ? server.arg("mac") : "";
  mac.trim();
  if (mac.length() > 0) toggleWatchMac(mac);
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleResetPortal() {
  sendNoCache();
  monitorMode = false;
  captureMode = false;
  isResting = false;
  wifi_promiscuous_enable(0);
  syncPortalAndRelayState();
  bannerState = "idle";
  bannerText = "All lab modes stopped. Main panel restored.";
  if (server.method() == HTTP_POST && !server.hasArg("t")) {
    server.sendHeader("Location", "/");
    server.send(302, "text/plain", "");
    return;
  }
  server.send(200, "application/json", "{\"state\":\"idle\",\"message\":\"" + escapeJson(bannerText) + "\"}");
}

// ============================================================================
// Setup & Main Loop
// ============================================================================
void setup() {
  pinMode(LED_R, OUTPUT);
  pinMode(LED_G, OUTPUT);
  pinMode(LED_B, OUTPUT);
  setLed(LED_R, false);
  setLed(LED_G, false);
  setLed(LED_B, false);

  Serial.begin(115200);
  delay(100);
  loadConfigFromEEPROM();
  startSoftAP();
  syncPortalAndRelayState();

  hopChannels = {1, 6, 11};
  performScan24();

  server.on("/", handleRoot);
  server.on("/portal/ack", HTTP_POST, handlePortalAck);
  server.on("/api/login", HTTP_POST, handleLogin);
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/scan", HTTP_GET, handleScan);
  server.on("/api/sta/connect", HTTP_POST, handleStaConnect);
  server.on("/api/sta/disconnect", HTTP_POST, handleStaDisconnect);
  server.on("/api/ap", HTTP_POST, handleApUpdate);
  server.on("/api/admin/pass", HTTP_POST, handleAdminPass);
  server.on("/api/watch/toggle", HTTP_POST, handleWatchToggle);
  server.on("/mode/monitor_on", HTTP_POST, [](){
    if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
    setMonitorState(true);
    server.send(200, "application/json", "{\"state\":\"idle\",\"message\":\"" + escapeJson(bannerText) + "\"}");
  });
  server.on("/mode/monitor_off", HTTP_POST, [](){
    if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
    setMonitorState(false);
    server.send(200, "application/json", "{\"state\":\"idle\",\"message\":\"" + escapeJson(bannerText) + "\"}");
  });
  server.on("/mode/capture_on", HTTP_POST, [](){
    if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
    setCaptureState(true);
    server.send(200, "application/json", "{\"state\":\"idle\",\"message\":\"" + escapeJson(bannerText) + "\"}");
  });
  server.on("/mode/capture_off", HTTP_POST, [](){
    if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
    setCaptureState(false);
    server.send(200, "application/json", "{\"state\":\"idle\",\"message\":\"" + escapeJson(bannerText) + "\"}");
  });
  server.on("/mode/reset_portal", HTTP_POST, handleResetPortal);
  server.on("/led/on", HTTP_POST, [](){
    if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
    ledEnabled = true;
    setLed(LED_R, true);
    server.send(200, "application/json", "{\"state\":\"idle\",\"message\":\"LED indicators enabled\"}");
  });
  server.on("/led/off", HTTP_POST, [](){
    if (!isAuthorized()) { server.send(401, "application/json", "{}"); return; }
    ledEnabled = false;
    digitalWrite(LED_R, HIGH);
    digitalWrite(LED_G, HIGH);
    digitalWrite(LED_B, HIGH);
    server.send(200, "application/json", "{\"state\":\"idle\",\"message\":\"LED indicators disabled\"}");
  });
  server.on("/generate_204", handleRoot);
  server.on("/hotspot-detect.html", handleRoot);
  server.on("/ncsi.txt", handleRoot);
  server.onNotFound(handleRoot);

  server.begin();
  setLed(LED_R, true);
  Serial.println("ExtenderLab D1 Mini initialized on 192.168.4.1");
}

void loop() {
  if (dnsRunning) dnsServer.processNextRequest();

  setLed(LED_G, true);
  server.handleClient();
  setLed(LED_G, false);

  wl_status_t st = WiFi.status();
  if (st == WL_CONNECTED) {
    if (staPending) {
      staPending = false;
      bannerState = "success";
      bannerText = "Connection Successful • Relaying via " + WiFi.SSID() + " (" + WiFi.localIP().toString() + ")";
      syncPortalAndRelayState();
    } else if (!naptEnabled) {
      syncPortalAndRelayState();
    }
  } else {
    if (naptEnabled) syncPortalAndRelayState();
    if (staPending && (millis() - staTryStartMs > 12000)) {
      staPending = false;
      bannerState = "failed";
      if (st == WL_WRONG_PASSWORD) bannerText = "Wrong Password! Check Wi-Fi password and try again.";
      else if (st == WL_NO_SSID_AVAIL) bannerText = "SSID not found! Router out of range.";
      else bannerText = "Connection Failed! Check SSID, password, or signal.";
      syncPortalAndRelayState();
    }
  }

  if (monitorMode && !hopChannels.empty()) {
    uint32_t now = millis();
    if (isResting) {
      if (now - lastHopMs >= 5000) {
        isResting = false;
        lastHopMs = now;
      }
    } else {
      int ch = hopChannels[hopIndex % hopChannels.size()];
      setLed(LED_B, true);
      wifi_set_channel((uint8)ch);
      if (hopDelayMs > 0) delay(hopDelayMs);
      setLed(LED_B, false);
      hopIndex = (hopIndex + 1) % hopChannels.size();
      if (now - lastHopMs >= 10000) {
        isResting = true;
        lastHopMs = now;
      }
    }
  }

  if (millis() - lastHeartbeatMs >= 30000) {
    lastHeartbeatMs = millis();
    Serial.printf("[HB] heap=%u sta=%d napt=%d sec=%d rx=%u\n",
                  ESP.getFreeHeap(), (int)WiFi.status(), (int)naptEnabled,
                  (int)secondaryPortal, rxTotalPackets);
  }
}
