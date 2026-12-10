
# Serverschrank-Lüftersteuerung (Antlantec GmbH)

Prototyp für ein aktives Temperaturmanagementsystem für einen Serverschrank auf Basis eines **ESP32** und des **Joy-Pi Advanced**.

## Gruppenmitglieder
- Christian Eckert
- Christian Koch

---

## Bild / Video der Schaltung
![Fertige Schaltung aufgebaut](media/Top_Ansicht.jpg)


https://github.com/user-attachments/assets/973a9b3f-4580-4067-9123-20279724bed3

Schematisches Video


https://github.com/user-attachments/assets/0c8168f5-f9db-45fe-aebf-6bf33800aa30


Live Demonstration der Schaltung auf eine Joy-Pi

---

## Funktionsbeschreibung

Das System überwacht kontinuierlich die Temperatur im Serverschrank (Istwert) und regelt einen PWM-Lüfter automatisch anhand einer einstellbaren Zieltemperatur (Sollwert).

### Kernfunktionen
1. **Temperaturmessung (DS18B20):**
   Die Ist-Temperatur wird einmal pro Sekunde über den OneWire-Bus ausgelesen. Die Messung erfolgt nicht-blockierend, sodass das System jederzeit flüssig auf Eingaben reagiert.
2. **Automatische Lüfterregelung (PWM mit Hysterese):**
   - Sobald die Ist-Temperatur den Sollwert erreicht, startet der Lüfter mit einem kurzen **Anlaufimpuls (100 % für 150 ms)**, um das Losbrechmoment zu überwinden.
   - Danach wird die Drehzahl linear zwischen **35 %** (bei 0 °C Differenz) und **100 %** (ab +10 °C über Sollwert) geregelt.
   - Eine **Hysterese von 0,5 °C** verhindert ständiges Ein- und Ausschalten (Takten) um den Schaltpunkt herum.
   - **Failsafe-Funktion:** Fällt der Temperatursensor aus (Kabelbruch / Wert `-127 °C`), schaltet der Lüfter zum Schutz der Server automatisch auf **100 % Dauerbetrieb**.
3. **Zugangskontrolle per RFID (MFRC522):**
   Um unbefugte Änderungen am Sollwert zu verhindern, ist die Bedienung standardmäßig gesperrt (`LOCK`). Erst nach dem Scannen eines berechtigten Admin-Chips (UID: `CB 49 64 73`) wird der Drehencoder für **30 Sekunden** freigegeben (`FREI`). Durch Drücken des Encoder-Tasters kann das System jederzeit sofort wieder gesperrt werden.
4. **Bedienung & Anzeigen (LCD & OLED):**
   - **16x2 LCD:** Zeigt dauerhaft die Ist-Temperatur, die aktuelle Lüfterleistung in Prozent, die Soll-Temperatur (einstellbar von 15,0 °C bis 50,0 °C in 0,5 °C-Schritten) sowie den Sperrstatus (`LOCK`/`FREI`).
   - **OLED-Display (SSD1306):** Zeigt den Sicherheitsstatus (`Gesperrt`, `Abgelehnt!` oder `Entsperrt` inklusive Restzeit-Countdown und Fortschrittsbalken).

---

## Schaltplan & Hardware-Konfiguration

![Aufbau der Schaltung](media/FIT61-Krusarbeit_ESP32_Temperatursteuerung_Schaltplan.png)
![Aufbau auf dem Steckbrett](media/FIT61-Krusarbeit_ESP32_Temperatursteuerung_Steckbrett.png)

*(Disclaimer: Die Nummerierten Pins auf dem Schaltplan entsprechen NICHT! denen im Code!)*

### Schalterstellungen am Joy-Pi Advanced
- **EIN:** `A8` (Lüfter), `A10` (DS18B20), `A12` (RFID), `C3` (Encoder DT), `C4` (Encoder CLK), `C5` (Encoder Taster)

![Auswahl der Sensor Schalter](media/Sensor_selection.jpg)

### Pinbelegung (ESP32)
| Komponente | Joy-Pi Schalter | ESP32 GPIO | Schnittstelle |
| :--- | :--- | :--- | :--- |
| Lüfter (PWM) | A8 | GPIO 14 | PWM |
| Temperatursensor (DS18B20) | A10 | GPIO 16 | OneWire |
| RFID-Leser (MFRC522) | A12 | GPIO 5 (CS) | SPI (SCK 18, MISO 19, MOSI 23) |
| Drehencoder (DT / CLK / SW) | C3 / C4 / C5 | GPIO 33 / 13 / 4 | Digital (INPUT_PULLUP) |
| 16x2 LCD & OLED Display | Intern | GPIO 21 (SDA), 22 (SCL) | I2C (`0x21` & `0x3C` @ 100 kHz) |

---

## Verwendete Bibliotheken (im Ordner `/lib`)
- `OneWire` & `DallasTemperature` (DS18B20 Temperatursensor)
- `MFRC522` (RFID-Lesemodul)
- `hd44780` (I2C 16x2 LCD)
- `Adafruit_GFX` & `Adafruit_SSD1306` (I2C OLED-Display)
