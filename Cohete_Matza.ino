#include <WiFi.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include <Wire.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_BME280.h>
#include <Adafruit_MPU6050.h>
#include <ESP32Servo.h>
#include <FS.h>
#include <SD.h>
#include <SPI.h>

const char* ssid = "COHETE_MATZA";
const char* password = "matza123";

WebServer server(80);
WebSocketsServer webSocket(81);

Adafruit_BME280 bme;
Adafruit_MPU6050 mpu;
Servo servo;

const int servoPin = 4;
const int sdCsPin = 5;
bool sdAvailable = false;

// Variables del servo
bool triggerServoFlag = false;
unsigned long servoMillis = 0;
bool servoMoved = false;

// Variables del cronómetro de vuelo
bool timerRunning = false;
unsigned long timerStartMillis = 0;
float elapsedFlightTime = 0.0;

// Variables de detección de apogeo
enum EstadoVuelo { EN_RAMPA, EN_VUELO, APOGEO_DETECTADO };
EstadoVuelo estadoActual = EN_RAMPA;

float altitudBase = 0.0;
float altitudMaxima = 0.0;

const float UMBRAL_DESPEGUE = 24.5; // m/s² (~2.5 G)
const float MARGEN_CAIDA = 1;     // Metros de caída desde el pico para confirmar apogeo

