#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include "BluetoothSerial.h"

// ====== PINES ESP32 ======
// SPI por hardware: SCK=18, MOSI=23, MISO=19

// Pantalla
#define TFT_CS   15
#define TFT_DC   2
#define TFT_RST  4

// LED (opcional, indicador de envío/recepción)
#define LED_PIN  5

Adafruit_ILI9341 tft(TFT_CS, TFT_DC, TFT_RST);
BluetoothSerial SerialBT;

// ====== SERIAL ENTRE ESP32 ======
HardwareSerial &SerialLink = Serial2;     // Usaremos UART2 como enlace
// Pines sugeridos: RX2 = 16, TX2 = 17 (conéctalos cruzado entre ESP32)

// Buffer para datos del enlace
String linkBuffer = "";
String pendingCipher = "";
bool hasPendingCipher = false;

// ================= ENIGMA =================
struct RotorConfig {
  const char* name;
  const char* wiring;  // A-Z
  char notch;          // posición de notch
};

// Usamos 5 rotores disponibles
RotorConfig rotors[5] = {
  { "I",   "EKMFLGDQVZNTOWYHXUSPAIBRCJ", 'Q' },
  { "II",  "AJDKSIRUXBLHWTMCQGZNPYFVOE", 'E' },
  { "III", "BDFHJLCPRTXVZNYEIWGAKMUSQO", 'V' },
  { "IV",  "ESOVPZJAYQUIRHXLNFTGKDCMWB", 'J' },
  { "V",   "VZBRGITYUPSDNHLXAWMJQOFEKC", 'Z' }
};

// Reflector B
const char* REFLECTOR_B = "YRUHQSLDPXNGOKMIEBFZCWVJAT";

// Rotores seleccionados (índices 0–4 de rotors[])
int selectedOrder[5];
int selectedCount = 3;   // se ajustará según lo que elija el usuario

// ================= UI / ESTADOS =================
enum ScreenState {
  SCREEN_MENU,

  SCREEN_ENCODE_COUNT,    // elegir cantidad de rotores (codificar)
  SCREEN_ENCODE_ORDER,    // elegir orden de rotores (codificar)
  SCREEN_ENCODE_CONFIRM,  // confirmar configuración (codificar)
  SCREEN_ENCODE_ACTIVE,   // ya codificando mensajes

  SCREEN_DECODE_COUNT,    // elegir cantidad de rotores (decodificar)
  SCREEN_DECODE_ORDER,    // elegir orden de rotores (decodificar)
  SCREEN_DECODE_CONFIRM,  // confirmar configuración (decodificar)
  SCREEN_DECODE_ACTIVE    // ya decodificando mensajes
};

ScreenState screenState = SCREEN_MENU;

// Mensajes para codificar
String inputMessage = "";
String encryptedMessage = "";

// Mensajes para decodificar
String decodeInputMessage  = "";
String decodeOutputMessage = "";

// Auxiliares para setup de rotores
String tempOrderInput       = "";   // para leer cosas como "231" en encode
String tempDecodeOrderInput = "";   // para leer cosas como "231" en decode

// ================= HELPERS ENIGMA =================
int charToIndex(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a';
  return -1;
}

char indexToChar(int i) {
  return char('A' + (i % 26));
}

// Paso de rotor en sentido forward
int rotorForward(int rotorIdx, int pos, int ch) {
  int shifted = (ch + pos + 26) % 26;
  char wired = rotors[rotorIdx].wiring[shifted];
  int out = wired - 'A';
  return (out - pos + 26) % 26;
}

// Paso de rotor en sentido backward
int rotorBackward(int rotorIdx, int pos, int ch) {
  int shifted = (ch + pos + 26) % 26;
  char c = indexToChar(shifted);
  const char* w = rotors[rotorIdx].wiring;
  int idx = 0;
  for (int i = 0; i < 26; i++) {
    if (w[i] == c) { idx = i; break; }
  }
  int out = idx;
  return (out - pos + 26) % 26;
}

