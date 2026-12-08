// LED/carga ESP32 com controle manual e temporizador semanal via MQTT
// Pagina: https://fabioufmabacabal-rgb.github.io/irrigacao-esp32/led.html
// Topico de comando:  fabioufmabacabal-rgb/led           (ON / OFF)
// Topico de horarios: fabioufmabacabal-rgb/led/horarios
// Topico de status:   fabioufmabacabal-rgb/led/status      (online / offline)
// Topico de confirmacao: fabioufmabacabal-rgb/led/confirmacao (ligado / desligado)
// Formato novo:  dia|HH:MM:SS|ON ou dia|HH:MM:SS|OFF, separados por ;
// Formato antigo dia|HH:MM|ON/OFF tambem e aceito (segundos = 00).
// Dias: 0=domingo, 1=segunda, 2=terca, 3=quarta, 4=quinta, 5=sexta, 6=sabado
// Exemplo alimentador (5 segundos): 1|07:00:00|ON;1|07:00:05|OFF
// Exemplo irrigacao: 1|06:00:00|ON;1|08:00:00|OFF;1|18:00:00|ON;1|22:00:00|OFF
//
// OFFLINE: os horarios ficam salvos na memoria interna (NVS/Preferences) e
// executam na propria placa, sem depender da pagina nem do MQTT. Depois que
// a hora e sincronizada (NTP ou RTC), eles continuam executando mesmo se o
// Wi-Fi/internet cair, enquanto a placa estiver energizada.
// Se faltar energia e a placa voltar SEM internet e SEM RTC, ela nao sabe a
// hora e precisa reconectar ao Wi-Fi/internet para sincronizar por NTP
// (America/Fortaleza, UTC-3) antes de executar a programacao.
//
// RTC OPCIONAL DS3231 (recomendado para voltar de queda de energia sem
// internet): ligue VCC->3V3, GND->GND, SDA->GPIO21, SCL->GPIO22, com bateria
// no modulo. Se o RTC estiver presente e com hora valida, a placa usa essa
// hora ja no boot; quando o NTP sincronizar, o RTC e atualizado. Se nao
// houver RTC, o codigo funciona normalmente so com NTP.
//
// Antes de enviar para a placa:
// 1. Instale o suporte a placas ESP32 no Arduino IDE.
// 2. Instale a biblioteca PubSubClient (Wire ja vem com o suporte ESP32).
// 3. Selecione a placa e a porta USB corretas.
// 4. Envie o codigo e abra o Monitor Serial em 115200.
//
// Troque SEU_WIFI e SUA_SENHA abaixo apenas na sua copia local.
// Nao coloque credenciais reais em repositorio publico.
#include <WiFi.h>
#include <PubSubClient.h>
#include <Preferences.h>
#include <Wire.h>
#include <time.h>
#include <sys/time.h>
#include <esp_sntp.h>

const char* ssid = "SEU_WIFI";
const char* password = "SUA_SENHA";
const char* mqtt_server = "broker.hivemq.com";
const int mqtt_port = 1883;
const char* mqtt_topic = "fabioufmabacabal-rgb/led";
const char* schedule_topic = "fabioufmabacabal-rgb/led/horarios";
const char* status_topic = "fabioufmabacabal-rgb/led/status";
const char* confirm_topic = "fabioufmabacabal-rgb/led/confirmacao";
const int LED_PIN = 2;  // LED embutido da maioria das placas ESP32

const int MAX_COMANDOS = 56;          // 4 periodos/dia x 7 dias x ON/OFF
const int MAX_PAYLOAD_HORARIOS = 900; // maximo real: 811 caracteres
const int SEGUNDOS_SEMANA = 604800;
const uint8_t RTC_ENDERECO = 0x68;    // DS3231
const int RTC_SDA_PIN = 21;
const int RTC_SCL_PIN = 22;

WiFiClient espClient;
PubSubClient client(espClient);
Preferences preferences;

String horarios = "";
bool ledOn = false;
bool timeConfigured = false;  // configTime/NTP ja foi iniciado
bool timeSynced = false;      // relogio do sistema esta valido (RTC ou NTP)
bool ntpSynced = false;
bool rtcPresente = false;
long lastCheckedSecondKey = -1;
unsigned long lastWiFiAttempt = 0;
unsigned long lastMqttAttempt = 0;
unsigned long lastScheduleCheck = 0;
unsigned long lastRtcWrite = 0;

