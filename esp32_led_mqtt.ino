// LED ESP32 com controle manual e temporizador semanal via MQTT
// Pagina: https://fabioufmabacabal-rgb.github.io/irrigacao-esp32/led.html
// Topico de comando:  fabioufmabacabal-rgb/led           (ON / OFF)
// Topico de horarios: fabioufmabacabal-rgb/led/horarios
// Formato dos horarios: dia|HH:MM|ON ou dia|HH:MM|OFF, separados por ;
// Dias: 0=domingo, 1=segunda, 2=terca, 3=quarta, 4=quinta, 5=sexta, 6=sabado
// Exemplo: 1|06:00|ON;1|08:00|OFF;1|18:00|ON;1|22:00|OFF;2|07:00|ON;2|09:00|OFF
// (segunda tem dois periodos; terca tem outro horario)
//
// Os horarios ficam salvos na memoria interna (NVS/Preferences) e executam
// mesmo com a pagina fechada. A hora e sincronizada por NTP (America/Fortaleza,
// UTC-3). Se a internet cair depois da sincronizacao, os horarios continuam
// enquanto a placa estiver energizada. Se faltar energia, a placa precisa
// reconectar ao Wi-Fi/internet para acertar a hora de novo (sem modulo RTC).
//
// Antes de enviar para a placa:
// 1. Instale o suporte a placas ESP32 no Arduino IDE.
// 2. Instale a biblioteca PubSubClient.
// 3. Selecione a placa e a porta USB corretas.
// 4. Envie o codigo e abra o Monitor Serial em 115200.
//
// Troque SEU_WIFI e SUA_SENHA abaixo apenas na sua copia local.
// Nao coloque credenciais reais em repositorio publico.
#include <WiFi.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <time.h>

const char* ssid = "SEU_WIFI";
const char* password = "SUA_SENHA";
const char* mqtt_server = "broker.hivemq.com";
const int mqtt_port = 1883;
const char* mqtt_topic = "fabioufmabacabal-rgb/led";
const char* schedule_topic = "fabioufmabacabal-rgb/led/horarios";
const int LED_PIN = 2;  // LED embutido da maioria das placas ESP32

WiFiClient espClient;
PubSubClient client(espClient);
Preferences preferences;

String horarios = "";
bool ledOn = false;
bool timeConfigured = false;
bool timeSynced = false;
int lastRunMinuteKey = -1;
unsigned long lastWiFiAttempt = 0;
unsigned long lastMqttAttempt = 0;
unsigned long lastScheduleCheck = 0;

void aplicarLed(bool ligar, bool publicarEstado) {
  ledOn = ligar;
  digitalWrite(LED_PIN, ligar ? HIGH : LOW);
  Serial.println(ligar ? "LED ligado" : "LED desligado");
  if (publicarEstado && client.connected()) {
    // Publica retido para a pagina refletir o estado. O callback apenas
    // reaplica o mesmo estado, sem publicar de novo, entao nao cria loop.
    client.publish(mqtt_topic, ligar ? "ON" : "OFF", true);
  }
}

bool horariosValidos(const String& valor) {
  // Ate 4 periodos por dia: 56 comandos, no maximo 671 caracteres.
  if (valor.length() > 700) return false;
  if (valor.length() == 0) return true;
  int quantidade = 0;
  int inicio = 0;
  while (inicio < (int)valor.length()) {
    int fim = valor.indexOf(';', inicio);
    if (fim < 0) fim = valor.length();
    String item = valor.substring(inicio, fim);
    item.trim();
    quantidade++;
    if (quantidade > 56) return false;
    // d|HH:MM|ON (10) ou d|HH:MM|OFF (11)
    if (item.length() < 10 || item.length() > 11) return false;
    if (item[0] < '0' || item[0] > '6') return false;
    if (item[1] != '|' || item[4] != ':' || item[7] != '|') return false;
    for (int i = 2; i <= 6; i++) {
      if (i == 4) continue;
      if (item[i] < '0' || item[i] > '9') return false;
    }
    int hora = item.substring(2, 4).toInt();
    int minuto = item.substring(5, 7).toInt();
    String acao = item.substring(8);
    if (hora > 23 || minuto > 59) return false;
    if (acao != "ON" && acao != "OFF") return false;
    inicio = fim + 1;
  }
  return true;
}


bool obterAgora(struct tm& agora) {
  if (!getLocalTime(&agora, 0)) return false;
  if (agora.tm_year + 1900 < 2024) return false;
  timeSynced = true;
  return true;
}

void aplicarEstadoProgramadoAtual() {
  if (horarios.length() == 0) return;
  struct tm agora;
  if (!obterAgora(agora)) return;

  int agoraKey = agora.tm_wday * 1440 + agora.tm_hour * 60 + agora.tm_min;
  int menorIdade = 10081;
  bool estado = false;
  bool encontrou = false;

  int inicio = 0;
  while (inicio < (int)horarios.length()) {
    int fim = horarios.indexOf(';', inicio);
    if (fim < 0) fim = horarios.length();
    String item = horarios.substring(inicio, fim);
    item.trim();
    if (item.length() >= 10) {
      int dia = item[0] - '0';
      int hora = item.substring(2, 4).toInt();
      int minuto = item.substring(5, 7).toInt();
      String acao = item.substring(8);
      int eventoKey = dia * 1440 + hora * 60 + minuto;
      int idade = agoraKey - eventoKey;
      if (idade < 0) idade += 10080;
      if (!encontrou || idade < menorIdade) {
        encontrou = true;
        menorIdade = idade;
        estado = (acao == "ON");
      }
    }
    inicio = fim + 1;
  }

  if (encontrou) {
    Serial.println("Aplicando estado atual da programacao.");
    aplicarLed(estado, true);
    lastRunMinuteKey = agoraKey;
  }
}

