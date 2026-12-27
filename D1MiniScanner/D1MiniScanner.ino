
/*
  =====================================================
       CYBERRELAY D1 MINI - NAT WIFI REPEATER
  =====================================================
  Hardware : ESP8266 D1 Mini
  Mode     : AP + STA + NAPT
  Web UI   : Admin Dashboard
  DHCP     : Built-in SoftAP DHCP
  DNS      : Upstream DNS forwarding through NAT
  Storage  : EEPROM
  =====================================================
*/

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <EEPROM.h>
#include <lwip/napt.h>

extern "C" {
  #include "user_interface.h"
}

#if !LWIP_FEATURES || LWIP_IPV6
#error "NAPT requires LWIP_FEATURES enabled and IPv6 disabled."
#endif

// ---------------- CONFIGURATION ----------------

#define NAPT 1000
#define NAPT_PORT 10

#define EEPROM_SIZE 256
#define MAGIC_BYTE 0xA5

#define SESSION_TIMEOUT 1800000UL
#define CONNECT_TIMEOUT 20000UL

const char* DEFAULT_AP_SSID = "CyberRelay_D1Mini";
const char* DEFAULT_AP_PASS = "12345678";
const char* DEFAULT_ADMIN_PASS = "admin123";

IPAddress apIP(192, 168, 77, 1);
IPAddress gateway(192, 168, 77, 1);
IPAddress subnet(255, 255, 255, 0);

ESP8266WebServer server(80);

// ---------------- GLOBAL VARIABLES ----------------

String currentApSSID;
String currentApPass;
String adminPass;

String targetStaSSID;
String statusMsg = "Ready in AP + STA Relay Mode";
String connState = "idle";
String activeToken = "";

bool staConnectPending = false;
bool naptInitDone = false;
bool naptEnabled = false;
bool apStarted = false;

unsigned long lastConnectTry = 0;
unsigned long lastSessionActivity = 0;

// =====================================================
// EEPROM STORAGE
// =====================================================

void loadSettings() {

  EEPROM.begin(EEPROM_SIZE);

  if (EEPROM.read(0) != MAGIC_BYTE) {

    currentApSSID = DEFAULT_AP_SSID;
    currentApPass = DEFAULT_AP_PASS;
    adminPass = DEFAULT_ADMIN_PASS;

    return;
  }

  uint8_t adminLen = EEPROM.read(2);

  if (adminLen >= 4 && adminLen <= 32) {

    String p = "";

    for (int i = 0; i < adminLen; i++) {
      p += char(EEPROM.read(3 + i));
    }

    adminPass = p;

  } else {
    adminPass = DEFAULT_ADMIN_PASS;
  }

  uint8_t ssidLen = EEPROM.read(35);

  if (ssidLen >= 1 && ssidLen <= 32) {

    currentApSSID = "";

    for (int i = 0; i < ssidLen; i++) {
      currentApSSID += char(EEPROM.read(36 + i));
    }

  } else {
    currentApSSID = DEFAULT_AP_SSID;
  }

  uint8_t passLen = EEPROM.read(68);

  if (passLen <= 63) {

    currentApPass = "";

    for (int i = 0; i < passLen; i++) {
      currentApPass += char(EEPROM.read(69 + i));
    }

  } else {
    currentApPass = DEFAULT_AP_PASS;
  }
}

void saveSettings() {

  EEPROM.write(0, MAGIC_BYTE);

  // Admin password
  uint8_t aLen = min((int)adminPass.length(), 32);

  EEPROM.write(2, aLen);

  for (int i = 0; i < aLen; i++) {
    EEPROM.write(3 + i, adminPass[i]);
  }

  // AP SSID
  uint8_t sLen = min((int)currentApSSID.length(), 32);

  EEPROM.write(35, sLen);

  for (int i = 0; i < sLen; i++) {
    EEPROM.write(36 + i, currentApSSID[i]);
  }

  // AP password
  uint8_t pLen = min((int)currentApPass.length(), 63);

  EEPROM.write(68, pLen);

  for (int i = 0; i < pLen; i++) {
    EEPROM.write(69 + i, currentApPass[i]);
  }

  EEPROM.commit();
}

// =====================================================
// JSON HELPERS
// =====================================================

String escapeJson(const String& input) {

  String out;

  for (unsigned int i = 0; i < input.length(); i++) {

    char c = input[i];

    switch (c) {

      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;

      default:
        if ((uint8_t)c >= 32) out += c;
        break;
    }
  }

  return out;
}

