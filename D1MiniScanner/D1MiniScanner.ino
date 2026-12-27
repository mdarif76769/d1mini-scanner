/*
  CYBERRELAY D1 MINI - ROUTER FIRMWARE V3.1
  Board: LOLIN(WEMOS) D1 R2 & mini (ESP8266)
  Recommended Core: ESP8266 Arduino Core 3.1.2
  Required lwIP: v2 Higher Bandwidth (or another LWIP_FEATURES build)
  IPv6: Disabled

  IMPORTANT: NAPT requires an ESP8266 core build with LWIP_FEATURES enabled.
  This sketch uses the official ESP8266 RangeExtender-NAPT API.
*/

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <EEPROM.h>
#include <lwip/napt.h>
#include <lwip/dns.h>
#include <user_interface.h>
#include <stddef.h>

#if !LWIP_FEATURES || LWIP_IPV6
#error "Select an ESP8266 lwIP v2 variant WITH features and disable IPv6. NAPT is unavailable in this build."
#endif

// ---------------- Configuration ----------------
#define NAPT_ENTRIES       1000
#define NAPT_PORTMAPS      10
#define EEPROM_SIZE        256
#define EEPROM_MAGIC       0xA5
#define MAX_BLOCKED        8
#define MAX_CLIENTS        4
#define CONNECT_TIMEOUT    30000UL
#define SESSION_TIMEOUT    1800000UL
#define RECONNECT_INTERVAL 12000UL

#define ADMIN_OFFSET       2
#define SSID_OFFSET        35
#define PASS_OFFSET        68
#define BLOCK_COUNT_OFFSET 132
#define BLOCK_LIST_OFFSET  133

const char DEFAULT_AP_SSID[] = "CyberRelay_D1Mini";
const char DEFAULT_AP_PASS[] = "12345678";
const char DEFAULT_ADMIN[]   = "admin123";

const IPAddress AP_IP(192,168,77,1);
const IPAddress AP_GW(192,168,77,1);
const IPAddress AP_MASK(255,255,255,0);

ESP8266WebServer server(80);

String apSSID, apPassword, adminPassword;
String upstreamSSID, statusMessage = "Router ready";
String connectionState = "idle";
String sessionToken;

bool apReady = false;
bool naptInitialized = false;
bool naptActive = false;
bool connectPending = false;
bool wasUpstreamConnected = false;

unsigned long connectStarted = 0;
unsigned long lastActivity = 0;
unsigned long bootTime = 0;
unsigned long lastReconnectAttempt = 0;

uint8_t blockedMACs[MAX_BLOCKED][6];
uint8_t blockedCount = 0;

volatile bool pendingDeauth = false;
uint8_t pendingMAC[6] = {0};
WiFiEventHandler apConnectHandler;

// ---------------- Utility ----------------
String macString(const uint8_t *m) {
  char b[18];
  snprintf(b, sizeof(b), "%02X:%02X:%02X:%02X:%02X:%02X",
           m[0],m[1],m[2],m[3],m[4],m[5]);
  return String(b);
}

bool parseMAC(String s, uint8_t *mac) {
  s.trim(); s.toUpperCase();
  unsigned int v[6];
  char tail;
  if (sscanf(s.c_str(), "%2x:%2x:%2x:%2x:%2x:%2x%c",
             &v[0],&v[1],&v[2],&v[3],&v[4],&v[5],&tail) != 6) return false;
  for (uint8_t i=0;i<6;i++) mac[i]=(uint8_t)v[i];
  return true;
}

bool sameMAC(const uint8_t *a, const uint8_t *b) {
  return memcmp(a,b,6)==0;
}

bool isBlocked(const uint8_t *mac) {
  for (uint8_t i=0;i<blockedCount;i++) if (sameMAC(mac,blockedMACs[i])) return true;
  return false;
}

String jsonEscape(const String &s) {
  String o; o.reserve(s.length()+8);
  for (size_t i=0;i<s.length();i++) {
    char c=s[i];
    if (c=='"') o += "\\\"";
    else if (c=='\\') o += "\\\\";
    else if (c=='\n') o += "\\n";
    else if (c=='\r') o += "\\r";
    else if ((uint8_t)c>=32) o += c;
  }
  return o;
}

String encryptionText(uint8_t e) {
  switch(e) {
    case ENC_TYPE_NONE: return "OPEN";
    case ENC_TYPE_WEP: return "WEP";
    case ENC_TYPE_TKIP: return "WPA";
    case ENC_TYPE_CCMP: return "WPA2";
    case ENC_TYPE_AUTO: return "WPA/WPA2";
    default: return "UNKNOWN";
  }
}

void sendJSON(int code, const String &body) {
  server.sendHeader("Cache-Control","no-store, no-cache, must-revalidate");
  server.sendHeader("Pragma","no-cache");
  server.sendHeader("X-Content-Type-Options","nosniff");
  server.send(code,"application/json",body);
}

bool authenticated() {
  String t=server.arg("t");
  if (!sessionToken.length() || t != sessionToken) return false;
  if (millis()-lastActivity > SESSION_TIMEOUT) {
    sessionToken="";
    return false;
  }
  lastActivity=millis();
  return true;
}

bool requireAuth() {
  if (authenticated()) return true;
  sendJSON(401,"{\"ok\":false,\"message\":\"Login required\"}");
  return false;
}

