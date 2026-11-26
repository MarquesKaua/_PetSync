#include <WiFi.h>
#include <WiFiMulti.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <HX711.h>
#include "config.h"

#include <ESP32Servo.h>
#include <time.h>
#include "segredos.h"

// ===== PINOS =====
const int TRIG_PIN = 5;
const int ECHO_PIN = 18;
const int HX_DT_PIN = 16;
const int HX_SCK_PIN = 4;

// ===== CALIBRACAO DA AGUA (montagem provisoria) =====
const float DIST_VAZIO_CM = 14.5;
const float DIST_CHEIO_CM = 11.5;
const float TOLERANCIA_CM = 2.0;

// ===== SO PARA TESTES: deixe true uma vez, grave, e volte para false =====                                                                                                                                                                                                                                       
const bool LIMPAR_CONFIG_NA_PARTIDA = false;        
const bool LIMPAR_FEITOS_NA_PARTIDA = false;

// ===== BALANCA E DISPENSADOR =====
// true  = peso inventado
// false = peso real do HX711 (usa a calibracao salva pelo f3b_calibracao)
const bool USAR_BALANCA_SIMULADA = false;
// true = nao ha servo: com balanca real, VOCE despeja a racao a mao a cada pulso
const bool DISPENSADOR_SIMULADO = false;   // false = usa o servo | true = despeje a mao

const int SERVO_RACAO_PIN = 22;
const int ANGULO_FECHADO = 10;
const int ANGULO_ABERTO = 45;          // ajustar quando houver a porteira
const unsigned long TEMPO_ABERTO_MS = 800; // quanto fica aberto por pulso
// ===== AGUA (servo da valvula) =====
const bool AGUA_AUTOMATICA = true;          // false = nunca abre a valvula sozinho
const int SERVO_AGUA_PIN = 23;
const int ANGULO_AGUA_FECHADO = 0;          // ajustar na montagem
const int ANGULO_AGUA_ABERTO = 50;          // ajustar na montagem
const unsigned long PULSO_AGUA_MS = 500;
const unsigned long ASSENTAR_AGUA_MS = 5000;
const int CONFIRMACOES_AGUA = 10;
const int SALTO_SUSPEITO_PCT = 30;
const int NIVEL_ABSOLUTO_MAX_PCT = 95;
const int MAX_PULSOS_AGUA_CICLO = 6;
const int MAX_PULSOS_AGUA_DIA = 30;
const int PULSOS_AGUA_SEM_GANHO = 3;
const int GANHO_MINIMO_PCT = 3;
const unsigned long PAUSA_ENTRE_CICLOS_MS = 600000UL;   // 10 min
const unsigned long PAUSA_APOS_FALHA_MS = 3600000UL;    // 1 h
const float CAPACIDADE_MAX_G = 90.0;        // teto do pote
const float TOLERANCIA_META_G = 2.0;        // considera "chegou" a 2 g da meta
const unsigned long ASSENTAR_MS = 3000;     // espera depois de cada pulso
const int MAX_PULSOS = 20;
const int PULSOS_SEM_GANHO = 3;             // pulsos seguidos sem subir = racao nao sai
const float GANHO_MINIMO_G = 1.0;
const float PULSO_SIM_G = 10.0;             // so na simulacao completa
const float PESO_ANTES_SIMULADO = 12.0;
const unsigned long PAUSA_MAO_MS = 6000;    // tempo para despejar a mao

const int JANELA_ATRASO_MIN = 15;
const long IDADE_MAX_S = 120;
const int ID_MAX = 40;
const unsigned long INTERVALO_ENVIO_MS = 5000;
const int JANELA = 5;
const int FALHAS_PARA_INVALIDAR = 3;

// ---------- tipos (antes de qualquer funcao) ----------
enum Leitura { LEITURA_OK, LEITURA_INSTAVEL, LEITURA_FALHOU };

struct PedidoPendente {
  bool ativo;
  char id[ID_MAX];
  int qtd;
};

// ---------- globais ----------
float historico[JANELA];
int quantos = 0;
int proximo = 0;
int falhasSeguidas = 0;

WiFiMulti wifiMulti;
WiFiClientSecure rede;
PubSubClient mqtt(rede);
Preferences prefs;
HX711 balanca;
Servo servoRacao;
Servo servoAgua;
int aguaConfirmacoes = 0;
int aguaUltimoPct = -1;
bool aguaTeveCiclo = false;
unsigned long aguaFimCiclo = 0;
unsigned long aguaPausaMs = 0;
int aguaPulsosHoje = 0;
int aguaDia = 0;
Config cfg;

bool balancaPronta = false;
float pesoSim = PESO_ANTES_SIMULADO;
bool ocupado = false;
PedidoPendente pendente = { false, "", 0 };

bool horaValida() {
  return time(nullptr) > 1700000000;
}

// ---------- configuracao ----------
bool horarioOk(const char *h) {
  if (!h || strlen(h) != 5 || h[2] != ':') return false;
  if (!isdigit(h[0]) || !isdigit(h[1]) || !isdigit(h[3]) || !isdigit(h[4])) return false;
  int hh = (h[0] - '0') * 10 + (h[1] - '0');
  int mm = (h[3] - '0') * 10 + (h[4] - '0');
  return hh <= 23 && mm <= 59;
}

