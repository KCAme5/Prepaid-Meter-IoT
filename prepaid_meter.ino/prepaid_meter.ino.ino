/*
  Prepaid Energy Meter - Phase 1 (offline, simulated load)

  - Keypad: digits = token, * = backspace, # = enter
  - Token: 12 digits = [ID 4][AMOUNT 4][CHECK 4]
      AMOUNT is in units of 0.1 kWh (100 Wh)
      CHECK  = keyed hash of (SECRET, "IIIIAAAA") mod 10000
  - Each token ID can be used once (tracked in flash)
  - Hold the button (GPIO 4) to simulate a load
  - Serial command (dev only):  gen <id> <amount>   -> prints a valid token
*/

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Keypad.h>
#include <Preferences.h>

// ---------- Pins ----------
#define RELAY_PIN   23
#define GREEN_LED   18
#define RED_LED     19
#define BUTTON_PIN  4

// If your relay clicks ON with HIGH (as in your relay test), keep this as is.
#define RELAY_ON    HIGH
#define RELAY_OFF   LOW

// ---------- Settings ----------
const char*    SECRET          = "freesecrettoken";  // CHANGE ME, keep private
const float    SIM_WATTS       = 1000.0;  // simulated load while button is held
const float    SIM_TIME_SCALE  = 100.0;   // speeds up time so you can see credit drop (set 1.0 for real time)
const uint32_t LOW_CREDIT_WH   = 500;     // red LED blinks below this (0.5 kWh)
const uint32_t SAVE_INTERVAL   = 30000;   // save balance to flash at most every 30 s

// ---------- OLED ----------
Adafruit_SSD1306 display(128, 64, &Wire, -1);

// ---------- Keypad (copy your working arrays from keypadtest if you changed them) ----------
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
uint32_t balanceWh = 0;
float    fracWh = 0;
bool     relayOn = false;
bool     dirty = false;
uint32_t lastSave = 0, lastTick = 0, lastDraw = 0;
float    powerW = 0;

String   entry = "";
String   message = "";
uint32_t messageUntil = 0;

uint8_t  usedBits[1250];   // 10000 token IDs, 1 bit each

// ---------- Token helpers ----------
uint16_t tokenCheck(uint16_t id, uint16_t amount) {
  char msg[9];
  snprintf(msg, sizeof(msg), "%04u%04u", id, amount);
  // Keyed hash (FNV-1a style): secret + message + secret, then final mixing
  uint32_t h = 2166136261UL;
  for (const char* p = SECRET; *p; p++) { h ^= (uint8_t)*p; h *= 16777619UL; }
  for (int i = 0; i < 8; i++)           { h ^= (uint8_t)msg[i]; h *= 16777619UL; }
  for (const char* p = SECRET; *p; p++) { h ^= (uint8_t)*p; h *= 16777619UL; }
  h ^= h >> 16;
  h *= 0x45d9f3bUL;
  h ^= h >> 16;
  return h % 10000;
}

bool isUsed(uint16_t id)  { return usedBits[id / 8] & (1 << (id % 8)); }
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

void redeem(const String &tok) {
  if (tok.length() != 12) { showMessage("Need 12 digits"); return; }
  uint16_t id     = tok.substring(0, 4).toInt();
  uint16_t amount = tok.substring(4, 8).toInt();
  uint16_t check  = tok.substring(8, 12).toInt();

  if (amount == 0 || check != tokenCheck(id, amount)) { showMessage("INVALID TOKEN"); return; }
  if (isUsed(id)) { showMessage("TOKEN ALREADY USED"); return; }

  markUsed(id);
  balanceWh += (uint32_t)amount * 100;
  saveAll();   // save immediately so a power cut can't allow reuse
  showMessage("OK +" + String(amount / 10.0, 1) + " kWh");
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
    display.print("Enter token + #");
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
    digitalWrite(GREEN_LED, HIGH);
    digitalWrite(RED_LED, (millis() % 1000) < 500);
  } else {
    digitalWrite(GREEN_LED, HIGH);
    digitalWrite(RED_LED, LOW);
  }
}

// ---------- Setup ----------
void setup() {
  pinMode(RELAY_PIN, OUTPUT);
  digitalWrite(RELAY_PIN, RELAY_OFF);   // safe state until balance is loaded
  pinMode(GREEN_LED, OUTPUT);
  pinMode(RED_LED, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  Serial.begin(115200);

  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println("OLED failed");
  }

  prefs.begin("meter", false);
  balanceWh = prefs.getUInt("wh", 0);
  memset(usedBits, 0, sizeof(usedBits));
  prefs.getBytes("used", usedBits, sizeof(usedBits));

  lastTick = millis();
  applyOutputs();
  Serial.println("Ready. Dev command: gen <id> <amount>");
}

// ---------- Loop ----------
void loop() {
  // Keypad
  char k = keypad.getKey();
  if (k) {
    if (k >= '0' && k <= '9') {
      if (entry.length() < 12) entry += k;
    } else if (k == '*') {
      if (entry.length() > 0) entry.remove(entry.length() - 1);
    } else if (k == '#') {
      redeem(entry);
      entry = "";
    }
  }

  // Dev serial command: gen <id> <amount>
  if (Serial.available()) {
    String line = Serial.readStringUntil('\n');
    line.trim();
    unsigned id, amt;
    if (line.equalsIgnoreCase("reset")) {
      balanceWh = 0;
      fracWh = 0;
      memset(usedBits, 0, sizeof(usedBits));
      entry = "";
      saveAll();
      showMessage("METER RESET");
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

  // Energy accounting (simulated load for now)
  uint32_t now = millis();
  uint32_t dt = now - lastTick;
  if (dt >= 200) {
    lastTick = now;
    bool loadOn = (digitalRead(BUTTON_PIN) == LOW) && relayOn;
    powerW = loadOn ? SIM_WATTS : 0;
    if (loadOn) {
      fracWh += powerW * (dt / 3600000.0) * SIM_TIME_SCALE;
      if (fracWh >= 1.0) {
        uint32_t whole = (uint32_t)fracWh;
        fracWh -= whole;
        balanceWh = (whole >= balanceWh) ? 0 : balanceWh - whole;
        dirty = true;
      }
    }
  }

  // Periodic save (limits flash wear) and immediate save at zero
  if (dirty && (millis() - lastSave > SAVE_INTERVAL || balanceWh == 0)) saveAll();

  applyOutputs();

  if (millis() - lastDraw > 250) {
    lastDraw = millis();
    draw();
  }
}