// ---------------- EEPROM settings ----------------
void saveSettings() {
  EEPROM.write(0,EEPROM_MAGIC);
  uint8_t len=(uint8_t)min((int)adminPassword.length(),32);
  EEPROM.write(ADMIN_OFFSET,len);
  for(uint8_t i=0;i<len;i++) EEPROM.write(ADMIN_OFFSET+1+i,adminPassword[i]);

  len=(uint8_t)min((int)apSSID.length(),32);
  EEPROM.write(SSID_OFFSET,len);
  for(uint8_t i=0;i<len;i++) EEPROM.write(SSID_OFFSET+1+i,apSSID[i]);

  len=(uint8_t)min((int)apPassword.length(),63);
  EEPROM.write(PASS_OFFSET,len);
  for(uint8_t i=0;i<len;i++) EEPROM.write(PASS_OFFSET+1+i,apPassword[i]);

  EEPROM.write(BLOCK_COUNT_OFFSET,blockedCount);
  for(uint8_t i=0;i<MAX_BLOCKED;i++)
    for(uint8_t j=0;j<6;j++) EEPROM.write(BLOCK_LIST_OFFSET+i*6+j,blockedMACs[i][j]);
  EEPROM.commit();
}

void loadSettings() {
  EEPROM.begin(EEPROM_SIZE);
  if (EEPROM.read(0)!=EEPROM_MAGIC) {
    apSSID=DEFAULT_AP_SSID; apPassword=DEFAULT_AP_PASS;
    adminPassword=DEFAULT_ADMIN; blockedCount=0;
    memset(blockedMACs,0,sizeof(blockedMACs));
    saveSettings(); return;
  }

  uint8_t len=EEPROM.read(ADMIN_OFFSET);
  adminPassword="";
  if(len>=4 && len<=32) for(uint8_t i=0;i<len;i++) adminPassword+=(char)EEPROM.read(ADMIN_OFFSET+1+i);
  if(adminPassword.length()<4) adminPassword=DEFAULT_ADMIN;

  len=EEPROM.read(SSID_OFFSET); apSSID="";
  if(len>=1 && len<=32) for(uint8_t i=0;i<len;i++) apSSID+=(char)EEPROM.read(SSID_OFFSET+1+i);
  if(!apSSID.length()) apSSID=DEFAULT_AP_SSID;

  len=EEPROM.read(PASS_OFFSET); apPassword="";
  if(len<=63) for(uint8_t i=0;i<len;i++) apPassword+=(char)EEPROM.read(PASS_OFFSET+1+i);
  if(apPassword.length()>0 && apPassword.length()<8) apPassword=DEFAULT_AP_PASS;

  blockedCount=EEPROM.read(BLOCK_COUNT_OFFSET);
  if(blockedCount>MAX_BLOCKED) blockedCount=0;
  for(uint8_t i=0;i<MAX_BLOCKED;i++)
    for(uint8_t j=0;j<6;j++) blockedMACs[i][j]=EEPROM.read(BLOCK_LIST_OFFSET+i*6+j);
}

// ---------------- AP and NAPT ----------------
bool startAP() {
  WiFi.mode(WIFI_AP_STA);
  if(!WiFi.softAPConfig(AP_IP,AP_GW,AP_MASK)) {
    Serial.println(F("softAPConfig failed"));
    return false;
  }
  bool ok;
  if(apPassword.length()>=8) ok=WiFi.softAP(apSSID.c_str(),apPassword.c_str(),1,false,MAX_CLIENTS);
  else ok=WiFi.softAP(apSSID.c_str(),nullptr,1,false,MAX_CLIENTS);
  apReady=ok;
  if(ok) {
    Serial.print(F("AP ready: ")); Serial.print(apSSID);
    Serial.print(F(" / IP: ")); Serial.println(WiFi.softAPIP());
  }
  return ok;
}

void configureClientDNS() {
  IPAddress dns=WiFi.dnsIP(0);
  if(dns==IPAddress(0,0,0,0)) dns=WiFi.dnsIP(1);
  if(dns==IPAddress(0,0,0,0)) dns=IPAddress(1,1,1,1);
  WiFi.softAPDhcpServer().setDns(dns);
  Serial.print(F("AP DHCP DNS: ")); Serial.println(dns);
}

bool enableNAPT() {
  if(WiFi.status()!=WL_CONNECTED || !apReady) return false;
  configureClientDNS();
  if(!naptInitialized) {
    err_t initResult=ip_napt_init(NAPT_ENTRIES,NAPT_PORTMAPS);
    Serial.printf("NAPT init result: %d (ERR_OK=%d)\n",(int)initResult,(int)ERR_OK);
    if(initResult!=ERR_OK) {
      connectionState="failed"; statusMessage="NAPT init failed; check lwIP build";
      return false;
    }
    naptInitialized=true;
  }
  err_t r=ip_napt_enable_no(SOFTAP_IF,1);
  Serial.printf("NAPT enable result: %d\n",(int)r);
  if(r!=ERR_OK) {
    connectionState="failed"; statusMessage="NAPT enable failed";
    naptActive=false; return false;
  }
  naptActive=true; connectionState="success";
  statusMessage="Internet relay active via "+WiFi.SSID();
  return true;
}

void disableNAPT() {
  if(naptActive) {
    ip_napt_enable_no(SOFTAP_IF,0);
    naptActive=false;
  }
}

