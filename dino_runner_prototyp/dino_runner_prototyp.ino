/*
  Dino-Runner fuer das BBS-Einbeck-ESP32-Board (LF07)
  ---------------------------------------------------
  Hardware (laut AB03 / AB04, nichts umzuverdrahten):
    - OLED SSD1306, 128x64, I2C-Adresse 0x3C (SDA = GPIO 21, SCL = GPIO 22)
    - 9 Kurzhubtaster ueber Widerstandsmatrix an GPIO 36 (SVP)
    - Lautsprecher SP1 an GPIO 25 (laut Board-Schaltplan)
    - LEDs (laut Board-Schaltplan): gruen = GPIO 18, gelb = GPIO 19, rot = GPIO 23

  LEDs:
    - gruen: leuchtet kurz beim Spielstart
    - gelb:  leuchtet, solange man springt oder sich duckt
    - rot:   leuchtet nach dem Game Over bis zum Neustart
    - alle blinken durcheinander (+ Fanfare), wenn der Highscore gebrochen wird

  Steuerung (Tasternummern laut Board-Schaltplan):
    - S4 bis S9 = Springen
    - S1 bis S3 = Ducken (in der Luft: schneller fallen)
    - jeder Taster startet das Spiel bzw. startet neu
  Die Unterscheidung laeuft ueber die Abweichung vom ADC-Ruhewert:
  kleine Abweichung = Springen, grosse Abweichung = Ducken.

  Bibliotheken: Adafruit GFX Library, Adafruit SSD1306 (wie in AB03)
*/

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire);

// ---------- Taster ----------
const int adcPin = 36;          // GPIO 36 (SVP), Tastermatrix
const int tasterSchwelle = 60;  // Mindestabweichung vom Ruhewert (ADC-Digits)
const int duckSchwelle = 1000;  // ab dieser Abweichung zaehlt der Taster als "Ducken"
int ruheWert = 0;               // wird in setup() gemessen (kein Taster gedrueckt)

// ---------- LEDs ----------
const int ledGruen = 18;
const int ledGelb = 19;
const int ledRot = 23;
const unsigned long gruenDauer = 500;    // ms nach dem Start
const unsigned long blinkDauer = 1200;   // ms Rekord-Blinken
unsigned long gruenBis = 0;
unsigned long blinkBis = 0;
bool rekordGemeldet = false;             // pro Spiel nur einmal feiern

// ---------- Klang ----------
const int lautsprecherPin = 25; // SP1 laut Board-Schaltplan

struct Note {
  int frequenz;   // Hz, 0 = Pause
  int dauer;      // ms
};
// Alle 100 Punkte: zwei kurze, aufsteigende Toene
const Note klangPunkte[] = { {1047, 70}, {1568, 110} };
// Game Over: absteigende Tonfolge
const Note klangGameOver[] = { {392, 120}, {330, 120}, {262, 120}, {196, 300} };

// Neuer Highscore: kleine Fanfare
const Note klangRekord[] = { {784, 80}, {988, 80}, {1175, 80}, {1568, 90}, {0, 40}, {1568, 220} };

const Note *aktuellerKlang = nullptr;
int klangLaenge = 0;
int klangIndex = 0;
unsigned long notenEnde = 0;

// ---------- Spielfeld ----------
const int bodenY = 56;          // y-Koordinate der Bodenlinie
const int laeuferX = 12;        // feste x-Position der Spielfigur
const int laeuferBreite = 12;
const int laeuferHoehe = 17;
const int duckHoehe = 9;        // Hoehe der geduckten Figur
const int duckBreite = 16;

// Flugsaurier: so hoch, dass man stehend dagegen laeuft, geduckt aber durchpasst
const int fliegerBreite = 13;
const int fliegerUnten = bodenY - 11;   // Unterkante
const int fliegerOben = bodenY - 21;    // Oberkante
const int fliegerAbPunkte = 100;        // erst ab diesem Punktestand

// ---------- Physik ----------
const float schwerkraft = 0.45;      // Pixel pro Frame^2
const float sprungKraft = -5.2;      // Startgeschwindigkeit beim Absprung
const float startTempo = 3.0;        // Pixel pro Frame
const float maxTempo = 6.0;
const unsigned long frameDauer = 33; // ms -> ca. 30 Bilder pro Sekunde

// ---------- Hindernisse ----------
struct Hindernis {
  float x;
  int breite;
  int hoehe;
  bool fliegt;    // true = Flugsaurier, false = Kaktus
  bool aktiv;
};
const int maxHindernisse = 3;
Hindernis hindernisse[maxHindernisse];
float abstandBisNaechstes = 0;

// ---------- Spielzustand ----------
enum Zustand { START, LAEUFT, GAME_OVER };
enum Eingabe { KEINE, SPRINGEN, DUCKEN };
Zustand zustand = START;

