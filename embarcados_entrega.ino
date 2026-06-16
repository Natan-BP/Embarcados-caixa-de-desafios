#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Keypad.h>
#include "BluetoothSerial.h"
#include <ESP32Servo.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"

// ============================================================================
// 1. CONFIGURAÇÃO DE HARDWARE E PINOS
// ============================================================================

// --- LCD ---
LiquidCrystal_I2C lcd(0x27, 16, 2);

// --- TECLADO DE MEMBRANA ---
const byte ROWS = 4;
const byte COLS = 3;
char keys[ROWS][COLS] = {
  {'1', '2', '3'},
  {'4', '5', '6'},
  {'7', '8', '9'},
  {'*', '0', '#'}
};
byte rowPins[ROWS] = {19, 23, 32, 15};
byte colPins[COLS]  = {26, 25, 33};
Keypad keypad = Keypad(makeKeymap(keys), rowPins, colPins, ROWS, COLS);

// --- JOGO DE MEMÓRIA (GENIUS) ---
const int pinosLEDs[4]    = {2, 4, 5, 18};
const int pinosBotoes[4]  = {12, 13, 14, 27};

// --- SENSOR ULTRASSÔNICO ---
const int TRIG_PIN = 16;
const int ECHO_PIN = 34;

// --- SERVO MOTOR ---
Servo travaServo;
const int PINO_SERVO = 17;

// --- BLUETOOTH ---
BluetoothSerial SerialBT;

// ============================================================================
// 2. ENUMERAÇÕES, ESTRUTURAS E TABELA DA MÁQUINA DE ESTADOS
// ============================================================================

typedef enum {
    AGUARDANDO_CONEXAO,
    DESAFIO_1_SENHA,
    DESAFIO_2_GENIUS,
    DESAFIO_3_ULTRASSOM,
    DESAFIO_4_EQUACAO,
    VITORIA_FINAL,
    NUM_ESTADOS
} EstadoJogo;

typedef enum {
    EV_CONECTADO,
    EV_SUCESSO,
    EV_FALHA,
    NUM_EVENTOS
} Evento;

typedef enum {
    NENHUMA,
    A_CONECTADO,
    A_SUCESSO_D1,
    A_ERRO_D1,
    A_SUCESSO_D2,
    A_ERRO_D2,
    A_SUCESSO_D3,
    A_ERRO_D3,
    A_SUCESSO_D4,
    A_ERRO_D4
} Acao;

typedef struct {
    EstadoJogo proximo;
    Acao       acao;
} Transicao;

// Estado Global e Primitivos de Sincronismo RTOS
EstadoJogo estadoAtual = AGUARDANDO_CONEXAO;
SemaphoreHandle_t xMutexEstado;   // Protege estadoAtual
SemaphoreHandle_t xMutexLCD;      // Protege o LCD (Recurso Compartilhado)

// Filas de Comunicação Inter-Task
QueueHandle_t xFilaTeclado;   // char -> TaskJogo
QueueHandle_t xFilaBT;        // String* -> TaskBluetooth

// Tabela de Transições (Matriz de Decisão)
Transicao tabela[NUM_ESTADOS][NUM_EVENTOS] = {
    /* EV_CONECTADO                      EV_SUCESSO                         EV_FALHA */
    /* AGUARDANDO_CONEXAO */ {{DESAFIO_1_SENHA, A_CONECTADO},     {AGUARDANDO_CONEXAO, NENHUMA},     {AGUARDANDO_CONEXAO, NENHUMA}},
    /* DESAFIO_1_SENHA    */ {{DESAFIO_1_SENHA, NENHUMA},        {DESAFIO_2_GENIUS, A_SUCESSO_D1},  {DESAFIO_1_SENHA, A_ERRO_D1}},
    /* DESAFIO_2_GENIUS   */ {{DESAFIO_2_GENIUS, NENHUMA},       {DESAFIO_3_ULTRASSOM, A_SUCESSO_D2},{DESAFIO_2_GENIUS, A_ERRO_D2}},
    /* DESAFIO_3_ULTRASSOM*/ {{DESAFIO_3_ULTRASSOM, NENHUMA},    {DESAFIO_4_EQUACAO, A_SUCESSO_D3}, {DESAFIO_3_ULTRASSOM, A_ERRO_D3}},
    /* DESAFIO_4_EQUACAO  */ {{DESAFIO_4_EQUACAO, NENHUMA},      {VITORIA_FINAL, A_SUCESSO_D4},     {DESAFIO_4_EQUACAO, A_ERRO_D4}},
    /* VITORIA_FINAL      */ {{VITORIA_FINAL, NENHUMA},          {VITORIA_FINAL, NENHUMA},          {VITORIA_FINAL, NENHUMA}}
};