bool configValida(const Config &c) {
  return c.versao > 0 && c.porcao_g > 0 && c.limite_diario_g >= c.porcao_g &&
         c.n_horarios >= 1 && c.n_horarios <= 6 &&
         c.agua_min >= 0 && c.agua_min < c.agua_alvo && c.agua_alvo <= 100;
}

void imprimirConfig(const Config &c) {
  Serial.printf("   versao=%d porcao=%d g limite_diario=%d g\n", c.versao, c.porcao_g, c.limite_diario_g);
  Serial.print("   horarios:");
  for (int i = 0; i < c.n_horarios; i++) Serial.printf(" %s", c.horarios[i]);
  Serial.printf("\n   agua: minimo=%d%% alvo=%d%%\n", c.agua_min, c.agua_alvo);
}

void salvarConfig() {
  String lista = "";
  for (int i = 0; i < cfg.n_horarios; i++) {
    if (i) lista += ",";
    lista += cfg.horarios[i];
  }
  prefs.begin("petsync", false);
  prefs.putInt("porcao", cfg.porcao_g);
  prefs.putInt("limite", cfg.limite_diario_g);
  prefs.putInt("agua_min", cfg.agua_min);
  prefs.putInt("agua_alvo", cfg.agua_alvo);
  prefs.putString("horarios", lista);
  prefs.putInt("versao", cfg.versao);  // por ultimo, de proposito
  prefs.end();
}

void carregarConfig() {
  prefs.begin("petsync", false);
  if (LIMPAR_CONFIG_NA_PARTIDA) {
    prefs.clear();
    Serial.println("Flash apagada (LIMPAR_CONFIG_NA_PARTIDA).");
  }
  Config c;
  c.versao = prefs.getInt("versao", 0);
  c.porcao_g = prefs.getInt("porcao", 0);
  c.limite_diario_g = prefs.getInt("limite", 0);
  c.agua_min = prefs.getInt("agua_min", 0);
  c.agua_alvo = prefs.getInt("agua_alvo", 0);
  String lista = prefs.getString("horarios", "");
  prefs.end();

  int ini = 0;
  while (ini < (int)lista.length() && c.n_horarios < 6) {
    int fim = lista.indexOf(',', ini);
    if (fim < 0) fim = lista.length();
    String h = lista.substring(ini, fim);
    if (!horarioOk(h.c_str())) { c.n_horarios = 0; break; }
    strcpy(c.horarios[c.n_horarios++], h.c_str());
    ini = fim + 1;
  }

  if (configValida(c)) {
    cfg = c;
    Serial.println("Config carregada da flash:");
    imprimirConfig(cfg);
  } else {
    Serial.println("Nenhuma config valida na flash (aguardando o Node).");
  }
}

void tratarConfig(JsonDocument &doc) {
  Config c;
  c.versao = doc["versao"] | 0;
  c.porcao_g = doc["porcao_g"] | 0;
  c.limite_diario_g = doc["limite_diario_g"] | 0;
  c.agua_min = doc["agua"]["nivel_minimo_pct"] | -1;
  c.agua_alvo = doc["agua"]["nivel_alvo_pct"] | -1;
  for (JsonVariant h : doc["horarios"].as<JsonArray>()) {
    const char *s = h.as<const char *>();
    if (c.n_horarios >= 6 || !horarioOk(s)) { c.n_horarios = 0; break; }
    strcpy(c.horarios[c.n_horarios++], s);
  }

  if (!configValida(c)) {
    Serial.println("   config INVALIDA: ignorada");
    return;
  }
  if (c.versao <= cfg.versao) {
    Serial.printf("   versao %d nao e mais nova que a atual (%d): ignorada\n", c.versao, cfg.versao);
    return;
  }
  cfg = c;
  salvarConfig();
  Serial.println("   config nova aplicada e salva na flash:");
  imprimirConfig(cfg);
}

// ---------- historico de alimentacoes (flash) ----------
char feitos[8][ID_MAX];
int idxFeito = 0;
int diaSalvo = 0;
int gramasDia = 0;

void carregarFeitos() {
  prefs.begin("petsync", false);
  if (LIMPAR_FEITOS_NA_PARTIDA) {
    for (int i = 0; i < 8; i++) {
      char k[6];
      snprintf(k, sizeof(k), "id%d", i);
      prefs.remove(k);
          prefs.remove("adia");
    prefs.remove("apul");
    }
    prefs.remove("idx");
    prefs.remove("dia");
    prefs.remove("gdia");
    Serial.println("IDs e gramas do dia apagados (LIMPAR_FEITOS_NA_PARTIDA).");
  }
  for (int i = 0; i < 8; i++) {
    char k[6];
    snprintf(k, sizeof(k), "id%d", i);
    String s = prefs.getString(k, "");
    strncpy(feitos[i], s.c_str(), ID_MAX - 1);
    feitos[i][ID_MAX - 1] = 0;
  }
  idxFeito = prefs.getInt("idx", 0) % 8;
  diaSalvo = prefs.getInt("dia", 0);
  gramasDia = prefs.getInt("gdia", 0);
  prefs.end();
  Serial.printf("Historico: %d g liberados no dia %d\n", gramasDia, diaSalvo);
}