// Step de rotores (Enigma simplificada)
void stepRotors(int positions[], int n) {
  bool stepNext = true;
  for (int i = n - 1; i >= 0; i--) {
    if (stepNext) {
      positions[i] = (positions[i] + 1) % 26;
      int rotorIdx = selectedOrder[i];
      int notchIndex = rotors[rotorIdx].notch - 'A';
      stepNext = (positions[i] == notchIndex);
    } else {
      break;
    }
  }
}

// Encripta un solo carácter
char enigmaEncryptChar(char plain, int rotorPositions[], int n) {
  int idx = charToIndex(plain);
  if (idx < 0) return plain; // No letra (espacio, puntuación, etc.)

  // Paso por rotores (derecha -> izquierda)
  for (int i = n - 1; i >= 0; i--) {
    int rIdx = selectedOrder[i];
    idx = rotorForward(rIdx, rotorPositions[i], idx);
  }

  // Reflector
  idx = REFLECTOR_B[idx] - 'A';

  // Paso por rotores (izquierda -> derecha)
  for (int i = 0; i < n; i++) {
    int rIdx = selectedOrder[i];
    idx = rotorBackward(rIdx, rotorPositions[i], idx);
  }

  return indexToChar(idx);
}

// Encripta/decodifica mensaje completo
String enigmaEncrypt(String msg) {
  int n = selectedCount;
  if (n < 3) return String("ERROR: menos de 3 rotores");

  // posiciones iniciales AAA (todas en A)
  int rotorPositions[5] = {0, 0, 0, 0, 0};

  String out = "";
  for (int i = 0; i < msg.length(); i++) {
    char c = msg[i];
    int idx = charToIndex(c);
    if (idx < 0) {
      // no es letra: no step, copiar
      out += c;
      continue;
    }

    // avanzar rotores ANTES de encriptar/decodificar
    stepRotors(rotorPositions, n);
    char enc = enigmaEncryptChar(c, rotorPositions, n);
    out += enc;
  }
  return out;
}

// ================== UI: PANTALLAS ==================

// Menú principal
void drawMenuScreen() {
  tft.fillScreen(ILI9341_BLACK);
  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);

  tft.setCursor(10, 20);
  tft.print("Enigma ESP32");

  tft.setCursor(10, 60);
  tft.print("1. Codificar");

  tft.setCursor(10, 90);
  tft.print("2. Decodificar");

  tft.setTextSize(1);
  tft.setCursor(10, 130);
  tft.print("0 = Volver al menu (desde otros modos)");
}

// Vista: elegir cantidad de rotores (encode)
void drawEncodeCountScreen() {
  tft.fillScreen(ILI9341_BLACK);

  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(10, 0);
  tft.print("Config. Enigma");

  tft.setTextSize(1);
  tft.setCursor(10, 30);
  tft.print("Paso 1 (Codificar): Cantidad de rotores");

  tft.setCursor(10, 50);
  tft.print("Escribe 3, 4 o 5");

  tft.setCursor(10, 70);
  tft.print("Tecla '0' para volver al menu.");
}

// Vista: elegir orden de rotores (encode)
void drawEncodeOrderScreen() {
  tft.fillScreen(ILI9341_BLACK);

  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(10, 0);
  tft.print("Config. Enigma");

  tft.setTextSize(1);
  tft.setCursor(10, 30);
  tft.print("Paso 2 (Codificar): Orden de rotores");

  tft.setCursor(10, 45);
  tft.print("Cantidad: ");
  tft.print(selectedCount);

  tft.setCursor(10, 60);
  tft.print("Rotores disponibles: 1,2,3,4,5");

  tft.setCursor(10, 75);
  tft.print("Ej.: 231 (si usas 3 rotores)");

  tft.setCursor(10, 90);
  tft.print("Escribe el orden y presiona ENTER.");

  tft.setCursor(10, 110);
  tft.print("Tecla '0' para volver al menu.");
}