struct EventoHorario {
  int dia;          // 0=domingo ... 6=sabado
  int segundoDia;   // 0..86399
  bool ligar;
};

void aplicarLed(bool ligar, bool publicarEstado) {
  ledOn = ligar;
  digitalWrite(LED_PIN, ligar ? HIGH : LOW);
  Serial.println(ligar ? "LED/carga ligado" : "LED/carga desligado");
  if (client.connected()) {
    client.publish(confirm_topic, ligar ? "ligado" : "desligado", true);
  }
  if (publicarEstado && client.connected()) {
    // Publica retido para a pagina refletir o estado. O callback apenas
    // reaplica o mesmo estado, sem publicar de novo, entao nao cria loop.
    client.publish(mqtt_topic, ligar ? "ON" : "OFF", true);
  }
}

bool digitos(const String& item, int inicio, int fim) {
  for (int i = inicio; i <= fim; i++) {
    if (item[i] < '0' || item[i] > '9') return false;
  }
  return true;
}

// Aceita dia|HH:MM|ON/OFF (antigo) e dia|HH:MM:SS|ON/OFF (novo).
bool parseEvento(const String& itemOriginal, EventoHorario& evento) {
  String item = itemOriginal;
  item.trim();
  bool comSegundos;
  if (item.length() == 10 || item.length() == 11) comSegundos = false;
  else if (item.length() == 13 || item.length() == 14) comSegundos = true;
  else return false;

  if (item[0] < '0' || item[0] > '6') return false;
  if (item[1] != '|' || item[4] != ':') return false;
  if (!digitos(item, 2, 3) || !digitos(item, 5, 6)) return false;

  int segundo = 0;
  int posAcao;
  if (comSegundos) {
    if (item[7] != ':' || item[10] != '|') return false;
    if (!digitos(item, 8, 9)) return false;
    segundo = item.substring(8, 10).toInt();
    posAcao = 11;
  } else {
    if (item[7] != '|') return false;
    posAcao = 8;
  }

  int hora = item.substring(2, 4).toInt();
  int minuto = item.substring(5, 7).toInt();
  String acao = item.substring(posAcao);
  if (hora > 23 || minuto > 59 || segundo > 59) return false;
  if (acao != "ON" && acao != "OFF") return false;

  evento.dia = item[0] - '0';
  evento.segundoDia = hora * 3600 + minuto * 60 + segundo;
  evento.ligar = (acao == "ON");
  return true;
}

bool horariosValidos(const String& valor) {
  if ((int)valor.length() > MAX_PAYLOAD_HORARIOS) return false;
  if (valor.length() == 0) return true;
  int quantidade = 0;
  int inicio = 0;
  while (inicio < (int)valor.length()) {
    int fim = valor.indexOf(';', inicio);
    if (fim < 0) fim = valor.length();
    if (fim == inicio) return false;  // item vazio / ";" sobrando
    quantidade++;
    if (quantidade > MAX_COMANDOS) return false;
    EventoHorario evento;
    if (!parseEvento(valor.substring(inicio, fim), evento)) return false;
    inicio = fim + 1;
  }
  return true;
}

// Percorre os eventos salvos chamando a funcao para cada um.
template <typename F>
void paraCadaEvento(F funcao) {
  int inicio = 0;
  while (inicio < (int)horarios.length()) {
    int fim = horarios.indexOf(';', inicio);
    if (fim < 0) fim = horarios.length();
    EventoHorario evento;
    if (parseEvento(horarios.substring(inicio, fim), evento)) funcao(evento);
    inicio = fim + 1;
  }
}

bool obterAgora(struct tm& agora) {
  if (!getLocalTime(&agora, 0)) return false;
  if (agora.tm_year + 1900 < 2024) return false;
  return true;
}

long chaveSegundoSemana(const struct tm& agora) {
  return (long)agora.tm_wday * 86400L + agora.tm_hour * 3600L +
         agora.tm_min * 60L + agora.tm_sec;
}

