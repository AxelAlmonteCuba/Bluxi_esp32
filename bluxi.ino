#include <Arduino.h>
#include <NimBLEDevice.h>
#include <NimBLEAdvertisedDevice.h>
#include "NimBLEEddystoneTLM.h"
#include <HTTPClient.h>
#include "NimBLEBeacon.h"
#include <WiFiManager.h>
#include <time.h>

#define AUTH_TOKEN "AIzaSyDW9yvInrILUchUT2gu8Yxz6Stfw3iY69U"
#define REFERENCE_URL "https://bluxi-17f34-default-rtdb.firebaseio.com/"
#define LED_BUILTIN 8

// --- CONFIGURACIÓN DE FILTRADO BLE ---
// Umbral mínimo de RSSI en dBm.
// Señales por debajo de -70 dBm (ej: -75, -80, etc.) se ignoran por ser débiles/lejanas.
const int RSSI_UMBRAL = -70;

WiFiManager wm;

#define ENDIAN_CHANGE_U16(x) ((((x) & 0xFF00) >> 8) + (((x) & 0xFF) << 8))

String firebaseBaseURL = "https://bluxi-17f34-default-rtdb.firebaseio.com/devices/";

int scanTime = 5 * 1000; // En milisegundos (5 segundos)
NimBLEScan* pBLEScan;

// Variables para capturar el mejor beacon (señal más fuerte >= RSSI_UMBRAL) en cada ciclo de escaneo
volatile int mejorMinorEnEscaneo = -1;
volatile int mejorRssiEnEscaneo = -999;

// Registro del último beacon subido exitosamente a Firebase
// Se inicializa en -1 para garantizar que el primer beacon detectado sea subido como "nuevo"
int ultimoMinorSubido = -1;

// Configuración NTP
const char* ntpServer = "pool.ntp.org";
const long gmtOffset_sec = -5 * 3600; // GMT-5 (Perú)
const int daylightOffset_sec = 0;

// Función para obtener la MAC sin ":"
String getMacKey() {
  String mac = WiFi.macAddress();
  mac.replace(":", "");
  return mac;
}

// Función para obtener fecha y hora actual
String obtenerFechaHora() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    Serial.println("Error al obtener la hora");
    return "";
  }
  
  char buffer[64];
  strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M:%S", &timeinfo);
  return String(buffer);
}

// Función para obtener solo la fecha
String obtenerFecha() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    return "";
  }
  
  char buffer[32];
  strftime(buffer, sizeof(buffer), "%Y-%m-%d", &timeinfo);
  return String(buffer);
}

// Función para obtener solo la hora
String obtenerHora() {
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo)) {
    return "";
  }
  
  char buffer[32];
  strftime(buffer, sizeof(buffer), "%H:%M:%S", &timeinfo);
  return String(buffer);
}

class ScanCallbacks : public NimBLEScanCallbacks {
  
  void onResult(const NimBLEAdvertisedDevice* advertisedDevice) override {
    int rssi = advertisedDevice->getRSSI();

    // 1. FILTRO DE RSSI:
    // Si la potencia de señal es menor a -70 dBm (ej: -71, -85), se ignora de inmediato.
    if (rssi < RSSI_UMBRAL) {
      return;
    }

    if (advertisedDevice->haveManufacturerData()) {
      std::string strManufacturerData = advertisedDevice->getManufacturerData();
      int minorDetectado = -1;
      
      // 2. DETECCIÓN iBeacon (Estándar Apple: 0x4C 0x00 0x02 0x15)
      // Se validan los bytes 2 y 3 para evitar falsos positivos con otros dispositivos Apple (AirPods, etc.)
      if (strManufacturerData.length() >= 25 &&
          (uint8_t)strManufacturerData[0] == 0x4C && 
          (uint8_t)strManufacturerData[1] == 0x00 &&
          (uint8_t)strManufacturerData[2] == 0x02 && 
          (uint8_t)strManufacturerData[3] == 0x15) {

        NimBLEBeacon oBeacon = NimBLEBeacon();
        oBeacon.setData(reinterpret_cast<const uint8_t*>(strManufacturerData.data()), strManufacturerData.length());
        
        uint16_t minor = ENDIAN_CHANGE_U16(oBeacon.getMinor());
        minorDetectado = (int)minor;

        Serial.printf("📍 iBeacon válido -> Minor: %d | RSSI: %d dBm (Umbral: %d dBm)\n",
                      minorDetectado, rssi, RSSI_UMBRAL);
      }
      
      // 3. DETECCIÓN AltBeacon (Cabecera 0xBE 0xAC)
      else if (strManufacturerData.length() >= 25) {
        const uint8_t* data = reinterpret_cast<const uint8_t*>(strManufacturerData.data());
        if (data[0] == 0xBE && data[1] == 0xAC) {
          uint16_t major = (data[18] << 8) | data[19];
          uint16_t minor = (data[20] << 8) | data[21];
          minorDetectado = (int)minor;

          Serial.printf("📡 AltBeacon válido -> Major: %d | Minor: %d | RSSI: %d dBm\n",
                        major, minorDetectado, rssi);
        }
      }

      // Si se detectó un beacon válido con señal >= RSSI_UMBRAL:
      // Conservamos el que tenga la señal más fuerte (el más cercano) de este escaneo
      if (minorDetectado != -1 && rssi > mejorRssiEnEscaneo) {
        mejorRssiEnEscaneo = rssi;
        mejorMinorEnEscaneo = minorDetectado;
      }
    }
  }
} scanCallbacks;