// ---------------- Block list ----------------
bool blockDevice(const uint8_t *mac) {
  if(isBlocked(mac)) return true;
  if(blockedCount>=MAX_BLOCKED) return false;
  memcpy(blockedMACs[blockedCount],mac,6);
  blockedCount++;
  saveSettings();
  uint8_t copy[6]; memcpy(copy,mac,6);
  bool deauthOK=wifi_softap_deauth(copy);
  Serial.printf("Block %s; deauth=%s\n",macString(mac).c_str(),deauthOK?"ok":"requested");
  return true; // persistent deny-list is saved even if client was already gone
}

bool unblockDevice(const uint8_t *mac) {
  int found=-1;
  for(uint8_t i=0;i<blockedCount;i++) if(sameMAC(mac,blockedMACs[i])) {found=i;break;}
  if(found<0) return false;
  for(uint8_t i=found;i<blockedCount-1;i++) memcpy(blockedMACs[i],blockedMACs[i+1],6);
  blockedCount--; memset(blockedMACs[blockedCount],0,6);
  saveSettings(); return true;
}

void onAPStationConnected(const WiFiEventSoftAPModeStationConnected &event) {
  // Keep callback short. Deauthentication is performed from loop().
  if(isBlocked(event.mac)) {
    memcpy(pendingMAC,event.mac,6);
    pendingDeauth=true;
  }
}