// Vista: confirmación de configuración (encode)
void drawEncodeConfirmScreen() {
  tft.fillScreen(ILI9341_BLACK);

  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(10, 0);
  tft.print("Config. Enigma");

  tft.setTextSize(1);
  tft.setCursor(10, 30);
  tft.print("Paso 3 (Codificar): Confirmacion");

  tft.setCursor(10, 50);
  tft.print("Cantidad de rotores: ");
  tft.print(selectedCount);

  tft.setCursor(10, 70);
  tft.print("Orden: ");

  for (int i = 0; i < selectedCount; i++) {
    tft.print(selectedOrder[i] + 1);  // 1..5
    if (i < selectedCount - 1) tft.print(" ");
  }

  tft.setCursor(10, 90);
  tft.print("Rotores: ");
  for (int i = 0; i < selectedCount; i++) {
    tft.print(rotors[selectedOrder[i]].name);
    if (i < selectedCount - 1) tft.print(", ");
  }

  tft.setCursor(10, 115);
  tft.print("ENTER: empezar a codificar.");
  tft.setCursor(10, 130);
  tft.print("0: volver al menu.");
}

// Pantalla de Codificar (vista activa)
void drawEncodeActiveScreen() {
  tft.fillScreen(ILI9341_BLACK);

  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(10, 0);
  tft.print("Modo: Codificar");

  tft.setTextSize(1);
  tft.setCursor(10, 25);
  tft.print("Rotores: ");
  for (int i = 0; i < selectedCount; i++) {
    tft.print(rotors[selectedOrder[i]].name);
    if (i < selectedCount - 1) tft.print(", ");
  }

  tft.setCursor(10, 40);
  tft.print("Escribe mensaje y ENTER");

  tft.setCursor(10, 55);
  tft.print("Tecla '0' para volver al menu");

  tft.setCursor(10, 70);
  tft.print("El mensaje cifrado se enviara por UART.");

  // Limpiar área de resultados
  tft.fillRect(0, 90, tft.width(), tft.height() - 90, ILI9341_BLACK);
}

// Mostrar resultado de codificación
void drawEncodeResult() {
  int w = tft.width();
  int h = tft.height();

  tft.fillRect(0, 90, w, h - 90, ILI9341_BLACK);
  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(1);

  int y = 95;
  tft.setCursor(10, y);
  tft.print("Original:");
  y += 12;

  tft.setCursor(10, y);
  tft.print(inputMessage);
  y += 20;

  tft.setCursor(10, y);
  tft.print("Encriptado:");
  y += 12;

  tft.setCursor(10, y);
  tft.print(encryptedMessage);
  y += 20;

  tft.setTextColor(ILI9341_GREEN);
  tft.setCursor(10, y);
  tft.print("Enviado a la otra ESP32.");
}

// === VISTAS DE DECODIFICAR ===

// Vista: elegir cantidad de rotores (decode)
void drawDecodeCountScreen() {
  tft.fillScreen(ILI9341_BLACK);

  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(10, 0);
  tft.print("Config. Enigma");

  tft.setTextSize(1);
  tft.setCursor(10, 30);
  tft.print("Paso 1 (Decodificar): Cant. rotores");

  tft.setCursor(10, 50);
  tft.print("Escribe 3, 4 o 5");

  tft.setCursor(10, 70);
  tft.print("Tecla '0' para volver al menu.");
}

// Vista: elegir orden de rotores (decode)
void drawDecodeOrderScreen() {
  tft.fillScreen(ILI9341_BLACK);

  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(10, 0);
  tft.print("Config. Enigma");

  tft.setTextSize(1);
  tft.setCursor(10, 30);
  tft.print("Paso 2 (Decodificar): Orden");

  tft.setCursor(10, 45);
  tft.print("Cantidad: ");
  tft.print(selectedCount);

  tft.setCursor(10, 60);
  tft.print("Rotores disponibles: 1,2,3,4,5");

  tft.setCursor(10, 75);
  tft.print("Ej.: 231 (si usas 3 rotores)");

  tft.setCursor(10, 90);
  tft.print("Escribe el orden y ENTER.");

  tft.setCursor(10, 110);
  tft.print("Tecla '0' para volver al menu.");
}