bool jaFeito(const char *id) {
  for (int i = 0; i < 8; i++)
    if (strcmp(feitos[i], id) == 0) return true;
  return false;
}

void marcarFeito(const char *id) {
  strncpy(feitos[idxFeito], id, ID_MAX - 1);
  feitos[idxFeito][ID_MAX - 1] = 0;
  prefs.begin("petsync", false);
  char k[6];
  snprintf(k, sizeof(k), "id%d", idxFeito);
  prefs.putString(k, id);
  idxFeito = (idxFeito + 1) % 8;
  prefs.putInt("idx", idxFeito);
  prefs.end();
}

int gramasHoje(int hoje) {
  if (diaSalvo != hoje) {
    diaSalvo = hoje;
    gramasDia = 0;
    prefs.begin("petsync", false);
    prefs.putInt("dia", hoje);
    prefs.putInt("gdia", 0);
    prefs.end();
  }
  return gramasDia;
}

void somarGramas(int hoje, int g) {
  gramasHoje(hoje);
  gramasDia += g;
  prefs.begin("petsync", false);
  prefs.putInt("gdia", gramasDia);
  prefs.end();
}

// ---------- confirmacoes (fila na RAM) ----------
const int FILA_MAX = 4;
const int FILA_TAM = 400;
char fila[FILA_MAX][FILA_TAM];
int nFila = 0;

void enfileirar(const char *msg) {
  if (nFila == FILA_MAX) {
    for (int i = 1; i < FILA_MAX; i++) strcpy(fila[i - 1], fila[i]);
    nFila--;
  }
  strncpy(fila[nFila], msg, FILA_TAM - 1);
  fila[nFila][FILA_TAM - 1] = 0;
  nFila++;
}

void descarregarFila() {
  while (nFila > 0 && mqtt.connected()) {
    if (!mqtt.publish("petsync/racao/confirmacao", fila[0])) break;
    Serial.println("   confirmacao enviada ao Node.");
    for (int i = 1; i < nFila; i++) strcpy(fila[i - 1], fila[i]);
    nFila--;
  }
}

void confirmar(const char *id, const char *origem, int meta, const char *status,
               float antes, float depois, const char *motivo) {
  JsonDocument d;
  d["cmd_id"] = id;
  d["origem"] = origem;
  d["meta_g"] = meta;
  d["status"] = status;
  if (antes >= 0) d["peso_antes_g"] = antes; else d["peso_antes_g"] = nullptr;
  if (depois >= 0) d["peso_depois_g"] = depois; else d["peso_depois_g"] = nullptr;
  if (motivo) d["motivo"] = motivo; else d["motivo"] = nullptr;
  d["ts"] = (long)time(nullptr);

  char buf[FILA_TAM];
  serializeJson(d, buf, sizeof(buf));
  Serial.printf("   confirmacao: %s\n", buf);
  enfileirar(buf);
  if (!mqtt.connected()) Serial.println("   sem conexao com o broker: confirmacao guardada na fila");
  descarregarFila();
}

// ---------- balanca ----------
void carregarBalanca() {
  if (USAR_BALANCA_SIMULADA) {
    Serial.println("Balanca SIMULADA (peso inventado).");
    return;
  }
  balanca.begin(HX_DT_PIN, HX_SCK_PIN);
  prefs.begin("balanca", true);
  long off = prefs.getLong("offset", 0);
  float esc = prefs.getFloat("escala", 0);
  prefs.end();
  if (esc != 0) {
    balanca.set_offset(off);
    balanca.set_scale(esc);
    balancaPronta = true;
    Serial.printf("Balanca REAL: calibracao carregada (offset=%ld, escala=%.3f)\n", off, esc);
  } else {
    Serial.println("Balanca REAL sem calibracao salva: rode o f3b_calibracao.");
  }
}

// Espera ms sem travar o MQTT (o keepalive precisa de mqtt.loop())
void esperar(unsigned long ms) {
  unsigned long ini = millis();
  while (millis() - ini < ms) {
    mqtt.loop();
    delay(20);
  }
}

bool lerPeso(float &g, int amostras = 8) {
  if (USAR_BALANCA_SIMULADA) {
    g = pesoSim;
    return true;
  }
  if (!balancaPronta) return false;
  if (!balanca.wait_ready_timeout(1000)) return false;
  float v = balanca.get_units(amostras);
  if (!isfinite(v) || v < -50.0 || v > 2000.0) return false;
  g = v;
  return true;
}


Leitura lerPesoConfirmado(float &g) {
  const int N = 7;
  const float TOL_G = 1.5;  // faixa aceita entre a menor e a maior leitura
  float v[N];
  for (int i = 0; i < N; i++) {
    if (!lerPeso(v[i], 2)) return LEITURA_FALHOU;
    esperar(150);
  }
  ordenar(v, N);
  g = v[N / 2];
  return (v[N - 1] - v[0] <= TOL_G) ? LEITURA_OK : LEITURA_INSTAVEL;
}

