
/*
 ==========================================================
 CYBERRELAY D1 MINI - ROUTER FIRMWARE V3.0
 ==========================================================
 Board       : ESP8266 D1 Mini
 Core        : ESP8266 Arduino Core 3.1.2
 Network     : AP + STA + NAPT
 Dashboard   : Router Management UI
 Device List : MAC + DHCP IP
 Security    : Persistent MAC Blocklist
 Storage     : EEPROM
 ==========================================================
*/

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <EEPROM.h>
#include <lwip/napt.h>

extern "C" {
  #include <user_interface.h>
  bool wifi_softap_deauth(uint8_t *mac);
}

// ---------------- BUILD REQUIREMENTS ----------------

#if !LWIP_FEATURES || LWIP_IPV6
#error "Enable LWIP_FEATURES and disable IPv6."
#endif

// ---------------- CONFIGURATION ----------------

#define NAPT_ENTRIES 1000
#define NAPT_PORTS 10

#define EEPROM_SIZE 256
#define MAGIC_BYTE 0xA5

#define MAX_BLOCKED 8
#define MAX_CLIENTS 4

#define CONNECT_TIMEOUT 25000UL
#define SESSION_TIMEOUT 1800000UL

#define ADMIN_OFFSET 2
#define SSID_OFFSET 35
#define PASS_OFFSET 68
#define BLOCK_COUNT_OFFSET 132
#define BLOCK_LIST_OFFSET 133

const char* DEFAULT_SSID = "CyberRelay_D1Mini";
const char* DEFAULT_PASS = "12345678";
const char* DEFAULT_ADMIN = "admin123";

IPAddress AP_IP(192,168,77,1);
IPAddress AP_GATEWAY(192,168,77,1);
IPAddress AP_MASK(255,255,255,0);

ESP8266WebServer server(80);

// ---------------- GLOBAL STATE ----------------

String apSSID;
String apPassword;
String adminPassword;

String upstreamSSID = "";
String statusMessage = "Router Ready";
String connectionState = "idle";

String sessionToken = "";

bool apReady = false;
bool naptInitialized = false;
bool naptActive = false;
bool connectPending = false;

unsigned long connectStarted = 0;
unsigned long lastActivity = 0;
unsigned long bootTime = 0;

uint8_t blockedMACs[MAX_BLOCKED][6];
uint8_t blockedCount = 0;

bool pendingDeauth = false;
uint8_t pendingMAC[6];

WiFiEventHandler apConnectHandler;

// ==========================================================
// EEPROM
// ==========================================================

void saveSettings() {

  EEPROM.write(0,MAGIC_BYTE);

  uint8_t len = min((int)adminPassword.length(),32);
  EEPROM.write(ADMIN_OFFSET,len);

  for(int i=0;i<len;i++)
    EEPROM.write(ADMIN_OFFSET+1+i,adminPassword[i]);

  len = min((int)apSSID.length(),32);
  EEPROM.write(SSID_OFFSET,len);

  for(int i=0;i<len;i++)
    EEPROM.write(SSID_OFFSET+1+i,apSSID[i]);

  len = min((int)apPassword.length(),63);
  EEPROM.write(PASS_OFFSET,len);

  for(int i=0;i<len;i++)
    EEPROM.write(PASS_OFFSET+1+i,apPassword[i]);

  EEPROM.write(BLOCK_COUNT_OFFSET,blockedCount);

  for(int i=0;i<MAX_BLOCKED;i++) {
    for(int j=0;j<6;j++) {
      EEPROM.write(
        BLOCK_LIST_OFFSET+i*6+j,
        blockedMACs[i][j]
      );
    }
  }

  EEPROM.commit();
}

void loadSettings() {

  EEPROM.begin(EEPROM_SIZE);

  if(EEPROM.read(0)!=MAGIC_BYTE) {

    apSSID=DEFAULT_SSID;
    apPassword=DEFAULT_PASS;
    adminPassword=DEFAULT_ADMIN;

    blockedCount=0;

    saveSettings();
    return;
  }

  uint8_t len=EEPROM.read(ADMIN_OFFSET);

  if(len>=4 && len<=32) {
    adminPassword="";
    for(int i=0;i<len;i++)
      adminPassword+=(char)EEPROM.read(ADMIN_OFFSET+1+i);
  } else {
    adminPassword=DEFAULT_ADMIN;
  }

  len=EEPROM.read(SSID_OFFSET);

  if(len>=1 && len<=32) {
    apSSID="";
    for(int i=0;i<len;i++)
      apSSID+=(char)EEPROM.read(SSID_OFFSET+1+i);
  } else {
    apSSID=DEFAULT_SSID;
  }

  len=EEPROM.read(PASS_OFFSET);

  if(len<=63) {
    apPassword="";
    for(int i=0;i<len;i++)
      apPassword+=(char)EEPROM.read(PASS_OFFSET+1+i);
  } else {
    apPassword=DEFAULT_PASS;
  }

  blockedCount=EEPROM.read(BLOCK_COUNT_OFFSET);

  if(blockedCount>MAX_BLOCKED)
    blockedCount=0;

  for(int i=0;i<MAX_BLOCKED;i++) {
    for(int j=0;j<6;j++) {
      blockedMACs[i][j]=
        EEPROM.read(BLOCK_LIST_OFFSET+i*6+j);
    }
  }
}

// ==========================================================
// HELPERS
// ==========================================================

String jsonEscape(const String& s) {

  String out;

  for(unsigned int i=0;i<s.length();i++) {

    char c=s[i];

    if(c=='"') out+="\\\"";
    else if(c=='\\') out+="\\\\";
    else if(c=='\n') out+="\\n";
    else if(c=='\r') out+="\\r";
    else if((uint8_t)c>=32) out+=c;
  }

  return out;
}

