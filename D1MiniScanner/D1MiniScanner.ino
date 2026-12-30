#include <Adafruit_GFX.h>
#include <Adafruit_NeoMatrix.h>
#include <Adafruit_NeoPixel.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <WebSocketsServer.h>

// ================= Wi-Fi AP Config =================
const char* WIFI_SSID = "OMNI BOT";
const char* WIFI_PASS = "123456789";

// ================= Hardware Pins =================
#define MATRIX_PIN D2
#define MATRIX_W   4
#define MATRIX_H   4

#define AIN1 D7
#define AIN2 D8
#define BIN1 D5
#define BIN2 D6
#define AIN3 D3
#define AIN4 D4

// ================= Objects =================
Adafruit_NeoMatrix matrix = Adafruit_NeoMatrix(
  MATRIX_W, MATRIX_H, MATRIX_PIN,
  NEO_MATRIX_BOTTOM + NEO_MATRIX_LEFT + NEO_MATRIX_COLUMNS + NEO_MATRIX_ZIGZAG,
  NEO_GRB + NEO_KHZ800
);

ESP8266WebServer server(80);
WebSocketsServer webSocket(81);

// ================= State =================
volatile char currentCmd = 'S';
const char* activeLabel = "IDLE";
unsigned long lastCmdTime = 0;
const unsigned long CMD_TIMEOUT_MS = 1800; // সেফটি অটো-স্টপ

unsigned long lastFaceTick = 0;
const unsigned long FACE_TICK_MS = 140;
int scrollX = MATRIX_W;
uint8_t colorIdx = 0;

