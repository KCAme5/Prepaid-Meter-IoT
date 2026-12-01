/*
  Prepaid Energy Meter - Phase 2 (Wi-Fi dashboard + token management)

  Keypad : digits = token, * = backspace, # = enter
  Web    : http://<ip>/        customer dashboard + redeem token
           http://<ip>/admin   generate tokens, view list, reset (password)
  Serial : gen <id> <amount> | reset   (dev commands)

  Token  : 12 digits = [ID 4][AMOUNT 4][CHECK 4]   AMOUNT in 0.1 kWh units
*/

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Keypad.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WebServer.h>

// ---------- Pins ----------
#define RELAY_PIN   23
#define GREEN_LED   18
#define RED_LED     19
#define BUTTON_PIN  4
#define RELAY_ON    HIGH
#define RELAY_OFF   LOW

// ---------- Settings (EDIT THESE) ----------
const char* WIFI_SSID   = "wifi_name";       // 2.4 GHz network only
const char* WIFI_PASS   = "wifi_password";
const char* AP_SSID     = "PrepaidMeter";         // fallback network if Wi-Fi fails
const char* AP_PASS     = "meter1234";
const char* ADMIN_USER  = "admin";
const char* ADMIN_PASS  = "adminsecretpass";
const char* SECRET      = "freesecrettoken";  

float          simWatts       = 1000.0;   // changeable from the admin page

// ---------- Current sensor (ACS712 5A) ----------
// 0 = simulated load (hold the button)   <- use until the resistors are fitted
// 1 = real AC current (RMS)              <- mains
// 2 = real DC current                    <- bench supply test
#define SENSOR_MODE 0
#define ACS_PIN 34
const float ACS_SENSITIVITY = 0.185;  // V per amp (5A version)
const float ACS_DIVIDER     = 1.5;    // 10k + 20k divider. Use 2.0 for two 10k.
float       supplyVolts     = 240.0;  // mains voltage (AC) or bench supply voltage (DC)
const float CURRENT_DEADBAND = 0.10;  // readings below this many amps count as zero
float       zeroDC = 2.5;             // measured at boot in mode 2
const float    SIM_TIME_SCALE = 100.0;   // set 1.0 for real time
const uint32_t LOW_CREDIT_WH  = 1500;   // 1.5 kWh: red blinks, green off
const uint32_t SAVE_INTERVAL  = 30000;

// ---------- OLED ----------
Adafruit_SSD1306 display(128, 64, &Wire, -1);

// ---------- Global Keypad  ----------
const byte ROWS = 4, COLS = 3;
char keys[ROWS][COLS] = {
  {'1','2','3'},
  {'4','5','6'},
  {'7','8','9'},
  {'*','0','#'}
};
byte rowPins[ROWS] = {13, 12, 14, 27};
byte colPins[COLS] = {26, 25, 33};
Keypad keypad = Keypad(makeKeymap(keys), rowPins, colPins, ROWS, COLS);

// ---------- State ----------
Preferences prefs;
WebServer server(80);

uint32_t balanceWh = 0;
float    fracWh = 0;
bool     relayOn = false;
bool     dirty = false;
uint32_t lastSave = 0, lastTick = 0, lastDraw = 0;
float    powerW = 0;

String   entry = "";
String   message = "";
uint32_t messageUntil = 0;
String   ipStr = "";
bool     apMode = false;

uint8_t  usedBits[1250];
uint16_t nextId = 1;

// Recent generated tokens (RAM only; tokens stay valid after reboot)
#define LOG_N 10
struct TokenLog { uint16_t id; uint16_t amount; };
TokenLog tokenLog[LOG_N];
int logHead = 0, logCount = 0;

// ---------- Token helpers ----------
uint16_t tokenCheck(uint16_t id, uint16_t amount) {
  char msg[9];
  snprintf(msg, sizeof(msg), "%04u%04u", id, amount);
  uint32_t h = 2166136261UL;
  for (const char* p = SECRET; *p; p++) { h ^= (uint8_t)*p; h *= 16777619UL; }
  for (int i = 0; i < 8; i++)           { h ^= (uint8_t)msg[i]; h *= 16777619UL; }
  for (const char* p = SECRET; *p; p++) { h ^= (uint8_t)*p; h *= 16777619UL; }
  h ^= h >> 16;
  h *= 0x45d9f3bUL;
  h ^= h >> 16;
  return h % 10000;
}