// Duas leituras seguidas a menos de 1 g uma da outra
Leitura lerPesoEstavel(float &g) {
  unsigned long ini = millis();
  while (true) {
    Leitura r = lerPesoConfirmado(g);
    if (r != LEITURA_INSTAVEL) return r;
    if (millis() - ini > 10000) return LEITURA_INSTAVEL;
  }
}


void tara() {
  if (USAR_BALANCA_SIMULADA) {
    Serial.println("Tara ignorada: balanca simulada.");
    return;
  }
  if (!balancaPronta) {
    Serial.println("Tara impossivel: balanca sem calibracao.");
    return;
  }
  Serial.println("TARA: nao encoste na balanca...");
  esperar(1500);
  balanca.tare(15);
  prefs.begin("balanca", false);
  prefs.putLong("offset", balanca.get_offset());
  prefs.end();
  Serial.println("   tara feita e salva.");
}

void tratarSerial() {
  if (!Serial.available()) return;
  String s = Serial.readStringUntil('\n');
  s.trim();
  if (s == "t") tara();
}

// ---------- dispensador ----------
void liberarPulso() {
  if (DISPENSADOR_SIMULADO) {
    if (USAR_BALANCA_SIMULADA) {
      pesoSim += PULSO_SIM_G;
      Serial.printf("   [DISPENSADOR] pulso simulado: +%.0f g\n", PULSO_SIM_G);
      esperar(500);
    } else {
      Serial.println("   [DISPENSADOR] DESPEJE RACAO A MAO agora (um pouco)...");
      esperar(PAUSA_MAO_MS);
    }
  } else {
    Serial.printf("   [DISPENSADOR] abrindo %d graus por %lu ms\n", ANGULO_ABERTO, TEMPO_ABERTO_MS);
    servoRacao.write(ANGULO_ABERTO);
    esperar(TEMPO_ABERTO_MS);
    servoRacao.write(ANGULO_FECHADO);
    Serial.println("   [DISPENSADOR] fechado");
  }
}