// Interfaz Web HTML/JS
const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Cohete Matza - Telemetría</title>
  <style>
    body { font-family: Arial, sans-serif; text-align: center; background-color: #f4f4f9; margin: 0; padding: 20px; }
    h2 { color: #333; margin-bottom: 10px; }
    .card { background: white; padding: 15px; margin: 12px auto; border-radius: 8px; box-shadow: 0 2px 5px rgba(0,0,0,0.1); max-width: 400px; }
    button { border: none; padding: 12px 20px; font-size: 16px; border-radius: 5px; cursor: pointer; font-weight: bold; margin: 5px; color: white; }
    .btn-timer { background-color: #2ed573; }
    .btn-timer.running { background-color: #ffa502; }
    .btn-reset { background-color: #747d8c; }
    .btn-servo { background-color: #ff4757; }
    p { font-size: 18px; margin: 10px 0; }
    .value { font-weight: bold; color: #007bc7; font-size: 22px; }
    .status { font-size: 14px; color: #57606f; font-weight: bold; }
  </style>
</head>
<body>
  <h2>Cohete Matza</h2>
  <div class="status">Estado: <span id="estado">EN RAMPA</span></div>

  <div class="card">
    <h3>Datos de Vuelo</h3>
    <p>Tiempo de Vuelo: <br><span id="tiempo" class="value">0.00</span> s</p>
    <p>Altura: <br><span id="alt" class="value">0.0</span> m</p>
    <p>Ángulo de Inclinación: <br><span id="angulo" class="value">0.0</span> &deg;</p>
    <p>Aceleración Total: <br><span id="acc" class="value">0.0</span> m/s&sup2;</p>
  </div>

  <div class="card">
    <h3>Controles</h3>
    <button id="btnTimer" class="btn-timer" onclick="toggleTimer()">Iniciar Cronómetro</button>
    <button class="btn-reset" onclick="resetTimer()">Reiniciar</button>
    <br><br>
    <button class="btn-servo" onclick="triggerServo()">Liberar Paracaídas (Manual)</button>
  </div>

  <script>
    var gateway = `ws://${window.location.hostname}:81/`;
    var websocket;
    var isRunning = false;

    window.addEventListener('load', onLoad);

    function onLoad() {
      websocket = new WebSocket(gateway);
      websocket.onmessage = function(event) {
        var data = JSON.parse(event.data);
        document.getElementById('estado').innerText = data.estado;
        document.getElementById('tiempo').innerText = data.tiempo;
        document.getElementById('alt').innerText = data.alt;
        document.getElementById('angulo').innerText = data.angulo;
        document.getElementById('acc').innerText = data.acc;
      };
      websocket.onclose = function() { setTimeout(onLoad, 2000); };
    }

    function toggleTimer() {
      if (websocket.readyState === WebSocket.OPEN) {
        isRunning = !isRunning;
        var btn = document.getElementById('btnTimer');
        if (isRunning) {
          websocket.send("TIMER_START");
          btn.innerText = "Detener Cronómetro";
          btn.classList.add("running");
        } else {
          websocket.send("TIMER_STOP");
          btn.innerText = "Reanudar Cronómetro";
          btn.classList.remove("running");
        }
      }
    }

    function resetTimer() {
      if (websocket.readyState === WebSocket.OPEN) {
        isRunning = false;
        var btn = document.getElementById('btnTimer');
        btn.innerText = "Iniciar Cronómetro";
        btn.classList.remove("running");
        websocket.send("TIMER_RESET");
      }
    }

    function triggerServo() {
      if (websocket.readyState === WebSocket.OPEN) {
        websocket.send("SERVO_TRIGGER");
      }
    }
  </script>
</body>
</html>
)rawliteral";

void webSocketEvent(uint8_t num, WStype_t type, uint8_t * payload, size_t length) {
  if (type == WStype_TEXT) {
    String text = "";
    for (size_t i = 0; i < length; i++) text += (char)payload[i];

    if (text == "SERVO_TRIGGER") {
      triggerServoFlag = true;
    } 
    else if (text == "TIMER_START") {
      if (!timerRunning) {
        timerRunning = true;
        // Ajustar el inicio para permitir reanudar sin perder lo acumulado
        timerStartMillis = millis() - (unsigned long)(elapsedFlightTime * 1000.0);
      }
    } 
    else if (text == "TIMER_STOP") {
      timerRunning = false;
    } 
    else if (text == "TIMER_RESET") {
      timerRunning = false;
      elapsedFlightTime = 0.0;
      estadoActual = EN_RAMPA; // Reinicia el estado de vuelo
    }
  }
}

void setup() {
  Serial.begin(115200);
  Wire.begin(21, 22);

  servo.attach(servoPin);
  servo.write(0);

  if (!bme.begin(0x76) && !bme.begin(0x77)) {
    Serial.println("Aviso: BME280 no detectado.");
  } else {
    delay(500);
    float sumaAlt = 0;
    for (int i = 0; i < 10; i++) {
      sumaAlt += bme.readAltitude(1013.25);
      delay(20);
    }
    altitudBase = sumaAlt / 10.0;
  }

  if (!mpu.begin()) {
    Serial.println("Aviso: MPU6050 no detectado.");
  } else {
    mpu.setAccelerometerRange(MPU6050_RANGE_8_G);
  }

  // Inicializar MicroSD y crear encabezados
  if (SD.begin(sdCsPin)) {
    sdAvailable = true;
    if (!SD.exists("/vuelo.csv")) {
      File dataFile = SD.open("/vuelo.csv", FILE_WRITE);
      if (dataFile) {
        dataFile.println("Tiempo_Vuelo_s,Altura_m,Angulo_Inclinacion_deg,Aceleracion_ms2");
        dataFile.close();
      }
    }
  }

  WiFi.softAP(ssid, password);
  server.on("/", HTTP_GET, []() { server.send_P(200, "text/html", index_html); });
  server.begin();
  webSocket.begin();
  webSocket.onEvent(webSocketEvent);
}

unsigned long lastTime = 0;
const long interval = 500; // Muestreo cada 500 ms

void loop() {
  server.handleClient();
  webSocket.loop();

  // Control del servo sin bloquear
  if (triggerServoFlag) {
    servo.write(90);
    servoMillis = millis();
    servoMoved = true;
    triggerServoFlag = false;
  }
  if (servoMoved && (millis() - servoMillis >= 1000)) {
    servo.write(0);
    servoMoved = false;
  }

  unsigned long now = millis();
  if (now - lastTime >= interval) {
    lastTime = now;

    // 1. Actualizar cronómetro
    if (timerRunning) {
      elapsedFlightTime = (now - timerStartMillis) / 1000.0;
    }

    // 2. Leer aceleración y calcular ángulo de inclinación
    sensors_event_t a, g, temp_mpu;
    mpu.getEvent(&a, &g, &temp_mpu);

    float accTotal = sqrt(sq(a.acceleration.x) + sq(a.acceleration.y) + sq(a.acceleration.z));
    
    float anguloInclinacion = 0.0;
    if (accTotal > 0.1) {
      float cosTheta = constrain(a.acceleration.z / accTotal, -1.0, 1.0);
      anguloInclinacion = acos(cosTheta) * (180.0 / PI);
    }

    // 3. Leer altura relativa
    float altAbsoluta = bme.readAltitude(1013.25);
    if (isnan(altAbsoluta)) altAbsoluta = altitudBase;
    float altRelativa = altAbsoluta - altitudBase;

    // 4. Máquina de estados para detección automática de apogeo
    String nombreEstado = "EN RAMPA";
    if (estadoActual == EN_RAMPA) {
      nombreEstado = "EN RAMPA";
      altitudBase = (altitudBase * 0.9) + (altAbsoluta * 0.1);
      if (accTotal > UMBRAL_DESPEGUE) {
        estadoActual = EN_VUELO;
        altitudMaxima = altRelativa;
      }
    } 
    else if (estadoActual == EN_VUELO) {
      nombreEstado = "EN VUELO";
      if (altRelativa > altitudMaxima) {
        altitudMaxima = altRelativa;
      }
      if (altRelativa < (altitudMaxima - MARGEN_CAIDA)) {
        estadoActual = APOGEO_DETECTADO;
        triggerServoFlag = true;
      }
    } 
    else if (estadoActual == APOGEO_DETECTADO) {
      nombreEstado = "APOGEO - PARACAIDAS";
    }

    // 5. Guardar los 4 datos en la MicroSD SOLO SI el cronómetro está activo
    if (sdAvailable && timerRunning) {
      File dataFile = SD.open("/vuelo.csv", FILE_APPEND);
      if (dataFile) {
        String row = String(elapsedFlightTime, 2) + "," + 
                     String(altRelativa, 2) + "," + 
                     String(anguloInclinacion, 1) + "," + 
                     String(accTotal, 2);
        dataFile.println(row);
        dataFile.close();
      }
    }

    // 6. Enviar los datos a la página web
    String jsonString = "{";
    jsonString += "\"estado\":\"" + nombreEstado + "\",";
    jsonString += "\"tiempo\":" + String(elapsedFlightTime, 2) + ",";
    jsonString += "\"alt\":" + String(altRelativa, 1) + ",";
    jsonString += "\"angulo\":" + String(anguloInclinacion, 1) + ",";
    jsonString += "\"acc\":" + String(accTotal, 1);
    jsonString += "}";

    webSocket.broadcastTXT(jsonString);
  }
}