String macToString(const uint8_t* mac) {

  char buf[18];

  snprintf(
    buf,
    sizeof(buf),
    "%02X:%02X:%02X:%02X:%02X:%02X",
    mac[0], mac[1], mac[2],
    mac[3], mac[4], mac[5]
  );

  return String(buf);
}

String encTypeToText(uint8_t enc) {

  switch (enc) {

    case ENC_TYPE_NONE: return "OPEN";
    case ENC_TYPE_WEP: return "WEP";
    case ENC_TYPE_TKIP: return "WPA/TKIP";
    case ENC_TYPE_CCMP: return "WPA2";
    case ENC_TYPE_AUTO: return "AUTO";

    default: return "UNKNOWN";
  }
}

// =====================================================
// AUTHENTICATION
// =====================================================

bool checkToken() {

  String t = server.arg("t");

  if (
    activeToken.length() == 0 ||
    t.length() == 0 ||
    t != activeToken
  ) {
    return false;
  }

  if (millis() - lastSessionActivity > SESSION_TIMEOUT) {

    activeToken = "";
    return false;
  }

  lastSessionActivity = millis();

  return true;
}

void sendUnauthorized() {

  server.send(
    401,
    "application/json",
    "{\"ok\":false,\"message\":\"Unauthorized or session expired\"}"
  );
}

// =====================================================
// ACCESS POINT
// =====================================================

bool startAccessPoint() {

  WiFi.softAPConfig(apIP, gateway, subnet);

  bool result;

  if (currentApPass.length() >= 8) {

    result = WiFi.softAP(
      currentApSSID.c_str(),
      currentApPass.c_str(),
      1,
      false,
      4
    );

  } else {

    result = WiFi.softAP(
      currentApSSID.c_str(),
      nullptr,
      1,
      false,
      4
    );
  }

  apStarted = result;

  return result;
}

// =====================================================
// DHCP DNS CONFIGURATION
// =====================================================

void updateClientDNS() {

  IPAddress dns = WiFi.dnsIP(0);

  if (dns == IPAddress(0, 0, 0, 0)) {
    dns = WiFi.dnsIP(1);
  }

  if (dns == IPAddress(0, 0, 0, 0)) {
    dns = IPAddress(1, 1, 1, 1);
  }

  WiFi.softAPDhcpServer().setDns(dns);

  Serial.print("Client DNS: ");
  Serial.println(dns);
}

// =====================================================
// NAPT ENGINE
// =====================================================

bool enableNatRelay() {

  if (WiFi.status() != WL_CONNECTED) {
    return false;
  }

  if (naptEnabled) {
    return true;
  }

  updateClientDNS();

  if (!naptInitDone) {

    err_t result = ip_napt_init(NAPT, NAPT_PORT);

    Serial.printf("NAPT INIT: %d\n", (int)result);

    if (result != ERR_OK) {

      statusMsg = "NAPT initialization failed";
      connState = "failed";

      return false;
    }

    naptInitDone = true;
  }

  err_t result = ip_napt_enable_no(SOFTAP_IF, 1);

  Serial.printf("NAPT ENABLE: %d\n", (int)result);

  if (result != ERR_OK) {

    statusMsg = "NAPT enable failed";
    connState = "failed";

    return false;
  }

  naptEnabled = true;

  connState = "success";

  statusMsg =
    "Internet Relay Active via " + WiFi.SSID();

  Serial.println(statusMsg);

  return true;
}

void disableNatRelay() {

  if (naptEnabled) {

    ip_napt_enable_no(SOFTAP_IF, 0);

    naptEnabled = false;
  }
}

// =====================================================
// HTML DASHBOARD
// =====================================================

const char PAGE_HTML[] PROGMEM = R"=====(
<!DOCTYPE html>
<html lang="en">
<head>

<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">

<title>CyberRelay D1 Mini</title>

<style>

:root{
--bg:#050911;
--card:rgba(13,22,38,.94);
--card2:#14223a;
--text:#eaf6ff;
--muted:#88a6c4;
--cyan:#00f0ff;
--border:rgba(0,240,255,.26);
--ok:#22c55e;
--err:#ef4444;
--warn:#f59e0b
}

*{
box-sizing:border-box;
font-family:system-ui,sans-serif
}

