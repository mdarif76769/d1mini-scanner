#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
extern "C" {
  #include "user_interface.h"
}

const char* AP_SSID = "D1Mini_Analyzer";
const char* AP_PASS = "12345678";

ESP8266WebServer server(80);
String lastStatus = "Ready (Defensive Scan & AP)";

const char PAGE_HTML[] PROGMEM = R"=====(
<!DOCTYPE html>
<html lang="bn">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>WeMos D1 Analyzer</title>
<style>
  body{margin:0;padding:16px;background:#0b101b;color:#e6eef8;font-family:system-ui,sans-serif}
  .wrap{max-width:860px;margin:0 auto}
  .card{background:#131c2e;border:1px solid #283852;border-radius:12px;padding:14px;margin-bottom:12px}
  h1,h3{margin:0 0 8px;color:#38bdf8}
  button{background:#38bdf8;color:#07111f;border:0;border-radius:8px;padding:8px 12px;font-weight:700;cursor:pointer}
  table{width:100%;border-collapse:collapse}
  th,td{padding:8px;border-bottom:1px solid #233149;text-align:left;font-size:.86rem}
</style>
</head>
<body>
<div class="wrap">
  <div class="card">
    <h1>WeMos D1 Wi-Fi Analyzer</h1>
    <div id="st">Loading...</div>
    <div style="margin-top:10px;display:flex;gap:8px">
      <button type="button" onclick="scanNet()">Scan Networks</button>
      <button type="button" onclick="refreshSt()">Refresh</button>
    </div>
  </div>
  <div class="card">
    <h3>Connected AP Clients</h3>
    <table><thead><tr><th>#</th><th>MAC</th></tr></thead><tbody id="clients"></tbody></table>
  </div>
  <div class="card">
    <h3>Nearby APs</h3>
    <table><thead><tr><th>SSID</th><th>Ch</th><th>RSSI</th></tr></thead><tbody id="aps"></tbody></table>
  </div>
</div>
<script>
function esc(s){return String(s).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));}
function refreshSt(){
  var x=new XMLHttpRequest(); x.open('GET','/api/status',true);
  x.onload=function(){
    if(x.status!==200)return;
    var d=JSON.parse(x.responseText);
    document.getElementById('st').textContent=d.status+' | Heap: '+(d.heap/1024).toFixed(1)+' KB';
    document.getElementById('clients').innerHTML=d.clients.length?d.clients.map((m,i)=>'<tr><td>'+(i+1)+'</td><td>'+esc(m)+'</td></tr>').join(''):'<tr><td colspan="2">None</td></tr>';
  }; x.send();
}
function scanNet(){
  var x=new XMLHttpRequest(); x.open('GET','/api/scan',true);
  x.onload=function(){
    if(x.status!==200)return;
    var d=JSON.parse(x.responseText);
    d.aps.sort((a,b)=>b.rssi-a.rssi);
    document.getElementById('aps').innerHTML=d.aps.map(a=>'<tr><td>'+esc(a.ssid||'[Hidden]')+'</td><td>'+a.ch+'</td><td>'+a.rssi+' dBm</td></tr>').join('');
  }; x.send();
}
refreshSt(); scanNet();
</script>
</body>
</html>
)=====";

String escJson(const String& s) {
  String out = s;
  out.replace("\\", "\\\\");
  out.replace("\"", "\\\"");
  return out;
}

String macFmt(const uint8_t* m) {
  char b[18];
  snprintf(b, sizeof(b), "%02X:%02X:%02X:%02X:%02X:%02X", m[0],m[1],m[2],m[3],m[4],m[5]);
  return String(b);
}

void handleRoot() {
  server.send_P(200, "text/html", PAGE_HTML);
}

void handleStatus() {
  struct station_info* info = wifi_softap_get_station_info();
  String list = "[";
  bool first = true;
  while (info != nullptr) {
    if (!first) list += ",";
    list += "\"" + macFmt(info->bssid) + "\"";
    first = false;
    info = STAILQ_NEXT(info, next);
  }
  list += "]";
  wifi_softap_free_station_info();

  String json = "{\"status\":\"" + escJson(lastStatus) + "\",\"heap\":" + String(ESP.getFreeHeap()) + ",\"clients\":" + list + "}";
  server.send(200, "application/json", json);
}

void handleScan() {
  int n = WiFi.scanNetworks(false, true);
  String json = "{\"aps\":[";
  for (int i = 0; i < n; i++) {
    if (i > 0) json += ",";
    json += "{\"ssid\":\"" + escJson(WiFi.SSID(i)) + "\",\"ch\":" + String(WiFi.channel(i)) + ",\"rssi\":" + String(WiFi.RSSI(i)) + "}";
  }
  json += "]}";
  WiFi.scanDelete();
  server.send(200, "application/json", json);
}

void setup() {
  Serial.begin(115200);
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID, AP_PASS);
  server.on("/", handleRoot);
  server.on("/api/status", handleStatus);
  server.on("/api/scan", handleScan);
  server.onNotFound(handleRoot);
  server.begin();
}

void loop() {
  server.handleClient();
}
