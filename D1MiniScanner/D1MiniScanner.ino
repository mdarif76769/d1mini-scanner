#include <Adafruit_GFX.h>
#include <Adafruit_NeoMatrix.h>
#include <Adafruit_NeoPixel.h>
#include <ESP8266WiFi.h>
#include <WiFiClient.h>
#include <ESP8266WebServer.h>
#include <WebSocketsServer.h>

const char* ssid = "OMNI BOT";
const char* password = "123456789";

volatile char Data = 'S';
unsigned long lastMatrixUpdate = 0;
const unsigned long matrixInterval = 120;

#define PIN D2

Adafruit_NeoMatrix matrix = Adafruit_NeoMatrix(
  4, 4, PIN,
  NEO_MATRIX_BOTTOM + NEO_MATRIX_LEFT + NEO_MATRIX_COLUMNS + NEO_MATRIX_ZIGZAG,
  NEO_GRB + NEO_KHZ800
);

const uint16_t colors[] = {
  matrix.Color(255, 0, 0),
  matrix.Color(0, 255, 0),
  matrix.Color(0, 0, 255)
};

#define AIN1 D7
#define AIN2 D8

#define BIN1 D5
#define BIN2 D6

#define AIN3 D3
#define AIN4 D4

static const char PROGMEM INDEX_HTML[] = R"rawliteral(
<!DOCTYPE html>
<html>
  <head>
    <meta name="viewport" content="width=device-width, initial-scale=1.0, maximum-scale=1.0, user-scalable=0">
    <title>OMNI BOT</title>
    <style>
      body {
        background-color: #343a40;
        font-family: Arial, Helvetica, sans-serif;
        color: #ffffff;
        text-align: center;
        margin: 16px;
      }
      .grid {
        display: grid;
        grid-template-columns: repeat(3, 1fr);
        gap: 10px;
        max-width: 420px;
        margin: 0 auto 14px auto;
      }
      .grid-4 {
        display: grid;
        grid-template-columns: repeat(2, 1fr);
        gap: 10px;
        max-width: 420px;
        margin: 0 auto 14px auto;
      }
      .button {
        border: none;
        color: #000000;
        padding: 16px;
        font-size: 15px;
        font-weight: bold;
        cursor: pointer;
        border-radius: 12px;
        width: 100%;
      }
      .red { background-color: #ff6b6b; }
      .green { background-color: #51cf66; }
      .yellow { background-color: #ffd43b; }
      .blue { background-color: #74c0fc; }
      #status { font-size: 14px; margin-bottom: 12px; color: #ced4da; }
    </style>
    <script>
      var websock;
      function start() {
        var host = window.location.hostname || '192.168.4.1';
        websock = new WebSocket('ws://' + host + ':81/');
        websock.onopen = function() {
          document.getElementById('status').innerText = 'Connected';
        };
        websock.onclose = function() {
          document.getElementById('status').innerText = 'Disconnected - retrying...';
          setTimeout(start, 1500);
        };
        websock.onerror = function(evt) {
          console.log(evt);
        };
      }
      function buttonclick(e) {
        if (websock && websock.readyState === WebSocket.OPEN) {
          websock.send(e.id);
        }
      }
    </script>
  </head>
  <body onload="start();">
    <h2>OMNI BOT</h2>
    <div id="status">Connecting...</div>

    <div class="grid">
      <div></div>
      <button id="F" type="button" onclick="buttonclick(this);" class="button green">Forward</button>
      <div></div>

      <button id="L" type="button" onclick="buttonclick(this);" class="button green">Left</button>
      <button id="S" type="button" onclick="buttonclick(this);" class="button red">Stop</button>
      <button id="R" type="button" onclick="buttonclick(this);" class="button green">Right</button>

      <div></div>
      <button id="B" type="button" onclick="buttonclick(this);" class="button green">Backward</button>
      <div></div>
    </div>

    <div class="grid-4">
      <button id="a" type="button" onclick="buttonclick(this);" class="button blue">Forward Right</button>
      <button id="b" type="button" onclick="buttonclick(this);" class="button blue">Forward Left</button>
      <button id="c" type="button" onclick="buttonclick(this);" class="button blue">Backward Right</button>
      <button id="d" type="button" onclick="buttonclick(this);" class="button blue">Backward Left</button>
    </div>

    <div class="grid">
      <button id="o" type="button" onclick="buttonclick(this);" class="button yellow">CCW</button>
      <div></div>
      <button id="f" type="button" onclick="buttonclick(this);" class="button yellow">CW</button>
    </div>
  </body>
</html>
)rawliteral";

WebSocketsServer webSocket = WebSocketsServer(81);
ESP8266WebServer server(80);

int x = 4;
int pass = 0;

void setMotors(int a1, int a2, int b1, int b2, int a3, int a4) {
  digitalWrite(AIN1, a1);
  digitalWrite(AIN2, a2);
  digitalWrite(BIN1, b1);
  digitalWrite(BIN2, b2);
  digitalWrite(AIN3, a3);
  digitalWrite(AIN4, a4);
}

void renderFace(const char* text, int yPos) {
  unsigned long now = millis();
  if (now - lastMatrixUpdate < matrixInterval) return;
  lastMatrixUpdate = now;

  matrix.fillScreen(0);
  matrix.setCursor(x, yPos);
  matrix.print(text);

  if (--x < -36) {
    x = matrix.width();
    if (++pass >= 3) pass = 0;
    matrix.setTextColor(matrix.Color(255, 0, 255));
  }
  matrix.show();
}

void face1() { renderFace("-----------", -1); }
void face2() { renderFace("^^^^^^^^^", 1); }

void stopBot()     { face1(); setMotors(LOW, LOW, LOW, LOW, LOW, LOW); }
void backword()    { face2(); setMotors(LOW, HIGH, LOW, HIGH, LOW, LOW); }
void forword()     { face2(); setMotors(HIGH, LOW, HIGH, LOW, LOW, LOW); }
void left()        { face2(); setMotors(HIGH, LOW, LOW, HIGH, HIGH, LOW); }
void right()       { face2(); setMotors(LOW, HIGH, HIGH, LOW, LOW, HIGH); }
void cw()          { face2(); setMotors(LOW, HIGH, HIGH, LOW, HIGH, LOW); }
void ccw()         { face2(); setMotors(HIGH, LOW, LOW, HIGH, LOW, HIGH); }
void br()          { face2(); setMotors(LOW, HIGH, LOW, LOW, LOW, HIGH); }
void fl()          { face2(); setMotors(HIGH, LOW, LOW, LOW, HIGH, LOW); }
void bl()          { face2(); setMotors(LOW, LOW, LOW, HIGH, HIGH, LOW); }
void fr()          { face2(); setMotors(LOW, LOW, HIGH, LOW, LOW, HIGH); }

void webSocketEvent(uint8_t num, WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_DISCONNECTED:
      break;
    case WStype_CONNECTED:
      break;
    case WStype_TEXT:
      if (length > 0) {
        Data = (char)payload[0];
        Serial.println(Data);
        webSocket.broadcastTXT(payload, length);
      }
      break;
    case WStype_BIN:
      webSocket.sendBIN(num, payload, length);
      break;
    default:
      break;
  }
}

void setup() {
  Serial.begin(9600);

  pinMode(AIN1, OUTPUT);
  pinMode(AIN2, OUTPUT);
  pinMode(BIN1, OUTPUT);
  pinMode(BIN2, OUTPUT);
  pinMode(AIN3, OUTPUT);
  pinMode(AIN4, OUTPUT);
  setMotors(LOW, LOW, LOW, LOW, LOW, LOW);

  matrix.begin();
  matrix.setTextWrap(false);
  matrix.setBrightness(20);
  matrix.setTextColor(colors[0]);
  x = matrix.width();

  WiFi.mode(WIFI_AP);
  WiFi.softAP(ssid, password);

  IPAddress myIP = WiFi.softAPIP();
  Serial.println();
  Serial.print("Connected to ");
  Serial.println(ssid);
  Serial.print("IP address: ");
  Serial.println(myIP);

  server.on("/", []() {
    server.send_P(200, "text/html", INDEX_HTML);
  });

  server.begin();
  webSocket.begin();
  webSocket.onEvent(webSocketEvent);
}

void loop() {
  webSocket.loop();
  server.handleClient();

  switch (Data) {
    case 'a': fl(); break;
    case 'b': fr(); break;
    case 'c': br(); break;
    case 'd': bl(); break;
    case 'o': ccw(); break;
    case 'f': cw(); break;
    case 'F': forword(); break;
    case 'B': backword(); break;
    case 'R': right(); break;
    case 'L': left(); break;
    case 'S': stopBot(); break;
    default:  stopBot(); break;
  }
}
