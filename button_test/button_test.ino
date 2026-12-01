#define BUTTON 4

void setup() {
  pinMode(BUTTON, INPUT_PULLUP);
  Serial.begin(115200);
}

void loop() {
  if (digitalRead(BUTTON) == LOW) {
    Serial.println("Button Pressed");
    delay(300);
  }
}