// Vista: confirmación (decode)
void drawDecodeConfirmScreen() {
  tft.fillScreen(ILI9341_BLACK);

  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(10, 0);
  tft.print("Config. Enigma");

  tft.setTextSize(1);
  tft.setCursor(10, 30);
  tft.print("Paso 3 (Decodificar): Confirmacion");

  tft.setCursor(10, 50);
  tft.print("Cantidad de rotores: ");
  tft.print(selectedCount);

  tft.setCursor(10, 70);
  tft.print("Orden: ");

  for (int i = 0; i < selectedCount; i++) {
    tft.print(selectedOrder[i] + 1);  // 1..5
    if (i < selectedCount - 1) tft.print(" ");
  }

  tft.setCursor(10, 90);
  tft.print("Rotores: ");
  for (int i = 0; i < selectedCount; i++) {
    tft.print(rotors[selectedOrder[i]].name);
    if (i < selectedCount - 1) tft.print(", ");
  }

  tft.setCursor(10, 115);
  tft.print("ENTER: empezar a decodificar.");
  tft.setCursor(10, 130);
  tft.print("0: volver al menu.");
}

// Vista: decodificar activa
void drawDecodeActiveScreen() {
  tft.fillScreen(ILI9341_BLACK);

  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(2);
  tft.setCursor(10, 0);
  tft.print("Modo: Decodificar");

  tft.setTextSize(1);
  tft.setCursor(10, 25);
  tft.print("Rotores: ");
  for (int i = 0; i < selectedCount; i++) {
    tft.print(rotors[selectedOrder[i]].name);
    if (i < selectedCount - 1) tft.print(", ");
  }

  tft.setCursor(10, 40);
  tft.print("Esperando mensaje cifrado por UART...");

  tft.setCursor(10, 55);
  tft.print("Tecla '0' para volver al menu");

  tft.fillRect(0, 80, tft.width(), tft.height() - 80, ILI9341_BLACK);
}

// Mostrar resultado de decodificación
void drawDecodeResult() {
  int w = tft.width();
  int h = tft.height();

  tft.fillRect(0, 80, w, h - 80, ILI9341_BLACK);
  tft.setTextColor(ILI9341_WHITE);
  tft.setTextSize(1);

  int y = 85;
  tft.setCursor(10, y);
  tft.print("Cifrado:");
  y += 12;

  tft.setCursor(10, y);
  tft.print(decodeInputMessage);
  y += 20;

  tft.setCursor(10, y);
  tft.print("Decodificado:");
  y += 12;

  tft.setCursor(10, y);
  tft.print(decodeOutputMessage);
  y += 20;

  tft.setTextColor(ILI9341_GREEN);
  tft.setCursor(10, y);
  tft.print("Mensaje decodificado.");
}

// ================== MANEJO DE ENTRADA ==================

char readInputChar() {
  // Prioridad Bluetooth, luego Serial USB
  if (SerialBT.available()) {
    return SerialBT.read();
  }
  if (Serial.available()) {
    return Serial.read();
  }
  return 0;
}

// Leer datos desde el enlace entre ESP32
void readFromLink() {
  while (SerialLink.available()) {
    char c = SerialLink.read();
    if (c == '\r') continue;

    if (c == '\n') {
      if (linkBuffer.startsWith("MSG:")) {
        pendingCipher = linkBuffer.substring(4);
        hasPendingCipher = true;

        Serial.print("Recibido por UART: ");
        Serial.println(pendingCipher);

        // Si ya estamos en modo DECODE_ACTIVE, decodificar de inmediato
        if (screenState == SCREEN_DECODE_ACTIVE) {
          decodeInputMessage  = pendingCipher;
          decodeOutputMessage = enigmaEncrypt(decodeInputMessage);
          hasPendingCipher = false;
          drawDecodeResult();
          digitalWrite(LED_PIN, HIGH);
        }
      }
      linkBuffer = "";
    } else {
      linkBuffer += c;
    }
  }
}