// ============================================================================
// 3. VARIÁVEIS GLOBAIS DOS DESAFIOS
// ============================================================================

// Desafio 1
const String SENHA_CORRETA   = "1386";
String       entradaD1       = "";

// Desafio 2
const int TAMANHO_SEQUENCIA = 4;
int  sequenciaGerada[TAMANHO_SEQUENCIA];
int  passoAtualJogador  = 0;
bool aguardandoJogador  = false;

// Desafio 3
const float        DISTANCIA_MIN    = 10.0;
const float        DISTANCIA_MAX    = 30.0;
const TickType_t   TICKS_ALVO       = pdMS_TO_TICKS(5000);
TickType_t         tickInicioUltra  = 0;
bool               contandoTempoUltra = false;

// Desafio 4
const String EQUACAO_FIXA      = "DESAFIO: Resolva a integral definida:\n ∫(-4 a 4) (5x³ - 2x) dx";
const String RESPOSTA_CORRETA  = "0";
String       entradaD4         = "";

// Declarar protótipos para evitar erros de compilação cruzada
void mostrarTelaD1();
void mostrarTelaD4();
void iniciarJogoGenius();
void executar_acao(Acao a);
void disparar_evento(Evento ev);

// ============================================================================
// 4. FUNÇÕES AUXILIARES DE LCD (Protegidas por Mutex)
// ============================================================================

void lcdPrint(int col, int row, const char* msg) {
  xSemaphoreTake(xMutexLCD, portMAX_DELAY);
  lcd.setCursor(col, row);
  lcd.print(msg);
  xSemaphoreGive(xMutexLCD);
}

void lcdClearPrint(int col, int row, const char* msg) {
  xSemaphoreTake(xMutexLCD, portMAX_DELAY);
  lcd.clear();
  lcd.setCursor(col, row);
  lcd.print(msg);
  xSemaphoreGive(xMutexLCD);
}

void lcdClearPrint2(const char* linha0, const char* linha1) {
  xSemaphoreTake(xMutexLCD, portMAX_DELAY);
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print(linha0);
  lcd.setCursor(0, 1); lcd.print(linha1);
  xSemaphoreGive(xMutexLCD);
}

// ============================================================================
// 5. MOTOR DE EXECUÇÃO DA MÁQUINA DE ESTADOS (FSM)
// ============================================================================