float laeuferY = bodenY;        // y-Position der Fuesse
float geschwindigkeitY = 0;
bool amBoden = true;
bool geduckt = false;
float tempo = startTempo;
float punkte = 0;
int highscore = 0;
int bodenVersatz = 0;
unsigned long frameZaehler = 0;
unsigned long letzterFrame = 0;
unsigned long gameOverZeit = 0;
bool tasterVorher = false;

// =====================================================================
// Eingabe
// =====================================================================

// Mittelt vier Messungen, um das ADC-Rauschen zu glaetten
int leseAdc() {
  long summe = 0;
  for (int i = 0; i < 4; i++) {
    summe += analogRead(adcPin);
  }
  return summe / 4;
}

// Ordnet die Abweichung vom Ruhewert einer Aktion zu
Eingabe leseEingabe() {
  int abweichung = abs(leseAdc() - ruheWert);
  if (abweichung > duckSchwelle) return DUCKEN;
  if (abweichung > tasterSchwelle) return SPRINGEN;
  return KEINE;
}

// =====================================================================
// Klang (ohne delay(), damit das Spiel nicht stockt)
// =====================================================================

void spieleNote(const Note &n) {
  if (n.frequenz > 0) {
    tone(lautsprecherPin, n.frequenz);
  } else {
    noTone(lautsprecherPin);
  }
  notenEnde = millis() + n.dauer;
}

// Startet eine Tonfolge; ein laufender Klang wird dabei abgebrochen
void starteKlang(const Note *klang, int laenge) {
  aktuellerKlang = klang;
  klangLaenge = laenge;
  klangIndex = 0;
  spieleNote(aktuellerKlang[0]);
}

// Wird in jedem loop()-Durchlauf aufgerufen und schaltet zur naechsten Note
void aktualisiereKlang() {
  if (aktuellerKlang == nullptr || millis() < notenEnde) return;
  klangIndex++;
  if (klangIndex < klangLaenge) {
    spieleNote(aktuellerKlang[klangIndex]);
  } else {
    noTone(lautsprecherPin);
    aktuellerKlang = nullptr;
  }
}

// =====================================================================
// LEDs
// =====================================================================

void aktualisiereLeds() {
  if (millis() < blinkBis) {
    // Rekord: alle zwei Frames ein neues Zufallsmuster
    if (frameZaehler % 2 == 0) {
      digitalWrite(ledGruen, random(2));
      digitalWrite(ledGelb, random(2));
      digitalWrite(ledRot, random(2));
    }
    return;
  }
  bool aktion = zustand == LAEUFT && (!amBoden || geduckt);
  digitalWrite(ledGruen, millis() < gruenBis ? HIGH : LOW);
  digitalWrite(ledGelb, aktion ? HIGH : LOW);
  digitalWrite(ledRot, zustand == GAME_OVER ? HIGH : LOW);
}

// =====================================================================
// Spiel-Logik
// =====================================================================

void neuesSpiel() {
  for (int i = 0; i < maxHindernisse; i++) {
    hindernisse[i].aktiv = false;
  }
  laeuferY = bodenY;
  geschwindigkeitY = 0;
  amBoden = true;
  geduckt = false;
  tempo = startTempo;
  punkte = 0;
  abstandBisNaechstes = 90;
  rekordGemeldet = false;
  blinkBis = 0;
  gruenBis = millis() + gruenDauer;
  zustand = LAEUFT;
}

void erzeugeHindernis() {
  for (int i = 0; i < maxHindernisse; i++) {
    if (!hindernisse[i].aktiv) {
      hindernisse[i].x = SCREEN_WIDTH;
      // ab 100 Punkten ist etwa jedes dritte Hindernis ein Flugsaurier
      hindernisse[i].fliegt = punkte >= fliegerAbPunkte && random(3) == 0;
      if (hindernisse[i].fliegt) {
        hindernisse[i].breite = fliegerBreite;
        hindernisse[i].hoehe = fliegerUnten - fliegerOben;
      } else {
        hindernisse[i].breite = random(5, 11);   // 5..10 Pixel
        hindernisse[i].hoehe = random(9, 16);    // 9..15 Pixel
      }
      hindernisse[i].aktiv = true;
      break;
    }
  }
  // Abstand waechst mit dem Tempo, damit es fair bleibt
  abstandBisNaechstes = random(70, 140) + tempo * 10;
}

