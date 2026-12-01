#define ACS_PIN 34
const float SENSITIVITY = 0.185;  // V per amp, 5A version
const float DIVIDER = 1.0;        // no divider (temporary test)
float zeroPoint = 2.5;

float readSensorVolts() {
  return analogReadMilliVolts(ACS_PIN) * DIVIDER / 1000.0;
}

void setup() {
  Serial.begin(115200);
  analogSetAttenuation(ADC_11db);
  delay(1000);

  // Calibrate zero point (keep nothing connected to the load terminals)
  float sum = 0;
  for (int i = 0; i < 2000; i++) {
    sum += readSensorVolts();
    delay(1);
  }
  zeroPoint = sum / 2000.0;
  Serial.print("Zero point: ");
  Serial.print(zeroPoint, 3);
  Serial.println(" V");
}

void loop() {
  float sum = 0;
  for (int i = 0; i < 500; i++) {
    sum += readSensorVolts();
    delay(1);
  }
  float v = sum / 500.0;
  Serial.print("Sensor voltage: ");
  Serial.print(v, 3);
  Serial.print(" V   Current: ");
  Serial.print((v - zeroPoint) / SENSITIVITY, 2);
  Serial.println(" A");
  delay(500);
}