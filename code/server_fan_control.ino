/**
 * @file    server_fan_control.ino
 * @brief   Temperaturgesteuerte Lüfterregelung mit RFID-Zugangsschutz (Joy-Pi Advanced / ESP32).
 *
 * Hardware-Konfiguration (Joy-Pi DIP-Schalter):
 * - EIN: A8 (Lüfter), A10 (DS18B20), A12 (RFID), C3 (Encoder DT), C4 (Encoder CLK), C5 (Encoder SW)
 * - AUS: Übrige Schalter auf diesen Kanälen (insb. B12, C12) sowie B9 (LED-Matrix; erfordert Kaltstart).
 */

#include <Wire.h>
#include <SPI.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <MFRC522.h>
#include <hd44780.h>
#include <hd44780ioClass/hd44780_I2Cexp.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// Hardware-Pinbelegung (ESP32 GPIO)
const int PIN_FAN_PWM = 14;
const int PIN_ONEWIRE = 16;
const int PIN_RFID_CS = 5;
const int PIN_ENC_DT  = 33;
const int PIN_ENC_CLK = 13;
const int PIN_ENC_SW  = 4;

// Regelungs- und Sicherheitsparameter
const String ERLAUBTE_UID     = "CB 49 64 73";
const float  SOLL_MIN         = 15.0;  // °C
const float  SOLL_MAX         = 50.0;  // °C
const int    LUEFTER_MIN_PROZ = 35;    // Minimale Anlauf-/Halteleistung [%]
const float  HYSTERESE        = 0.5;   // °C; verhindert Takten im Grenzbereich
const unsigned long ENTSPERR_ZEIT = 30000; // ms

// Peripherie-Instanzen
OneWire           oneWire(PIN_ONEWIRE);
DallasTemperature sensors(&oneWire);
MFRC522           rfid(PIN_RFID_CS, MFRC522::UNUSED_PIN);
hd44780_I2Cexp    lcd(0x21);
// I2C-Takt explizit auf 100 kHz begrenzen, da der gemeinsame Bus mit dem HD44780-Expander sonst instabil wird
Adafruit_SSD1306  oled(128, 64, &Wire, -1, 100000UL, 100000UL);

// Systemzustand
float istTemp        = 20.0;
float sollTemp       = 25.0;
bool  sensorFehler   = false;
bool  luefterAktiv   = false;
int   luefterProzent = 0;

bool          entsperrt     = false;
unsigned long entsperrtSeit = 0;
bool          abgelehnt     = false;
unsigned long abgelehntSeit = 0;
int           letzterClk    = HIGH;

// Zeitstempel für nicht-blockierendes Scheduling
unsigned long letzteTempMessung = 0;
unsigned long letzterRfidCheck  = 0;
unsigned long letztesLcdUpdate  = 0;
unsigned long letzterEncoderMs  = 0;

// Dirty-Checking-Cache zur Vermeidung unnötiger I2C-Transfers und Display-Flackerns
String letzteLcdZeile1  = "";
String letzteLcdZeile2  = "";
bool   letzterOledStatus  = true;
int    letzteOledSekunden = -1;
bool   letztesAbgelehnt   = false;

void setup() {
  Serial.begin(115200);

  Wire.begin(21, 22);
  Wire.setClock(100000);
  SPI.begin(18, 19, 23, PIN_RFID_CS);

  pinMode(PIN_ENC_DT,  INPUT_PULLUP);
  pinMode(PIN_ENC_CLK, INPUT_PULLUP);
  pinMode(PIN_ENC_SW,  INPUT_PULLUP);
  letzterClk = digitalRead(PIN_ENC_CLK);

  // Asynchronen Messmodus aktivieren, um die Hauptschleife nicht durch 750 ms Konvertierungszeit zu blockieren
  sensors.begin();
  sensors.setWaitForConversion(false);
  sensors.requestTemperatures();

  // Lüfter-Selbsttest; die 800 ms überbrücken gleichzeitig die erste DS18B20-Konvertierung
  pinMode(PIN_FAN_PWM, OUTPUT);
  analogWrite(PIN_FAN_PWM, 255);
  delay(800);
  analogWrite(PIN_FAN_PWM, 0);

  // Maximale Empfängerverstärkung zur Kompensation der Dämpfung durch das Joy-Pi-Gehäuse
  rfid.PCD_Init();
  rfid.PCD_SetAntennaGain(rfid.RxGain_max);

  lcd.begin(16, 2);
  lcd.backlight();
  lcd.clear();

  oled.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  oled.clearDisplay();
  oled.display();

  Serial.println("System bereit.");
}