body{
margin:0;
min-height:100vh;
padding:12px;
color:var(--text);
background:
radial-gradient(circle at 12% 8%,rgba(0,240,255,.16),transparent 42%),
radial-gradient(circle at 88% 0%,rgba(56,189,248,.12),transparent 38%),
var(--bg)
}

.wrap{
max-width:940px;
margin:auto
}

.card{
background:var(--card);
border:1px solid var(--border);
border-radius:16px;
padding:15px;
margin-bottom:12px;
box-shadow:0 12px 30px rgba(0,0,0,.35)
}

h1,h3{
margin:0 0 8px;
color:var(--cyan)
}

.muted{
color:var(--muted);
font-size:.82rem
}

.grid{
display:grid;
grid-template-columns:repeat(auto-fit,minmax(260px,1fr));
gap:12px
}

.kpis{
display:grid;
grid-template-columns:repeat(auto-fit,minmax(140px,1fr));
gap:10px;
margin-top:12px
}

.kpi{
background:var(--card2);
border:1px solid var(--border);
border-radius:12px;
padding:11px
}

.kpi-v{
font-size:1.05rem;
font-weight:700;
color:var(--cyan);
margin-top:4px;
overflow-wrap:anywhere
}

label{
display:block;
font-size:.78rem;
color:var(--muted);
margin:9px 0 4px
}

input{
width:100%;
padding:10px;
border-radius:10px;
border:1px solid var(--border);
background:var(--card2);
color:var(--text);
outline:none
}

input:focus{
border-color:var(--cyan)
}