void handleMenuInput(char c) {
  if (c == '1') {
    // Paso 1: elegir cantidad de rotores (codificar)
    screenState = SCREEN_ENCODE_COUNT;
    selectedCount = 3;    // default
    tempOrderInput = "";
    drawEncodeCountScreen();
  } else if (c == '2') {
    // Paso 1: elegir cantidad de rotores (decodificar)
    screenState = SCREEN_DECODE_COUNT;
    selectedCount = 3;    // default
    tempDecodeOrderInput = "";
    drawDecodeCountScreen();
  }
}

// ======== ENCODE HANDLERS ========

void handleEncodeCountInput(char c) {
  if (c == 0) return;

  if (c == '0') {
    screenState = SCREEN_MENU;
    drawMenuScreen();
    return;
  }

  if (c == '\r' || c == '\n') {
    return;
  }

  // esperamos un solo caracter: '3', '4' o '5'
  if (c == '3' || c == '4' || c == '5') {
    selectedCount = c - '0';  // 3, 4 o 5
    // Pasamos al siguiente paso: orden
    tempOrderInput = "";
    screenState = SCREEN_ENCODE_ORDER;
    drawEncodeOrderScreen();

    Serial.print("Cantidad de rotores (encode): ");
    Serial.println(selectedCount);
  } else {
    // Opción inválida, mostramos aviso rápido
    tft.setTextColor(ILI9341_RED);
    tft.setTextSize(1);
    tft.setCursor(10, 150);
    tft.print("Valor invalido. Usa 3, 4 o 5.");
  }
}

bool validateAndSetRotorOrder(const String& orderStr) {
  if ((int)orderStr.length() != selectedCount) return false;

  bool used[5] = {false, false, false, false, false};

  for (int i = 0; i < selectedCount; i++) {
    char c = orderStr[i];
    if (c < '1' || c > '5') return false;
    int num = c - '0';       // 1..5
    int idx = num - 1;       // 0..4
    if (used[idx]) return false; // repetido
    used[idx] = true;
    selectedOrder[i] = idx;  // guardamos índice de rotor
  }
  return true;
}

void handleEncodeOrderInput(char c) {
  if (c == 0) return;

  if (c == '0') {
    screenState = SCREEN_MENU;
    drawMenuScreen();
    return;
  }

  if (c == '\r') {
    return;
  }

  if (c == '\n') {
    // Validar el orden ingresado
    if (validateAndSetRotorOrder(tempOrderInput)) {
      // Orden OK, pasamos a confirmación
      screenState = SCREEN_ENCODE_CONFIRM;
      drawEncodeConfirmScreen();

      Serial.print("Orden de rotores (encode): ");
      Serial.println(tempOrderInput);
    } else {
      // Orden inválido
      tft.setTextColor(ILI9341_RED);
      tft.setTextSize(1);
      tft.setCursor(10, 150);
      tft.print("Orden invalido. Ej.: 231, sin repetir.");

      tempOrderInput = "";
    }
  } else {
    // Solo aceptamos dígitos 1..5, y máximo selectedCount caracteres
    if (c >= '1' && c <= '5') {
      if ((int)tempOrderInput.length() < selectedCount) {
        tempOrderInput += c;

        // Mostrar lo que se va escribiendo
        tft.setTextColor(ILI9341_WHITE);
        tft.setTextSize(1);
        tft.fillRect(0, 140, tft.width(), 20, ILI9341_BLACK);
        tft.setCursor(10, 145);
        tft.print("Actual: ");
        tft.print(tempOrderInput);
      }
    }
  }
}