void executar_acao(Acao a) {
  String* msg = nullptr;

  switch (a) {
    case A_CONECTADO:
      msg = new String(
        "=====================================\n"
        "  CONEXAO ESTABELECIDA COM SUCESSO!  \n"
        "  Acompanhe o visor da caixa...      \n"
        "=====================================\n"
      );
      xQueueSend(xFilaBT, &msg, 0);
      mostrarTelaD1();
      break;

    case A_SUCESSO_D1:
      lcdClearPrint2("  >> CORRETO! <<", " Proximo desafio");
      vTaskDelay(pdMS_TO_TICKS(3000));
      break;

    case A_ERRO_D1:
      lcdClearPrint(0, 0, "  >> ERRADO! << ");
      vTaskDelay(pdMS_TO_TICKS(2000));
      entradaD1 = "";
      mostrarTelaD1();
      break;

    case A_SUCESSO_D2:
      lcdClearPrint(0, 0, "Muito bem!");
      for (int k = 0; k < 10; k++) {
        for (int j = 0; j < 4; j++) digitalWrite(pinosLEDs[j], HIGH);
        vTaskDelay(pdMS_TO_TICKS(250));
        for (int j = 0; j < 4; j++) digitalWrite(pinosLEDs[j], LOW);
        vTaskDelay(pdMS_TO_TICKS(250));
      }
      msg = new String(
        "\n=====================================\n"
        "  Os botões não podem mais te ajudar.\n"
        "  Meus últimos segredos dormem na\n"
        "  escuridão sob meus próprios pés.\n"
        "  Tire-me do chão para acordá-los.\n"
        "=====================================\n"
      );
      xQueueSend(xFilaBT, &msg, 0);
      lcdClearPrint2(" Nao estou onde ", "  eu quero...   ");
      break;

    case A_ERRO_D2:
      lcdClearPrint(0, 0, "Errou a ordem!");
      vTaskDelay(pdMS_TO_TICKS(2000));
      iniciarJogoGenius();
      break;

    case A_SUCESSO_D3:
      lcdClearPrint2("    Desafio     ", "    Concluido!   ");
      vTaskDelay(pdMS_TO_TICKS(3000));
      
      // Envia o desafio matemático de forma estrita na transição
      msg = new String(
        "---------------------------------------\n" +
        EQUACAO_FIXA + "\n" +
        "Digite a resposta no painel da caixa.\n" +
        "---------------------------------------\n"
      );
      xQueueSend(xFilaBT, &msg, 0);
      mostrarTelaD4();
      break;

    case A_ERRO_D3:
      lcdPrint(0, 0, " Nao estou onde ");
      lcdPrint(0, 1, "  eu quero...   ");
      break;

    case A_SUCESSO_D4:
      lcdClearPrint(0, 0, " >> CORRETO! <<");
      travaServo.write(180); // Abrir trinco
      vTaskDelay(pdMS_TO_TICKS(1000));
      travaServo.write(90);

      msg = new String("SUCESSO! CAIXA ABERTA.\nEla se fechará em 10 segundos.");
      xQueueSend(xFilaBT, &msg, 0);
      lcdClearPrint2(" CAIXA ABERTA!", "Fechando em 10s");

      vTaskDelay(pdMS_TO_TICKS(10000)); // Aguarda 10 segundos aberta

      lcdClearPrint(0, 0, " FECHANDO CAIXA!");
      travaServo.write(0); // Fechar trinco
      vTaskDelay(pdMS_TO_TICKS(1000));
      travaServo.write(90);

      lcdClearPrint2(" JOGO FINALIZADO", " Pressione Reset");
      break;

    case A_ERRO_D4:
      lcdClearPrint(0, 0, "  >> ERRADO! << ");
      msg = new String("ERRO: Resposta incorreta. Tente de novo!");
      xQueueSend(xFilaBT, &msg, 0);
      vTaskDelay(pdMS_TO_TICKS(2000));
      entradaD4 = "";
      mostrarTelaD4();
      break;

    default:
      break;
  }
}

void disparar_evento(Evento ev) {
  xSemaphoreTake(xMutexEstado, portMAX_DELAY);
  EstadoJogo atual = estadoAtual;
  Transicao t = tabela[atual][ev];
  estadoAtual = t.proximo;
  xSemaphoreGive(xMutexEstado);
  
  // Execução de efeitos colaterais
  executar_acao(t.acao); 
}

// ============================================================================
// 6. FUNÇÕES DOS DESAFIOS (Gatilhos de Eventos)
// ============================================================================

// ----- Desafio 1: Senha -----
void mostrarTelaD1() {
  lcdClearPrint2("   DIGITE A SENHA", "    [_ _ _ _]   ");
}

void processarTeclaD1(char tecla) {
  if (tecla == '*') {
    entradaD1 = "";
    mostrarTelaD1();
    return;
  }

  if (tecla == '#') {
    if (entradaD1.length() < 4) {
      lcdClearPrint(0, 0, " SENHA INCOMPLETA");
      vTaskDelay(pdMS_TO_TICKS(2000));
      mostrarTelaD1();
    } else if (entradaD1 == SENHA_CORRETA) {
      disparar_evento(EV_SUCESSO);
    } else {
      disparar_evento(EV_FALHA);
    }
    return;
  }

  if (isDigit(tecla) && entradaD1.length() < 4) {
    entradaD1 += tecla;
    xSemaphoreTake(xMutexLCD, portMAX_DELAY);
    lcd.setCursor(4, 1);
    for (int i = 0; i < 4; i++) {
      lcd.print(i < (int)entradaD1.length() ? entradaD1[i] : '_');
      if (i < 3) lcd.print(" ");
    }
    xSemaphoreGive(xMutexLCD);
  }
}