button{
background:linear-gradient(135deg,#00f0ff,#0284c7);
color:#041018;
border:0;
border-radius:10px;
padding:10px 13px;
font-weight:700;
cursor:pointer
}

button:disabled{
opacity:.5
}

button.ghost{
background:var(--card2);
color:var(--cyan);
border:1px solid var(--border)
}

button.danger{
background:#7f1d1d;
color:#fee2e2;
border:1px solid #ef4444
}

.box{
margin-top:10px;
padding:11px;
border-radius:10px;
background:rgba(0,240,255,.08);
border:1px solid var(--border);
font-size:.85rem;
overflow-wrap:anywhere
}

.box.ok{
background:rgba(34,197,94,.16);
border-color:var(--ok);
color:#bbf7d0
}

.box.err{
background:rgba(239,68,68,.18);
border-color:var(--err);
color:#fecaca
}

.box.warn{
background:rgba(245,158,11,.16);
border-color:var(--warn);
color:#fde68a
}

table{
width:100%;
border-collapse:collapse;
min-width:460px
}

th,td{
padding:9px;
border-bottom:1px solid rgba(255,255,255,.08);
text-align:left;
font-size:.83rem
}

th{color:var(--cyan)}

.tw{overflow-x:auto}

.bar-bg{
height:8px;
background:rgba(255,255,255,.08);
border-radius:20px;
overflow:hidden
}

.bar-fill{
height:100%;
background:linear-gradient(90deg,#0284c7,#00f0ff)
}

#lockCard{
max-width:430px;
margin:12vh auto 0;
padding:25px
}

.login-title{
text-align:center;
margin-bottom:20px
}

.login-btn{
width:100%;
margin-top:12px
}

.small{
font-size:12px;
color:var(--muted);
text-align:center;
margin-top:12px
}

@media(max-width:480px){
body{padding:8px}
.card{padding:12px}
}

</style>
</head>

<body>

<div class="wrap">

<!-- LOGIN -->

<div id="lockCard" class="card">

<div class="login-title">
<h1>CyberRelay</h1>
<div class="muted">D1 Mini Secure Administration</div>
</div>

<label>Admin Password</label>

<input
id="loginPass"
type="password"
placeholder="Enter admin password"
autocomplete="current-password"
>

<button
id="loginBtn"
class="login-btn"
onclick="login()"
>
Unlock Dashboard
</button>

<div class="box" id="lockMsg">Panel Locked</div>

<div class="small">
CyberRelay Network Management
</div>

</div>

<!-- DASHBOARD -->

<div id="app" style="display:none">

<div class="card">

<div style="display:flex;justify-content:space-between;align-items:center;gap:8px;flex-wrap:wrap">

<div>
<h1>CyberRelay D1 Mini</h1>
<div class="muted">AP + STA NAT Router • 192.168.77.1</div>
</div>

<div style="display:flex;gap:8px;flex-wrap:wrap">

<button onclick="scanNet()">Scan Wi-Fi</button>

<button class="ghost" onclick="refresh()">Refresh</button>

<button class="ghost" onclick="lockPanel()">Lock</button>

</div>

</div>

<div class="kpis">

<div class="kpi">
<div class="muted">UPSTREAM</div>
<div class="kpi-v" id="kSta">-</div>
</div>

<div class="kpi">
<div class="muted">NAPT</div>
<div class="kpi-v" id="kNapt">-</div>
</div>

<div class="kpi">
<div class="muted">CLIENTS</div>
<div class="kpi-v" id="kCli">0</div>
</div>

<div class="kpi">
<div class="muted">FREE HEAP</div>
<div class="kpi-v" id="kHeap">-</div>
</div>

</div>

<div class="box" id="status">Loading...</div>

</div>

<div class="grid">

<!-- UPSTREAM -->

<div class="card">

<h3>Upstream Relay (STA)</h3>

<div id="staConnectBox">

<label>Target SSID</label>
<input id="staSsid" placeholder="Router SSID">

<label>Password</label>
<input id="staPass" type="password" placeholder="Wi-Fi Password">

<div style="margin-top:10px">
<button onclick="connectSta()">Connect & Relay</button>
</div>

</div>

<div id="staConnectedBox" style="display:none">

<div class="box ok" id="staInfo">Connected</div>

<div style="margin-top:10px">
<button class="danger" onclick="disconnectSta()">Disconnect Relay</button>
</div>

</div>

</div>

<!-- AP SETTINGS -->

<div class="card">

<h3>Customize AP & Admin Password</h3>

<label>AP SSID</label>
<input id="apSsid">

<label>AP Password (8+ characters or blank)</label>
<input id="apPass" type="password">

<div style="margin-top:8px">
<button class="ghost" onclick="saveAp()">Save AP</button>
</div>

<label>New Admin Password (8+ characters)</label>
<input id="newAdminPass" type="password">

<div style="margin-top:8px">
<button class="ghost" onclick="changeAdmin()">Change Admin Pass</button>
</div>

</div>

</div>

<!-- CLIENTS -->

<div class="card">

<h3>Connected Clients (AP)</h3>

<div class="tw">

<table>

<thead>
<tr>
<th>#</th>
<th>MAC</th>
<th>Watch</th>
</tr>
</thead>

<tbody id="cRows"></tbody>

</table>

</div>

</div>

<!-- SCANNER -->

<div class="card">

<h3>Network Analyzer</h3>

<div class="tw">

<table>

<thead>
<tr>
<th>SSID</th>
<th>Ch</th>
<th>Sec</th>
<th>RSSI</th>
<th>Signal</th>
<th>Use</th>
</tr>
</thead>

<tbody id="nRows"></tbody>

</table>

</div>

</div>

</div>

</div>

<script>

var token='';
var watch={};
var scanData=[];
var pollTimer=null;
var refreshTimer=null;

function esc(s){

return String(s).replace(/[&<>"']/g,function(c){

return {
'&':'&amp;',
'<':'&lt;',
'>':'&gt;',
'"':'&quot;',
"'":'&#39;'
}[c];

});

}

function showApp(ok){

document.getElementById('lockCard').style.display=
ok?'none':'block';

document.getElementById('app').style.display=
ok?'block':'none';

}

function banner(state,msg){

var el=document.getElementById('status');

el.className='box '+(
state==='success'?'ok':
state==='failed'?'err':
state==='connecting'?'warn':''
);

el.textContent=msg;

}

// ----------------------------------------
// HTTP REQUEST
// ----------------------------------------

function request(method,url,body,callback){

var x=new XMLHttpRequest();

x.open(method,url,true);

x.timeout=12000;

if(method==='POST'){

x.setRequestHeader(
'Content-Type',
'application/x-www-form-urlencoded'
);

}

x.onreadystatechange=function(){

if(x.readyState!==4)return;

if(x.status===401){

token='';

clearTimeout(pollTimer);

showApp(false);

document.getElementById('lockMsg').textContent=
'Session expired. Login again.';

callback('Unauthorized');

return;

}

if(x.status>=200 && x.status<300){

try{
callback(null,JSON.parse(x.responseText));
}catch(e){
callback('Invalid server response');
}

}else{

callback('HTTP Error '+x.status);

}

};

x.onerror=function(){
callback('Connection error');
};

x.ontimeout=function(){
callback('Request timeout');
};

x.send(body||null);

}

function post(url,data,callback){

var body=[];

data.t=token;

for(var key in data){

body.push(
encodeURIComponent(key)+'='+
encodeURIComponent(data[key])
);

}

request(
'POST',
url,
body.join('&'),
callback
);

}

// ----------------------------------------
// LOGIN
// ----------------------------------------

function login(){

var btn=document.getElementById('loginBtn');

var msg=document.getElementById('lockMsg');

var pass=document.getElementById('loginPass').value;

if(!pass){

msg.className='box err';
msg.textContent='Enter admin password.';

return;

}

btn.disabled=true;
btn.textContent='Authenticating...';

msg.className='box warn';
msg.textContent='Checking credentials...';

request(
'POST',
'/api/login',
'pass='+encodeURIComponent(pass),
function(err,d){

btn.disabled=false;
btn.textContent='Unlock Dashboard';

if(err){

msg.className='box err';
msg.textContent=err;

return;

}

if(d && d.ok && d.token){

token=d.token;

showApp(true);

refresh();

setTimeout(scanNet,500);

return;

}

msg.className='box err';

msg.textContent=d.message||'Wrong password';

});

}

document.getElementById('loginPass').addEventListener(
'keydown',function(e){
if(e.key==='Enter')login();
}
);

function lockPanel(){

token='';

clearTimeout(pollTimer);

showApp(false);

document.getElementById('loginPass').value='';

document.getElementById('lockMsg').textContent='Panel Locked';

}

// ----------------------------------------
// REFRESH
// ----------------------------------------

function refresh(){

if(!token)return;

request(
'GET',
'/api/status?t='+encodeURIComponent(token),
null,
function(err,d){

if(err || !d)return;

document.getElementById('kSta').textContent=
d.sta_connected?d.sta_ip:
d.conn_state==='connecting'?'Connecting...':'Offline';

document.getElementById('kNapt').textContent=
d.napt_enabled?'ON':'OFF';

document.getElementById('kCli').textContent=
d.clients.length;

document.getElementById('kHeap').textContent=
(d.heap/1024).toFixed(1)+' KB';

banner(d.conn_state,d.message);

var ap=document.getElementById('apSsid');

if(document.activeElement!==ap){
ap.value=d.ap_ssid;
}

document.getElementById('staConnectBox').style.display=
d.sta_connected?'none':'block';

document.getElementById('staConnectedBox').style.display=
d.sta_connected?'block':'none';

document.getElementById('staInfo').textContent=
d.sta_ssid+' • '+d.sta_ip;

var html='';

if(!d.clients.length){

html='<tr><td colspan="3">No clients connected</td></tr>';

}

for(var i=0;i<d.clients.length;i++){

var mac=d.clients[i];

html+='<tr>'+
'<td>'+(i+1)+'</td>'+
'<td>'+esc(mac)+'</td>'+
'<td><button class="ghost" data-mac="'+
esc(mac)+'">'+
(watch[mac]?'Flagged':'Normal')+
'</button></td>'+
'</tr>';

}

document.getElementById('cRows').innerHTML=html;

});

}

// Client watch buttons

document.getElementById('cRows').addEventListener(
'click',function(e){

var mac=e.target.getAttribute('data-mac');

if(!mac)return;

watch[mac]=!watch[mac];

refresh();

}
);

// ----------------------------------------
// WIFI SCANNER
// ----------------------------------------

function pickSSID(index){

if(!scanData[index])return;

document.getElementById('staSsid').value=
scanData[index].ssid;

}

function scanNet(){

if(!token)return;

var rows=document.getElementById('nRows');

rows.innerHTML='<tr><td colspan="6">Scanning networks...</td></tr>';

request(
'GET',
'/api/scan?t='+encodeURIComponent(token),
null,
function(err,d){

if(err || !d){

rows.innerHTML='<tr><td colspan="6">Scan failed</td></tr>';

return;

}

scanData=d.networks||[];

scanData.sort(function(a,b){
return b.rssi-a.rssi;
});

var html='';

for(var i=0;i<scanData.length;i++){

var n=scanData[i];

var strength=Math.max(
5,
Math.min(100,Math.round((n.rssi+95)*2))
);

html+='<tr>'+
'<td>'+esc(n.ssid||'[Hidden]')+'</td>'+
'<td>'+n.channel+'</td>'+
'<td>'+esc(n.enc)+'</td>'+
'<td>'+n.rssi+' dBm</td>'+
'<td style="min-width:85px">'+
'<div class="bar-bg"><div class="bar-fill" style="width:'+
strength+'%"></div></div></td>'+
'<td><button class="ghost" data-index="'+i+'">Use</button></td>'+
'</tr>';

}

rows.innerHTML=html||'<tr><td colspan="6">No networks found</td></tr>';

});

}

document.getElementById('nRows').addEventListener(
'click',function(e){

var index=e.target.getAttribute('data-index');

if(index!==null)pickSSID(Number(index));

}
);

// ----------------------------------------
// CONNECT STA
// ----------------------------------------

function connectSta(){

var ssid=document.getElementById('staSsid').value;

var pass=document.getElementById('staPass').value;

if(!ssid){

banner('failed','SSID is required');

return;

}

banner('connecting','Connecting to upstream router...');

post(
'/api/sta',
{
ssid:ssid,
pass:pass
},
function(err,d){

if(err){

banner('failed',err);

return;

}

banner(d.conn_state,d.message);

clearTimeout(pollTimer);

pollTimer=setTimeout(refresh,1500);

});

}

// ----------------------------------------
// DISCONNECT STA
// ----------------------------------------

function disconnectSta(){

if(!confirm('Disconnect from upstream Wi-Fi?'))return;

post(
'/api/sta/disconnect',
{},
function(err,d){

if(err){

banner('failed',err);

return;

}

banner('idle',d.message);

setTimeout(refresh,500);

});

}

// ----------------------------------------
// SAVE AP
// ----------------------------------------

function saveAp(){

var ssid=document.getElementById('apSsid').value;

var pass=document.getElementById('apPass').value;

if(!ssid){

banner('failed','SSID required');

return;

}

if(pass.length>0 && pass.length<8){

banner('failed','AP password must be at least 8 characters');

return;

}

if(!confirm('Apply new AP settings? Your devices may disconnect.'))return;

post(
'/api/ap',
{
ssid:ssid,
pass:pass
},
function(err,d){

if(err){

banner('failed',err);

return;

}

banner('idle',d.message);

document.getElementById('apPass').value='';

setTimeout(refresh,1000);

});

}

// ----------------------------------------
// CHANGE ADMIN PASSWORD
// ----------------------------------------

function changeAdmin(){

var pass=document.getElementById('newAdminPass').value;

if(pass.length<8){

banner('failed','Minimum 8 characters required');

return;

}

post(
'/api/admin/pass',
{
pass:pass
},
function(err,d){

if(err){

banner('failed',err);

return;

}

document.getElementById('newAdminPass').value='';

banner('success',d.message);

});

}

// ----------------------------------------
// AUTOMATIC STATUS
// ----------------------------------------

setInterval(function(){

if(token && document.visibilityState==='visible'){

refresh();

}

},5000);

</script>

</body>
</html>
)=====";