void handleEncodeConfirmInput(char c) {
  if (c == 0) return;

  if (c == '0') {
    screenState = SCREEN_MENU;
    drawMenuScreen();
    return;
  }

  if (c == '\r') return;

  if (c == '\n') {
    // Confirmado: pasamos a pantalla de codificación
    screenState = SCREEN_ENCODE_ACTIVE;
    inputMessage = "";
    encryptedMessage = "";
    drawEncodeActiveScreen();

    Serial.println("Config Enigma (encode) confirmada. Modo Codificar.");
  }
}

void handleEncodeActiveInput(char c) {
  if (c == 0) return;

  if (c == '0') {
    // Volver al menú
    screenState = SCREEN_MENU;
    drawMenuScreen();
    return;
  }

  if (c == '\r') {
    return;
  }

  if (c == '\n') {
    // Fin de línea: encriptar mensaje
    if (inputMessage.length() > 0) {
      encryptedMessage = enigmaEncrypt(inputMessage);

      // Mostrar en pantalla
      drawEncodeResult();

      // También enviarlo por Serial/BT si quieres
      Serial.println("----- Enigma Codificar -----");
      Serial.print("Original:   "); Serial.println(inputMessage);
      Serial.print("Encriptado: "); Serial.println(encryptedMessage);

      SerialBT.println("----- Enigma Codificar -----");
      SerialBT.print("Original:   "); SerialBT.println(inputMessage);
      SerialBT.print("Encriptado: "); SerialBT.println(encryptedMessage);

      // Enviar al otro ESP32 vía UART
      SerialLink.print("MSG:");
      SerialLink.println(encryptedMessage);

      // Encender LED como indicador
      digitalWrite(LED_PIN, HIGH);

      // Preparar para siguiente mensaje
      inputMessage = "";
    }
  } else {
    // Cualquier otro caracter: añadir al mensaje
    inputMessage += c;
  }
}

// ======== DECODE HANDLERS ========

void handleDecodeCountInput(char c) {
  if (c == 0) return;

  if (c == '0') {
    screenState = SCREEN_MENU;
    drawMenuScreen();
    return;
  }

  if (c == '\r' || c == '\n') {
    return;
  }

  if (c == '3' || c == '4' || c == '5') {
    selectedCount = c - '0';  // 3, 4 o 5
    tempDecodeOrderInput = "";
    screenState = SCREEN_DECODE_ORDER;
    drawDecodeOrderScreen();

    Serial.print("Cantidad de rotores (decode): ");
    Serial.println(selectedCount);
  } else {
    tft.setTextColor(ILI9341_RED);
    tft.setTextSize(1);
    tft.setCursor(10, 150);
    tft.print("Valor invalido. Usa 3, 4 o 5.");
  }
}

void handleDecodeOrderInput(char c) {
  if (c == 0) return;

  if (c == '0') {
    screenState = SCREEN_MENU;
    drawMenuScreen();
    return;
  }

  if (c == '\r') {
    return;
  }

  if (c == '\n') {
    if (validateAndSetRotorOrder(tempDecodeOrderInput)) {
      screenState = SCREEN_DECODE_CONFIRM;
      drawDecodeConfirmScreen();

      Serial.print("Orden de rotores (decode): ");
      Serial.println(tempDecodeOrderInput);
    } else {
      tft.setTextColor(ILI9341_RED);
      tft.setTextSize(1);
      tft.setCursor(10, 150);
      tft.print("Orden invalido. Ej.: 231, sin repetir.");
      tempDecodeOrderInput = "";
    }
  } else {
    if (c >= '1' && c <= '5') {
      if ((int)tempDecodeOrderInput.length() < selectedCount) {
        tempDecodeOrderInput += c;

        tft.setTextColor(ILI9341_WHITE);
        tft.setTextSize(1);
        tft.fillRect(0, 140, tft.width(), 20, ILI9341_BLACK);
        tft.setCursor(10, 145);
        tft.print("Actual: ");
        tft.print(tempDecodeOrderInput);
      }
    }
  }
}