String macString(const uint8_t* m) {

  char b[18];

  snprintf(
    b,sizeof(b),
    "%02X:%02X:%02X:%02X:%02X:%02X",
    m[0],m[1],m[2],m[3],m[4],m[5]
  );

  return String(b);
}

bool parseMAC(String s,uint8_t* mac) {

  s.toUpperCase();

  unsigned int v[6];

  if(sscanf(
    s.c_str(),
    "%2x:%2x:%2x:%2x:%2x:%2x",
    &v[0],&v[1],&v[2],
    &v[3],&v[4],&v[5]
  )!=6) return false;

  for(int i=0;i<6;i++)
    mac[i]=(uint8_t)v[i];

  return true;
}

bool sameMAC(const uint8_t* a,const uint8_t* b) {

  return memcmp(a,b,6)==0;
}

bool isBlocked(const uint8_t* mac) {

  for(int i=0;i<blockedCount;i++) {
    if(sameMAC(mac,blockedMACs[i]))
      return true;
  }

  return false;
}

String encryptionText(uint8_t enc) {

  switch(enc) {
    case ENC_TYPE_NONE: return "OPEN";
    case ENC_TYPE_WEP: return "WEP";
    case ENC_TYPE_TKIP: return "WPA";
    case ENC_TYPE_CCMP: return "WPA2";
    case ENC_TYPE_AUTO: return "AUTO";
    default: return "UNKNOWN";
  }
}

// ==========================================================
// AUTHENTICATION
// ==========================================================

bool authenticated() {

  String t=server.arg("t");

  if(sessionToken.length()==0 || t!=sessionToken)
    return false;

  if(millis()-lastActivity>SESSION_TIMEOUT) {
    sessionToken="";
    return false;
  }

  lastActivity=millis();

  return true;
}

void unauthorized() {

  server.send(
    401,
    "application/json",
    "{\"ok\":false,\"message\":\"Login required\"}"
  );
}

void noCache() {

  server.sendHeader("Cache-Control","no-store");
  server.sendHeader("Pragma","no-cache");
  server.sendHeader("X-Content-Type-Options","nosniff");
}

// ==========================================================
// DEVICE BLOCK MANAGEMENT
// ==========================================================

bool blockDevice(const uint8_t* mac) {

  if(isBlocked(mac))
    return true;

  if(blockedCount>=MAX_BLOCKED)
    return false;

  memcpy(
    blockedMACs[blockedCount],
    mac,
    6
  );

  blockedCount++;

  saveSettings();

  uint8_t copy[6];
  memcpy(copy,mac,6);

  bool result=wifi_softap_deauth(copy);

  Serial.print("BLOCKED: ");
  Serial.println(macString(mac));

  return result;
}

bool unblockDevice(const uint8_t* mac) {

  int found=-1;

  for(int i=0;i<blockedCount;i++) {
    if(sameMAC(mac,blockedMACs[i])) {
      found=i;
      break;
    }
  }

  if(found<0)
    return false;

  for(int i=found;i<blockedCount-1;i++) {
    memcpy(
      blockedMACs[i],
      blockedMACs[i+1],
      6
    );
  }

  blockedCount--;

  memset(blockedMACs[blockedCount],0,6);

  saveSettings();

  Serial.print("UNBLOCKED: ");
  Serial.println(macString(mac));

  return true;
}

// ==========================================================
// AP EVENT
// ==========================================================

void onAPStationConnected(
  const WiFiEventSoftAPModeStationConnected& event
) {

  if(isBlocked(event.mac)) {

    memcpy(pendingMAC,event.mac,6);

    pendingDeauth=true;
  }
}

// ==========================================================
// ACCESS POINT
// ==========================================================

bool startAP() {

  WiFi.softAPConfig(AP_IP,AP_GATEWAY,AP_MASK);

  bool result;

  if(apPassword.length()>=8) {

    result=WiFi.softAP(
      apSSID.c_str(),
      apPassword.c_str(),
      1,
      false,
      MAX_CLIENTS
    );

  } else {

    result=WiFi.softAP(
      apSSID.c_str(),
      nullptr,
      1,
      false,
      MAX_CLIENTS
    );
  }

  apReady=result;

  return result;
}

// ==========================================================
// DNS + NAPT
// ==========================================================

void configureClientDNS() {

  IPAddress dns=WiFi.dnsIP(0);

  if(dns==IPAddress(0,0,0,0))
    dns=WiFi.dnsIP(1);

  if(dns==IPAddress(0,0,0,0)) {
    dns=IPAddress(1,1,1,1);
  }

  WiFi.softAPDhcpServer().setDns(dns);

  Serial.print("DHCP DNS: ");
  Serial.println(dns);
}

bool enableNAPT() {

  if(WiFi.status()!=WL_CONNECTED)
    return false;

  if(naptActive)
    return true;

  configureClientDNS();

  if(!naptInitialized) {

    err_t r=ip_napt_init(
      NAPT_ENTRIES,
      NAPT_PORTS
    );

    Serial.printf("NAPT INIT: %d\n",(int)r);

    if(r!=ERR_OK) {

      connectionState="failed";
      statusMessage="NAPT initialization failed";

      return false;
    }

    naptInitialized=true;
  }

  err_t r=ip_napt_enable_no(SOFTAP_IF,1);

  Serial.printf("NAPT ENABLE: %d\n",(int)r);

  if(r!=ERR_OK) {

    connectionState="failed";
    statusMessage="NAPT enable failed";

    return false;
  }

  naptActive=true;

  connectionState="success";

  statusMessage=
    "Internet Relay Active - "+WiFi.SSID();

  Serial.println(statusMessage);

  return true;
}