// ---------------- Dashboard ----------------
const char HTML[] PROGMEM = R"HTML(
<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>CyberRelay | Router OS</title>
<style>
:root{--bg:#070b14;--panel:#101827;--panel2:#152238;--line:#263951;--cyan:#35d9ee;--blue:#568cff;--green:#42d392;--red:#ff657a;--amber:#ffc66d;--txt:#edf5ff;--muted:#8ea3bd}*{box-sizing:border-box}body{margin:0;background:radial-gradient(ellipse at 15% 0%,#10263a 0,transparent 42%),var(--bg);color:var(--txt);font:14px Inter,system-ui,Arial,sans-serif}button,input{font:inherit}button{border:1px solid transparent;border-radius:10px;padding:10px 14px;background:linear-gradient(110deg,var(--cyan),var(--blue));color:#06111d;font-weight:750;cursor:pointer}button:disabled{opacity:.5;cursor:wait}.secondary{background:#18283e;color:var(--cyan);border-color:#2a4663}.danger{background:#3b1c2a;color:#ffb2bd;border-color:#713044}.login{width:calc(100% - 28px);max-width:390px;margin:12vh auto;background:rgba(16,24,39,.96);border:1px solid var(--line);border-radius:22px;padding:26px;box-shadow:0 24px 70px #0009}.logo{font-size:23px;font-weight:900;letter-spacing:2px;color:var(--cyan)}.sub{color:var(--muted);font-size:12px;letter-spacing:1.5px}.login h1{text-align:center}.login button{width:100%;margin-top:16px}label{display:block;color:var(--muted);font-size:12px;margin:14px 0 7px}input{width:100%;padding:12px;background:#091321;color:var(--txt);border:1px solid var(--line);border-radius:10px;outline:none}input:focus{border-color:var(--cyan)}#app{display:none}.top{display:flex;justify-content:space-between;align-items:center;gap:12px;padding:15px 20px;background:#0d1725eF;border-bottom:1px solid var(--line);position:sticky;top:0;z-index:3;backdrop-filter:blur(14px)}.brand{display:flex;align-items:center;gap:12px}.mark{width:38px;height:38px;border-radius:12px;background:linear-gradient(135deg,#31dced,#3479ef);display:grid;place-items:center;color:#071421;font-weight:1000;font-size:18px}.brandname{font-weight:900;letter-spacing:1.5px;color:var(--cyan)}.muted{color:var(--muted);font-size:12px}.topactions{display:flex;align-items:center;gap:8px;flex-wrap:wrap}.badge{padding:7px 10px;border-radius:30px;background:#40202b;color:#ffacb8;font-size:11px;font-weight:800}.badge.on{background:#12392f;color:#80edbd}.layout{display:grid;grid-template-columns:218px minmax(0,1fr);min-height:calc(100vh - 69px)}aside{padding:15px 11px;background:#0a1320;border-right:1px solid var(--line)}.nav{display:block;width:100%;text-align:left;background:transparent;color:var(--muted);border:1px solid transparent;margin:4px 0;padding:12px}.nav.active,.nav:hover{background:#14283b;color:var(--cyan);border-color:#294761}main{padding:22px;min-width:0;max-width:1500px;width:100%;margin:auto}.page{display:none}.page.active{display:block}.heading{font-size:23px;margin:0 0 17px}.grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(160px,1fr));gap:13px}.card{background:linear-gradient(145deg,#121e30,#0e1726);border:1px solid var(--line);border-radius:16px;padding:17px;margin-bottom:14px;min-width:0;box-shadow:0 12px 30px #0002}.klabel{color:var(--muted);font-size:11px;letter-spacing:1.2px}.kvalue{font-size:23px;font-weight:850;color:var(--cyan);margin-top:9px;overflow-wrap:anywhere}.section{color:var(--cyan);font-size:15px;margin:0 0 15px}.status{padding:12px 14px;border:1px solid var(--line);border-radius:11px;background:#0b1727;color:var(--muted);overflow-wrap:anywhere}.status.good{border-color:#24674e;color:#8ce7ba}.status.bad{border-color:#713044;color:#ffabb8}.status.wait{border-color:#775a2c;color:#ffda98}.row{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:12px}.actions{display:flex;gap:8px;flex-wrap:wrap;margin-top:14px}.tablewrap{overflow:auto}table{width:100%;min-width:540px;border-collapse:collapse}th,td{text-align:left;padding:12px 9px;border-bottom:1px solid #24364b;font-size:12px}th{color:var(--cyan);font-weight:800}td{color:#d6e3f2}.small{font-size:11px;color:var(--muted)}.field{margin:12px 0}.info{display:grid;grid-template-columns:145px 1fr;gap:9px;padding:8px 0;border-bottom:1px solid #203147}.info span:first-child{color:var(--muted)}.info b{overflow-wrap:anywhere}.hidden{display:none!important}@media(max-width:720px){.layout{grid-template-columns:1fr}aside{display:flex;overflow-x:auto;border-right:0;border-bottom:1px solid var(--line);gap:5px;padding:8px}.nav{width:auto;white-space:nowrap;margin:0;padding:10px}main{padding:13px}.top{padding:12px}.row{grid-template-columns:1fr}.heading{font-size:20px}}
</style></head><body>
<div class="login" id="loginPanel"><h1><div class="logo">CYBERRELAY</div><div class="sub">D1 MINI ROUTER ADMINISTRATION</div></h1><label>Administrator password</label><input id="loginPass" type="password" placeholder="Enter admin password"><button id="loginBtn" onclick="login()">Unlock Router</button><p id="loginMsg" class="status" style="margin-top:14px">Secure session required</p><p class="small">Default first-boot password: admin123 — change it after login.</p></div>
<div id="app"><header class="top"><div class="brand"><div class="mark">CR</div><div><div class="brandname">CYBERRELAY</div><div class="sub">NETWORK CONTROL CENTER</div></div></div><div class="topactions"><span id="topStatus" class="badge">OFFLINE</span><button class="secondary" onclick="refreshAll()">Refresh</button><button class="danger" onclick="logout()">Logout</button></div></header>
<div class="layout"><aside><button class="nav active" data-page="overview">◈ Overview</button><button class="nav" data-page="internet">⌁ Internet</button><button class="nav" data-page="devices">▤ Devices</button><button class="nav" data-page="wireless">◉ Wireless</button><button class="nav" data-page="scanner">⌕ Wi-Fi Scanner</button><button class="nav" data-page="security">◇ Security</button><button class="nav" data-page="system">⚙ System</button></aside><main>
<section class="page active" id="overview"><h2 class="heading">Router Overview</h2><div class="grid"><div class="card"><div class="klabel">UPSTREAM INTERNET</div><div class="kvalue" id="internetKPI">OFFLINE</div></div><div class="card"><div class="klabel">NAPT ROUTING</div><div class="kvalue" id="naptKPI">DISABLED</div></div><div class="card"><div class="klabel">CONNECTED CLIENTS</div><div class="kvalue" id="clientKPI">0 / 4</div></div><div class="card"><div class="klabel">FREE HEAP</div><div class="kvalue" id="heapKPI">—</div></div></div><div class="card"><h3 class="section">Live Router Status</h3><div class="status" id="mainStatus">Loading router status…</div></div><div class="card"><h3 class="section">Network Interfaces</h3><div class="info"><span>LAN / AP IP</span><b id="lanIP">—</b></div><div class="info"><span>WAN / STA IP</span><b id="wanIP">—</b></div><div class="info"><span>Gateway</span><b id="wanGateway">—</b></div><div class="info"><span>DNS</span><b id="wanDNS">—</b></div><div class="info"><span>Upstream SSID</span><b id="wanSSID">—</b></div><div class="info"><span>Signal (RSSI)</span><b id="wanSignal">—</b></div></div></section>
<section class="page" id="internet"><h2 class="heading">Internet Connection</h2><div class="card"><h3 class="section">Connect to Main Router</h3><label>Upstream Wi-Fi SSID</label><input id="staSSID" maxlength="32" placeholder="Select from scanner or type SSID"><label>Wi-Fi Password</label><input id="staPassword" type="password" maxlength="63" placeholder="Main router password"><div class="actions"><button onclick="connectSTA()">Connect & Enable Repeater</button><button class="danger" onclick="disconnectSTA()">Disconnect</button></div><p id="internetMessage" class="status" style="margin-top:14px">Waiting for upstream connection</p><p class="small">After connecting, reconnect client devices to CyberRelay Wi-Fi if DHCP/DNS settings were updated.</p></div></section>
<section class="page" id="devices"><h2 class="heading">Connected Devices</h2><div class="card"><h3 class="section">Live AP Client List</h3><p class="small">Client IP and MAC are read from the ESP8266 SoftAP station table.</p><div class="tablewrap"><table><thead><tr><th>#</th><th>MAC ADDRESS</th><th>IP ADDRESS</th><th>SECURITY</th><th>ACTION</th></tr></thead><tbody id="deviceRows"><tr><td colspan="5">Loading…</td></tr></tbody></table></div></div></section>
<section class="page" id="wireless"><h2 class="heading">Wireless Settings</h2><div class="card"><h3 class="section">Repeater Access Point</h3><label>Extended Wi-Fi Name</label><input id="apSSID" maxlength="32"><label>New Wi-Fi Password (8+ characters; leave blank to keep current)</label><input id="apPassword" type="password" maxlength="63" placeholder="Leave blank to keep current password"><div class="actions"><button onclick="saveAP()">Save & Restart AP</button></div><p id="apMessage" class="status" style="margin-top:14px">Current access point settings</p></div></section>
<section class="page" id="scanner"><h2 class="heading">Wi-Fi Analyzer</h2><div class="card"><button onclick="scanWiFi()">Scan Nearby Networks</button><p class="small">Scanning briefly interrupts Wi-Fi airtime; the AP remains configured.</p><div class="tablewrap" style="margin-top:14px"><table><thead><tr><th>SSID</th><th>CHANNEL</th><th>SECURITY</th><th>SIGNAL</th><th>ACTION</th></tr></thead><tbody id="scanRows"><tr><td colspan="5">Press scan to discover networks</td></tr></tbody></table></div></div></section>
<section class="page" id="security"><h2 class="heading">Security Center</h2><div class="card"><h3 class="section">Persistent MAC Blocklist</h3><p class="small">Blocked MAC addresses are saved in EEPROM and rejected when they attempt to join the AP. Maximum entries: 8.</p><div class="tablewrap"><table><thead><tr><th>#</th><th>BLOCKED MAC</th><th>ACTION</th></tr></thead><tbody id="blockedRows"><tr><td colspan="3">Loading…</td></tr></tbody></table></div></div><div class="card"><h3 class="section">Administrator Password</h3><label>New password (8–32 characters)</label><input id="adminNewPassword" type="password" maxlength="32"><button style="margin-top:14px" onclick="changeAdmin()">Update Password</button></div></section>
<section class="page" id="system"><h2 class="heading">System Information</h2><div class="card"><div class="info"><span>Board</span><b>ESP8266 D1 Mini</b></div><div class="info"><span>Firmware</span><b>CyberRelay V3.1</b></div><div class="info"><span>AP IP</span><b id="systemIP">—</b></div><div class="info"><span>AP MAC</span><b id="apMAC">—</b></div><div class="info"><span>STA MAC</span><b id="staMAC">—</b></div><div class="info"><span>Flash Size</span><b id="flashSize">—</b></div><div class="info"><span>Free Heap</span><b id="systemHeap">—</b></div><div class="info"><span>Uptime</span><b id="uptime">—</b></div><div class="info"><span>NAPT table</span><b>1000 entries / 10 port maps</b></div><div class="info"><span>Maximum AP clients</span><b>4</b></div></div></section>
</main></div></div>
<script>
let token='',scanResults=[],refreshBusy=false;
const $=id=>document.getElementById(id);
function esc(s){return String(s??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));}
function req(method,url,data,cb,timeout=25000){const x=new XMLHttpRequest();x.open(method,url,true);x.timeout=timeout;if(method==='POST')x.setRequestHeader('Content-Type','application/x-www-form-urlencoded');x.onreadystatechange=()=>{if(x.readyState!==4)return;if(x.status===401){token='';sessionStorage.removeItem('cr_token');$('app').style.display='none';$('loginPanel').style.display='block';$('loginMsg').textContent='Session expired. Login again.';return;}if(x.status>=200&&x.status<300){try{cb(null,JSON.parse(x.responseText));}catch(e){cb('Invalid server response');}}else cb('HTTP '+x.status);};x.onerror=()=>cb('Connection error');x.ontimeout=()=>cb('Request timed out');x.send(data||null);}
function post(url,obj,cb,timeout){obj.t=token;const body=Object.keys(obj).map(k=>encodeURIComponent(k)+'='+encodeURIComponent(obj[k])).join('&');req('POST',url,body,cb,timeout);}
function login(){const p=$('loginPass').value;if(!p){$('loginMsg').textContent='Password required';return;}const b=$('loginBtn');b.disabled=true;b.textContent='Authenticating…';req('POST','/api/login','pass='+encodeURIComponent(p),(e,d)=>{b.disabled=false;b.textContent='Unlock Router';if(e){$('loginMsg').textContent=e;return;}if(d.ok){token=d.token;sessionStorage.setItem('cr_token',token);$('loginPanel').style.display='none';$('app').style.display='block';refreshAll();}else $('loginMsg').textContent=d.message||'Login failed';});}
$('loginPass').addEventListener('keydown',e=>{if(e.key==='Enter')login();});
function logout(){token='';sessionStorage.removeItem('cr_token');$('app').style.display='none';$('loginPanel').style.display='block';$('loginPass').value='';}
document.querySelectorAll('.nav').forEach(b=>b.addEventListener('click',()=>{document.querySelectorAll('.nav').forEach(n=>n.classList.remove('active'));document.querySelectorAll('.page').forEach(p=>p.classList.remove('active'));b.classList.add('active');$(b.dataset.page).classList.add('active');if(b.dataset.page==='devices'||b.dataset.page==='security')refreshAll();}));
function setStatus(el,msg,cls=''){el.textContent=msg;el.className='status '+cls;}
function refreshAll(){if(!token||refreshBusy)return;refreshBusy=true;req('GET','/api/status?t='+encodeURIComponent(token),null,(e,d)=>{refreshBusy=false;if(e||!d)return;$('internetKPI').textContent=d.sta_connected?'ONLINE':'OFFLINE';$('naptKPI').textContent=d.napt_enabled?'ACTIVE':'OFF';$('clientKPI').textContent=d.clients.length+' / 4';$('heapKPI').textContent=(d.heap/1024).toFixed(1)+' KB';setStatus($('mainStatus'),d.message,d.napt_enabled?'good':d.conn_state==='connecting'?'wait':d.conn_state==='failed'?'bad':'');$('topStatus').textContent=d.napt_enabled?'INTERNET ONLINE':d.sta_connected?'STA CONNECTED':'OFFLINE';$('topStatus').className='badge '+(d.napt_enabled?'on':'');$('lanIP').textContent=d.ap_ip;$('wanIP').textContent=d.sta_ip;$('wanGateway').textContent=d.gateway;$('wanDNS').textContent=d.dns;$('wanSSID').textContent=d.sta_ssid||'—';$('wanSignal').textContent=d.sta_connected?d.rssi+' dBm':'—';$('systemIP').textContent=d.ap_ip;$('apMAC').textContent=d.ap_mac;$('staMAC').textContent=d.sta_mac;$('flashSize').textContent=(d.flash/1048576).toFixed(1)+' MB';$('systemHeap').textContent=d.heap+' bytes';$('uptime').textContent=d.uptime+' seconds';if(document.activeElement!==$('apSSID'))$('apSSID').value=d.ap_ssid;renderClients(d.clients);renderBlocked(d.blocked);if(d.conn_state==='connecting'||d.conn_state==='failed'||d.napt_enabled)setStatus($('internetMessage'),d.message,d.napt_enabled?'good':d.conn_state==='failed'?'bad':'wait');});}
function renderClients(a){let h='';if(!a.length)h='<tr><td colspan="5">No connected devices</td></tr>';a.forEach((c,i)=>{h+='<tr><td>'+(i+1)+'</td><td>'+esc(c.mac)+'</td><td>'+esc(c.ip)+'</td><td><span class="badge '+(c.blocked?'':'on')+'">'+(c.blocked?'BLOCKED':'ALLOWED')+'</span></td><td><button class="danger" data-block="'+esc(c.mac)+'">Block</button></td></tr>';});$('deviceRows').innerHTML=h;}
function renderBlocked(a){let h='';if(!a.length)h='<tr><td colspan="3">No blocked devices</td></tr>';a.forEach((m,i)=>h+='<tr><td>'+(i+1)+'</td><td>'+esc(m)+'</td><td><button class="secondary" data-unblock="'+esc(m)+'">Unblock</button></td></tr>');$('blockedRows').innerHTML=h;}
$('deviceRows').addEventListener('click',e=>{const m=e.target.dataset.block;if(!m)return;if(!confirm('Block '+m+'?'))return;post('/api/device/block',{mac:m},(err,d)=>{setStatus($('mainStatus'),err||d.message,err?'bad':'');refreshAll();});});
$('blockedRows').addEventListener('click',e=>{const m=e.target.dataset.unblock;if(!m)return;post('/api/device/unblock',{mac:m},(err,d)=>{setStatus($('mainStatus'),err||d.message,err?'bad':'');refreshAll();});});
function connectSTA(){const ssid=$('staSSID').value.trim(),pass=$('staPassword').value;if(!ssid){setStatus($('internetMessage'),'SSID is required','bad');return;}setStatus($('internetMessage'),'Connecting to '+ssid+'…','wait');post('/api/sta',{ssid,pass},(e,d)=>{setStatus($('internetMessage'),e||d.message,e?'bad':'wait');refreshAll();});}
function disconnectSTA(){if(!confirm('Disconnect from the main router?'))return;post('/api/sta/disconnect',{},(e,d)=>{setStatus($('internetMessage'),e||d.message,e?'bad':'');refreshAll();});}
function saveAP(){const ssid=$('apSSID').value.trim(),pass=$('apPassword').value;if(!ssid||ssid.length>32||(pass.length>0&&pass.length<8)||pass.length>63){setStatus($('apMessage'),'Invalid SSID or password. Password must be blank or 8–63 characters.','bad');return;}if(!confirm('Apply new AP settings? Connected clients will be disconnected.'))return;post('/api/ap',{ssid,pass},(e,d)=>{setStatus($('apMessage'),e||d.message,e?'bad':'good');$('apPassword').value='';refreshAll();});}
function changeAdmin(){const p=$('adminNewPassword').value;if(p.length<8||p.length>32){alert('Password must be 8–32 characters');return;}post('/api/admin/pass',{pass:p},(e,d)=>{alert(e||d.message);$('adminNewPassword').value='';});}
function scanWiFi(){$('scanRows').innerHTML='<tr><td colspan="5">Scanning…</td></tr>';req('GET','/api/scan?t='+encodeURIComponent(token),null,(e,d)=>{if(e||!d){$('scanRows').innerHTML='<tr><td colspan="5">Scan failed: '+esc(e)+'</td></tr>';return;}scanResults=d.networks||[];let h='';scanResults.forEach((n,i)=>{h+='<tr><td>'+esc(n.ssid||'[Hidden]')+'</td><td>'+n.channel+'</td><td>'+esc(n.enc)+'</td><td>'+n.rssi+' dBm</td><td><button class="secondary" data-use="'+i+'">Select</button></td></tr>';});$('scanRows').innerHTML=h||'<tr><td colspan="5">No networks found</td></tr>';},35000);}
$('scanRows').addEventListener('click',e=>{const i=e.target.dataset.use;if(i===undefined)return;$('staSSID').value=scanResults[Number(i)].ssid;document.querySelector('[data-page="internet"]').click();});
setInterval(()=>{if(token&&document.visibilityState==='visible')refreshAll();},4000);
token=sessionStorage.getItem('cr_token')||'';if(token){$('loginPanel').style.display='none';$('app').style.display='block';refreshAll();}
</script></body></html>
)HTML";