bool kollision(const Hindernis &h) {
  // Hitbox der Figur etwas kleiner als die Grafik (verzeiht knappe Spruenge)
  int links = laeuferX + 2;
  int rechts = laeuferX + (geduckt ? duckBreite : laeuferBreite) - 2;
  int unten = (int)laeuferY;
  int oben = unten - (geduckt ? duckHoehe : laeuferHoehe) + 2;

  // Rechteck des Hindernisses
  int hOben = h.fliegt ? fliegerOben : bodenY - h.hoehe;
  int hUnten = h.fliegt ? fliegerUnten : bodenY;

  bool ueberlapptX = rechts > h.x && links < h.x + h.breite;
  bool ueberlapptY = unten > hOben + 1 && oben < hUnten - 1;
  return ueberlapptX && ueberlapptY;
}

void aktualisiereSpiel(Eingabe eingabe) {
  // Ducken geht nur am Boden
  geduckt = (eingabe == DUCKEN) && amBoden;

  // Springen (Taster halten = direkt wieder springen)
  if (eingabe == SPRINGEN && amBoden) {
    geschwindigkeitY = sprungKraft;
    amBoden = false;
  }

  // Schwerkraft (Ducken in der Luft = schneller fallen)
  if (!amBoden) {
    geschwindigkeitY += (eingabe == DUCKEN) ? schwerkraft * 3 : schwerkraft;
    laeuferY += geschwindigkeitY;
    if (laeuferY >= bodenY) {
      laeuferY = bodenY;
      geschwindigkeitY = 0;
      amBoden = true;
    }
  }

  // Hindernisse bewegen und pruefen
  for (int i = 0; i < maxHindernisse; i++) {
    if (!hindernisse[i].aktiv) continue;
    hindernisse[i].x -= tempo;
    if (hindernisse[i].x + hindernisse[i].breite < 0) {
      hindernisse[i].aktiv = false;
    } else if (kollision(hindernisse[i])) {
      zustand = GAME_OVER;
      gameOverZeit = millis();
      blinkBis = 0;   // Rekord-Blinken abbrechen, rot hat Vorrang
      if ((int)punkte > highscore) highscore = (int)punkte;
      starteKlang(klangGameOver, sizeof(klangGameOver) / sizeof(klangGameOver[0]));
      return;   // Spiel ist vorbei, nichts weiter berechnen
    }
  }

  abstandBisNaechstes -= tempo;
  if (abstandBisNaechstes <= 0) erzeugeHindernis();

  // Punkte und Schwierigkeit
  int hunderterVorher = (int)punkte / 100;
  punkte += tempo * 0.05;
  if ((int)punkte / 100 > hunderterVorher) {
    starteKlang(klangPunkte, sizeof(klangPunkte) / sizeof(klangPunkte[0]));
  }

  // Highscore gebrochen? (Beim allerersten Spiel gibt es noch keinen Rekord.)
  if (!rekordGemeldet && highscore > 0 && (int)punkte > highscore) {
    rekordGemeldet = true;
    blinkBis = millis() + blinkDauer;
    starteKlang(klangRekord, sizeof(klangRekord) / sizeof(klangRekord[0]));
  }
  tempo = startTempo + punkte / 150.0;
  if (tempo > maxTempo) tempo = maxTempo;

  bodenVersatz = (bodenVersatz + (int)tempo) % 16;
}

// =====================================================================
// Zeichnen
// =====================================================================

void zeichneLaeufer() {
  int x = laeuferX;
  int y = (int)laeuferY;
  bool schritt = amBoden && (frameZaehler / 4) % 2 == 0;

  if (geduckt) {
    display.fillRect(x, y - 8, 11, 5, SSD1306_WHITE);       // flacher Rumpf
    display.fillRect(x - 2, y - 8, 2, 2, SSD1306_WHITE);    // Schwanz
    display.fillRect(x + 10, y - 9, 6, 5, SSD1306_WHITE);   // Kopf nach vorn
    display.drawPixel(x + 13, y - 7, SSD1306_BLACK);        // Auge
    display.fillRect(x + 2, y - 3, 2, schritt ? 3 : 2, SSD1306_WHITE);
    display.fillRect(x + 7, y - 3, 2, schritt ? 2 : 3, SSD1306_WHITE);
    return;
  }

  display.fillRect(x, y - 12, 9, 7, SSD1306_WHITE);       // Rumpf
  display.fillRect(x - 2, y - 11, 2, 3, SSD1306_WHITE);   // Schwanz
  display.fillRect(x + 6, y - 17, 6, 6, SSD1306_WHITE);   // Kopf
  display.drawPixel(x + 9, y - 15, SSD1306_BLACK);        // Auge
  // Beine: im Lauf abwechselnd angezogen
  display.fillRect(x + 1, y - 5, 2, schritt ? 5 : 3, SSD1306_WHITE);
  display.fillRect(x + 6, y - 5, 2, schritt ? 3 : 5, SSD1306_WHITE);
}