// Aplica o estado que a programacao manda NESTE instante: vale o evento mais
// recente. Assim, salvar/sincronizar depois que um periodo curto (ex.: 5s)
// ja terminou NAO religa a carga; o evento mais recente e o OFF.
void aplicarEstadoProgramadoAtual() {
  struct tm agora;
  if (!obterAgora(agora)) return;
  long agoraKey = chaveSegundoSemana(agora);
  lastCheckedSecondKey = agoraKey;
  if (horarios.length() == 0) return;

  long menorIdade = SEGUNDOS_SEMANA + 1;
  bool estado = false;
  bool encontrou = false;
  paraCadaEvento([&](const EventoHorario& evento) {
    long eventoKey = (long)evento.dia * 86400L + evento.segundoDia;
    long idade = agoraKey - eventoKey;
    if (idade < 0) idade += SEGUNDOS_SEMANA;
    // Empate no mesmo segundo: OFF vence, por seguranca da carga.
    if (!encontrou || idade < menorIdade ||
        (idade == menorIdade && !evento.ligar)) {
      encontrou = true;
      menorIdade = idade;
      estado = evento.ligar;
    }
  });

  if (encontrou) {
    Serial.print("Aplicando estado atual da programacao: ");
    Serial.println(estado ? "LIGADO" : "DESLIGADO");
    aplicarLed(estado, true);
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
  Serial.print("Horarios salvos na placa: ");
  Serial.println(horarios.length() ? horarios : "(nenhum)");
  if (timeSynced) {
    // Entra ja no estado certo deste segundo, sem esperar o proximo evento
    // e sem religar um periodo curto que ja acabou.
    aplicarEstadoProgramadoAtual();
  } else {
    Serial.println("Hora ainda nao sincronizada; programacao entra ao sincronizar (NTP/RTC).");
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
    Serial.print("Comando manual recebido: ");
    Serial.println(msg);
    if (msg == "ON") aplicarLed(true, false);
    else if (msg == "OFF") aplicarLed(false, false);
  }
}

// ---------- RTC DS3231 opcional (I2C, sem biblioteca externa) ----------
uint8_t bcdParaBin(uint8_t valor) { return (valor >> 4) * 10 + (valor & 0x0F); }
uint8_t binParaBcd(uint8_t valor) { return ((valor / 10) << 4) | (valor % 10); }

bool rtcDetectar() {
  Wire.beginTransmission(RTC_ENDERECO);
  return Wire.endTransmission() == 0;
}

bool rtcLerHora(struct tm& resultado) {
  // Status 0x0F, bit OSF: oscilador parou (bateria acabou) -> hora invalida.
  Wire.beginTransmission(RTC_ENDERECO);
  Wire.write(0x0F);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)RTC_ENDERECO, 1) != 1) return false;
  if (Wire.read() & 0x80) {
    Serial.println("RTC DS3231 presente, mas a hora esta invalida (OSF/bateria).");
    return false;
  }

  Wire.beginTransmission(RTC_ENDERECO);
  Wire.write(0x00);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)RTC_ENDERECO, 7) != 7) return false;
  uint8_t reg[7];
  for (int i = 0; i < 7; i++) reg[i] = Wire.read();

  int segundo = bcdParaBin(reg[0] & 0x7F);
  int minuto = bcdParaBin(reg[1] & 0x7F);
  int hora;
  if (reg[2] & 0x40) {  // modo 12h
    hora = bcdParaBin(reg[2] & 0x1F) % 12;
    if (reg[2] & 0x20) hora += 12;
  } else {              // modo 24h
    hora = bcdParaBin(reg[2] & 0x3F);
  }
  int diaSemana = reg[3] & 0x07;       // gravamos tm_wday + 1
  int dia = bcdParaBin(reg[4] & 0x3F);
  int mes = bcdParaBin(reg[5] & 0x1F);
  int ano = 2000 + bcdParaBin(reg[6]);
  if (reg[5] & 0x80) ano += 100;       // bit de seculo

  if (segundo > 59 || minuto > 59 || hora > 23) return false;
  if (diaSemana < 1 || diaSemana > 7) return false;
  if (mes < 1 || mes > 12 || dia < 1 || dia > 31) return false;
  if (ano < 2024 || ano > 2099) return false;

  memset(&resultado, 0, sizeof(resultado));
  resultado.tm_sec = segundo;
  resultado.tm_min = minuto;
  resultado.tm_hour = hora;
  resultado.tm_wday = diaSemana - 1;
  resultado.tm_mday = dia;
  resultado.tm_mon = mes - 1;
  resultado.tm_year = ano - 1900;
  resultado.tm_isdst = 0;
  return true;
}