void handleDecodeConfirmInput(char c) {
  if (c == 0) return;

  if (c == '0') {
    screenState = SCREEN_MENU;
    drawMenuScreen();
    return;
  }

  if (c == '\r') return;

  if (c == '\n') {
    screenState = SCREEN_DECODE_ACTIVE;
    decodeInputMessage  = "";
    decodeOutputMessage = "";
    drawDecodeActiveScreen();

    Serial.println("Config Enigma (decode) confirmada. Modo Decodificar.");

    // Si ya hay mensaje pendiente, decodificarlo de inmediato
    if (hasPendingCipher) {
      decodeInputMessage  = pendingCipher;
      decodeOutputMessage = enigmaEncrypt(decodeInputMessage);
      hasPendingCipher    = false;
      drawDecodeResult();
      digitalWrite(LED_PIN, HIGH);
    }
  }
}

void handleDecodeActiveInput(char c) {
  if (c == 0) return;

  if (c == '0') {
    screenState = SCREEN_MENU;
    drawMenuScreen();
    return;
  }

  // En este modo no esperamos texto manual, pero si llega ENTER lo ignoramos.
  if (c == '\r' || c == '\n') {
    return;
  }

  // Si quieres permitir ingreso manual de mensaje cifrado también,
  // aquí podrías implementarlo similar a handleEncodeActiveInput().
}

// ================= SETUP & LOOP =================

void setup() {
  Serial.begin(9600);
  delay(500);

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  // Inicializar SPI en los pines del ESP32
  SPI.begin(18, 19, 23);

  // TFT
  tft.begin();
  tft.setRotation(2); // horizontal (320x240)

  // Bluetooth Serial
  if (!SerialBT.begin("EnigmaESP32")) {
    Serial.println("Error iniciando BluetoothSerial");
  } else {
    Serial.println("BluetoothSerial listo. Nombre: EnigmaESP32");
  }

  // UART de enlace entre ESP32
  // RX = 16, TX = 17 (puedes cambiar si lo necesitas)
  SerialLink.begin(115200, SERIAL_8N1, 16, 17);

  // Valores por defecto (no se usan si siempre pasas por el wizard)
  selectedOrder[0] = 0;  // Rotor I
  selectedOrder[1] = 1;  // Rotor II
  selectedOrder[2] = 2;  // Rotor III
  selectedCount = 3;

  // Pantalla inicial
  screenState = SCREEN_MENU;
  drawMenuScreen();

  Serial.println("Sistema listo.");
  Serial.println("Conecta TX2(17) <-> RX2(16) cruzado entre ESP32 y GND comun.");
  Serial.println("Menu: 1=Codificar, 2=Decodificar, 0=Menu desde otros modos.");
}

void loop() {
  // Primero revisamos si llegó algo por el enlace entre ESP32
  readFromLink();

  // Luego leemos del teclado BT / Serial USB
  char c = readInputChar();
  if (c == 0) {
    return;
  }

  Serial.print("Input: ");
  Serial.println(c);

  switch (screenState) {
    case SCREEN_MENU:
      handleMenuInput(c);
      break;

    case SCREEN_ENCODE_COUNT:
      handleEncodeCountInput(c);
      break;
    case SCREEN_ENCODE_ORDER:
      handleEncodeOrderInput(c);
      break;
    case SCREEN_ENCODE_CONFIRM:
      handleEncodeConfirmInput(c);
      break;
    case SCREEN_ENCODE_ACTIVE:
      handleEncodeActiveInput(c);
      break;

    case SCREEN_DECODE_COUNT:
      handleDecodeCountInput(c);
      break;
    case SCREEN_DECODE_ORDER:
      handleDecodeOrderInput(c);
      break;
    case SCREEN_DECODE_CONFIRM:
      handleDecodeConfirmInput(c);
      break;
    case SCREEN_DECODE_ACTIVE:
      handleDecodeActiveInput(c);
      break;
  }
}