// ---------- alimentacao (agendada ou manual) ----------
int hojeNumero(const struct tm &t) {
  return (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
}

void cicloAlimentacao(const char *id, const char *origem, int meta, int hoje) {
  Serial.printf("\n>> ALIMENTACAO %s (%s, meta %d g)\n", id, origem, meta);
  marcarFeito(id);  // antes de agir: se faltar luz no meio, prefere pular a repetir

  if (meta > CAPACIDADE_MAX_G) {
    Serial.println("   REJEITADO: meta acima da capacidade do pote");
    confirmar(id, origem, meta, "rejeitado", -1, -1, "Meta acima da capacidade do pote");
    return;
  }

  if (USAR_BALANCA_SIMULADA) pesoSim = PESO_ANTES_SIMULADO;

  float antes = 0;
  Leitura r = lerPesoEstavel(antes);
  if (r == LEITURA_FALHOU) {
    Serial.println("   FALHOU: balanca sem leitura");
    confirmar(id, origem, meta, "falhou", -1, -1, "Balanca sem leitura");
    return;
  }
  if (r == LEITURA_INSTAVEL) {
    Serial.println("   REJEITADO: peso instavel");
    confirmar(id, origem, meta, "rejeitado", -1, -1, "Peso instavel, tente de novo");
    return;
  }
  if (antes < -10.0 || antes > CAPACIDADE_MAX_G) {
    Serial.printf("   REJEITADO: peso do pote fora do esperado (%.1f g)\n", antes);
    confirmar(id, origem, meta, "rejeitado", -1, -1, "Peso do pote fora do esperado (refaca a tara)");
    return;
  }
  if (antes < 0) antes = 0;

  if (antes >= meta - TOLERANCIA_META_G) {
    Serial.printf("   REJEITADO: pote ja estava cheio (%.1f g)\n", antes);
    confirmar(id, origem, meta, "rejeitado", antes, -1, "Pote ja estava cheio");
    return;
  }

  float necessario = meta - antes;
  if (gramasHoje(hoje) + necessario > cfg.limite_diario_g) {
    Serial.printf("   REJEITADO: limite diario (%d g ja liberados + %.0f g > %d g)\n",
                  gramasDia, necessario, cfg.limite_diario_g);
    confirmar(id, origem, meta, "rejeitado", antes, -1, "Limite diario atingido");
    return;
  }

  float atual = antes;
  int semGanho = 0;
  int pulsos = 0;
  const char *falha = nullptr;

  while (atual < meta - TOLERANCIA_META_G) {
    if (pulsos >= MAX_PULSOS) { falha = "Limite de pulsos atingido"; break; }
    pulsos++;
    liberarPulso();
    esperar(ASSENTAR_MS);

    float novo = atual;
    Leitura rl = lerPesoEstavel(novo);
    if (rl == LEITURA_FALHOU) { falha = "Balanca sem leitura durante a alimentacao"; break; }
    if (novo < 0) novo = 0;
    Serial.printf("   pulso %d: %.1f g\n", pulsos, novo);

    if (novo > CAPACIDADE_MAX_G) {
      atual = novo;
      falha = "Peso acima da capacidade do pote";
      break;
    }
    if (novo - atual < GANHO_MINIMO_G) semGanho++; else semGanho = 0;
    atual = novo;
    if (semGanho >= PULSOS_SEM_GANHO) { falha = "Racao nao esta saindo"; break; }
  }

  float liberado = atual - antes;
  if (liberado < 0) liberado = 0;
  somarGramas(hoje, (int)(liberado + 0.5));
  Serial.printf("   FIM: %.1f -> %.1f g (%.1f g liberados) | %d g hoje\n",
                antes, atual, liberado, gramasDia);

  if (falha) {
    Serial.printf("   FALHOU: %s\n", falha);
    confirmar(id, origem, meta, "falhou", antes, atual, falha);
  } else {
    confirmar(id, origem, meta, "executado", antes, atual, nullptr);
  }
}

void executarAlimentacao(const char *id, const char *origem, int meta, int hoje) {
  ocupado = true;
  cicloAlimentacao(id, origem, meta, hoje);
  ocupado = false;
}

void verificarHorarios() {
  static unsigned long ultimoCheck = 0;
  static unsigned long ultimoAviso = 0;
  static char ultimoIgnorado[ID_MAX] = "";

  if (millis() - ultimoCheck < 1000) return;
  ultimoCheck = millis();

  if (cfg.versao == 0) return;

  if (!horaValida()) {
    if (millis() - ultimoAviso > 30000) {
      ultimoAviso = millis();
      Serial.println("Sem hora valida: horarios suspensos (nao alimenta).");
    }
    return;
  }

  struct tm t;
  if (!getLocalTime(&t, 0)) return;
  int minutosAgora = t.tm_hour * 60 + t.tm_min;
  int hoje = hojeNumero(t);

  for (int i = 0; i < cfg.n_horarios; i++) {
    const char *h = cfg.horarios[i];
    int hh = (h[0] - '0') * 10 + (h[1] - '0');
    int mm = (h[3] - '0') * 10 + (h[4] - '0');
    int atraso = minutosAgora - (hh * 60 + mm);
    if (atraso < 0 || atraso > JANELA_ATRASO_MIN) continue;

    char id[ID_MAX];
    snprintf(id, sizeof(id), "ag-%04d-%02d-%02d-%02d%02d",
             t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, hh, mm);

    if (jaFeito(id)) {
      if (strcmp(ultimoIgnorado, id) != 0) {
        strcpy(ultimoIgnorado, id);
        Serial.printf("Horario %s ja foi tratado hoje: ignorado.\n", id);
      }
      continue;
    }
    executarAlimentacao(id, "agendado", cfg.porcao_g, hoje);
  }
}

// ---------- pedido manual (vem do Node) ----------
bool idValido(const char *id) {
  if (!id) return false;
  size_t n = strlen(id);
  if (n < 1 || n > 64) return false;
  for (size_t i = 0; i < n; i++) {
    char c = id[i];
    if (!(isalnum((unsigned char)c) || c == '_' || c == '-')) return false;
  }
  return true;
}

// Valida e coloca na fila. Quem executa e o loop(), nunca dentro do callback do MQTT.
void tratarPedido(JsonDocument &doc) {
  const char *id = doc["cmd_id"] | "";
  int qtd = doc["quantidade_g"] | 0;
  long ts = doc["ts"] | 0L;

  if (!idValido(id)) {
    Serial.println("   pedido sem cmd_id valido: ignorado (nao ha como responder)");
    return;
  }
  int meta = qtd > 0 ? qtd : (cfg.porcao_g > 0 ? cfg.porcao_g : 1);
  Serial.printf("   PEDIDO cmd_id=%s meta=%d g\n", id, qtd);

  if (strlen(id) > (size_t)(ID_MAX - 1)) {
    confirmar(id, "manual", meta, "rejeitado", -1, -1, "Identificador longo demais");
    return;
  }
  if (jaFeito(id)) {
    Serial.println("   DUPLICADO: ja executei esse pedido, nao alimento de novo");
    confirmar(id, "manual", meta, "duplicado", -1, -1, nullptr);
    return;
  }
  if (!horaValida()) {
    confirmar(id, "manual", meta, "rejeitado", -1, -1, "Dispositivo sem hora valida");
    return;
  }

  long idade = (long)time(nullptr) - ts;
  if (ts <= 0 || idade > IDADE_MAX_S) {
    Serial.printf("   EXPIRADO: pedido com %ld s (maximo %ld)\n", idade, IDADE_MAX_S);
    confirmar(id, "manual", meta, "expirado", -1, -1, "Pedido velho demais");
    return;
  }
  if (idade < -IDADE_MAX_S) {
    confirmar(id, "manual", meta, "rejeitado", -1, -1, "Data do pedido no futuro");
    return;
  }
  if (cfg.versao == 0) {
    confirmar(id, "manual", meta, "rejeitado", -1, -1, "Dispositivo sem configuracao");
    return;
  }
  if (qtd <= 0 || qtd > cfg.limite_diario_g) {
    confirmar(id, "manual", meta, "rejeitado", -1, -1, "Quantidade invalida");
    return;
  }

  if (pendente.ativo && strcmp(pendente.id, id) == 0) {
    Serial.println("   pedido repetido (ja esta na fila): ignorado");
    return;
  }
  if (ocupado || pendente.ativo) {
    Serial.println("   REJEITADO: dispositivo ocupado");
    confirmar(id, "manual", meta, "rejeitado", -1, -1, "Dispositivo ocupado, tente de novo");
    return;
  }

  pendente.ativo = true;
  strncpy(pendente.id, id, ID_MAX - 1);
  pendente.id[ID_MAX - 1] = 0;
  pendente.qtd = qtd;
  Serial.println("   pedido na fila: executo ja ja.");
}

void processarPendente() {
  if (!pendente.ativo || ocupado) return;
  PedidoPendente p = pendente;
  pendente.ativo = false;

  struct tm t;
  if (!getLocalTime(&t, 0)) {
    confirmar(p.id, "manual", p.qtd, "rejeitado", -1, -1, "Dispositivo sem hora valida");
    return;
  }
  executarAlimentacao(p.id, "manual", p.qtd, hojeNumero(t));
}

// ---------- sensor de agua ----------
float lerUmaVez() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);
  unsigned long duracao = pulseIn(ECHO_PIN, HIGH, 30000);
  if (duracao == 0) return -1;
  return duracao * 0.0343 / 2.0;
}

