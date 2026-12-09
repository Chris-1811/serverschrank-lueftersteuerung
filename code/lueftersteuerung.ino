/*
 * ============================================================================
 *  Joy-Pi Advanced + ESP32: Serverschrank-Lüftersteuerung
 * ============================================================================
 *  SCHALTERSTELLUNG:
 *    EIN: A8 (Lüfter), A10 (DS18B20), A12 (RFID),
 *         C3 (Encoder DT), C4 (Encoder CLK), C5 (Encoder Taster)
 *    AUS: Alle anderen Schalter auf diesen Kanalnummern (besonders B12 & C12!)
 *         B9 (LED-Matrix) auf AUS + Joy-Pi einmal neu starten (Strom trennen).
 * ============================================================================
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
 
// ============================================================================
//  1. PINS & EINSTELLUNGEN
// ============================================================================
const int PIN_FAN_PWM = 14;  // A8:  Lüfter (PWM)
const int PIN_ONEWIRE = 16;  // A10: Temperatursensor DS18B20
const int PIN_RFID_CS = 5;   // A12: RFID-Leser (SPI Chip Select)
const int PIN_ENC_DT  = 33;  // C3:  Drehencoder Richtung (DT)
const int PIN_ENC_CLK = 13;  // C4:  Drehencoder Takt (CLK)
const int PIN_ENC_SW  = 4;   // C5:  Drehencoder Taster
 
const String ERLAUBTE_UID     = "CB 49 64 73"; // Berechtigter Admin-Chip
const float  SOLL_MIN         = 15.0;          // Minimaler Sollwert [°C]
const float  SOLL_MAX         = 50.0;          // Maximaler Sollwert [°C]
const int    LUEFTER_MIN_PROZ = 35;            // Mindestleistung, damit Lüfter dreht [%]
const float  HYSTERESE        = 0.5;           // Abschalt-Puffer gegen ständiges Takten [°C]
const unsigned long ENTSPERR_ZEIT = 30000;     // RFID-Freigabe für 30 Sekunden
 
// ============================================================================
//  2. OBJEKTE & ZUSTANDSVARIABLEN
// ============================================================================
OneWire           oneWire(PIN_ONEWIRE);
DallasTemperature sensors(&oneWire);
MFRC522           rfid(PIN_RFID_CS, MFRC522::UNUSED_PIN);
hd44780_I2Cexp    lcd(0x21);
// WICHTIG: 100000UL zwingt das OLED auf 100 kHz, damit das LCD am selben I2C-Bus stabil bleibt!
Adafruit_SSD1306  oled(128, 64, &Wire, -1, 100000UL, 100000UL);
 
// Mess- und Regelwerte
float istTemp        = 20.0;
float sollTemp       = 25.0;
bool  sensorFehler   = false;
bool  luefterAktiv   = false;
int   luefterProzent = 0;
 
// RFID & Encoder
bool          entsperrt     = false;
unsigned long entsperrtSeit = 0;
bool          abgelehnt     = false;
unsigned long abgelehntSeit = 0;
int           letzterClk    = HIGH;
 
// Zeitstempel für millis() (ersetzt blockierende delays)
unsigned long letzteTempMessung = 0;
unsigned long letzterRfidCheck  = 0;
unsigned long letztesLcdUpdate  = 0;
unsigned long letzterEncoderMs  = 0;
 
// Merker für Displays, damit nur bei echten Änderungen neu gezeichnet wird
String letzteLcdZeile1  = "";
String letzteLcdZeile2  = "";
bool   letzterOledStatus  = true;
int    letzteOledSekunden = -1;
bool   letztesAbgelehnt   = false;
 
// ============================================================================
//  3. SETUP (Läuft einmal beim Einschalten)
// ============================================================================
void setup() {
  Serial.begin(115200);
 
  // Bus-Systeme (I2C mit stabilen 100 kHz für LCD & OLED, SPI für RFID) starten
  Wire.begin(21, 22);
  Wire.setClock(100000);
  SPI.begin(18, 19, 23, PIN_RFID_CS);
 
  // Encoder-Pins mit internem Pull-Up-Widerstand konfigurieren
  pinMode(PIN_ENC_DT,  INPUT_PULLUP);
  pinMode(PIN_ENC_CLK, INPUT_PULLUP);
  pinMode(PIN_ENC_SW,  INPUT_PULLUP);
  letzterClk = digitalRead(PIN_ENC_CLK);
 
  // Temperatursensor starten (nicht-blockierend)
  sensors.begin();
  sensors.setWaitForConversion(false);
  sensors.requestTemperatures(); // Erste Messung direkt anstoßen
 
  // Kurzer Lüfter-Selbsttest (währenddessen beendet der DS18B20 die erste Messung)
  pinMode(PIN_FAN_PWM, OUTPUT);
  analogWrite(PIN_FAN_PWM, 255); // 100 %
  delay(800);
  analogWrite(PIN_FAN_PWM, 0);   // Aus
 
  // RFID starten (maximale Antennenleistung wegen Joy-Pi-Gehäuse)
  rfid.PCD_Init();
  rfid.PCD_SetAntennaGain(rfid.RxGain_max);
 
  // LCD starten
  lcd.begin(16, 2);
  lcd.backlight();
  lcd.clear();
 
  // OLED starten
  oled.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  oled.clearDisplay();
  oled.display();
 
  Serial.println("System bereit.");
}
 
// ============================================================================
//  4. HAUPTSCHLEIFE (Läuft dauerhaft)
// ============================================================================
void loop() {
  messeTemperatur();
  pruefeRfid();
  pruefeEncoder();
  regleLuefter();
  aktualisiereAnzeigen();
}
 
// ============================================================================
//  5. FUNKTIONEN
// ============================================================================
 
// --- A) Temperatur einmal pro Sekunde auslesen ---
void messeTemperatur() {
  if (millis() - letzteTempMessung < 1000) return;
  letzteTempMessung = millis();
 
  float t = sensors.getTempCByIndex(0);
  sensors.requestTemperatures(); // Nächste Messung direkt im Hintergrund starten
 
  // Bei Kabelbruch/Defekt liefert die Bibliothek -127 °C (DEVICE_DISCONNECTED_C)
  if (t == DEVICE_DISCONNECTED_C) {
    sensorFehler = true;
  } else {
    istTemp = t;
    sensorFehler = false;
  }
 
  Serial.printf("Ist: %.1f C | Soll: %.1f C | Luefter: %d%% | %s\n",
                istTemp, sollTemp, luefterProzent, entsperrt ? "FREI" : "GESPERRT");
}
 
// --- B) RFID-Tag prüfen & 30-Sekunden-Sperre verwalten ---
String leseUid() {
  String uid = "";
  for (byte i = 0; i < rfid.uid.size; i++) {
    if (rfid.uid.uidByte[i] < 0x10) uid += "0"; // Führende Null ergänzen
    uid += String(rfid.uid.uidByte[i], HEX);
    if (i < rfid.uid.size - 1) uid += " ";
  }
  uid.toUpperCase();
  return uid;
}
 
void pruefeRfid() {
  // Automatisch wieder sperren, wenn 30 Sekunden um sind
  if (entsperrt && (millis() - entsperrtSeit >= ENTSPERR_ZEIT)) {
    entsperrt = false;
    Serial.println("RFID: Automatisch gesperrt.");
  }
 
  // "Abgelehnt"-Hinweis nach 2 Sekunden wieder ausblenden
  if (abgelehnt && (millis() - abgelehntSeit >= 2000)) {
    abgelehnt = false;
  }
 
  // Nur alle 200 ms nach einer neuen Karte fragen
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
 
// --- C) Drehencoder & Taster auslesen ---
void pruefeEncoder() {
  int clkJetzt = digitalRead(PIN_ENC_CLK);
 
  // Auf fallende Flanke an CLK reagieren (mit 5 ms Entprellung)
  if (clkJetzt == LOW && letzterClk == HIGH && (millis() - letzterEncoderMs > 5)) {
    letzterEncoderMs = millis();
 
    if (entsperrt) {
      // DT entscheidet über die Drehrichtung (bei Bedarf + und - tauschen)
      if (digitalRead(PIN_ENC_DT) == HIGH) {
        sollTemp += 0.5;
      } else {
        sollTemp -= 0.5;
      }
      sollTemp = constrain(sollTemp, SOLL_MIN, SOLL_MAX);
      aktualisiereLcd(); // Änderung sofort sichtbar machen
    }
  }
  letzterClk = clkJetzt;
 
  // Druck auf den Encoder-Taster sperrt sofort wieder
  if (digitalRead(PIN_ENC_SW) == LOW && entsperrt) {
    entsperrt = false;
    aktualisiereLcd();
  }
}
 
// --- D) Lüfterdrehzahl berechnen & per PWM ausgeben ---
void regleLuefter() {
  int neuerWert = 0;
 
  if (sensorFehler) {
    // Failsafe: Bei Sensorausfall volle Kühlung zum Schutz der Server
    neuerWert = 100;
  } else {
    float differenz = istTemp - sollTemp;
 
    // Hysterese: Einschalten ab Sollwert, Ausschalten erst 0,5 °C darunter
    if (differenz >= 0.0) {
      luefterAktiv = true;
    } else if (differenz <= -HYSTERESE) {
      luefterAktiv = false;
    }
 
    if (luefterAktiv) {
      // Linear von 35 % (bei 0 °C Diff.) bis 100 % (bei +10 °C Diff.)
      neuerWert = LUEFTER_MIN_PROZ + (int)((differenz / 10.0) * (100 - LUEFTER_MIN_PROZ));
      neuerWert = constrain(neuerWert, LUEFTER_MIN_PROZ, 100);
    }
  }
 
  // PWM-Ausgang nur aktualisieren, wenn sich der Zielwert geändert hat
  if (neuerWert != luefterProzent) {
    // Kurzer Anlaufimpuls, damit der Lüfter aus dem Stand sicher anläuft
    if (luefterProzent == 0 && neuerWert > 0) {
      analogWrite(PIN_FAN_PWM, 255);
      delay(150);
    }
 
    luefterProzent = neuerWert;
    int pwmWert = map(luefterProzent, 0, 100, 0, 255); // 0..100 % -> 0..255
    analogWrite(PIN_FAN_PWM, pwmWert);
  }
}
 
// --- E) Displays (LCD & OLED) aktualisieren ---
void aktualisiereAnzeigen() {
  aktualisiereOled();
 
  // LCD alle 250 ms prüfen (schreibt aber nur, wenn sich Text geändert hat)
  if (millis() - letztesLcdUpdate >= 250) {
    letztesLcdUpdate = millis();
    aktualisiereLcd();
  }
}
 
void aktualisiereLcd() {
  char puffer1[17]; // Genau 16 Zeichen + Nullterminator
  char puffer2[17];
 
  if (sensorFehler) {
    snprintf(puffer1, sizeof(puffer1), "Ist FEHLER L100%%");
  } else {
    // Beispiel: "Ist 24.5°C L 35%" (immer exakt 16 Zeichen lang)
    snprintf(puffer1, sizeof(puffer1), "Ist%5.1f\xDF" "C L%3d%%", istTemp, luefterProzent);
  }
 
  // Beispiel: "Soll 25.0°C LOCK" (immer exakt 16 Zeichen lang)
  snprintf(puffer2, sizeof(puffer2), "Soll%5.1f\xDF" "C %s", sollTemp, entsperrt ? "FREI" : "LOCK");
 
  String zeile1 = String(puffer1);
  String zeile2 = String(puffer2);
 
  // Nur senden, wenn sich die jeweilige Zeile geändert hat -> verhindert Flackern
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
 
void aktualisiereOled() {
  int restSekunden = 0;
  if (entsperrt) {
    unsigned long vergangen = millis() - entsperrtSeit;
    if (vergangen < ENTSPERR_ZEIT) {
      restSekunden = (ENTSPERR_ZEIT - vergangen + 999) / 1000;
    }
  }
 
  // Nur neu zeichnen, wenn sich Status oder Sekundenzahl geändert haben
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
 
    // Fortschrittsbalken unten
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