bool rtcGravarHora(const struct tm& agora) {
  if (!rtcPresente) return false;
  Wire.beginTransmission(RTC_ENDERECO);
  Wire.write(0x00);
  Wire.write(binParaBcd(agora.tm_sec));
  Wire.write(binParaBcd(agora.tm_min));
  Wire.write(binParaBcd(agora.tm_hour));       // modo 24h
  Wire.write((uint8_t)(agora.tm_wday + 1));
  Wire.write(binParaBcd(agora.tm_mday));
  Wire.write(binParaBcd(agora.tm_mon + 1));
  Wire.write(binParaBcd((agora.tm_year + 1900) % 100));
  if (Wire.endTransmission() != 0) return false;
  // Limpa o bit OSF do registrador de status (0x0F).
  Wire.beginTransmission(RTC_ENDERECO);
  Wire.write(0x0F);
  if (Wire.endTransmission(false) == 0 && Wire.requestFrom((int)RTC_ENDERECO, 1) == 1) {
    uint8_t status = Wire.read() & 0x7F;
    Wire.beginTransmission(RTC_ENDERECO);
    Wire.write(0x0F);
    Wire.write(status);
    Wire.endTransmission();
  }
  lastRtcWrite = millis();
  return true;
}

void definirFusoHorario() {
  // America/Fortaleza: UTC-3, sem horario de verao.
  setenv("TZ", "<-03>3", 1);
  tzset();
}

bool iniciarHoraDoRtc() {
  Wire.begin(RTC_SDA_PIN, RTC_SCL_PIN);
  rtcPresente = rtcDetectar();
  if (!rtcPresente) {
    Serial.println("RTC DS3231 nao detectado (opcional). Hora vira do NTP.");
    return false;
  }
  struct tm horaRtc;
  if (!rtcLerHora(horaRtc)) {
    Serial.println("RTC DS3231 detectado, sem hora valida. Aguardando NTP.");
    return false;
  }
  definirFusoHorario();
  time_t epoch = mktime(&horaRtc);
  if (epoch <= 0) return false;
  struct timeval tv = { epoch, 0 };
  settimeofday(&tv, nullptr);
  timeSynced = true;
  Serial.printf("Hora sincronizada pelo RTC DS3231: %02d/%02d/%04d %02d:%02d:%02d\n",
                horaRtc.tm_mday, horaRtc.tm_mon + 1, horaRtc.tm_year + 1900,
                horaRtc.tm_hour, horaRtc.tm_min, horaRtc.tm_sec);
  return true;
}
// -------------------------------------------------------------------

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
  if (client.connect(clientId.c_str(), status_topic, 1, true, "offline")) {
    Serial.println(" conectado");
    client.publish(status_topic, "online", true);
    client.publish(confirm_topic, ledOn ? "ligado" : "desligado", true);
    client.subscribe(mqtt_topic, 1);
    client.subscribe(schedule_topic, 1);
    Serial.println("Escutando comando e horarios.");
  } else {
    Serial.print(" falhou. Codigo: ");
    Serial.println(client.state());
  }
}

void executarEventosNoSegundo(long segundoKey) {
  // ON antes de OFF no mesmo segundo: o estado final e desligado.
  for (int passagem = 0; passagem < 2; passagem++) {
    bool ligar = (passagem == 0);
    paraCadaEvento([&](const EventoHorario& evento) {
      long eventoKey = (long)evento.dia * 86400L + evento.segundoDia;
      if (eventoKey == segundoKey && evento.ligar == ligar) {
        Serial.printf("Temporizador executando: dia %d %02d:%02d:%02d %s\n",
                      evento.dia, evento.segundoDia / 3600,
                      (evento.segundoDia % 3600) / 60, evento.segundoDia % 60,
                      evento.ligar ? "ON" : "OFF");
        aplicarLed(evento.ligar, true);
      }
    });
  }
}

