byte rowPins[4] = {13, 12, 14, 27};
byte colPins[3] = {26, 25, 33};

void setup() {
  Serial.begin(115200);
  for (int c = 0; c < 3; c++) pinMode(colPins[c], INPUT_PULLUP);
  for (int r = 0; r < 4; r++) pinMode(rowPins[r], INPUT);
  Serial.println("Press keys...");
}

void loop() {
  for (int r = 0; r < 4; r++) {
    pinMode(rowPins[r], OUTPUT);
    digitalWrite(rowPins[r], LOW);
    delayMicroseconds(50);
    for (int c = 0; c < 3; c++) {
      if (digitalRead(colPins[c]) == LOW) {
        Serial.printf("Row %d (GPIO %d) + Col %d (GPIO %d)\n", r + 1, rowPins[r], c + 1, colPins[c]);
        delay(200);
      }
    }
    pinMode(rowPins[r], INPUT);
  }
}