// =====================================================
// WEB SERVER HANDLERS
// =====================================================

void sendNoCache() {

  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Pragma", "no-cache");
  server.sendHeader("X-Content-Type-Options", "nosniff");
}

void handleRoot() {

  sendNoCache();

  server.send_P(200, "text/html", PAGE_HTML);
}

// ---------------- LOGIN ----------------

void handleLogin() {

  sendNoCache();

  String p = server.arg("pass");

  if (p == adminPass && p.length() > 0) {

    activeToken =
      String(ESP.random(), HEX) +
      String(ESP.random(), HEX) +
      String(micros(), HEX);

    lastSessionActivity = millis();

    String json =
      "{\"ok\":true,\"token\":\"" +
      activeToken +
      "\"}";

    server.send(200, "application/json", json);

  } else {

    server.send(
      401,
      "application/json",
      "{\"ok\":false,\"message\":\"Incorrect admin password\"}"
    );
  }
}

// ---------------- STATUS ----------------

void handleStatus() {

  sendNoCache();

  if (!checkToken()) {
    sendUnauthorized();
    return;
  }

  bool connected = WiFi.status() == WL_CONNECTED;

  struct station_info* info =
    wifi_softap_get_station_info();

  String clients = "[";
  bool first = true;

  while (info != nullptr) {

    if (!first) clients += ",";

    clients += "\"";
    clients += macToString(info->bssid);
    clients += "\"";

    first = false;

    info = STAILQ_NEXT(info, next);
  }

  wifi_softap_free_station_info();

  String json = "{";

  json += "\"sta_connected\":";
  json += connected ? "true" : "false";

  json += ",\"sta_ssid\":\"";
  json += escapeJson(
    connected ? WiFi.SSID() : targetStaSSID
  );

  json += "\",\"sta_ip\":\"";
  json += connected ?
    WiFi.localIP().toString() : "0.0.0.0";

  json += "\",\"ap_ssid\":\"";
  json += escapeJson(currentApSSID);

  json += "\",\"napt_enabled\":";
  json += naptEnabled ? "true" : "false";

  json += ",\"heap\":";
  json += String(ESP.getFreeHeap());

  json += ",\"clients\":";
  json += clients;

  json += ",\"conn_state\":\"";
  json += connState;

  json += "\",\"message\":\"";
  json += escapeJson(statusMsg);

  json += "\"}";

  server.send(200, "application/json", json);
}