void loop() {
  messeTemperatur();
  pruefeRfid();
  pruefeEncoder();
  regleLuefter();
  aktualisiereAnzeigen();
}

/**
 * @brief Liest den DS18B20 im 1-Sekunden-Intervall asynchron aus und erkennt Sensorausfälle.
 */
void messeTemperatur() {
  if (millis() - letzteTempMessung < 1000) return;
  letzteTempMessung = millis();

  float t = sensors.getTempCByIndex(0);
  sensors.requestTemperatures();

  if (t == DEVICE_DISCONNECTED_C) {
    sensorFehler = true;
  } else {
    istTemp = t;
    sensorFehler = false;
  }

  Serial.printf("Ist: %.1f C | Soll: %.1f C | Luefter: %d%% | %s\n",
                istTemp, sollTemp, luefterProzent, entsperrt ? "FREI" : "GESPERRT");
}

/**
 * @brief Formatiert die zuletzt gelesene RFID-UID als Hex-String (z. B. "CB 49 64 73").
 */
String leseUid() {
  String uid = "";
  for (byte i = 0; i < rfid.uid.size; i++) {
    if (rfid.uid.uidByte[i] < 0x10) uid += "0";
    uid += String(rfid.uid.uidByte[i], HEX);
    if (i < rfid.uid.size - 1) uid += " ";
  }
  uid.toUpperCase();
  return uid;
}

/**
 * @brief Verwaltet RFID-Authentifizierung sowie Timeouts für Freigabe und Ablehnungsmeldung.
 */
void pruefeRfid() {
  if (entsperrt && (millis() - entsperrtSeit >= ENTSPERR_ZEIT)) {
    entsperrt = false;
    Serial.println("RFID: Automatisch gesperrt.");
  }

  if (abgelehnt && (millis() - abgelehntSeit >= 2000)) {
    abgelehnt = false;
  }

  // Polling-Intervall begrenzen, um SPI-Buslast gering zu halten
  if (millis() - letzterRfidCheck < 200) return;
  letzterRfidCheck = millis();

  if (rfid.PICC_IsNewCardPresent() && rfid.PICC_ReadCardSerial()) {
    String geleseneUid = leseUid();

    if (geleseneUid == ERLAUBTE_UID) {
      entsperrt     = true;
      abgelehnt     = false;
      entsperrtSeit = millis();
      Serial.println("RFID: Zugriff erlaubt (" + geleseneUid + ")");
    } else {
      abgelehnt     = true;
      abgelehntSeit = millis();
      Serial.println("RFID: Zugriff verweigert (" + geleseneUid + ")");
    }

    rfid.PICC_HaltA();
    rfid.PCD_StopCrypto1();
  }
}

/**
 * @brief Wertet den Drehencoder (Sollwert in 0,5-°C-Schritten) und den Taster (Sofortsperre) aus.
 */
void pruefeEncoder() {
  int clkJetzt = digitalRead(PIN_ENC_CLK);

  // Fallende Flanke an CLK mit 5 ms Software-Entprellung auswerten
  if (clkJetzt == LOW && letzterClk == HIGH && (millis() - letzterEncoderMs > 5)) {
    letzterEncoderMs = millis();

    if (entsperrt) {
      if (digitalRead(PIN_ENC_DT) == HIGH) {
        sollTemp += 0.5;
      } else {
        sollTemp -= 0.5;
      }
      sollTemp = constrain(sollTemp, SOLL_MIN, SOLL_MAX);
      aktualisiereLcd(); // Sofortiges visuelles Feedback ohne Warten auf den 250-ms-Zyklus
    }
  }
  letzterClk = clkJetzt;

  if (digitalRead(PIN_ENC_SW) == LOW && entsperrt) {
    entsperrt = false;
    aktualisiereLcd();
  }
}

/**
 * @brief Berechnet die PWM-Lüfterleistung (linear zwischen Sollwert und Sollwert + 10 °C) inkl. Failsafe.
 */