void disableNAPT() {

  if(naptActive) {

    ip_napt_enable_no(SOFTAP_IF,0);

    naptActive=false;
  }
}

// ==========================================================
// DASHBOARD HTML
// ==========================================================

const char HTML[] PROGMEM=R"HTML(

<!DOCTYPE html>
<html lang="en">
<head>

<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">

<title>CyberRelay Router</title>

<style>

:root {
--bg:#080d18;
--panel:#111b2d;
--panel2:#18263d;
--cyan:#00e5ff;
--blue:#168bff;
--green:#22c55e;
--red:#ef4444;
--yellow:#f59e0b;
--text:#e8f4ff;
--muted:#91a7c2;
--border:#253b56;
}

*{
box-sizing:border-box;
font-family:Arial, sans-serif;
}

body{
margin:0;
background:var(--bg);
color:var(--text);
}

button,input{
font:inherit;
}

button{
cursor:pointer;
border:0;
border-radius:8px;
padding:10px 14px;
background:linear-gradient(120deg,var(--cyan),var(--blue));
color:#00131d;
font-weight:bold;
}

button:disabled{
opacity:.5;
}

button.secondary{
background:var(--panel2);
color:var(--cyan);
border:1px solid var(--border);
}

button.danger{
background:#641c29;
color:#ffdce2;
border:1px solid var(--red);
}

input{
width:100%;
padding:11px;
border-radius:8px;
background:#0a1424;
color:white;
border:1px solid var(--border);
outline:none;
}

input:focus{
border-color:var(--cyan);
}

label{
display:block;
color:var(--muted);
font-size:13px;
margin:13px 0 6px;
}

.login{
width:calc(100% - 30px);
max-width:390px;
margin:13vh auto;
padding:25px;
background:var(--panel);
border:1px solid var(--border);
border-radius:17px;
}

.login h1{
color:var(--cyan);
text-align:center;
}

.login button{
width:100%;
margin-top:14px;
}

#app{
display:none;
}

.topbar{
background:#101a2b;
padding:15px 18px;
border-bottom:1px solid var(--border);
display:flex;
justify-content:space-between;
align-items:center;
gap:10px;
flex-wrap:wrap;
}

.brand{
font-size:20px;
font-weight:bold;
color:var(--cyan);
}

.layout{
display:grid;
grid-template-columns:205px minmax(0,1fr);
min-height:calc(100vh - 65px);
}

.sidebar{
background:#0d1728;
padding:14px 10px;
border-right:1px solid var(--border);
}

.nav{
display:block;
width:100%;
text-align:left;
margin:5px 0;
background:transparent;
color:var(--muted);
border:1px solid transparent;
}

.nav.active,.nav:hover{
color:var(--cyan);
background:#14263d;
border-color:var(--border);
}

main{
padding:18px;
min-width:0;
}

.page{
display:none;
}

.page.active{
display:block;
}

.heading{
font-size:21px;
margin:0 0 16px;
}

.grid{
display:grid;
grid-template-columns:repeat(auto-fit,minmax(155px,1fr));
gap:12px;
}

.card{
background:var(--panel);
border:1px solid var(--border);
border-radius:12px;
padding:15px;
margin-bottom:13px;
min-width:0;
}

.kpi-title{
color:var(--muted);
font-size:12px;
}

.kpi-value{
color:var(--cyan);
font-size:22px;
font-weight:bold;
margin-top:9px;
overflow-wrap:anywhere;
}

.status{
padding:12px;
margin:12px 0;
border:1px solid var(--border);
border-radius:9px;
background:#14263d;
overflow-wrap:anywhere;
}

.status.success{
border-color:var(--green);
color:#a7f3c0;
}

.status.error{
border-color:var(--red);
color:#ffc1c1;
}

.status.wait{
border-color:var(--yellow);
color:#ffe4a3;
}

.section-title{
color:var(--cyan);
font-size:17px;
margin:0 0 14px;
}

.actions{
display:flex;
gap:8px;
flex-wrap:wrap;
margin-top:12px;
}

.table-wrap{
overflow-x:auto;
}

table{
width:100%;
min-width:540px;
border-collapse:collapse;
}

td,th{
padding:11px 9px;
border-bottom:1px solid var(--border);
font-size:13px;
text-align:left;
}

th{
color:var(--cyan);
}

.badge{
display:inline-block;
padding:5px 8px;
border-radius:6px;
font-size:11px;
background:#173e31;
color:#86efac;
}

.badge.off{
background:#481d2a;
color:#fca5a5;
}

.muted{
color:var(--muted);
font-size:12px;
}

.progress{
height:7px;
background:#24364e;
border-radius:10px;
overflow:hidden;
}

.fill{
height:100%;
background:linear-gradient(90deg,var(--blue),var(--cyan));
}

@media(max-width:650px){

.layout{
grid-template-columns:1fr;
}

.sidebar{
display:flex;
overflow-x:auto;
gap:5px;
border-right:0;
border-bottom:1px solid var(--border);
padding:8px;
}

.nav{
width:auto;
white-space:nowrap;
margin:0;
}

main{
padding:11px;
}

}

</style>
</head>

<body>

<!-- LOGIN -->

<div class="login" id="loginPanel">

<h1>CYBERRELAY</h1>

<p class="muted" style="text-align:center">
Router Administration Panel
</p>

<label>Administrator Password</label>

<input id="loginPass" type="password"
placeholder="Enter password">

<button id="loginButton" onclick="login()">
Login to Router
</button>

<div class="status" id="loginMessage">
Router Locked
</div>

</div>

<!-- MAIN APPLICATION -->