// ---------------- HTTP handlers ----------------
void handleRoot() {
  server.sendHeader("Cache-Control","no-store");
  server.send_P(200,"text/html",HTML);
}

void handleLogin() {
  String p=server.arg("pass");
  if(p.length() && p==adminPassword) {
    sessionToken=String(ESP.getChipId(),HEX)+String(ESP.getCycleCount(),HEX)+String(random(100000,999999),HEX);
    lastActivity=millis();
    sendJSON(200,"{\"ok\":true,\"token\":\""+sessionToken+"\"}");
  } else sendJSON(200,"{\"ok\":false,\"message\":\"Wrong password\"}");
}

void handleStatus() {
  if(!requireAuth()) return;
  bool connected=(WiFi.status()==WL_CONNECTED);
  String clients="[";
  struct station_info *info=wifi_softap_get_station_info();
  bool first=true;
  while(info) {
    if(!first) clients+=",";
    String mac=macString(info->bssid);
    IPAddress ip((uint32_t)info->ip.addr);
    clients+="{\"mac\":\""+mac+"\",\"ip\":\""+ip.toString()+"\",\"blocked\":"+(isBlocked(info->bssid)?"true":"false")+"}";
    first=false;
    info=STAILQ_NEXT(info,next);
  }
  wifi_softap_free_station_info();
  clients+="]";

  String blocked="[";
  for(uint8_t i=0;i<blockedCount;i++){if(i)blocked+=",";blocked+="\""+macString(blockedMACs[i])+"\"";}
  blocked+="]";

  IPAddress dns=connected?WiFi.dnsIP(0):IPAddress(0,0,0,0);
  if(connected && dns==IPAddress(0,0,0,0)) dns=WiFi.dnsIP(1);
  String j="{";
  j+="\"sta_connected\":"+(connected?String("true"):String("false"));
  j+=",\"napt_enabled\":"+(naptActive?String("true"):String("false"));
  j+=",\"conn_state\":\""+connectionState+"\"";
  j+=",\"message\":\""+jsonEscape(statusMessage)+"\"";
  j+=",\"sta_ssid\":\""+jsonEscape(connected?WiFi.SSID():upstreamSSID)+"\"";
  j+=",\"sta_ip\":\""+(connected?WiFi.localIP().toString():String("0.0.0.0"))+"\"";
  j+=",\"gateway\":\""+(connected?WiFi.gatewayIP().toString():String("0.0.0.0"))+"\"";
  j+=",\"dns\":\""+dns.toString()+"\"";
  j+=",\"rssi\":"+(connected?String(WiFi.RSSI()):String("0"));
  j+=",\"ap_ip\":\""+WiFi.softAPIP().toString()+"\"";
  j+=",\"ap_ssid\":\""+jsonEscape(apSSID)+"\"";
  j+=",\"ap_mac\":\""+WiFi.softAPmacAddress()+"\"";
  j+=",\"sta_mac\":\""+WiFi.macAddress()+"\"";
  j+=",\"heap\":"+String(ESP.getFreeHeap());
  j+=",\"flash\":"+String(ESP.getFlashChipRealSize());
  j+=",\"uptime\":"+String((millis()-bootTime)/1000);
  j+=",\"clients\":"+clients+",\"blocked\":"+blocked+"}";
  sendJSON(200,j);
}

