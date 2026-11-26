#include <HX711.h>
#include <Preferences.h>

const int DT_PIN  = 16;
const int SCK_PIN = 4;

HX711 balanca;
Preferences prefs;

void salvar() {
  prefs.begin("balanca", false);
  prefs.putLong("offset", balanca.get_offset());
  prefs.putFloat("escala", balanca.get_scale());
  prefs.end();
  Serial.println("   (calibracao salva na flash)");
}

void carregar() {
  prefs.begin("balanca", true);
  long off = prefs.getLong("offset", 0);
  float esc = prefs.getFloat("escala", 0);
  prefs.end();
  if (esc != 0) {
    balanca.set_offset(off);
    balanca.set_scale(esc);
    Serial.printf("Calibracao carregada da flash (offset=%ld, escala=%.3f)\n", off, esc);
  } else {
    Serial.println("Sem calibracao salva: mostrando so o valor cru.");
  }
}

void comando(String s) {
  s.trim();
  if (s == "t") {
    Serial.println("TARA: nao encoste na balanca...");
    delay(1500);
    balanca.tare(15);
    salvar();
    Serial.println("   tara feita: agora o zero e o que esta em cima da celula.");
  } else if (s.startsWith("c ")) {
    float peso = s.substring(2).toFloat();
    if (peso <= 0) {
      Serial.println("Uso: c PESO_EM_GRAMAS (ex.: c 1000)");
      return;
    }
    Serial.printf("CALIBRANDO com %.1f g: nao mexa no peso...\n", peso);
    delay(1500);
    long v = balanca.read_average(15) - balanca.get_offset();
    float fator = (float)v / peso;
    if (fator == 0) {
      Serial.println("   fator zero: a leitura nao mudou. O peso esta mesmo em cima da celula?");
      return;
    }
    balanca.set_scale(fator);
    salvar();
    Serial.printf("   fator = %.3f (contagens por grama)\n", fator);
  } else if (s == "z") {
    prefs.begin("balanca", false);
    prefs.clear();
    prefs.end();
    balanca.set_offset(0);
    balanca.set_scale(1.0);
    Serial.println("Calibracao apagada.");
  } else if (s.length() > 0) {
    Serial.println("Comandos: t (tara) | c PESO_G (calibrar) | z (apagar)");
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);
  balanca.begin(DT_PIN, SCK_PIN);
  carregar();
  Serial.println("Comandos: t (tara) | c PESO_G (calibrar) | z (apagar)");
}

void loop() {
  if (Serial.available()) comando(Serial.readStringUntil('\n'));

  static unsigned long ultimo = 0;
  if (millis() - ultimo < 500) return;
  ultimo = millis();

  if (!balanca.wait_ready_timeout(1000)) {
    Serial.println("HX711 nao responde");
    return;
  }
  long cru = balanca.read_average(5);
  float esc = balanca.get_scale();
  float g = (cru - balanca.get_offset()) / esc;
  Serial.printf("cru=%ld  ->  %.1f g\n", cru, g);
}