void ordenar(float *v, int k) {
  for (int i = 0; i < k - 1; i++)
    for (int j = i + 1; j < k; j++)
      if (v[j] < v[i]) { float t = v[i]; v[i] = v[j]; v[j] = t; }
}

float lerMediana(int n = 9) {
  float v[15];
  int k = 0;
  for (int i = 0; i < n && i < 15; i++) {
    float d = lerUmaVez();
    if (d >= 2 && d <= 400) v[k++] = d;
    delay(60);
  }
  if (k < n / 2 + 1) return -1;
  ordenar(v, k);
  return v[k / 2];
}

float filtrar(float nova) {
  if (nova > 0) {
    falhasSeguidas = 0;
    historico[proximo] = nova;
    proximo = (proximo + 1) % JANELA;
    if (quantos < JANELA) quantos++;
  } else {
    falhasSeguidas++;
    if (falhasSeguidas >= FALHAS_PARA_INVALIDAR) {
      quantos = 0;
      proximo = 0;
    }
  }
  if (quantos < 3) return -1;
  float copia[JANELA];
  for (int i = 0; i < quantos; i++) copia[i] = historico[i];
  ordenar(copia, quantos);
  return copia[quantos / 2];
}

bool distanciaParaPct(float d, int &pct) {
  if (d < 0) return false;
  if (d < DIST_CHEIO_CM - TOLERANCIA_CM) return false;
  if (d > DIST_VAZIO_CM + TOLERANCIA_CM) return false;
  float p = (DIST_VAZIO_CM - d) / (DIST_VAZIO_CM - DIST_CHEIO_CM) * 100.0;
  if (p < 0) p = 0;
  if (p > 100) p = 100;
  pct = (int)(p + 0.5);
  return true;
}

// ---------- valvula da agua ----------
void carregarAgua() {
  prefs.begin("petsync", false);
  aguaDia = prefs.getInt("adia", 0);
  aguaPulsosHoje = prefs.getInt("apul", 0);
  prefs.end();
}

int aguaPulsosDeHoje(int hoje) {
  if (aguaDia != hoje) {
    aguaDia = hoje;
    aguaPulsosHoje = 0;
    prefs.begin("petsync", false);
    prefs.putInt("adia", hoje);
    prefs.putInt("apul", 0);
    prefs.end();
  }
  return aguaPulsosHoje;
}

void aguaSomarPulso(int hoje) {
  aguaPulsosDeHoje(hoje);
  aguaPulsosHoje++;
  prefs.begin("petsync", false);
  prefs.putInt("apul", aguaPulsosHoje);
  prefs.end();
}

void pulsoAgua() {
  Serial.printf("   [AGUA] abrindo %d graus por %lu ms\n", ANGULO_AGUA_ABERTO, PULSO_AGUA_MS);
  servoAgua.write(ANGULO_AGUA_ABERTO);
  esperar(PULSO_AGUA_MS);
  servoAgua.write(ANGULO_AGUA_FECHADO);
  Serial.println("   [AGUA] fechada");
}

// Leitura nova, sem herdar nada do historico de antes do pulso
bool lerAguaFresca(int &pct) {
  quantos = 0;
  proximo = 0;
  falhasSeguidas = 0;
  float d = -1;
  for (int i = 0; i < 5 && quantos < 3; i++) d = filtrar(lerMediana());
  if (quantos < 3) return false;
  return distanciaParaPct(d, pct);
}