void regleLuefter() {
  int neuerWert = 0;

  if (sensorFehler) {
    // Failsafe: Volllast bei Sensorausfall zum Schutz vor Überhitzung
    neuerWert = 100;
  } else {
    float differenz = istTemp - sollTemp;

    if (differenz >= 0.0) {
      luefterAktiv = true;
    } else if (differenz <= -HYSTERESE) {
      luefterAktiv = false;
    }

    if (luefterAktiv) {
      // Kennlinie: LUEFTER_MIN_PROZ bei 0 °C Differenz bis 100 % bei +10 °C Differenz
      neuerWert = LUEFTER_MIN_PROZ + (int)((differenz / 10.0) * (100 - LUEFTER_MIN_PROZ));
      neuerWert = constrain(neuerWert, LUEFTER_MIN_PROZ, 100);
    }
  }

  if (neuerWert != luefterProzent) {
    // Anlaufimpuls (Kickstart) zur Überwindung des Losbrechmoments aus dem Stillstand
    if (luefterProzent == 0 && neuerWert > 0) {
      analogWrite(PIN_FAN_PWM, 255);
      delay(150);
    }

    luefterProzent = neuerWert;
    int pwmWert = map(luefterProzent, 0, 100, 0, 255);
    analogWrite(PIN_FAN_PWM, pwmWert);
  }
}

void aktualisiereAnzeigen() {
  aktualisiereOled();

  if (millis() - letztesLcdUpdate >= 250) {
    letztesLcdUpdate = millis();
    aktualisiereLcd();
  }
}

/**
 * @brief Schreibt Ist-/Soll-Temperatur, Lüfterleistung und Sperrstatus zeilenweise bei Änderung aufs LCD.
 */
void aktualisiereLcd() {
  char puffer1[17];
  char puffer2[17];

  // \xDF entspricht dem Gradzeichen (°) im HD44780-Zeichensatz; feste Breite von 16 Zeichen verhindert Artefakte
  if (sensorFehler) {
    snprintf(puffer1, sizeof(puffer1), "Ist FEHLER L100%%");
  } else {
    snprintf(puffer1, sizeof(puffer1), "Ist%5.1f\xDF" "C L%3d%%", istTemp, luefterProzent);
  }

  snprintf(puffer2, sizeof(puffer2), "Soll%5.1f\xDF" "C %s", sollTemp, entsperrt ? "FREI" : "LOCK");

  String zeile1 = String(puffer1);
  String zeile2 = String(puffer2);

  if (zeile1 != letzteLcdZeile1) {
    lcd.setCursor(0, 0);
    lcd.print(zeile1);
    letzteLcdZeile1 = zeile1;
  }

  if (zeile2 != letzteLcdZeile2) {
    lcd.setCursor(0, 1);
    lcd.print(zeile2);
    letzteLcdZeile2 = zeile2;
  }
}

/**
 * @brief Rendert den Zugriffsstatus und die verbleibende Entsperrzeit inkl. Fortschrittsbalken auf dem OLED.
 */
void aktualisiereOled() {
  int restSekunden = 0;
  if (entsperrt) {
    unsigned long vergangen = millis() - entsperrtSeit;
    if (vergangen < ENTSPERR_ZEIT) {
      // Aufrunden auf ganze Sekunden, damit die Anzeige nicht vor Ablauf auf 0 springt
      restSekunden = (ENTSPERR_ZEIT - vergangen + 999) / 1000;
    }
  }

  if (entsperrt == letzterOledStatus &&
      restSekunden == letzteOledSekunden &&
      abgelehnt == letztesAbgelehnt) return;
  letzterOledStatus  = entsperrt;
  letzteOledSekunden = restSekunden;
  letztesAbgelehnt   = abgelehnt;

  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);

  if (entsperrt) {
    oled.setTextSize(2);
    oled.setCursor(0, 4);
    oled.print("Entsperrt");
    oled.setCursor(0, 28);
    oled.print("Noch ");
    oled.print(restSekunden);
    oled.print(" s");

    int balkenBreite = map(restSekunden, 0, ENTSPERR_ZEIT / 1000, 0, 124);
    oled.drawRect(0, 52, 128, 12, SSD1306_WHITE);
    oled.fillRect(2, 54, balkenBreite, 8, SSD1306_WHITE);
  } else if (abgelehnt) {
    oled.setTextSize(2);
    oled.setCursor(0, 10);
    oled.print("Abgelehnt!");
    oled.setTextSize(1);
    oled.setCursor(0, 42);
    oled.print("Chip nicht berechtigt");
  } else {
    oled.setTextSize(2);
    oled.setCursor(0, 10);
    oled.print("Gesperrt");
    oled.setTextSize(1);
    oled.setCursor(0, 42);
    oled.print("RFID-Tag scannen");
  }
  oled.display();
}