<div id="app">

<header class="topbar">

<div>
<div class="brand">CYBERRELAY</div>
<div class="muted">D1 MINI ROUTER MANAGEMENT</div>
</div>

<div class="actions">
<span id="topStatus" class="badge off">OFFLINE</span>
<button class="secondary" onclick="refreshAll()">Refresh</button>
<button class="danger" onclick="logout()">Logout</button>
</div>

</header>

<div class="layout">

<aside class="sidebar">

<button class="nav active" onclick="openPage('overview',this)">Overview</button>

<button class="nav" onclick="openPage('internet',this)">Internet</button>

<button class="nav" onclick="openPage('devices',this)">Connected Devices</button>

<button class="nav" onclick="openPage('wireless',this)">Wireless</button>

<button class="nav" onclick="openPage('scanner',this)">Wi-Fi Scanner</button>

<button class="nav" onclick="openPage('security',this)">Security</button>

<button class="nav" onclick="openPage('system',this)">System</button>

</aside>

<main>

<!-- OVERVIEW -->

<section class="page active" id="overview">

<h2 class="heading">Router Overview</h2>

<div class="grid">

<div class="card">
<div class="kpi-title">INTERNET</div>
<div class="kpi-value" id="internetKPI">Offline</div>
</div>

<div class="card">
<div class="kpi-title">NAPT STATUS</div>
<div class="kpi-value" id="naptKPI">OFF</div>
</div>

<div class="card">
<div class="kpi-title">CONNECTED DEVICES</div>
<div class="kpi-value" id="clientKPI">0</div>
</div>

<div class="card">
<div class="kpi-title">FREE MEMORY</div>
<div class="kpi-value" id="heapKPI">-</div>
</div>

</div>

<div class="card">
<h3 class="section-title">Router Status</h3>
<div class="status" id="mainStatus">Loading...</div>
</div>

<div class="card">
<h3 class="section-title">Network Information</h3>
<p>LAN IP: <b id="lanIP">192.168.77.1</b></p>
<p>Upstream IP: <b id="wanIP">-</b></p>
<p>Gateway: <b id="wanGateway">-</b></p>
<p>DNS: <b id="wanDNS">-</b></p>
<p>Upstream SSID: <b id="wanSSID">-</b></p>
<p>Signal: <b id="wanSignal">-</b></p>
</div>

</section>

<!-- INTERNET -->

<section class="page" id="internet">

<h2 class="heading">Internet Settings</h2>

<div class="card">

<h3 class="section-title">Upstream Wi-Fi Connection</h3>

<label>Router SSID</label>
<input id="staSSID" placeholder="Enter upstream SSID">

<label>Wi-Fi Password</label>
<input id="staPassword" type="password"
placeholder="Enter Wi-Fi password">

<div class="actions">
<button onclick="connectSTA()">Connect & Enable Internet</button>
<button class="danger" onclick="disconnectSTA()">Disconnect</button>
</div>

<div class="status" id="internetMessage">
Not connected
</div>

</div>

</section>

<!-- DEVICES -->

<section class="page" id="devices">

<h2 class="heading">Connected Devices</h2>

<div class="card">

<div style="display:flex;justify-content:space-between;gap:10px;flex-wrap:wrap">
<h3 class="section-title">Live Client List</h3>
<button class="secondary" onclick="refreshAll()">Refresh List</button>
</div>

<div class="table-wrap">
<table>

<thead>
<tr>
<th>#</th>
<th>MAC Address</th>
<th>IP Address</th>
<th>Action</th>
</tr>
</thead>

<tbody id="deviceRows">
<tr><td colspan="4">Loading...</td></tr>
</tbody>

</table>
</div>

</div>

</section>

<!-- WIRELESS -->

<section class="page" id="wireless">

<h2 class="heading">Wireless Settings</h2>

<div class="card">

<h3 class="section-title">Access Point Configuration</h3>

<label>Wi-Fi Network Name</label>
<input id="apSSID">

<label>Wi-Fi Password (8+ characters or blank)</label>
<input id="apPassword" type="password">

<div class="actions">
<button onclick="saveAP()">Save Wireless Settings</button>
</div>

<div class="status" id="apMessage">
Current AP Settings
</div>

</div>

</section>

<!-- SCANNER -->

<section class="page" id="scanner">

<h2 class="heading">Wi-Fi Analyzer</h2>

<div class="card">

<button onclick="scanWiFi()">Scan Available Networks</button>

<div class="table-wrap" style="margin-top:15px">

<table>

<thead>
<tr>
<th>SSID</th>
<th>Channel</th>
<th>Security</th>
<th>RSSI</th>
<th>Action</th>
</tr>
</thead>

<tbody id="scanRows">
<tr><td colspan="5">Press Scan</td></tr>
</tbody>

</table>

</div>

</div>

</section>

<!-- SECURITY -->

<section class="page" id="security">

<h2 class="heading">Security Management</h2>

<div class="card">

<h3 class="section-title">Blocked Devices</h3>

<div class="table-wrap">

<table>

<thead>
<tr>
<th>#</th>
<th>MAC Address</th>
<th>Action</th>
</tr>
</thead>

<tbody id="blockedRows">
<tr><td colspan="3">Loading...</td></tr>
</tbody>

</table>

</div>

</div>

<div class="card">

<h3 class="section-title">Administrator Password</h3>

<label>New Password</label>
<input id="adminNewPassword" type="password">

<button style="margin-top:12px" onclick="changeAdmin()">
Update Admin Password
</button>

</div>

</section>

<!-- SYSTEM -->

<section class="page" id="system">

<h2 class="heading">System Information</h2>

<div class="card">