bool isUsed(uint16_t id)   { return usedBits[id / 8] & (1 << (id % 8)); }
void markUsed(uint16_t id) { usedBits[id / 8] |= (1 << (id % 8)); }

void saveAll() {
  prefs.putUInt("wh", balanceWh);
  prefs.putBytes("used", usedBits, sizeof(usedBits));
  dirty = false;
  lastSave = millis();
}

void showMessage(const String &m, uint32_t ms = 3000) {
  message = m;
  messageUntil = millis() + ms;
}

// Shared by keypad and web. Returns true on success, msg holds the result text.
bool redeemToken(const String &tok, String &msg) {
  if (tok.length() != 12) { msg = "Need 12 digits"; return false; }
  for (unsigned i = 0; i < tok.length(); i++) {
    if (!isDigit(tok[i])) { msg = "Digits only"; return false; }
  }
  uint16_t id     = tok.substring(0, 4).toInt();
  uint16_t amount = tok.substring(4, 8).toInt();
  uint16_t check  = tok.substring(8, 12).toInt();

  if (amount == 0 || check != tokenCheck(id, amount)) { msg = "INVALID TOKEN"; return false; }
  if (isUsed(id)) { msg = "TOKEN ALREADY USED"; return false; }

  markUsed(id);
  balanceWh += (uint32_t)amount * 100;
  saveAll();
  msg = "OK +" + String(amount / 10.0, 1) + " kWh";
  return true;
}

void resetMeter() {
  balanceWh = 0;
  fracWh = 0;
  memset(usedBits, 0, sizeof(usedBits));
  entry = "";
  nextId = 1;
  prefs.putUShort("nid", nextId);
  logHead = 0;
  logCount = 0;
  saveAll();
  showMessage("METER RESET");
}