void salvarHorarios(const String& novoValor) {
  if (!horariosValidos(novoValor)) {
    Serial.println("Horarios recebidos em formato invalido; ignorando.");
    return;
  }
  if (novoValor == horarios) return;
  horarios = novoValor;
  preferences.begin("led-timer", false);
  preferences.putString("horarios", horarios);
  preferences.end();
  lastRunMinuteKey = -1;  // Permite executar ja neste minuto, se for o caso.
  Serial.print("Horarios salvos na placa: ");
  Serial.println(horarios.length() ? horarios : "(nenhum)");
  if (timeSynced) {
    // Se salvar no meio de um periodo, entra no estado certo sem esperar
    // o proximo horario. Se ainda nao sincronizou, isso acontece no NTP.
    aplicarEstadoProgramadoAtual();
  }
}

void callback(char* topic, byte* payload, unsigned int length) {
  String msg;
  msg.reserve(length);
  for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];
  msg.trim();

  if (strcmp(topic, schedule_topic) == 0) {
    salvarHorarios(msg);
    return;
  }
  if (strcmp(topic, mqtt_topic) == 0) {
    Serial.print("Comando recebido: ");
    Serial.println(msg);
    if (msg == "ON") aplicarLed(true, false);
    else if (msg == "OFF") aplicarLed(false, false);
  }
}

void iniciarWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  lastWiFiAttempt = millis();
}

void configurarHora() {
  // America/Fortaleza: UTC-3, sem horario de verao.
  configTime(-3 * 3600, 0, "pool.ntp.org", "time.google.com", "time.nist.gov");
  timeConfigured = true;
  Serial.println("Sincronizando hora por NTP (America/Fortaleza)...");
}

void tentarMQTT() {
  if (WiFi.status() != WL_CONNECTED || client.connected()) return;
  if (millis() - lastMqttAttempt < 5000) return;
  lastMqttAttempt = millis();
  Serial.print("Conectando ao MQTT...");
  String clientId = "esp32-led-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  if (client.connect(clientId.c_str())) {
    Serial.println(" conectado");
    client.subscribe(mqtt_topic, 1);
    client.subscribe(schedule_topic, 1);
    Serial.println("Escutando comando e horarios.");
  } else {
    Serial.print(" falhou. Codigo: ");
    Serial.println(client.state());
  }
}

void verificarHorarios() {
  if (millis() - lastScheduleCheck < 500) return;
  lastScheduleCheck = millis();

  bool jaSincronizado = timeSynced;
  struct tm agora;
  if (!obterAgora(agora)) return;  // Hora ainda nao sincronizada.

  int minuteKey = agora.tm_wday * 1440 + agora.tm_hour * 60 + agora.tm_min;
  if (!jaSincronizado) {
    Serial.println("Hora sincronizada por NTP.");
    // Ao religar/sincronizar no meio de um periodo, recupera o estado
    // programado em vez de esperar o proximo ligar/desligar.
    aplicarEstadoProgramadoAtual();
    lastRunMinuteKey = minuteKey;
    return;
  }

  if (horarios.length() == 0) return;
  if (minuteKey == lastRunMinuteKey) return;
  lastRunMinuteKey = minuteKey;

  int inicio = 0;
  while (inicio < (int)horarios.length()) {
    int fim = horarios.indexOf(';', inicio);
    if (fim < 0) fim = horarios.length();
    String item = horarios.substring(inicio, fim);
    item.trim();
    if (item.length() >= 10) {
      int dia = item[0] - '0';
      int hora = item.substring(2, 4).toInt();
      int minuto = item.substring(5, 7).toInt();
      String acao = item.substring(8);
      if (dia == agora.tm_wday && hora == agora.tm_hour && minuto == agora.tm_min) {
        Serial.print("Temporizador executando: ");
        Serial.println(item);
        aplicarLed(acao == "ON", true);
      }
    }
    inicio = fim + 1;
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  preferences.begin("led-timer", true);
  horarios = preferences.getString("horarios", "");
  preferences.end();
  if (!horariosValidos(horarios)) horarios = "";
  Serial.print("Horarios guardados na placa: ");
  Serial.println(horarios.length() ? horarios : "(nenhum)");

  iniciarWiFi();
  Serial.print("Conectando ao Wi-Fi");
  unsigned long inicioEspera = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - inicioEspera < 20000) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("Wi-Fi conectado. IP: ");
    Serial.println(WiFi.localIP());
    configurarHora();
  } else {
    Serial.println("Wi-Fi ainda nao conectou; tentando de novo no loop.");
  }

  client.setServer(mqtt_server, mqtt_port);
  client.setCallback(callback);
  if (!client.setBufferSize(1024)) {
    Serial.println("Aviso: nao foi possivel ampliar o buffer MQTT.");
  }
  client.setKeepAlive(60);
}

void loop() {
  // Temporizador primeiro: executa mesmo sem internet, depois da hora
  // sincronizada e enquanto a placa estiver energizada.
  verificarHorarios();

  if (WiFi.status() != WL_CONNECTED) {
    if (millis() - lastWiFiAttempt >= 15000) {
      Serial.println("Tentando reconectar ao Wi-Fi...");
      iniciarWiFi();
    }
  } else {
    if (!timeConfigured) configurarHora();
    tentarMQTT();
  }
  client.loop();
}