// ================= Web UI (Cyberpunk Robot Deck) =================
static const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0, maximum-scale=1.0, user-scalable=no">
  <title>OMNI BOT // Control Deck</title>
  <style>
    :root {
      --bg: #070b14;
      --panel: #0f172a;
      --cyan: #00f5d4;
      --purple: #9b5de5;
      --pink: #f15bb5;
      --amber: #fee440;
      --text: #e2e8f0;
    }
    * { box-sizing: border-box; user-select: none; -webkit-tap-highlight-color: transparent; }
    body {
      margin: 0;
      padding: 16px;
      background: radial-gradient(circle at top, #131c31, var(--bg) 70%);
      color: var(--text);
      font-family: system-ui, -apple-system, Segoe UI, Roboto, sans-serif;
      display: flex;
      justify-content: center;
    }
    .deck {
      width: 100%;
      max-width: 440px;
      background: var(--panel);
      border: 1px solid rgba(0, 245, 212, 0.25);
      border-radius: 18px;
      padding: 16px;
      box-shadow: 0 0 30px rgba(0, 245, 212, 0.08);
    }
    .header {
      display: flex;
      justify-content: space-between;
      align-items: center;
      margin-bottom: 12px;
    }
    .title {
      font-weight: 800;
      letter-spacing: 1.5px;
      color: var(--cyan);
      font-size: 18px;
    }
    .badge {
      font-size: 12px;
      padding: 4px 10px;
      border-radius: 999px;
      background: rgba(241, 91, 181, 0.16);
      border: 1px solid var(--pink);
      color: #ffd6ee;
    }
    .badge.ok {
      background: rgba(0, 245, 212, 0.16);
      border-color: var(--cyan);
      color: var(--cyan);
    }
    .telemetry {
      display: flex;
      justify-content: space-between;
      font-size: 12px;
      color: #94a3b8;
      background: #080d1a;
      padding: 8px 12px;
      border-radius: 10px;
      margin-bottom: 14px;
    }
    .grid-3 {
      display: grid;
      grid-template-columns: repeat(3, 1fr);
      gap: 10px;
      margin-bottom: 12px;
    }
    .grid-2 {
      display: grid;
      grid-template-columns: repeat(2, 1fr);
      gap: 10px;
      margin-bottom: 12px;
    }
    button {
      border: 1px solid rgba(255,255,255,0.12);
      border-radius: 12px;
      padding: 15px 8px;
      font-size: 14px;
      font-weight: 700;
      color: #070b14;
      cursor: pointer;
      transition: transform 0.08s ease;
    }
    button:active { transform: scale(0.95); }
    .move { background: var(--cyan); }
    .stop { background: var(--pink); color: #fff; }
    .diag { background: var(--purple); color: #fff; }
    .spin { background: var(--amber); }
    .hint {
      text-align: center;
      font-size: 11px;
      color: #64748b;
      margin-top: 6px;
    }
  </style>
</head>
<body>
  <div class="deck">
    <div class="header">
      <div class="title">OMNI BOT</div>
      <div id="conn" class="badge">OFFLINE</div>
    </div>
    <div class="telemetry">
      <span>MODE: <strong id="mode">IDLE</strong></span>
      <span>CMD: <strong id="cmd">S</strong></span>
    </div>

    <div class="grid-3">
      <div></div>
      <button class="move" data-cmd="F">FWD</button>
      <div></div>

      <button class="move" data-cmd="L">LEFT</button>
      <button class="stop" data-cmd="S">STOP</button>
      <button class="move" data-cmd="R">RIGHT</button>

      <div></div>
      <button class="move" data-cmd="B">BACK</button>
      <div></div>
    </div>

    <div class="grid-2">
      <button class="diag" data-cmd="a">FWD-LEFT</button>
      <button class="diag" data-cmd="b">FWD-RIGHT</button>
      <button class="diag" data-cmd="c">BACK-RIGHT</button>
      <button class="diag" data-cmd="d">BACK-LEFT</button>
    </div>

    <div class="grid-3">
      <button class="spin" data-cmd="o">CCW</button>
      <div></div>
      <button class="spin" data-cmd="f">CW</button>
    </div>

    <div class="hint">Hold to move • Auto-stop safety enabled</div>
  </div>

  <script>
    let ws;
    let activeTimer = null;
    const connEl = document.getElementById('conn');
    const modeEl = document.getElementById('mode');
    const cmdEl = document.getElementById('cmd');

    function connectWS() {
      const host = location.hostname || '192.168.4.1';
      ws = new WebSocket('ws://' + host + ':81/');
      ws.onopen = () => {
        connEl.textContent = 'ONLINE';
        connEl.classList.add('ok');
      };
      ws.onclose = () => {
        connEl.textContent = 'OFFLINE';
        connEl.classList.remove('ok');
        setTimeout(connectWS, 1200);
      };
      ws.onmessage = (ev) => {
        cmdEl.textContent = ev.data;
        modeEl.textContent = ev.data === 'S' ? 'IDLE' : 'ACTIVE';
      };
    }

    function sendCmd(c) {
      cmdEl.textContent = c;
      modeEl.textContent = c === 'S' ? 'IDLE' : 'ACTIVE';
      if (ws && ws.readyState === WebSocket.OPEN) {
        ws.send(c);
      }
    }

    document.querySelectorAll('button[data-cmd]').forEach(btn => {
      const cmd = btn.dataset.cmd;
      const startMove = (e) => {
        e.preventDefault();
        sendCmd(cmd);
        if (cmd !== 'S') {
          clearInterval(activeTimer);
          activeTimer = setInterval(() => sendCmd(cmd), 350);
        }
      };
      const stopMove = (e) => {
        e.preventDefault();
        clearInterval(activeTimer);
        if (cmd !== 'S') sendCmd('S');
      };

      btn.addEventListener('pointerdown', startMove);
      btn.addEventListener('pointerup', stopMove);
      btn.addEventListener('pointerleave', stopMove);
      btn.addEventListener('pointercancel', stopMove);
    });

    connectWS();
  </script>
</body>
</html>
)rawliteral";

// ================= Motor Helpers =================
void writeMotors(uint8_t a1, uint8_t a2, uint8_t b1, uint8_t b2, uint8_t a3, uint8_t a4) {
  digitalWrite(AIN1, a1);
  digitalWrite(AIN2, a2);
  digitalWrite(BIN1, b1);
  digitalWrite(BIN2, b2);
  digitalWrite(AIN3, a3);
  digitalWrite(AIN4, a4);
}

void applyDrive(char cmd) {
  switch (cmd) {
    case 'F': activeLabel = "FORWARD";  writeMotors(HIGH, LOW,  HIGH, LOW,  LOW,  LOW);  break;
    case 'B': activeLabel = "BACKWARD"; writeMotors(LOW,  HIGH, LOW,  HIGH, LOW,  LOW);  break;
    case 'L': activeLabel = "LEFT";     writeMotors(HIGH, LOW,  LOW,  HIGH, HIGH, LOW);  break;
    case 'R': activeLabel = "RIGHT";    writeMotors(LOW,  HIGH, HIGH, LOW,  LOW,  HIGH); break;
    case 'o': activeLabel = "SPIN-CCW"; writeMotors(HIGH, LOW,  LOW,  HIGH, LOW,  HIGH); break;
    case 'f': activeLabel = "SPIN-CW";  writeMotors(LOW,  HIGH, HIGH, LOW,  HIGH, LOW);  break;
    case 'a': activeLabel = "FWD-L";    writeMotors(HIGH, LOW,  LOW,  LOW,  HIGH, LOW);  break;
    case 'b': activeLabel = "FWD-R";    writeMotors(LOW,  LOW,  HIGH, LOW,  LOW,  HIGH); break;
    case 'c': activeLabel = "BACK-R";   writeMotors(LOW,  HIGH, LOW,  LOW,  LOW,  HIGH); break;
    case 'd': activeLabel = "BACK-L";   writeMotors(LOW,  LOW,  LOW,  HIGH, HIGH, LOW);  break;
    case 'S':
    default:  activeLabel = "IDLE";     writeMotors(LOW,  LOW,  LOW,  LOW,  LOW,  LOW);  break;
  }
}

// ================= Matrix Face Renderer =================
uint16_t faceColor() {
  switch (currentCmd) {
    case 'S': return matrix.Color(0, 245, 212);   // Cyan (Idle)
    case 'o':
    case 'f': return matrix.Color(255, 210, 0);   // Amber (Spin)
    default:  return matrix.Color(255, 60, 175);  // Neon Pink (Move)
  }
}

void updateMatrixFace() {
  unsigned long now = millis();
  if (now - lastFaceTick < FACE_TICK_MS) return;
  lastFaceTick = now;

  const char* glyph = (currentCmd == 'S') ? "---" : (currentCmd == 'o' || currentCmd == 'f') ? "ooo" : "^^^";
  int yPos = (currentCmd == 'S') ? -1 : 1;

  matrix.fillScreen(0);
  matrix.setTextColor(faceColor());
  matrix.setCursor(scrollX, yPos);
  matrix.print(glyph);

  if (--scrollX < -24) {
    scrollX = MATRIX_W;
    colorIdx = (colorIdx + 1) % 3;
  }
  matrix.show();
}

// ================= WebSocket Event =================
void onWsEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_TEXT:
      if (length > 0) {
        currentCmd = (char)payload[0];
        lastCmdTime = millis();
        applyDrive(currentCmd);
        Serial.printf("[WS #%u] CMD: %c (%s)\n", num, currentCmd, activeLabel);
        webSocket.broadcastTXT((uint8_t*)&currentCmd, 1);
      }
      break;
    case WStype_DISCONNECTED:
      currentCmd = 'S';
      applyDrive('S');
      break;
    default:
      break;
  }
}