void handleScan() {
  if(!requireAuth()) return;
  int n=WiFi.scanNetworks(false,true);
  if(n<0){sendJSON(500,"{\"networks\":[],\"message\":\"Scan failed\"}");return;}
  String j="{\"networks\":[";
  for(int i=0;i<n;i++){
    if(i)j+=",";
    j+="{\"ssid\":\""+jsonEscape(WiFi.SSID(i))+"\",\"channel\":"+String(WiFi.channel(i))+",\"rssi\":"+String(WiFi.RSSI(i))+",\"enc\":\""+encryptionText(WiFi.encryptionType(i))+"\"}";
  }
  j+="]}";
  WiFi.scanDelete();
  sendJSON(200,j);
}

void handleConnect() {
  if(!requireAuth()) return;
  String ssid=server.arg("ssid"), pass=server.arg("pass"); ssid.trim();
  if(ssid.length()<1||ssid.length()>32||pass.length()>63){sendJSON(400,"{\"message\":\"Invalid Wi-Fi credentials\"}");return;}
  disableNAPT();
  WiFi.mode(WIFI_AP_STA);
  WiFi.disconnect(false);
  delay(80);
  upstreamSSID=ssid;
  connectionState="connecting"; statusMessage="Connecting to "+ssid;
  connectPending=true; connectStarted=millis();
  WiFi.begin(ssid.c_str(),pass.c_str());
  sendJSON(200,"{\"ok\":true,\"message\":\"Connection started. Wait for status to become ONLINE.\"}");
}

