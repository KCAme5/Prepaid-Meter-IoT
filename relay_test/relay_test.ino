#define RELAY 23
#define GREEN_LED 18
#define RED_LED 19

void setup() {
  pinMode(RELAY, OUTPUT);
  pinMode(GREEN_LED, OUTPUT);
  pinMode(RED_LED, OUTPUT);
}

void loop() {
  // Turn everything ON
  digitalWrite(RELAY, HIGH);
  digitalWrite(GREEN_LED, HIGH);
  digitalWrite(RED_LED, LOW);
  delay(1000);

  // Turn everything OFF
  digitalWrite(RELAY, LOW);
  digitalWrite(GREEN_LED, LOW);
  digitalWrite(RED_LED, HIGH);
  delay(1000);
}