<p>Device: ESP8266 D1 Mini</p>
<p>Firmware: CyberRelay Router v3.0</p>
<p>AP IP: <b id="systemIP">192.168.77.1</b></p>
<p>AP MAC: <b id="apMAC">-</b></p>
<p>STA MAC: <b id="staMAC">-</b></p>
<p>Flash Size: <b id="flashSize">-</b></p>
<p>Free Heap: <b id="systemHeap">-</b></p>
<p>Uptime: <b id="uptime">-</b></p>
<p>NAPT Entries: <b>1000</b></p>
<p>Maximum Clients: <b>4</b></p>

</div>

</section>

</main>
</div>
</div>

<script>

var token='';
var scanResults=[];

function $(id){
return document.getElementById(id);
}

function escapeHTML(s){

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

function request(method,url,body,callback){

var x=new XMLHttpRequest();

x.open(method,url,true);
x.timeout=15000;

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

localStorage.removeItem('cyber_token');

$('app').style.display='none';
$('loginPanel').style.display='block';

$('loginMessage').textContent='Session expired. Login again.';

if(callback)callback('Unauthorized');

return;
}

if(x.status>=200 && x.status<300){

try{
if(callback)callback(null,JSON.parse(x.responseText));
}catch(e){
if(callback)callback('Invalid JSON');
}

}else{

if(callback)callback('HTTP '+x.status);

}

};

x.onerror=function(){
if(callback)callback('Connection error');
};

x.ontimeout=function(){
if(callback)callback('Timeout');
};

x.send(body||null);

}

function post(url,data,callback){

data.t=token;

var parts=[];

for(var k in data){

parts.push(
encodeURIComponent(k)+'='+
encodeURIComponent(data[k])
);

}

request('POST',url,parts.join('&'),callback);

}

// ---------------- LOGIN ----------------

function login(){

var pass=$('loginPass').value;

if(!pass){
$('loginMessage').textContent='Password required';
return;
}

$('loginButton').disabled=true;
$('loginButton').textContent='Checking...';

request(
'POST',
'/api/login',
'pass='+encodeURIComponent(pass),
function(err,d){

$('loginButton').disabled=false;
$('loginButton').textContent='Login to Router';

if(err){
$('loginMessage').textContent=err;
return;
}

if(d.ok){

token=d.token;

localStorage.setItem('cyber_token',token);

$('loginPanel').style.display='none';
$('app').style.display='block';

refreshAll();

return;
}

$('loginMessage').textContent=d.message||'Login failed';

});

}

$('loginPass').addEventListener('keydown',function(e){
if(e.key==='Enter')login();
});

// ---------------- LOGOUT ----------------

function logout(){

token='';

localStorage.removeItem('cyber_token');

$('app').style.display='none';
$('loginPanel').style.display='block';

$('loginPass').value='';

}

// ---------------- NAVIGATION ----------------

function openPage(id,button){

document.querySelectorAll('.page').forEach(function(p){
p.classList.remove('active');
});

document.querySelectorAll('.nav').forEach(function(p){
p.classList.remove('active');
});

$(id).classList.add('active');

button.classList.add('active');

if(id==='devices'||id==='security')
refreshAll();

}

// ---------------- STATUS ----------------

function refreshAll(){

if(!token)return;

request(
'GET',
'/api/status?t='+encodeURIComponent(token),
null,
function(err,d){

if(err||!d)return;

$('internetKPI').textContent=
d.sta_connected?'ONLINE':'OFFLINE';

$('naptKPI').textContent=
d.napt_enabled?'ACTIVE':'OFF';

$('clientKPI').textContent=d.clients.length;

$('heapKPI').textContent=
(d.heap/1024).toFixed(1)+' KB';

$('mainStatus').textContent=d.message;

$('mainStatus').className='status '+(
d.napt_enabled?'success':
d.conn_state==='connecting'?'wait':
d.conn_state==='failed'?'error':''
);

$('topStatus').textContent=
d.napt_enabled?'INTERNET ONLINE':'OFFLINE';

$('topStatus').className=
d.napt_enabled?'badge':'badge off';

$('lanIP').textContent=d.ap_ip;

$('wanIP').textContent=d.sta_ip;

$('wanGateway').textContent=d.gateway;

$('wanDNS').textContent=d.dns;

$('wanSSID').textContent=d.sta_ssid||'-';

$('wanSignal').textContent=
d.sta_connected?d.rssi+' dBm':'-';

$('systemIP').textContent=d.ap_ip;
$('apMAC').textContent=d.ap_mac;
$('staMAC').textContent=d.sta_mac;

$('flashSize').textContent=
(d.flash/1048576).toFixed(1)+' MB';

$('systemHeap').textContent=d.heap+' bytes';

$('uptime').textContent=d.uptime+' seconds';

if(document.activeElement!==$('apSSID'))
$('apSSID').value=d.ap_ssid;

renderClients(d.clients);

renderBlocked(d.blocked);

if(d.conn_state==='connecting'){
$('internetMessage').textContent=d.message;
}

}
);

}

function renderClients(clients){

var h='';

if(!clients.length){
h='<tr><td colspan="4">No connected devices</td></tr>';
}

clients.forEach(function(c,i){

h+='<tr>'+
'<td>'+(i+1)+'</td>'+
'<td>'+escapeHTML(c.mac)+'</td>'+
'<td>'+escapeHTML(c.ip)+'</td>'+
'<td><button class="danger" data-block="'+
escapeHTML(c.mac)+'">Block</button></td>'+
'</tr>';

});

$('deviceRows').innerHTML=h;

}