void verificarHorarios() {
  if (millis() - lastScheduleCheck < 100) return;  // precisao de segundo
  lastScheduleCheck = millis();

  // NTP acabou de sincronizar? Vale mesmo se a hora ja veio do RTC:
  // atualiza o RTC e reaplica o estado programado atual.
  if (timeConfigured && !ntpSynced &&
      sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
    ntpSynced = true;
    timeSynced = true;
    struct tm agoraNtp;
    if (obterAgora(agoraNtp)) {
      Serial.printf("Hora sincronizada por NTP: %02d/%02d/%04d %02d:%02d:%02d\n",
                    agoraNtp.tm_mday, agoraNtp.tm_mon + 1,
                    agoraNtp.tm_year + 1900, agoraNtp.tm_hour,
                    agoraNtp.tm_min, agoraNtp.tm_sec);
      if (rtcPresente && rtcGravarHora(agoraNtp)) {
        Serial.println("RTC DS3231 atualizado pelo NTP.");
      }
    }
    aplicarEstadoProgramadoAtual();
    return;
  }

  if (!timeSynced) {
    // Sem RTC valido, o relogio so fica valido apos o NTP.
    struct tm agora;
    if (!obterAgora(agora)) return;
    timeSynced = true;
    Serial.println("Hora sincronizada.");
    aplicarEstadoProgramadoAtual();
    return;
  }

  struct tm agora;
  if (!obterAgora(agora)) return;
  long agoraKey = chaveSegundoSemana(agora);
  if (lastCheckedSecondKey < 0) {
    aplicarEstadoProgramadoAtual();
    return;
  }
  if (agoraKey == lastCheckedSecondKey) return;

  long decorridos = agoraKey - lastCheckedSecondKey;
  if (decorridos < 0) decorridos += SEGUNDOS_SEMANA;
  long anterior = lastCheckedSecondKey;
  lastCheckedSecondKey = agoraKey;

  if (decorridos > 10) {
    // Placa ocupada/desligada por um tempo: nao repete pulso curto atrasado,
    // apenas entra no estado que a programacao manda agora.
    aplicarEstadoProgramadoAtual();
    return;
  }
  // Executa cada segundo entre a ultima checagem e agora, na ordem.
  // Nao depende de Wi-Fi/MQTT: e o relogio interno ja sincronizado.
  for (long passo = 1; passo <= decorridos; passo++) {
    executarEventosNoSegundo((anterior + passo) % SEGUNDOS_SEMANA);
  }

  // Mantem o RTC corrigido enquanto o NTP estiver sincronizado.
  if (ntpSynced && rtcPresente && millis() - lastRtcWrite > 3600000UL) {
    rtcGravarHora(agora);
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

  // RTC primeiro: com ele, a programacao ja executa no boot, sem internet.
  if (iniciarHoraDoRtc()) {
    aplicarEstadoProgramadoAtual();
  }

  iniciarWiFi();
  Serial.print("Conectando ao Wi-Fi");
  unsigned long inicioEspera = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - inicioEspera < 20000) {
    delay(500);
    Serial.print(".");
    verificarHorarios();  // nao perde horario durante a espera do Wi-Fi
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("Wi-Fi conectado. IP: ");
    Serial.println(WiFi.localIP());
    configurarHora();
  } else {
    Serial.println("Wi-Fi ainda nao conectou; tentando de novo no loop.");
    if (timeSynced) {
      Serial.println("Sem internet, mas a programacao segue executando offline.");
    }
  }

  client.setServer(mqtt_server, mqtt_port);
  client.setCallback(callback);
  if (!client.setBufferSize(1536)) {
    Serial.println("Aviso: nao foi possivel ampliar o buffer MQTT.");
  }
  client.setKeepAlive(60);
}

void loop() {
  // Temporizador primeiro: executa mesmo sem internet, depois da hora
  // sincronizada (NTP ou RTC) e enquanto a placa estiver energizada.
  verificarHorarios();

  if (WiFi.status() != WL_CONNECTED) {
    if (millis() - lastWiFiAttempt >= 15000) {
      Serial.println("Tentando reconectar ao Wi-Fi (programacao segue offline)...");
      iniciarWiFi();
    }
  } else {
    if (!timeConfigured) configurarHora();
    tentarMQTT();
  }
  client.loop();
}
