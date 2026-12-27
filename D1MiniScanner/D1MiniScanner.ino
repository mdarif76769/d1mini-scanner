#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>

const char* AP_SSID = "LabMonitor_D1Mini";
const byte DNS_PORT = 53;

IPAddress apIP(192, 168, 4, 1);
IPAddress netMsk(255, 255, 255, 0);

DNSServer dnsServer;
ESP8266WebServer server(80);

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

String buildPage() {
  String html = R"rawliteral(
<!DOCTYPE html>
<html lang="bn">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>D1 Mini Wi-Fi Lab Panel</title>
<style>
  :root {
    --bg: #0b101b;
    --card: #121a2b;
    --text: #e6edf7;
    --muted: #8ea0bd;
    --accent: #00e5ff;
    --border: rgba(255,255,255,0.08);
  }
  * { box-sizing: border-box; font-family: system-ui, -apple-system, sans-serif; }
  body { margin: 0; background: var(--bg); color: var(--text); padding: 16px; }
  .wrap { max-width: 820px; margin: 0 auto; }
  .top { display: flex; justify-content: space-between; align-items: center; gap: 12px; flex-wrap: wrap; }
  h1 { margin: 0; font-size: 1.25rem; color: var(--accent); }
  .meta { color: var(--muted); font-size: 0.85rem; margin-top: 4px; }
  button {
    background: var(--accent); color: #051018; border: 0; padding: 10px 14px;
    border-radius: 8px; font-weight: 700; cursor: pointer;
  }
  .grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(160px, 1fr)); gap: 10px; margin: 16px 0; }
  .stat { background: var(--card); border: 1px solid var(--border); border-radius: 10px; padding: 12px; }
  .stat .k { color: var(--muted); font-size: 0.78rem; }
  .stat .v { font-size: 1.2rem; font-weight: 700; margin-top: 4px; }
  table { width: 100%; border-collapse: collapse; background: var(--card); border-radius: 10px; overflow: hidden; }
  th, td { padding: 10px 12px; border-bottom: 1px solid var(--border); text-align: left; font-size: 0.9rem; }
  th { color: var(--muted); font-size: 0.78rem; text-transform: uppercase; }
  .bar-wrap { width: 90px; height: 8px; background: rgba(255,255,255,0.1); border-radius: 999px; overflow: hidden; }
  .bar { height: 100%; background: var(--accent); }
</style>
</head>
<body>
<div class="wrap">
  <div class="top">
    <div>
      <h1>ESP8266 Wi-Fi Signal Panel</h1>
      <div class="meta">AP IP: 192.168.4.1 | Passive RSSI Diagnostics</div>
    </div>
    <button onclick="loadScan()">Scan Now</button>
  </div>

  <div class="grid">
    <div class="stat"><div class="k">Networks Found</div><div class="v" id="cnt">-</div></div>
    <div class="stat"><div class="k">Strongest Signal</div><div class="v" id="best">-</div></div>
    <div class="stat"><div class="k">Free Heap</div><div class="v" id="heap">-</div></div>
  </div>

  <table>
    <thead>
      <tr><th>SSID</th><th>Ch</th><th>Security</th><th>RSSI (dBm)</th><th>Quality</th></tr>
    </thead>
    <tbody id="rows"><tr><td colspan="5">Loading scan...</td></tr></tbody>
  </table>
</div>

<script>
async function loadScan() {
  const rows = document.getElementById('rows');
  rows.innerHTML = '<tr><td colspan="5">Scanning channels...</td></tr>';
  try {
    const res = await fetch('/api/scan');
    const data = await res.json();
    document.getElementById('cnt').textContent = data.networks.length;
    document.getElementById('heap').textContent = (data.heap / 1024).toFixed(1) + ' KB';

    let best = null;
    rows.innerHTML = '';
    data.networks.sort((a, b) => b.rssi - a.rssi);

    for (const n of data.networks) {
      if (best === null || n.rssi > best) best = n.rssi;
      const pct = Math.max(5, Math.min(100, (n.rssi + 100) * 2));
      const tr = document.createElement('tr');
      tr.innerHTML = `
        <td>${escapeHtml(n.ssid || '[Hidden]')}</td>
        <td>${n.channel}</td>
        <td>${n.enc}</td>
        <td>${n.rssi} dBm</td>
        <td><div class="bar-wrap"><div class="bar" style="width:${pct}%"></div></div></td>
      `;
      rows.appendChild(tr);
    }
    document.getElementById('best').textContent = best !== null ? best + ' dBm' : 'N/A';
  } catch (e) {
    rows.innerHTML = '<tr><td colspan="5">Scan failed</td></tr>';
  }
}

function escapeHtml(s) {
  return s.replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
}

loadScan();
</script>
</body>
</html>
)rawliteral";
  return html;
}

void handleRoot() {
  server.send(200, "text/html", buildPage());
}

void handleApiScan() {
  int n = WiFi.scanNetworks(false, true);
  String json = "{\"heap\":" + String(ESP.getFreeHeap()) + ",\"networks\":[";
  for (int i = 0; i < n; ++i) {
    if (i > 0) json += ",";
    String ssid = WiFi.SSID(i);
    ssid.replace("\\", "\\\\");
    ssid.replace("\"", "\\\"");
    json += "{\"ssid\":\"" + ssid + "\"";
    json += ",\"channel\":" + String(WiFi.channel(i));
    json += ",\"rssi\":" + String(WiFi.RSSI(i));
    json += ",\"enc\":\"" + encTypeToText(WiFi.encryptionType(i)) + "\"}";
  }
  json += "]}";
  WiFi.scanDelete();
  server.send(200, "application/json", json);
}

void setup() {
  Serial.begin(115200);
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAPConfig(apIP, apIP, netMsk);
  WiFi.softAP(AP_SSID);

  dnsServer.start(DNS_PORT, "*", apIP);

  server.on("/", handleRoot);
  server.on("/api/scan", handleApiScan);

  // Android / iOS / Windows captive portal detection endpoints
  server.on("/generate_204", handleRoot);
  server.on("/hotspot-detect.html", handleRoot);
  server.on("/ncsi.txt", handleRoot);
  server.onNotFound(handleRoot);

  server.begin();
  Serial.println("AP Started: " + String(AP_SSID));
  Serial.println("IP: " + apIP.toString());
}

void loop() {
  dnsServer.processNextRequest();
  server.handleClient();
}