function renderBlocked(items){

var h='';

if(!items.length){
h='<tr><td colspan="3">No blocked devices</td></tr>';
}

items.forEach(function(mac,i){

h+='<tr>'+
'<td>'+(i+1)+'</td>'+
'<td>'+escapeHTML(mac)+'</td>'+
'<td><button class="secondary" data-unblock="'+
escapeHTML(mac)+'">Unblock</button></td>'+
'</tr>';

});

$('blockedRows').innerHTML=h;

}

// ---------------- BLOCK ----------------

$('deviceRows').addEventListener('click',function(e){

var mac=e.target.getAttribute('data-block');

if(!mac)return;

if(!confirm('Block device '+mac+'?'))return;

post(
'/api/device/block',
{mac:mac},
function(err,d){

$('mainStatus').textContent=
err||d.message;

setTimeout(refreshAll,300);

});

});

// ---------------- UNBLOCK ----------------

$('blockedRows').addEventListener('click',function(e){

var mac=e.target.getAttribute('data-unblock');

if(!mac)return;

post(
'/api/device/unblock',
{mac:mac},
function(err,d){

$('mainStatus').textContent=
err||d.message;

refreshAll();

});

});

// ---------------- CONNECT ----------------

function connectSTA(){

var ssid=$('staSSID').value;
var pass=$('staPassword').value;

if(!ssid){
$('internetMessage').textContent='SSID required';
return;
}

$('internetMessage').textContent='Connecting...';

post(
'/api/sta',
{
ssid:ssid,
pass:pass
},
function(err,d){

$('internetMessage').textContent=
err||d.message;

refreshAll();

});

}

// ---------------- DISCONNECT ----------------

function disconnectSTA(){

if(!confirm('Disconnect upstream Wi-Fi?'))return;

post(
'/api/sta/disconnect',
{},
function(err,d){

$('internetMessage').textContent=
err||d.message;

refreshAll();

});

}

// ---------------- AP SETTINGS ----------------

function saveAP(){

var ssid=$('apSSID').value;
var pass=$('apPassword').value;

if(!ssid){
$('apMessage').textContent='SSID required';
return;
}

if(pass.length>0 && pass.length<8){
$('apMessage').textContent='Minimum 8 characters';
return;
}

if(!confirm('Apply new Wi-Fi settings?'))return;

post(
'/api/ap',
{
ssid:ssid,
pass:pass
},
function(err,d){

$('apMessage').textContent=
err||d.message;

$('apPassword').value='';

refreshAll();

});

}

// ---------------- ADMIN PASSWORD ----------------

function changeAdmin(){

var p=$('adminNewPassword').value;

if(p.length<8){
alert('Minimum 8 characters required');
return;
}

post(
'/api/admin/pass',
{pass:p},
function(err,d){

alert(err||d.message);

$('adminNewPassword').value='';

});

}

// ---------------- SCANNER ----------------

function scanWiFi(){

$('scanRows').innerHTML=
'<tr><td colspan="5">Scanning...</td></tr>';

request(
'GET',
'/api/scan?t='+encodeURIComponent(token),
null,
function(err,d){

if(err||!d){
$('scanRows').innerHTML=
'<tr><td colspan="5">Scan failed</td></tr>';
return;
}

scanResults=d.networks;

var h='';

scanResults.forEach(function(n,i){

h+='<tr>'+
'<td>'+escapeHTML(n.ssid||'[Hidden]')+'</td>'+
'<td>'+n.channel+'</td>'+
'<td>'+escapeHTML(n.enc)+'</td>'+
'<td>'+n.rssi+' dBm</td>'+
'<td><button class="secondary" data-use="'+i+'">Use</button></td>'+
'</tr>';

});

$('scanRows').innerHTML=
h||'<tr><td colspan="5">No networks</td></tr>';

});

}

$('scanRows').addEventListener('click',function(e){

var i=e.target.getAttribute('data-use');

if(i===null)return;

$('staSSID').value=scanResults[Number(i)].ssid;

openPage('internet',document.querySelectorAll('.nav')[1]);

});

// ---------------- AUTO UPDATE ----------------

setInterval(function(){

if(token && document.visibilityState==='visible')
refreshAll();

},4000);

// ---------------- RESTORE SESSION ----------------

token=localStorage.getItem('cyber_token')||'';

if(token){

$('loginPanel').style.display='none';
$('app').style.display='block';

refreshAll();

}

</script>

</body>
</html>

)HTML";

// ==========================================================
// WEB ROUTES
// ==========================================================

void handleRoot() {

  noCache();

  server.send_P(200,"text/html",HTML);
}

// ---------------- LOGIN ----------------

void handleLogin() {

  noCache();

  String p=server.arg("pass");

  if(p==adminPassword && p.length()>0) {

    sessionToken=
      String(ESP.getChipId(),HEX)+
      String(ESP.getCycleCount(),HEX)+
      String(random(100000,999999),HEX);

    lastActivity=millis();

    server.send(
      200,
      "application/json",
      "{\"ok\":true,\"token\":\""+sessionToken+"\"}"
    );

  } else {

    server.send(
      200,
      "application/json",
      "{\"ok\":false,\"message\":\"Wrong password\"}"
    );
  }
}

// ---------------- STATUS ----------------

