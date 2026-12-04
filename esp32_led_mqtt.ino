// LED ESP32 controlado de qualquer lugar do mundo via MQTT
// 1. Abra no Arduino IDE, instale a biblioteca PubSubClient
// 2. Troque SEU_WIFI e SUA_SENHA abaixo
// 3. Envie para o ESP32. O LED da placa (GPIO 2) vai acender/apagar
//    conforme o comando da pagina hospedada no GitHub Pages.
// Topico: fabioufmabacabal-rgb/led  |  Mensagens: ON / OFF

#include <WiFi.h>
#include <PubSubClient.h>

const char* ssid = "SEU_WIFI";
const char* password = "SUA_SENHA";
const char* mqtt_server = "broker.hivemq.com";
const int mqtt_port = 1883;
const char* mqtt_topic = "fabioufmabacabal-rgb/led";
const int LED_PIN = 2; // LED embutido da maioria das placas ESP32

WiFiClient espClient;
PubSubClient client(espClient);

void callback(char* topic, byte* payload, unsigned int length) {
  String msg;
  for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];
  msg.trim();
  Serial.print("Comando recebido: ");
  Serial.println(msg);
  if (msg == "ON") {
    digitalWrite(LED_PIN, HIGH);
    Serial.println("LED ligado");
  } else if (msg == "OFF") {
    digitalWrite(LED_PIN, LOW);
    Serial.println("LED desligado");
  }
}

void reconnect() {
  while (!client.connected()) {
    Serial.print("Conectando ao MQTT...");
    String clientId = "esp32-led-" + String(random(0xffff), HEX);
    if (client.connect(clientId.c_str())) {
      Serial.println("conectado");
      client.subscribe(mqtt_topic);
    } else {
      Serial.print("falhou, tentando de novo em 5s. Codigo: ");
      Serial.println(client.state());
      delay(5000);
    }
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  WiFi.begin(ssid, password);
  Serial.print("Conectando ao WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nWiFi conectado");
  Serial.print("IP: ");
  Serial.println(WiFi.localIP());

  client.setServer(mqtt_server, mqtt_port);
  client.setCallback(callback);
}

void loop() {
  if (!client.connected()) reconnect();
  client.loop();
}
