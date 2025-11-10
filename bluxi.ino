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

WiFiManager wm;

#define ENDIAN_CHANGE_U16(x) ((((x) & 0xFF00) >> 8) + (((x) & 0xFF) << 8))

String firebaseBaseURL = "https://bluxi-17f34-default-rtdb.firebaseio.com/devices/";

int scanTime = 5 * 1000; // In milliseconds
NimBLEScan* pBLEScan;

// Variable global para almacenar el último minor detectado
volatile int ultimoMinor = -1;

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
    if (advertisedDevice->haveName()) {
      Serial.print("Device name: ");
      Serial.println(advertisedDevice->getName().c_str());
      Serial.println("");
    }

    if (advertisedDevice->haveManufacturerData() == true) {
      std::string strManufacturerData = advertisedDevice->getManufacturerData();
      
      // Detectar iBeacon (Apple formato)
      if (strManufacturerData.length() == 25 && strManufacturerData[0] == 0x4C && strManufacturerData[1] == 0x00) {
        Serial.println("Found an iBeacon!");
        NimBLEBeacon oBeacon = NimBLEBeacon();
        oBeacon.setData(reinterpret_cast<const uint8_t*>(strManufacturerData.data()), strManufacturerData.length());
        
        uint16_t minor = ENDIAN_CHANGE_U16(oBeacon.getMinor());
        ultimoMinor = (int)minor;
        
        Serial.printf("iBeacon Frame\n");
        Serial.printf("ID: %04X Major: %d Minor: %d UUID: %s Power: %d\n",
                      oBeacon.getManufacturerId(),
                      ENDIAN_CHANGE_U16(oBeacon.getMajor()),
                      minor,
                      oBeacon.getProximityUUID().toString().c_str(),
                      oBeacon.getSignalPower());
      }
      
      // Detectar AltBeacon (formato alternativo)
      if (strManufacturerData.length() >= 25) {
        const uint8_t* data = reinterpret_cast<const uint8_t*>(strManufacturerData.data());
        if (data[0] == 0xBE && data[1] == 0xAC) {
          uint16_t major = (data[18] << 8) | data[19];
          uint16_t minor = (data[20] << 8) | data[21];
          
          ultimoMinor = (int)minor;
          
          Serial.println("Found an AltBeacon!");
          Serial.print("📡 AltBeacon -> major: ");
          Serial.print(major);
          Serial.print(" | minor: ");
          Serial.println(minor);
        }
      }
      
      return;
    }
  }
} scanCallbacks;

void setup() {
  Serial.begin(115200);
  Serial.println(F("----------------PULSERA BLUXI----------------"));

  Serial.println(F("CONECTANDO A WIFI"));
  digitalWrite(LED_BUILTIN, HIGH);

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

  Serial.println(F("ESCANEADO BEACONS (iBeacon)..."));

  NimBLEDevice::init("Beacon-scanner");
  pBLEScan = NimBLEDevice::getScan();
  pBLEScan->setScanCallbacks(&scanCallbacks);
  pBLEScan->setActiveScan(true);
  pBLEScan->setInterval(100);
  pBLEScan->setWindow(100);
}

void loop() {
  NimBLEScanResults foundDevices = pBLEScan->getResults(scanTime, false);
  Serial.println("----------------NUEVO ESCANEO----------------");
  pBLEScan->clearResults(); // delete results scan buffer to release memory

  // Subir datos a Firebase si hay WiFi y se detectó un beacon
  if (WiFi.status() == WL_CONNECTED && ultimoMinor != -1) {
    HTTPClient http;

    String macKey = getMacKey();
    String url = firebaseBaseURL + macKey + ".json";

    String fechaActual = obtenerFecha();
    String horaActual = obtenerHora();

    // JSON con fecha y hora
    String jsonData = "{";
    jsonData += "\"direccionMac\":\"" + WiFi.macAddress() + "\",";
    jsonData += "\"ultimo_Beacon_conectado\":" + String(ultimoMinor) + ",";
    jsonData += "\"fecha\":\"" + fechaActual + "\",";
    jsonData += "\"hora_de_conexion\":\"" + horaActual + "\"";
    jsonData += "}";

    http.begin(url);
    http.addHeader("Content-Type", "application/json");
    int code = http.PUT(jsonData);

    if (code > 0) {
      Serial.print("✅ PUT ");
      Serial.print(code);
      Serial.print(" -> ");
      Serial.println(url);
      Serial.println(jsonData);
    } else {
      Serial.print("❌ HTTP error: ");
      Serial.println(code);
    }
    http.end();
  }
  else {
    Serial.println(ultimoMinor);
  }

  delay(2000);
}