// ----- Desafio 2: Genius -----
void iniciarJogoGenius() {
  aguardandoJogador  = false;
  passoAtualJogador  = 0;
  lcdClearPrint(0, 0, "Siga os LEDs...");
  vTaskDelay(pdMS_TO_TICKS(1500));

  for (int i = 0; i < TAMANHO_SEQUENCIA; i++)
    sequenciaGerada[i] = random(0, 4);

  for (int i = 0; i < TAMANHO_SEQUENCIA; i++) {
    int led = sequenciaGerada[i];
    digitalWrite(pinosLEDs[led], HIGH);
    vTaskDelay(pdMS_TO_TICKS(600));
    digitalWrite(pinosLEDs[led], LOW);
    vTaskDelay(pdMS_TO_TICKS(400));
  }
  aguardandoJogador = true;
}

void verificarBotaoGenius() {
  for (int i = 0; i < 4; i++) {
    if (digitalRead(pinosBotoes[i]) == LOW) {
      digitalWrite(pinosLEDs[i], HIGH);
      while (digitalRead(pinosBotoes[i]) == LOW) vTaskDelay(pdMS_TO_TICKS(10));
      digitalWrite(pinosLEDs[i], LOW);

      if (i == sequenciaGerada[passoAtualJogador]) {
        passoAtualJogador++;
        if (passoAtualJogador >= TAMANHO_SEQUENCIA) {
          disparar_evento(EV_SUCESSO);
        }
      } else {
        disparar_evento(EV_FALHA);
      }
      break;
    }
  }
}

// ----- Desafio 3: Ultrassom -----
void processarUltrassom() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);

  long duracao = pulseIn(ECHO_PIN, HIGH, 30000); 
  float dist   = duracao * 0.034f / 2.0f;

  if (dist >= DISTANCIA_MIN && dist <= DISTANCIA_MAX) {
    if (!contandoTempoUltra) {
      tickInicioUltra    = xTaskGetTickCount();
      contandoTempoUltra = true;
      lcdPrint(0, 0, "   Alvo Visto   ");
      lcdPrint(0, 1, "   segure ai... ");
    } else if ((xTaskGetTickCount() - tickInicioUltra) >= TICKS_ALVO) {
      disparar_evento(EV_SUCESSO);
    }
  } else {
    if (contandoTempoUltra) {
      contandoTempoUltra = false;
      disparar_evento(EV_FALHA); 
    } else {
      lcdPrint(0, 0, " Nao estou onde ");
      lcdPrint(0, 1, "  eu quero...   ");
    }
  }
}

// ----- Desafio 4: Equação -----
void mostrarTelaD4() {
  xSemaphoreTake(xMutexLCD, portMAX_DELAY);
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("Desafio Final!  ");
  lcd.setCursor(0, 1); lcd.print("Resposta: ");
  for (int i = 0; i < (int)RESPOSTA_CORRETA.length(); i++) lcd.print("_");
  xSemaphoreGive(xMutexLCD);
}

void processarTeclaD4(char tecla) {
  if (tecla == '*') {
    entradaD4 = "";
    mostrarTelaD4();
    return;
  }

  if (tecla == '#') {
    if (entradaD4 == RESPOSTA_CORRETA) {
      disparar_evento(EV_SUCESSO);
    } else {
      disparar_evento(EV_FALHA);
    }
    return;
  }

  if (isDigit(tecla) && entradaD4.length() < RESPOSTA_CORRETA.length()) {
    entradaD4 += tecla;
    xSemaphoreTake(xMutexLCD, portMAX_DELAY);
    lcd.setCursor(10, 1);
    for (int i = 0; i < (int)RESPOSTA_CORRETA.length(); i++) {
      lcd.print(i < (int)entradaD4.length() ? entradaD4[i] : '_');
    }
    xSemaphoreGive(xMutexLCD);
  }
}

// ============================================================================
// 7. TASKS FREERTOS
// ============================================================================