void cicloAgua(int hoje) {
  ocupado = true;
  Serial.printf("\n>> AGUA: %d%% (minimo %d%%). Enchendo ate %d%%.\n",
                aguaUltimoPct, cfg.agua_min, cfg.agua_alvo);

  int atual = aguaUltimoPct;
  int semGanho = 0;
  int pulsos = 0;
  bool falha = false;
  const char *motivo = nullptr;

  while (atual < cfg.agua_alvo) {
    if (pulsos >= MAX_PULSOS_AGUA_CICLO) { motivo = "limite de pulsos do ciclo"; falha = true; break; }
    if (aguaPulsosDeHoje(hoje) >= MAX_PULSOS_AGUA_DIA) { motivo = "limite de pulsos do dia"; falha = true; break; }

    pulsos++;
    aguaSomarPulso(hoje);
    pulsoAgua();
    esperar(ASSENTAR_AGUA_MS);

    int novo;
    if (!lerAguaFresca(novo)) { motivo = "sensor invalido depois do pulso"; falha = true; break; }
    Serial.printf("   pulso %d: %d%%\n", pulsos, novo);

    if (novo >= NIVEL_ABSOLUTO_MAX_PCT) {
      atual = novo;
      Serial.println("   nivel maximo de seguranca atingido");
      break;
    }
    if (novo - atual < GANHO_MINIMO_PCT) semGanho++; else semGanho = 0;
    atual = novo;
    if (semGanho >= PULSOS_AGUA_SEM_GANHO) {
      motivo = "nivel nao sobe (reservatorio vazio ou sensor travado?)";
      falha = true;
      break;
    }
  }

  servoAgua.write(ANGULO_AGUA_FECHADO);  // garantia
  aguaUltimoPct = atual;
  aguaTeveCiclo = true;
  aguaFimCiclo = millis();
  aguaPausaMs = falha ? PAUSA_APOS_FALHA_MS : PAUSA_ENTRE_CICLOS_MS;
  aguaConfirmacoes = 0;

  if (falha) {
    Serial.printf("   AGUA FALHOU: %s. Nova tentativa so em %lu min.\n", motivo, aguaPausaMs / 60000UL);
  } else {
    Serial.printf("   AGUA OK: %d%% com %d pulsos.\n", atual, pulsos);
  }
  ocupado = false;
}

void avaliarAgua(bool valido, int pct) {
  if (!AGUA_AUTOMATICA || cfg.versao == 0) return;

  if (!valido) {  // leitura invalida nunca abre a valvula
    aguaConfirmacoes = 0;
    aguaUltimoPct = -1;
    return;
  }

  bool suspeito = (aguaUltimoPct >= 0 && aguaUltimoPct - pct > SALTO_SUSPEITO_PCT);
  aguaUltimoPct = pct;
  if (suspeito) {
    aguaConfirmacoes = 0;
    Serial.printf("agua: queda suspeita ate %d%%, ignorada\n", pct);
    return;
  }

  if (pct >= cfg.agua_min) {
    aguaConfirmacoes = 0;
    return;
  }

  if (aguaConfirmacoes < CONFIRMACOES_AGUA) {
    aguaConfirmacoes++;
    Serial.printf("agua: %d%% abaixo do minimo (%d%%), confirmacao %d/%d\n",
                  pct, cfg.agua_min, aguaConfirmacoes, CONFIRMACOES_AGUA);
  }
  if (aguaConfirmacoes < CONFIRMACOES_AGUA) return;

  if (ocupado) return;
  if (!horaValida()) return;  // sem hora nao ha como contar os pulsos do dia
  if (aguaTeveCiclo && millis() - aguaFimCiclo < aguaPausaMs) return;

  struct tm t;
  if (!getLocalTime(&t, 0)) return;
  int hoje = hojeNumero(t);
  if (aguaPulsosDeHoje(hoje) >= MAX_PULSOS_AGUA_DIA) return;

  cicloAgua(hoje);
}

void publicarAgua() {
  float bruta = lerMediana();
  float d = filtrar(bruta);

  if (quantos < 3 && falhasSeguidas < FALHAS_PARA_INVALIDAR) {
    Serial.println("aquecendo o filtro da agua...");
    return;
  }

  int pct = 0;
  bool ok = distanciaParaPct(d, pct);
  long ts = (long)time(nullptr);

  char msg[160];
  if (ok) {
    snprintf(msg, sizeof(msg),
             "{\"nivel_pct\":%d,\"distancia_cm\":%.1f,\"valido\":true,\"ts\":%ld}", pct, d, ts);
  } else {
    snprintf(msg, sizeof(msg),
             "{\"nivel_pct\":null,\"distancia_cm\":%.1f,\"valido\":false,\"ts\":%ld}",
             d < 0 ? -1.0 : d, ts);
  }

  if (mqtt.connected()) {
    bool enviado = mqtt.publish("petsync/agua/nivel", msg);
    Serial.printf("agua: %s (%s)\n", msg, enviado ? "ok" : "falhou");
  } else {
    Serial.printf("agua: %s (sem conexao)\n", msg);
  }

  avaliarAgua(ok, pct);
}