void setup() {
  Serial.begin(115200);
  Serial.println(F("----------------PULSERA BLUXI----------------"));

  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, HIGH);

  Serial.println(F("CONECTANDO A WIFI"));
  wm.autoConnect("AutoConnectAP", "password");

  while (WiFi.status() != WL_CONNECTED) {
    Serial.print("-");
    delay(500);
  }

  Serial.print(F("MAC ESP32-C3: "));
  Serial.println(WiFi.macAddress());

  // Configurar y sincronizar hora con NTP
  Serial.println(F("Sincronizando hora con servidor NTP..."));
  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
  
  // Esperar a que se sincronice la hora
  struct tm timeinfo;
  int intentos = 0;
  while (!getLocalTime(&timeinfo) && intentos < 10) {
    Serial.print(".");
    delay(1000);
    intentos++;
  }
  
  if (intentos < 10) {
    Serial.println(F("\n✅ Hora sincronizada correctamente"));
    Serial.print(F("Fecha y hora actual: "));
    Serial.println(obtenerFechaHora());
  } else {
    Serial.println(F("\n⚠️ No se pudo sincronizar la hora"));
  }

  Serial.println(F("INICIANDO ESCÁNER BLE..."));

  NimBLEDevice::init("Beacon-scanner");
  pBLEScan = NimBLEDevice::getScan();
  pBLEScan->setScanCallbacks(&scanCallbacks);
  pBLEScan->setActiveScan(true);
  pBLEScan->setInterval(100);
  pBLEScan->setWindow(100);
}

void loop() {
  // Verificar estado del WiFi
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("⚠️ WiFi desconectado, intentando reconectar...");
    WiFi.reconnect();
  }

  // Reiniciar candidatos para el nuevo ciclo de escaneo
  mejorMinorEnEscaneo = -1;
  mejorRssiEnEscaneo = -999;

  Serial.println("\n----------------NUEVO ESCANEO BLE----------------");
  // Ejecutar escaneo BLE durante el tiempo configurado (bloquea scanTime ms)
  NimBLEScanResults foundDevices = pBLEScan->getResults(scanTime, false);
  pBLEScan->clearResults(); // Liberar memoria del buffer de escaneo

  // EVALUAR RESULTADO DEL ESCANEO:
  if (mejorMinorEnEscaneo != -1) {
    Serial.printf("🎯 Mejor beacon detectado en ciclo: Minor %d (RSSI: %d dBm)\n",
                  mejorMinorEnEscaneo, mejorRssiEnEscaneo);

    // CONDICIÓN CRÍTICA: ¿Es un beacon NUEVO (diferente al último subido)?
    if (mejorMinorEnEscaneo != ultimoMinorSubido) {
      Serial.printf("✨ ¡NUEVO BEACON DETECTADO! (Anterior: %d -> Nuevo: %d)\n",
                    ultimoMinorSubido, mejorMinorEnEscaneo);

      if (WiFi.status() == WL_CONNECTED) {
        HTTPClient http;

        String macKey = getMacKey();
        String url = firebaseBaseURL + macKey + ".json";

        String fechaActual = obtenerFecha();
        String horaActual = obtenerHora();

        // JSON con el nuevo beacon, RSSI, fecha y hora
        String jsonData = "{";
        jsonData += "\"direccionMac\":\"" + WiFi.macAddress() + "\",";
        jsonData += "\"ultimo_Beacon_conectado\":" + String(mejorMinorEnEscaneo) + ",";
        jsonData += "\"rssi\":" + String(mejorRssiEnEscaneo) + ",";
        jsonData += "\"fecha\":\"" + fechaActual + "\",";
        jsonData += "\"hora_de_conexion\":\"" + horaActual + "\"";
        jsonData += "}";

        http.begin(url);
        http.addHeader("Content-Type", "application/json");
        int code = http.PUT(jsonData);

        if (code > 0) {
          Serial.printf("✅ Subida exitosa a Firebase (Código HTTP %d)\n", code);
          Serial.print("   URL: ");
          Serial.println(url);
          Serial.print("   Data: ");
          Serial.println(jsonData);
          
          // Actualizamos el último minor subido para evitar reenvíos innecesarios
          ultimoMinorSubido = mejorMinorEnEscaneo;
        } else {
          Serial.printf("❌ Error HTTP al subir a Firebase: %d\n", code);
        }
        http.end();
      } else {
        Serial.println("❌ Error: No hay conexión WiFi para subir a Firebase.");
      }
    } else {
      // El beacon detectado es el mismo que ya se subió previamente
      Serial.printf("ℹ️ Beacon Minor %d sigue en rango. No se reenvía a Firebase (evita spam).\n",
                    mejorMinorEnEscaneo);
    }
  } else {
    Serial.println("🔍 Ningún beacon detectado con RSSI >= -70 dBm en este ciclo.");
  }

  delay(2000);
}