void handleDisconnect() {
  if(!requireAuth()) return;
  connectPending=false; disableNAPT();
  WiFi.disconnect(false);
  WiFi.mode(WIFI_AP_STA);
  upstreamSSID=""; connectionState="idle"; statusMessage="Upstream disconnected; AP remains active";
  wasUpstreamConnected=false;
  sendJSON(200,"{\"ok\":true,\"message\":\"Upstream disconnected; AP is still running\"}");
}

void handleBlock() {
  if(!requireAuth()) return;
  uint8_t mac[6];
  if(!parseMAC(server.arg("mac"),mac)){sendJSON(400,"{\"message\":\"Invalid MAC address\"}");return;}
  if(isBlocked(mac)){sendJSON(200,"{\"message\":\"Device is already blocked\"}");return;}
  if(blockedCount>=MAX_BLOCKED){sendJSON(400,"{\"message\":\"Blocklist full (8 entries)\"}");return;}
  blockDevice(mac);
  sendJSON(200,"{\"message\":\"MAC saved to persistent blocklist; deauthentication requested\"}");
}

void handleUnblock() {
  if(!requireAuth()) return;
  uint8_t mac[6];
  if(!parseMAC(server.arg("mac"),mac)){sendJSON(400,"{\"message\":\"Invalid MAC address\"}");return;}
  if(!unblockDevice(mac)){sendJSON(404,"{\"message\":\"MAC not found\"}");return;}
  sendJSON(200,"{\"message\":\"Device removed from blocklist\"}");
}