void zeichneFlieger(const Hindernis &h) {
  int x = (int)h.x;
  int y = fliegerOben + 4;                                 // Oberkante Rumpf
  bool fluegelOben = (frameZaehler / 6) % 2 == 0;

  display.fillRect(x + 3, y, 10, 3, SSD1306_WHITE);        // Rumpf
  display.fillRect(x, y + 1, 3, 1, SSD1306_WHITE);         // Schnabel
  if (fluegelOben) {
    display.fillTriangle(x + 5, y, x + 10, y, x + 8, y - 4, SSD1306_WHITE);
  } else {
    display.fillTriangle(x + 5, y + 2, x + 10, y + 2, x + 8, y + 6, SSD1306_WHITE);
  }
}

void zeichneHindernis(const Hindernis &h) {
  if (h.fliegt) {
    zeichneFlieger(h);
    return;
  }
  int x = (int)h.x;
  int mitte = x + h.breite / 2;
  // Stamm
  display.fillRect(mitte - 1, bodenY - h.hoehe, 3, h.hoehe, SSD1306_WHITE);
  // Seitenarme
  display.fillRect(x, bodenY - h.hoehe + 4, 1, 4, SSD1306_WHITE);
  display.drawFastHLine(x, bodenY - h.hoehe + 8, mitte - x, SSD1306_WHITE);
  display.fillRect(x + h.breite - 1, bodenY - h.hoehe + 2, 1, 4, SSD1306_WHITE);
  display.drawFastHLine(mitte, bodenY - h.hoehe + 6, x + h.breite - mitte, SSD1306_WHITE);
}

void zeichneBoden() {
  display.drawFastHLine(0, bodenY, SCREEN_WIDTH, SSD1306_WHITE);
  // kleine Striche unter der Linie, die mitlaufen -> Bewegungseindruck
  for (int x = -bodenVersatz; x < SCREEN_WIDTH; x += 16) {
    display.drawFastHLine(x + 3, bodenY + 3, 3, SSD1306_WHITE);
    display.drawPixel(x + 11, bodenY + 5, SSD1306_WHITE);
  }
}

void zeichnePunkte() {
  char text[20];
  sprintf(text, "HI %05d %05d", highscore, (int)punkte);
  display.setTextSize(1);
  display.setCursor(SCREEN_WIDTH - 6 * strlen(text), 0);
  display.print(text);
}

void zeichneTextMittig(const char *text, int y) {
  display.setCursor((SCREEN_WIDTH - 6 * strlen(text)) / 2, y);
  display.print(text);
}

void zeichneBild() {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);

  zeichneBoden();
  for (int i = 0; i < maxHindernisse; i++) {
    if (hindernisse[i].aktiv) zeichneHindernis(hindernisse[i]);
  }
  zeichneLaeufer();
  zeichnePunkte();

  if (zustand == START) {
    zeichneTextMittig("S4-S9 = Springen", 14);
    zeichneTextMittig("S1-S3 = Ducken", 26);
  } else if (zustand == GAME_OVER) {
    zeichneTextMittig("G A M E  O V E R", 14);
    zeichneTextMittig("Taster = Neustart", 26);
  }

  display.display();
}

// =====================================================================
// setup / loop
// =====================================================================

void setup() {
  Serial.begin(115200);
  analogSetAttenuation(ADC_11db);

  pinMode(ledGruen, OUTPUT);
  pinMode(ledGelb, OUTPUT);
  pinMode(ledRot, OUTPUT);

  Wire.begin();
  Wire.setClock(400000);   // schneller I2C-Takt fuer fluessiges Bild
  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println("OLED nicht gefunden!");
    while (true) delay(1000);
  }

  // Ruhewert der Tastermatrix messen -> beim Einschalten KEINEN Taster druecken
  delay(200);
  ruheWert = leseAdc();
  Serial.print("Ruhewert ADC: ");
  Serial.println(ruheWert);

  randomSeed(micros());
}

void loop() {
  aktualisiereKlang();

  // feste Bildrate ohne delay(), damit die Taster sofort reagieren
  if (millis() - letzterFrame < frameDauer) return;
  letzterFrame = millis();
  frameZaehler++;

  Eingabe eingabe = leseEingabe();
  bool taste = eingabe != KEINE;
  bool neuGedrueckt = taste && !tasterVorher;
  tasterVorher = taste;

  switch (zustand) {
    case START:
      if (neuGedrueckt) neuesSpiel();
      break;
    case LAEUFT:
      aktualisiereSpiel(eingabe);
      break;
    case GAME_OVER:
      // kurze Sperre, damit man nicht versehentlich sofort neu startet
      if (neuGedrueckt && millis() - gameOverZeit > 500) neuesSpiel();
      break;
  }

  aktualisiereLeds();
  zeichneBild();
}