void publicarRacao() {
  float g = 0;
  Leitura r = lerPesoConfirmado(g);
  if (r == LEITURA_INSTAVEL) {
    Serial.println("racao: peso instavel (algo mexendo no pote), nao publiquei.");
    return;
  }
  bool ok = (r == LEITURA_OK) && g >= -10.0;
  int porcao = cfg.porcao_g > 0 ? cfg.porcao_g : 50;
  long ts = (long)time(nullptr);

  char msg[170];
  if (ok) {
    if (g < 0) g = 0;
    int pct = (int)(g / porcao * 100.0 + 0.5);
    snprintf(msg, sizeof(msg),
             "{\"peso_g\":%.1f,\"porcao_alvo_g\":%d,\"nivel_pct\":%d,\"valido\":true,\"ts\":%ld}",
             g, porcao, pct, ts);
  } else {
    snprintf(msg, sizeof(msg),
             "{\"peso_g\":null,\"porcao_alvo_g\":%d,\"nivel_pct\":null,\"valido\":false,\"ts\":%ld}",
             porcao, ts);
  }

  if (mqtt.connected()) {
    bool enviado = mqtt.publish("petsync/racao/nivel", msg);
    Serial.printf("racao: %s (%s)\n", msg, enviado ? "ok" : "falhou");
  } else {
    Serial.printf("racao: %s (sem conexao)\n", msg);
  }
}

void publicarSensores() {
  static unsigned long ultimo = 0;
  if (millis() - ultimo < INTERVALO_ENVIO_MS) return;
  ultimo = millis();
  publicarAgua();
  publicarRacao();
}

// ---------- ouvir o Node ----------
void aoReceber(char *topico, byte *payload, unsigned int tam) {
  Serial.printf("\n<< %s (%u bytes)\n", topico, tam);

  JsonDocument doc;
  DeserializationError erro = deserializeJson(doc, payload, tam);
  if (erro) {
    Serial.printf("   JSON invalido: %s\n", erro.c_str());
    return;
  }

  String t = topico;
  if (t == "petsync/config") {
    tratarConfig(doc);
  } else if (t == "petsync/racao/liberar") {
    tratarPedido(doc);
  }
}

// ---------- conexoes (sem travar) ----------
void manterConexoes() {
  static unsigned long tentativaWifi = 0;
  static unsigned long tentativaMqtt = 0;
  static bool eraConectado = false;
  static bool primeiraTentativa = true;

  bool conectado = (WiFi.status() == WL_CONNECTED);
  if (conectado && !eraConectado) {
    Serial.printf("Wi-Fi conectado em \"%s\". IP: %s\n",
                  WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
    configTzTime("<-03>3", "pool.ntp.org", "time.google.com");
  }
  if (!conectado && eraConectado) Serial.println("Wi-Fi caiu.");
  eraConectado = conectado;

  if (!conectado) {
    if (primeiraTentativa || millis() - tentativaWifi > 15000) {
      primeiraTentativa = false;
      tentativaWifi = millis();
      Serial.println("Procurando uma rede conhecida...");
      wifiMulti.run(8000);
    }
    return;
  }

  if (mqtt.connected()) return;
  if (millis() - tentativaMqtt < 5000) return;
  tentativaMqtt = millis();

  if (!horaValida()) {
    Serial.println("Aguardando a hora (o TLS precisa da data certa)...");
    return;
  }

  String id = "petsync-esp32-" + String((uint32_t)ESP.getEfuseMac(), HEX);
  Serial.print("MQTT...");
  if (mqtt.connect(id.c_str(), MQTT_USER, MQTT_SENHA)) {
    Serial.println(" conectado");
    mqtt.subscribe("petsync/config", 1);
    mqtt.subscribe("petsync/racao/liberar", 1);
  } else {
    Serial.printf(" falhou (estado %d)\n", mqtt.state());
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);
    servoRacao.setPeriodHertz(50);
  servoRacao.attach(SERVO_RACAO_PIN, 500, 2400);
  servoRacao.write(ANGULO_FECHADO);
    servoAgua.setPeriodHertz(50);
  servoAgua.attach(SERVO_AGUA_PIN, 500, 2400);
  servoAgua.write(ANGULO_AGUA_FECHADO);
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);

  carregarConfig();   // funciona sem internet
  carregarFeitos();
    carregarAgua();
  carregarBalanca();

  rede.setCACert(EMQX_CA);
  mqtt.setServer(MQTT_HOST, MQTT_PORTA);
  mqtt.setBufferSize(1024);
  mqtt.setKeepAlive(30);
  mqtt.setCallback(aoReceber);

  WiFi.mode(WIFI_STA);
  wifiMulti.addAP(WIFI_SSID_1, WIFI_SENHA_1);
  wifiMulti.addAP(WIFI_SSID_2, WIFI_SENHA_2);
  configTzTime("<-03>3", "pool.ntp.org", "time.google.com");

  Serial.println("Comando pelo Monitor Serial (menu em 'New Line'): t = tara da balanca");
    Serial.println("Filtro de peso: 7 leituras, tolerancia 1.5 g");
}

void loop() {
  manterConexoes();
  mqtt.loop();
  descarregarFila();
  tratarSerial();
  processarPendente();
  verificarHorarios();
  publicarSensores();
}