// ---------------- WIFI SCAN ----------------

void handleScan() {

  sendNoCache();

  if (!checkToken()) {
    sendUnauthorized();
    return;
  }

  int n = WiFi.scanNetworks(false, true);

  if (n < 0) {

    server.send(
      500,
      "application/json",
      "{\"networks\":[]}"
    );

    return;
  }

  String json = "{\"networks\":[";

  for (int i = 0; i < n; i++) {

    if (i > 0) json += ",";

    json += "{";

    json += "\"ssid\":\"";
    json += escapeJson(WiFi.SSID(i));

    json += "\",\"channel\":";
    json += String(WiFi.channel(i));

    json += ",\"rssi\":";
    json += String(WiFi.RSSI(i));

    json += ",\"enc\":\"";
    json += encTypeToText(WiFi.encryptionType(i));

    json += "\"}";
  }

  json += "]}";

  WiFi.scanDelete();

  server.send(200, "application/json", json);
}

// ---------------- STA CONNECT ----------------

void handleStaConnect() {

  sendNoCache();

  if (!checkToken()) {
    sendUnauthorized();
    return;
  }

  String ssid = server.arg("ssid");
  String pass = server.arg("pass");

  if (ssid.length() < 1 || ssid.length() > 32) {

    server.send(
      400,
      "application/json",
      "{\"message\":\"Invalid SSID\"}"
    );

    return;
  }

  if (pass.length() > 63) {

    server.send(
      400,
      "application/json",
      "{\"message\":\"Invalid password length\"}"
    );

    return;
  }

  disableNatRelay();

  targetStaSSID = ssid;

  WiFi.disconnect();

  delay(100);

  WiFi.mode(WIFI_AP_STA);

  WiFi.begin(
    targetStaSSID.c_str(),
    pass.c_str()
  );

  staConnectPending = true;

  lastConnectTry = millis();

  connState = "connecting";

  statusMsg = "Connecting to " + targetStaSSID;

  server.send(
    200,
    "application/json",
    "{\"conn_state\":\"connecting\",\"message\":\"Connection started\"}"
  );
}