void TaskTeclado(void* pvParameters) {
  for (;;) {
    char tecla = keypad.getKey();
    if (tecla != NO_KEY) {
      xQueueSend(xFilaTeclado, &tecla, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(20)); 
  }
}

void TaskJogo(void* pvParameters) {
  while (true) {
    if (SerialBT.connected()) {
      disparar_evento(EV_CONECTADO);
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(500));
  }

  for (;;) {
    EstadoJogo estado;
    xSemaphoreTake(xMutexEstado, portMAX_DELAY);
    estado = estadoAtual;
    xSemaphoreGive(xMutexEstado);

    char tecla = NO_KEY;
    bool temTecla = (xQueueReceive(xFilaTeclado, &tecla, 0) == pdTRUE);

    switch (estado) {
      case DESAFIO_1_SENHA:
        if (temTecla) processarTeclaD1(tecla);
        break;

      case DESAFIO_2_GENIUS:
        if (!aguardandoJogador) {
          iniciarJogoGenius();
        } else {
          verificarBotaoGenius();
        }
        break;

      case DESAFIO_4_EQUACAO:
        if (temTecla) processarTeclaD4(tecla);
        break;

      case VITORIA_FINAL:
        vTaskDelay(pdMS_TO_TICKS(5000));
        break;

      default:
        break;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void TaskSensores(void* pvParameters) {
  for (;;) {
    EstadoJogo estado;
    xSemaphoreTake(xMutexEstado, portMAX_DELAY);
    estado = estadoAtual;
    xSemaphoreGive(xMutexEstado);

    if (estado == DESAFIO_3_ULTRASSOM) {
      processarUltrassom();
      vTaskDelay(pdMS_TO_TICKS(50));
    } else {
      vTaskDelay(pdMS_TO_TICKS(200)); 
    }
  }
}

void TaskBluetooth(void* pvParameters) {
  for (;;) {
    String* msg = nullptr;
    if (xQueueReceive(xFilaBT, &msg, pdMS_TO_TICKS(100)) == pdTRUE) {
      if (msg != nullptr) {
        if (SerialBT.connected()) {
          SerialBT.println(*msg);
        }
        delete msg; 
      }
    }
  }
}

// ============================================================================
// 8. SETUP E LOOP
// ============================================================================

void setup() {
  delay(1000);
  Serial.begin(115200);

  // LCD
  lcd.init();
  lcd.backlight();

  // Genius
  for (int i = 0; i < 4; i++) {
    pinMode(pinosLEDs[i], OUTPUT);
    digitalWrite(pinosLEDs[i], LOW);
    pinMode(pinosBotoes[i], INPUT_PULLUP);
  }

  // Ultrassom
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);

  // Servo
  ESP32PWM::allocateTimer(0);
  travaServo.setPeriodHertz(50);
  travaServo.attach(PINO_SERVO, 500, 2400);
  travaServo.write(90);

  // Bluetooth
  SerialBT.begin("Puzzle_Box_ESP32");

  // Semente aleatória
  randomSeed(analogRead(35));

  // Tela inicial
  lcd.clear();
  lcd.setCursor(0, 0); lcd.print("Aguardando pare-");
  lcd.setCursor(0, 1); lcd.print("amento app/PC...");

  // ---------- Criação dos primitivos RTOS ----------
  xMutexEstado = xSemaphoreCreateMutex();
  xMutexLCD    = xSemaphoreCreateMutex();
  xFilaTeclado = xQueueCreate(10, sizeof(char));
  xFilaBT      = xQueueCreate(10, sizeof(String*));

  // ---------- Criação das tasks ----------
  xTaskCreatePinnedToCore(TaskTeclado,   "TaskTeclado",   2048, NULL, 1, NULL, 1);
  xTaskCreatePinnedToCore(TaskJogo,      "TaskJogo",      8192, NULL, 2, NULL, 1);
  xTaskCreatePinnedToCore(TaskSensores,  "TaskSensores",  4096, NULL, 2, NULL, 0);
  xTaskCreatePinnedToCore(TaskBluetooth, "TaskBluetooth", 4096, NULL, 3, NULL, 0);
}

void loop() {
  // Deleta a task de loop padrão do Arduino para economizar recursos,
  // dado que a arquitetura roda puramente nas Tasks criadas no setup.
  vTaskDelete(NULL); 
}