void setup() {
  Serial.begin(115200);

  pinMode(AIN1, OUTPUT); pinMode(AIN2, OUTPUT);
  pinMode(BIN1, OUTPUT); pinMode(BIN2, OUTPUT);
  pinMode(AIN3, OUTPUT); pinMode(AIN4, OUTPUT);
  applyDrive('S');

  matrix.begin();
  matrix.setTextWrap(false);
  matrix.setBrightness(24);
  matrix.fillScreen(0);
  matrix.show();

  WiFi.mode(WIFI_AP);
  WiFi.softAP(WIFI_SSID, WIFI_PASS);

  Serial.println();
  Serial.print("AP SSID: "); Serial.println(WIFI_SSID);
  Serial.print("AP IP  : "); Serial.println(WiFi.softAPIP());

  server.on("/", []() {
    server.send_P(200, "text/html", INDEX_HTML);
  });
  server.begin();

  webSocket.begin();
  webSocket.onEvent(onWsEvent);
  lastCmdTime = millis();
}

void loop() {
  server.handleClient();
  webSocket.loop();

  if (currentCmd != 'S' && (millis() - lastCmdTime > CMD_TIMEOUT_MS)) {
    currentCmd = 'S';
    applyDrive('S');
    webSocket.broadcastTXT((uint8_t*)"S", 1);
  }

  updateMatrixFace();
}