// ---------------- STA DISCONNECT ----------------

void handleStaDisconnect() {

  sendNoCache();

  if (!checkToken()) {
    sendUnauthorized();
    return;
  }

  staConnectPending = false;

  targetStaSSID = "";

  disableNatRelay();

  WiFi.disconnect(false);

  WiFi.mode(WIFI_AP_STA);

  connState = "idle";

  statusMsg = "Upstream disconnected. AP remains active.";

  server.send(
    200,
    "application/json",
    "{\"message\":\"Upstream disconnected successfully\"}"
  );
}

// ---------------- AP UPDATE ----------------

void handleApUpdate() {

  sendNoCache();

  if (!checkToken()) {
    sendUnauthorized();
    return;
  }

  String ssid = server.arg("ssid");
  String pass = server.arg("pass");

  ssid.trim();

  if (ssid.length() < 1 || ssid.length() > 32) {

    server.send(
      400,
      "application/json",
      "{\"message\":\"Invalid SSID\"}"
    );

    return;
  }

  if (pass.length() > 0 && pass.length() < 8) {

    server.send(
      400,
      "application/json",
      "{\"message\":\"Password must be 8+ characters or blank\"}"
    );

    return;
  }

  currentApSSID = ssid;
  currentApPass = pass;

  saveSettings();

  bool result = startAccessPoint();

  if (!result) {

    statusMsg = "AP restart failed";

    server.send(
      500,
      "application/json",
      "{\"message\":\"AP restart failed\"}"
    );

    return;
  }

  if (WiFi.status() == WL_CONNECTED) {
    enableNatRelay();
  }

  statusMsg = "AP updated successfully";

  server.send(
    200,
    "application/json",
    "{\"message\":\"AP settings saved. Reconnect to the new network.\"}"
  );
}