void handleStatus() {

  noCache();

  if(!authenticated()) {
    unauthorized();
    return;
  }

  bool connected=WiFi.status()==WL_CONNECTED;

  String clients="[";

  struct station_info* info=
    wifi_softap_get_station_info();

  bool first=true;

  while(info!=nullptr) {

    if(!first)clients+=",";

    String mac=macString(info->bssid);
    String ip=IPAddress(info->ip.addr).toString();

    clients+="{\"mac\":\""+mac+
             "\",\"ip\":\""+ip+"\"}";

    first=false;

    info=STAILQ_NEXT(info,next);
  }

  wifi_softap_free_station_info();

  String blocked="[";

  for(int i=0;i<blockedCount;i++) {

    if(i)blocked+=",";

    blocked+="\""+macString(blockedMACs[i])+"\"";
  }

  blocked+="]";

  String json="{";

  json+="\"sta_connected\":";
  json+=connected?"true":"false";

  json+=",\"napt_enabled\":";
  json+=naptActive?"true":"false";

  json+=",\"conn_state\":\""+connectionState+"\"";

  json+=",\"message\":\""+jsonEscape(statusMessage)+"\"";

  json+=",\"sta_ssid\":\""+
        jsonEscape(connected?WiFi.SSID():upstreamSSID)+"\"";

  json+=",\"sta_ip\":\""+
        String(connected?WiFi.localIP().toString():"0.0.0.0")+"\"";

  json+=",\"gateway\":\""+
        String(connected?WiFi.gatewayIP().toString():"0.0.0.0")+"\"";

  json+=",\"dns\":\""+
        String(connected?WiFi.dnsIP(0).toString():"0.0.0.0")+"\"";

  json+=",\"rssi\":";
  json+=connected?String(WiFi.RSSI()):"0";

  json+=",\"ap_ip\":\""+WiFi.softAPIP().toString()+"\"";

  json+=",\"ap_ssid\":\""+jsonEscape(apSSID)+"\"";

  json+=",\"ap_mac\":\""+WiFi.softAPmacAddress()+"\"";

  json+=",\"sta_mac\":\""+WiFi.macAddress()+"\"";

  json+=",\"heap\":"+String(ESP.getFreeHeap());

  json+=",\"flash\":"+String(ESP.getFlashChipRealSize());

  json+=",\"uptime\":"+String((millis()-bootTime)/1000);

  json+=",\"clients\":"+clients;

  json+=",\"blocked\":"+blocked;

  json+="}";

  server.send(200,"application/json",json);
}

// ---------------- SCAN ----------------

void handleScan() {

  noCache();

  if(!authenticated()) {
    unauthorized();
    return;
  }

  int n=WiFi.scanNetworks(false,true);

  if(n<0) {
    server.send(
      500,
      "application/json",
      "{\"networks\":[]}"
    );
    return;
  }

  String json="{\"networks\":[";

  for(int i=0;i<n;i++) {

    if(i)json+=",";

    json+="{\"ssid\":\""+jsonEscape(WiFi.SSID(i))+"\"";

    json+=",\"channel\":"+String(WiFi.channel(i));

    json+=",\"rssi\":"+String(WiFi.RSSI(i));

    json+=",\"enc\":\""+
          encryptionText(WiFi.encryptionType(i))+"\"}";

  }

  json+="]}";

  WiFi.scanDelete();

  server.send(200,"application/json",json);
}

// ---------------- CONNECT ----------------

void handleConnect() {

  noCache();

  if(!authenticated()) {
    unauthorized();
    return;
  }

  String ssid=server.arg("ssid");
  String pass=server.arg("pass");

  ssid.trim();

  if(ssid.length()<1 || ssid.length()>32 ||
     pass.length()>63) {

    server.send(
      400,
      "application/json",
      "{\"message\":\"Invalid Wi-Fi credentials\"}"
    );

    return;
  }

  disableNAPT();

  WiFi.disconnect(false);

  delay(100);

  WiFi.mode(WIFI_AP_STA);

  upstreamSSID=ssid;

  WiFi.begin(
    ssid.c_str(),
    pass.c_str()
  );

  connectPending=true;

  connectStarted=millis();

  connectionState="connecting";

  statusMessage="Connecting to "+ssid;

  server.send(
    200,
    "application/json",
    "{\"message\":\"Connection started\",\"conn_state\":\"connecting\"}"
  );
}

// ---------------- DISCONNECT ----------------

void handleDisconnect() {

  noCache();

  if(!authenticated()) {
    unauthorized();
    return;
  }

  connectPending=false;

  disableNAPT();

  WiFi.disconnect(false);

  WiFi.mode(WIFI_AP_STA);

  upstreamSSID="";

  connectionState="idle";

  statusMessage="Upstream disconnected. AP is active.";

  server.send(
    200,
    "application/json",
    "{\"message\":\"Upstream disconnected\"}"
  );
}

// ---------------- BLOCK DEVICE ----------------

void handleBlock() {

  noCache();

  if(!authenticated()) {
    unauthorized();
    return;
  }

  uint8_t mac[6];

  if(!parseMAC(server.arg("mac"),mac)) {

    server.send(
      400,
      "application/json",
      "{\"message\":\"Invalid MAC address\"}"
    );

    return;
  }

  if(isBlocked(mac)) {

    server.send(
      200,
      "application/json",
      "{\"message\":\"Device already blocked\"}"
    );

    return;
  }

  if(blockedCount>=MAX_BLOCKED) {

    server.send(
      400,
      "application/json",
      "{\"message\":\"Blocklist is full\"}"
    );

    return;
  }

  blockDevice(mac);

  server.send(
    200,
    "application/json",
    "{\"message\":\"Device added to blocklist and deauthentication requested\"}"
  );
}

// ---------------- UNBLOCK DEVICE ----------------

void handleUnblock() {

  noCache();

  if(!authenticated()) {
    unauthorized();
    return;
  }

  uint8_t mac[6];

  if(!parseMAC(server.arg("mac"),mac)) {

    server.send(
      400,
      "application/json",
      "{\"message\":\"Invalid MAC address\"}"
    );

    return;
  }

  if(!unblockDevice(mac)) {

    server.send(
      404,
      "application/json",
      "{\"message\":\"Device not found in blocklist\"}"
    );

    return;
  }

  server.send(
    200,
    "application/json",
    "{\"message\":\"Device unblocked successfully\"}"
  );
}