void handleAPUpdate() {
  if(!requireAuth()) return;
  String ssid=server.arg("ssid"), pass=server.arg("pass"); ssid.trim();
  if(ssid.length()<1||ssid.length()>32||(pass.length()>0&&pass.length()<8)||pass.length()>63){sendJSON(400,"{\"message\":\"SSID must be 1-32 chars; password blank or 8-63 chars\"}");return;}
  apSSID=ssid;
  // Empty password from the UI means keep the existing password, not make an open AP.
  if(pass.length()) apPassword=pass;
  saveSettings();
  bool ok=startAP();
  if(!ok){sendJSON(500,"{\"message\":\"AP restart failed\"}");return;}
  if(WiFi.status()==WL_CONNECTED) configureClientDNS();
  sendJSON(200,"{\"message\":\"AP settings saved. Reconnect clients using the updated SSID/password.\"}");
}

void handleAdminPassword() {
  if(!requireAuth()) return;
  String p=server.arg("pass");
  if(p.length()<8||p.length()>32){sendJSON(400,"{\"message\":\"Password must be 8-32 characters\"}");return;}
  adminPassword=p; saveSettings();
  sessionToken="";
  sendJSON(200,"{\"message\":\"Admin password updated. Log in again with the new password.\"}");
}

// ---------------- Setup / loop ----------------
void setup() {
  Serial.begin(115200); delay(250); bootTime=millis();
  Serial.println(); Serial.println(F("=== CYBERRELAY D1 MINI V3.1 ==="));
  Serial.printf("Core: %s | Flash: %u | Heap: %u\n", ESP.getCoreVersion().c_str(), ESP.getFlashChipRealSize(), ESP.getFreeHeap());
  loadSettings();
  randomSeed(ESP.getCycleCount());
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.mode(WIFI_AP_STA);
  startAP();

  apConnectHandler=WiFi.onSoftAPModeStationConnected(onAPStationConnected);

  server.on("/",HTTP_GET,handleRoot);
  server.on("/api/login",HTTP_POST,handleLogin);
  server.on("/api/status",HTTP_GET,handleStatus);
  server.on("/api/scan",HTTP_GET,handleScan);
  server.on("/api/sta",HTTP_POST,handleConnect);
  server.on("/api/sta/disconnect",HTTP_POST,handleDisconnect);
  server.on("/api/device/block",HTTP_POST,handleBlock);
  server.on("/api/device/unblock",HTTP_POST,handleUnblock);
  server.on("/api/ap",HTTP_POST,handleAPUpdate);
  server.on("/api/admin/pass",HTTP_POST,handleAdminPassword);
  server.onNotFound([](){server.send(404,"text/plain","404 Not Found");});
  server.begin();
  Serial.print(F("Dashboard: http://")); Serial.println(WiFi.softAPIP());
  Serial.println(F("Default AP password: 12345678 | Default admin password: admin123"));
}

void loop() {
  server.handleClient();

  if(pendingDeauth) {
    uint8_t mac[6];
    noInterrupts(); memcpy(mac,pendingMAC,6); pendingDeauth=false; interrupts();
    if(isBlocked(mac)) {
      wifi_softap_deauth(mac);
      Serial.print(F("Rejected blocked client: ")); Serial.println(macString(mac));
    }
  }

  wl_status_t s=WiFi.status();
  if(s==WL_CONNECTED) {
    if(!wasUpstreamConnected) {
      wasUpstreamConnected=true;
      connectPending=false;
      Serial.print(F("STA connected. IP: ")); Serial.println(WiFi.localIP());
      Serial.print(F("Gateway: ")); Serial.println(WiFi.gatewayIP());
      Serial.print(F("DNS: ")); Serial.println(WiFi.dnsIP(0));
      configureClientDNS();
    }
    if(!naptActive) enableNAPT();
  } else {
    if(wasUpstreamConnected) {
      wasUpstreamConnected=false; disableNAPT();
      connectionState="reconnecting"; statusMessage="Upstream lost; waiting for automatic reconnect";
      Serial.println(F("Upstream lost; NAPT disabled"));
    }
    if(connectPending && millis()-connectStarted>CONNECT_TIMEOUT) {
      connectPending=false; connectionState="failed";
      if(s==WL_NO_SSID_AVAIL) statusMessage="SSID not found";
      else if(s==WL_CONNECT_FAILED) statusMessage="Authentication failed; check password";
      else statusMessage="Connection timeout; check signal and credentials";
      Serial.println(statusMessage);
    }
    if(upstreamSSID.length() && !connectPending && millis()-lastReconnectAttempt>RECONNECT_INTERVAL && connectionState!="failed") {
      lastReconnectAttempt=millis();
      WiFi.reconnect();
    }
  }
  delay(1);
}