// ---------------- ADMIN PASSWORD ----------------

void handleAdminPass() {

  sendNoCache();

  if (!checkToken()) {
    sendUnauthorized();
    return;
  }

  String p = server.arg("pass");

  if (p.length() < 8 || p.length() > 32) {

    server.send(
      400,
      "application/json",
      "{\"message\":\"Password must contain 8-32 characters\"}"
    );

    return;
  }

  adminPass = p;

  saveSettings();

  server.send(
    200,
    "application/json",
    "{\"message\":\"Admin password updated successfully\"}"
  );
}

// =====================================================
// SETUP
// =====================================================

void setup() {

  Serial.begin(115200);

  delay(300);

  Serial.println();
  Serial.println("=================================");
  Serial.println(" CYBERRELAY D1 MINI NAT ROUTER");
  Serial.println("=================================");

  Serial.printf(
    "Real Flash: %u bytes\n",
    ESP.getFlashChipRealSize()
  );

  Serial.printf(
    "Configured Flash: %u bytes\n",
    ESP.getFlashChipSize()
  );

  Serial.printf(
    "Free Heap: %u bytes\n",
    ESP.getFreeHeap()
  );

  // Load configuration

  loadSettings();

  // WiFi configuration

  WiFi.persistent(false);

  WiFi.setAutoReconnect(true);

  WiFi.mode(WIFI_AP_STA);

  WiFi.setSleepMode(WIFI_NONE_SLEEP);

  WiFi.softAPdisconnect(false);

  // Start AP

  if (startAccessPoint()) {

    Serial.println("AP Started");

    Serial.print("SSID: ");
    Serial.println(currentApSSID);

    Serial.print("IP: ");
    Serial.println(WiFi.softAPIP());

  } else {

    Serial.println("AP START FAILED");
  }

  // Start Web Server

  server.on("/", HTTP_GET, handleRoot);

  server.on("/api/login", HTTP_POST, handleLogin);

  server.on("/api/status", HTTP_GET, handleStatus);

  server.on("/api/scan", HTTP_GET, handleScan);

  server.on("/api/sta", HTTP_POST, handleStaConnect);

  server.on(
    "/api/sta/disconnect",
    HTTP_POST,
    handleStaDisconnect
  );

  server.on("/api/ap", HTTP_POST, handleApUpdate);

  server.on(
    "/api/admin/pass",
    HTTP_POST,
    handleAdminPass
  );

  server.onNotFound([]() {

    server.send(
      404,
      "application/json",
      "{\"message\":\"Endpoint not found\"}"
    );

  });

  server.begin();

  Serial.println("Web Server Started");

  Serial.println("Dashboard: http://192.168.77.1");

  Serial.println("Waiting for upstream connection...");

}

// =====================================================
// MAIN LOOP
// =====================================================

void loop() {

  server.handleClient();

  wl_status_t state = WiFi.status();

  // ---------------- CONNECTED ----------------

  if (state == WL_CONNECTED) {

    if (staConnectPending) {

      staConnectPending = false;

      Serial.println("Upstream Connected");

      Serial.print("STA IP: ");
      Serial.println(WiFi.localIP());

      Serial.print("Gateway: ");
      Serial.println(WiFi.gatewayIP());

      Serial.print("DNS: ");
      Serial.println(WiFi.dnsIP(0));
    }

    if (!naptEnabled) {
      enableNatRelay();
    }

  }

  // ---------------- DISCONNECTED ----------------

  else {

    if (naptEnabled) {

      disableNatRelay();

      Serial.println("NAPT Disabled");
    }

    if (
      staConnectPending &&
      millis() - lastConnectTry > CONNECT_TIMEOUT
    ) {

      staConnectPending = false;

      connState = "failed";

      if (state == WL_NO_SSID_AVAIL) {

        statusMsg = "SSID not found";

      } else if (state == WL_CONNECT_FAILED) {

        statusMsg = "Connection failed. Check credentials.";

      } else {

        statusMsg = "Connection timeout. Check Wi-Fi signal.";
      }

      Serial.println(statusMsg);
    }
  }

  delay(1);
}