// ---------------- UPDATE AP ----------------

void handleAPUpdate() {

  noCache();

  if(!authenticated()) {
    unauthorized();
    return;
  }

  String ssid=server.arg("ssid");
  String pass=server.arg("pass");

  ssid.trim();

  if(ssid.length()<1 || ssid.length()>32 ||
     (pass.length()>0 && pass.length()<8) ||
     pass.length()>63) {

    server.send(
      400,
      "application/json",
      "{\"message\":\"Invalid AP settings\"}"
    );

    return;
  }

  apSSID=ssid;
  apPassword=pass;

  saveSettings();

  bool result=startAP();

  if(!result) {

    server.send(
      500,
      "application/json",
      "{\"message\":\"AP restart failed\"}"
    );

    return;
  }

  if(WiFi.status()==WL_CONNECTED) {
    configureClientDNS();
  }

  statusMessage="Access Point settings updated";

  server.send(
    200,
    "application/json",
    "{\"message\":\"AP updated. Reconnect using new credentials.\"}"
  );
}

// ---------------- ADMIN PASSWORD ----------------

void handleAdminPassword() {

  noCache();

  if(!authenticated()) {
    unauthorized();
    return;
  }

  String p=server.arg("pass");

  if(p.length()<8 || p.length()>32) {

    server.send(
      400,
      "application/json",
      "{\"message\":\"Password must be 8-32 characters\"}"
    );

    return;
  }

  adminPassword=p;

  saveSettings();

  server.send(
    200,
    "application/json",
    "{\"message\":\"Administrator password changed\"}"
  );
}

// ==========================================================
// SETUP
// ==========================================================

void setup() {

  Serial.begin(115200);

  delay(300);

  bootTime=millis();

  Serial.println();
  Serial.println("==================================");
  Serial.println(" CYBERRELAY ROUTER V3.0");
  Serial.println("==================================");

  Serial.printf(
    "Real Flash: %u bytes\n",
    ESP.getFlashChipRealSize()
  );

  Serial.printf(
    "Configured Flash: %u bytes\n",
    ESP.getFlashChipSize()
  );

  loadSettings();

  randomSeed(ESP.getCycleCount());

  WiFi.persistent(false);

  WiFi.setAutoReconnect(true);

  WiFi.setSleepMode(WIFI_NONE_SLEEP);

  WiFi.mode(WIFI_AP_STA);

  // Start AP

  if(startAP()) {

    Serial.println("AP STARTED");

    Serial.print("SSID: ");
    Serial.println(apSSID);

    Serial.print("IP: ");
    Serial.println(WiFi.softAPIP());

  } else {

    Serial.println("AP START FAILED");
  }

  // Register client connection event

  apConnectHandler=
    WiFi.onSoftAPModeStationConnected(
      onAPStationConnected
    );

  // Register routes

  server.on("/",HTTP_GET,handleRoot);

  server.on("/api/login",HTTP_POST,handleLogin);

  server.on("/api/status",HTTP_GET,handleStatus);

  server.on("/api/scan",HTTP_GET,handleScan);

  server.on("/api/sta",HTTP_POST,handleConnect);

  server.on(
    "/api/sta/disconnect",
    HTTP_POST,
    handleDisconnect
  );

  server.on(
    "/api/device/block",
    HTTP_POST,
    handleBlock
  );

  server.on(
    "/api/device/unblock",
    HTTP_POST,
    handleUnblock
  );

  server.on("/api/ap",HTTP_POST,handleAPUpdate);

  server.on(
    "/api/admin/pass",
    HTTP_POST,
    handleAdminPassword
  );

  server.onNotFound([]() {
    server.send(404,"text/plain","404 Not Found");
  });

  server.begin();

  Serial.println("WEB SERVER STARTED");

  Serial.println("Dashboard: http://192.168.77.1");

  Serial.println("Waiting for upstream Wi-Fi...");
}

// ==========================================================
// MAIN LOOP
// ==========================================================

void loop() {

  server.handleClient();

  // Handle delayed device deauthentication

  if(pendingDeauth) {

    noInterrupts();

    uint8_t mac[6];

    memcpy(mac,pendingMAC,6);

    pendingDeauth=false;

    interrupts();

    wifi_softap_deauth(mac);

    Serial.print("REJECTED BLOCKED CLIENT: ");
    Serial.println(macString(mac));
  }

  // Monitor upstream connection

  wl_status_t state=WiFi.status();

  if(state==WL_CONNECTED) {

    if(connectPending) {

      connectPending=false;

      Serial.println("UPSTREAM CONNECTED");

      Serial.print("STA IP: ");
      Serial.println(WiFi.localIP());

      Serial.print("GATEWAY: ");
      Serial.println(WiFi.gatewayIP());

      Serial.print("DNS: ");
      Serial.println(WiFi.dnsIP(0));
    }

    if(!naptActive) {
      enableNAPT();
    }

  } else {

    if(naptActive) {

      disableNAPT();

      Serial.println("UPSTREAM LOST - NAPT OFF");
    }

    if(
      connectPending &&
      millis()-connectStarted>CONNECT_TIMEOUT
    ) {

      connectPending=false;

      connectionState="failed";

      if(state==WL_NO_SSID_AVAIL) {

        statusMessage="SSID not found";

      } else if(state==WL_CONNECT_FAILED) {

        statusMessage="Authentication failed. Check password.";

      } else {

        statusMessage="Connection timeout. Check router signal.";
      }

      Serial.println(statusMessage);
    }
  }

  delay(1);
}