// ---------- Web pages ----------
const char PAGE_HOME[] PROGMEM = R"rawliteral(
<!DOCTYPE html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Prepaid Meter</title>
<style>
:root{--bg:#f4f6f8;--card:#fff;--text:#1b1f24;--muted:#667085;--ok:#0a8f5b;--bad:#d33;--warn:#d98300;--line:#d0d5dd}
@media(prefers-color-scheme:dark){:root{--bg:#111418;--card:#1c2128;--text:#e8ebef;--muted:#9aa4b2;--ok:#2fd08a;--bad:#ff6b6b;--warn:#ffb84d;--line:#39414d}}
body{margin:0;padding:16px;font-family:system-ui,sans-serif;background:var(--bg);color:var(--text)}
.card{background:var(--card);border-radius:12px;padding:16px;margin:0 auto 12px;max-width:420px}
h1{font-size:18px;margin:0 0 12px}
.big{font-size:44px;font-weight:700}
.muted{color:var(--muted);font-size:14px}
.ok{color:var(--ok)}.bad{color:var(--bad)}.warn{color:var(--warn)}
input{width:100%;box-sizing:border-box;padding:12px;font-size:18px;border:1px solid var(--line);border-radius:8px;background:var(--bg);color:var(--text);margin:8px 0}
button{width:100%;padding:12px;font-size:16px;border:0;border-radius:8px;background:var(--ok);color:#fff;font-weight:600}
a{color:var(--muted);font-size:14px}
</style></head><body>
<div class="card"><h1>Prepaid Energy Meter</h1>
<div class="muted">Credit remaining</div>
<div><span class="big" id="credit">--</span> kWh</div>
<p>Load: <b id="power">--</b> W</p>
<p id="state" class="muted">Connecting...</p></div>
<div class="card"><h1>Enter token</h1>
<input id="tok" inputmode="numeric" maxlength="12" placeholder="12-digit token">
<button onclick="redeem()">Recharge</button>
<p id="msg" class="muted"></p></div>
<div class="card" style="text-align:center"><a href="/admin">Admin</a></div>
<script>
async function refresh(){
  try{
    const d=await (await fetch('/api/status')).json();
    document.getElementById('credit').textContent=d.credit.toFixed(2);
    document.getElementById('power').textContent=d.power;
    const s=document.getElementById('state');
    if(!d.relay){s.textContent='Supply OFF - recharge to restore';s.className='bad';}
    else if(d.low){s.textContent='Low credit - recharge soon';s.className='warn';}
    else{s.textContent='Supply ON';s.className='ok';}
  }catch(e){}
}
async function redeem(){
  const t=document.getElementById('tok').value.trim();
  const d=await (await fetch('/api/redeem',{method:'POST',body:new URLSearchParams({token:t})})).json();
  const m=document.getElementById('msg');
  m.textContent=d.msg;m.className=d.ok?'ok':'bad';
  if(d.ok)document.getElementById('tok').value='';
  refresh();
}
refresh();setInterval(refresh,2000);
</script></body></html>
)rawliteral";

const char PAGE_ADMIN[] PROGMEM = R"rawliteral(
<!DOCTYPE html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Meter Admin</title>
<style>
:root{--bg:#f4f6f8;--card:#fff;--text:#1b1f24;--muted:#667085;--ok:#0a8f5b;--bad:#d33;--line:#d0d5dd}
@media(prefers-color-scheme:dark){:root{--bg:#111418;--card:#1c2128;--text:#e8ebef;--muted:#9aa4b2;--ok:#2fd08a;--bad:#ff6b6b;--line:#39414d}}
body{margin:0;padding:16px;font-family:system-ui,sans-serif;background:var(--bg);color:var(--text)}
.card{background:var(--card);border-radius:12px;padding:16px;margin:0 auto 12px;max-width:420px}
h1{font-size:18px;margin:0 0 12px}
input{width:100%;box-sizing:border-box;padding:12px;font-size:18px;border:1px solid var(--line);border-radius:8px;background:var(--bg);color:var(--text);margin:8px 0}
button{width:100%;padding:12px;font-size:16px;border:0;border-radius:8px;background:var(--ok);color:#fff;font-weight:600}
button.danger{background:var(--bad);margin-top:8px}
.token{font-size:24px;font-weight:700;letter-spacing:1px;word-break:break-all}
table{width:100%;border-collapse:collapse;font-size:14px}
td,th{padding:6px 4px;text-align:left;border-bottom:1px solid var(--line)}
.ok{color:var(--ok)}.bad{color:var(--bad)}.muted{color:var(--muted);font-size:14px}
a{color:var(--muted);font-size:14px}
</style></head><body>
<div class="card"><h1>Generate token</h1>
<input id="kwh" type="number" step="0.1" min="0.1" value="5" placeholder="kWh">
<button onclick="gen()">Generate</button>
<p id="out" class="token"></p><p id="gmsg" class="muted"></p></div>
<div class="card"><h1>Recent tokens</h1>
<table><thead><tr><th>Token</th><th>kWh</th><th>Status</th></tr></thead><tbody id="rows"></tbody></table>
<p class="muted">List shows tokens generated since the last reboot.</p></div>
<div class="card"><h1>Simulated load (W)</h1>
<input id="watts" type="number" step="50" min="0" max="10000" value="1000">
<button onclick="setLoad()">Set load</button>
<p id="lmsg" class="muted">Applies while the push button is held.</p></div>
<div class="card"><h1>Reset meter</h1>
<button class="danger" onclick="resetAll()">Wipe credit and used tokens</button>
<p id="rmsg" class="muted"></p></div>
<div class="card" style="text-align:center"><a href="/">Back to dashboard</a></div>
<script>
async function gen(){
  const r=await fetch('/api/gen',{method:'POST',body:new URLSearchParams({kwh:document.getElementById('kwh').value})});
  const d=await r.json();
  document.getElementById('out').textContent=d.ok?d.token:'';
  document.getElementById('gmsg').textContent=d.msg||'';
  load();
}
async function load(){
  const list=await (await fetch('/api/tokens')).json();
  const tb=document.getElementById('rows');tb.innerHTML='';
  list.forEach(t=>{
    const tr=document.createElement('tr');
    tr.innerHTML='<td>'+t.token+'</td><td>'+t.kwh.toFixed(1)+'</td><td class="'+(t.used?'bad':'ok')+'">'+(t.used?'Used':'Unused')+'</td>';
    tb.appendChild(tr);
  });
}
async function setLoad(){
  const d=await (await fetch('/api/load',{method:'POST',body:new URLSearchParams({watts:document.getElementById('watts').value})})).json();
  document.getElementById('lmsg').textContent=d.msg;
}
async function resetAll(){
  if(!confirm('Wipe credit and all used tokens?'))return;
  const d=await (await fetch('/api/reset',{method:'POST'})).json();
  document.getElementById('rmsg').textContent=d.msg;
  document.getElementById('out').textContent='';
  load();
}
load();setInterval(load,3000);
</script></body></html>
)rawliteral";

// ---------- Web handlers ----------
bool requireAdmin() {
  if (!server.authenticate(ADMIN_USER, ADMIN_PASS)) {
    server.requestAuthentication();
    return false;
  }
  return true;
}

void handleRoot()  { server.send_P(200, "text/html", PAGE_HOME); }
void handleAdmin() { if (requireAdmin()) server.send_P(200, "text/html", PAGE_ADMIN); }

void handleStatus() {
  bool low = relayOn && balanceWh < LOW_CREDIT_WH;
  String j = "{\"credit\":" + String(balanceWh / 1000.0, 2) +
             ",\"power\":" + String(powerW, 0) +
             ",\"relay\":" + (relayOn ? "true" : "false") +
             ",\"low\":" + (low ? "true" : "false") + "}";
  server.send(200, "application/json", j);
}

void handleRedeem() {
  String msg;
  bool ok = redeemToken(server.arg("token"), msg);
  showMessage(msg);
  server.send(200, "application/json",
              String("{\"ok\":") + (ok ? "true" : "false") + ",\"msg\":\"" + msg + "\"}");
}

void handleGen() {
  if (!requireAdmin()) return;
  float kwh = server.arg("kwh").toFloat();
  int amt = (int)(kwh * 10 + 0.5);
  if (amt < 1 || amt > 9999) {
    server.send(200, "application/json", "{\"ok\":false,\"msg\":\"Amount must be 0.1 to 999.9 kWh\"}");
    return;
  }
  while (nextId < 10000 && isUsed(nextId)) nextId++;
  if (nextId >= 10000) {
    server.send(200, "application/json", "{\"ok\":false,\"msg\":\"No token IDs left. Reset the meter.\"}");
    return;
  }
  uint16_t id = nextId++;
  prefs.putUShort("nid", nextId);

  char tok[16];
  snprintf(tok, sizeof(tok), "%04u%04u%04u", id, amt, tokenCheck(id, amt));

  tokenLog[logHead] = {id, (uint16_t)amt};
  logHead = (logHead + 1) % LOG_N;
  if (logCount < LOG_N) logCount++;

  server.send(200, "application/json",
              String("{\"ok\":true,\"token\":\"") + tok + "\",\"msg\":\"Give this token to the customer.\"}");
}

void handleTokens() {
  if (!requireAdmin()) return;
  String j = "[";
  for (int i = 0; i < logCount; i++) {
    int idx = (logHead - 1 - i + LOG_N * 2) % LOG_N;
    TokenLog &t = tokenLog[idx];
    char tok[16];
    snprintf(tok, sizeof(tok), "%04u%04u%04u", t.id, t.amount, tokenCheck(t.id, t.amount));
    if (i) j += ",";
    j += String("{\"token\":\"") + tok + "\",\"kwh\":" + String(t.amount / 10.0, 1) +
         ",\"used\":" + (isUsed(t.id) ? "true" : "false") + "}";
  }
  j += "]";
  server.send(200, "application/json", j);
}

void handleLoad() {
  if (!requireAdmin()) return;
  float w = server.arg("watts").toFloat();
  if (w < 0 || w > 10000) {
    server.send(200, "application/json", "{\"ok\":false,\"msg\":\"Load must be 0 to 10000 W\"}");
    return;
  }
  simWatts = w;
  server.send(200, "application/json", "{\"ok\":true,\"msg\":\"Simulated load set to " + String(w, 0) + " W\"}");
}

void handleReset() {
  if (!requireAdmin()) return;
  resetMeter();
  server.send(200, "application/json", "{\"ok\":true,\"msg\":\"Meter reset. Credit is 0 and all tokens are cleared.\"}");
}

// ---------- Network ----------
void startNetwork() {
  display.clearDisplay();
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(0, 0);
  display.println("Connecting Wi-Fi...");
  display.display();

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) delay(250);

  if (WiFi.status() == WL_CONNECTED) {
    ipStr = WiFi.localIP().toString();
    apMode = false;
  } else {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);
    ipStr = WiFi.softAPIP().toString();
    apMode = true;
  }
  Serial.print(apMode ? "Fallback AP started. Join '" : "Wi-Fi connected. ");
  Serial.print(apMode ? AP_SSID : "");
  Serial.print(apMode ? "' then open http://" : "Open http://");
  Serial.println(ipStr);

  server.on("/", HTTP_GET, handleRoot);
  server.on("/admin", HTTP_GET, handleAdmin);
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/redeem", HTTP_POST, handleRedeem);
  server.on("/api/gen", HTTP_POST, handleGen);
  server.on("/api/tokens", HTTP_GET, handleTokens);
  server.on("/api/reset", HTTP_POST, handleReset);
  server.on("/api/load", HTTP_POST, handleLoad);
  server.begin();
}

// ---------- Display ----------
void draw() {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("PREPAID METER");

  display.setCursor(0, 12);
  display.print("Credit:");
  display.setTextSize(2);
  display.setCursor(0, 22);
  display.print(balanceWh / 1000.0, 2);
  display.setTextSize(1);
  display.print(" kWh");

  display.setCursor(0, 42);
  display.print("Load: ");
  display.print(powerW, 0);
  display.print(" W  ");
  display.print(relayOn ? "ON" : "OFF");

  display.setCursor(0, 54);
  if (millis() < messageUntil) {
    display.print(message);
  } else if (entry.length() > 0) {
    display.print("Token: ");
    display.print(entry);
  } else {
    display.print(apMode ? "AP " : "");
    display.print(ipStr);
  }
  display.display();
}

// ---------- Relay / LEDs ----------
void applyOutputs() {
  bool shouldBeOn = balanceWh > 0;
  if (shouldBeOn != relayOn) {
    relayOn = shouldBeOn;
    digitalWrite(RELAY_PIN, relayOn ? RELAY_ON : RELAY_OFF);
  }

  if (!relayOn) {
    digitalWrite(GREEN_LED, LOW);
    digitalWrite(RED_LED, HIGH);
  } else if (balanceWh < LOW_CREDIT_WH) {
    digitalWrite(GREEN_LED, LOW);
    digitalWrite(RED_LED, (millis() % 1000) < 500);
  } else {
    digitalWrite(GREEN_LED, HIGH);
    digitalWrite(RED_LED, LOW);
  }
}

// ---------- Current measurement ----------
void calibrateZero() {   // mode 2 only: keep the load off while this runs
  double sum = 0;
  for (int i = 0; i < 2000; i++) {
    sum += analogReadMilliVolts(ACS_PIN) * ACS_DIVIDER / 1000.0;
    delay(1);
  }
  zeroDC = sum / 2000.0;
}

// Samples for 100 ms (a whole number of 50 Hz and 60 Hz cycles)
float measureCurrent() {
  double sum = 0, sumSq = 0;
  uint32_t n = 0;
  uint32_t t0 = millis();
  while (millis() - t0 < 100) {
    float v = analogReadMilliVolts(ACS_PIN) * ACS_DIVIDER / 1000.0;
    sum += v;
    sumSq += (double)v * v;
    n++;
  }
  if (n == 0) return 0;
  double mean = sum / n;
  float amps;
  if (SENSOR_MODE == 1) {                       // AC: RMS around the measured mean
    double var = sumSq / n - mean * mean;
    if (var < 0) var = 0;
    amps = sqrt(var) / ACS_SENSITIVITY;
  } else {                                      // DC: distance from calibrated zero
    amps = fabs(mean - zeroDC) / ACS_SENSITIVITY;
  }
  return (amps < CURRENT_DEADBAND) ? 0 : amps;
}

void addEnergy(float watts, uint32_t dtMs, float scale) {
  if (watts <= 0) return;
  fracWh += watts * (dtMs / 3600000.0) * scale;
  if (fracWh >= 1.0) {
    uint32_t whole = (uint32_t)fracWh;
    fracWh -= whole;
    balanceWh = (whole >= balanceWh) ? 0 : balanceWh - whole;
    dirty = true;
  }
}

// ---------- Setup ----------
void setup() {
  pinMode(RELAY_PIN, OUTPUT);
  digitalWrite(RELAY_PIN, RELAY_OFF);
  pinMode(GREEN_LED, OUTPUT);
  pinMode(RED_LED, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  Serial.begin(115200);

  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println("OLED failed");
  }

  prefs.begin("meter", false);
  balanceWh = prefs.getUInt("wh", 0);
  nextId = prefs.getUShort("nid", 1);
  memset(usedBits, 0, sizeof(usedBits));
  prefs.getBytes("used", usedBits, sizeof(usedBits));

  lastTick = millis();
  applyOutputs();          // relay state is set before the Wi-Fi wait

  startNetwork();

  analogSetAttenuation(ADC_11db);
#if SENSOR_MODE == 2
  calibrateZero();
  Serial.print("DC zero point: ");
  Serial.println(zeroDC, 3);
#endif
  lastTick = millis();
  Serial.println("Ready. Dev commands: gen <id> <amount> | reset");
}

// ---------- Loop ----------
void loop() {
  server.handleClient();

  // Keypad
  char k = keypad.getKey();
  if (k) {
    if (k >= '0' && k <= '9') {
      if (entry.length() < 12) entry += k;
    } else if (k == '*') {
      if (entry.length() > 0) entry.remove(entry.length() - 1);
    } else if (k == '#') {
      String m;
      redeemToken(entry, m);
      showMessage(m);
      entry = "";
    }
  }

  // Dev serial commands
  if (Serial.available()) {
    String line = Serial.readStringUntil('\n');
    line.trim();
    unsigned id, amt;
    if (line.equalsIgnoreCase("reset")) {
      resetMeter();
      Serial.println("Meter reset: balance = 0, all used tokens cleared.");
    } else if (sscanf(line.c_str(), "gen %u %u", &id, &amt) == 2 && id < 10000 && amt > 0 && amt < 10000) {
      char tok[16];
      snprintf(tok, sizeof(tok), "%04u%04u%04u", id, amt, tokenCheck(id, amt));
      Serial.print("Token: ");
      Serial.println(tok);
    } else {
      Serial.println("Commands: gen <id 0-9999> <amount 1-9999 in 0.1 kWh>  |  reset");
    }
  }

  // Energy accounting
  uint32_t now = millis();
  uint32_t dt = now - lastTick;
#if SENSOR_MODE == 0
  if (dt >= 200) {                                  // simulated load
    lastTick = now;
    bool loadOn = (digitalRead(BUTTON_PIN) == LOW) && relayOn;
    powerW = loadOn ? simWatts : 0;
    addEnergy(powerW, dt, SIM_TIME_SCALE);
  }
#else
  if (dt >= 1000) {                                 // real sensor, once per second
    float amps = relayOn ? measureCurrent() : 0;
    powerW = amps * supplyVolts;                    // assumes power factor 1
    lastTick = millis();
    addEnergy(powerW, dt, 1.0);
    Serial.printf("Current: %.2f A  Power: %.0f W\n", amps, powerW);
  }
#endif

  if (dirty && (millis() - lastSave > SAVE_INTERVAL || balanceWh == 0)) saveAll();

  applyOutputs();

  if (millis() - lastDraw > 250) {
    lastDraw = millis();
    draw();
  }
}
