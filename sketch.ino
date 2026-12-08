
#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <Adafruit_NeoPixel.h>
#include <atomic>
#include <initializer_list>
#include <math.h>
#include <string.h>
#include <esp_timer.h>

// ==========================================
// HARDWARE CONFIGURATION
// ==========================================

constexpr int RODS = 34;
constexpr int COOLING = 35;
constexpr int SCRAM = 21;
constexpr int RESET = 14;
constexpr int PUMP_FAIL = 32;
constexpr int BACKUP = 33;

constexpr int GREEN = 4;
constexpr int YELLOW = 5;
constexpr int RED = 15;
constexpr int BLUE = 13;

constexpr int DATA = 23;
constexpr int CLOCK = 18;
constexpr int LATCH = 19;

constexpr int MATRIX = 27;
constexpr int SDA_PIN = 25;
constexpr int SCL_PIN = 26;

// ==========================================
// SIMULATION PARAMETERS
// Educational model, not actual reactor physics
// ==========================================

constexpr float AMBIENT = 25;
constexpr float WARNING = 330;
constexpr float TRIP = 400;
constexpr float RESET_LIMIT = 150;
constexpr float DT = 0.1f;

constexpr int N = 8;
constexpr uint32_t SCRAM_TARGET_US = 20000;

// ==========================================
// DISPLAY OBJECTS
// ==========================================

LiquidCrystal_I2C lcd(0x27, 20, 4);

Adafruit_NeoPixel pixels(
  64, MATRIX, NEO_GRB + NEO_KHZ800
);

// ==========================================
// DATA STRUCTURES
// ==========================================

struct Input {
  float rods;
  float cooling;
  bool failed;
  bool backup;
  bool reset;
};

struct State {
  float power;
  float flow;
  float avg;
  float peak;
  float residual;
  float rods;
  float demand;

  bool scram;
  bool failed;
  bool backup;

  uint32_t safetyEpoch;

  float cell[N][N];
};

State state{};

// ==========================================
// FREERTOS OBJECTS
// ==========================================

QueueHandle_t inputQueue;
QueueHandle_t eventQueue;

SemaphoreHandle_t stateMutex;
TaskHandle_t safetyHandle = nullptr;

std::atomic<bool> stress{false};

// ==========================================
// TASK PERFORMANCE STATISTICS
// ==========================================

enum TaskId {
  SAFETY_JOB,
  REACTOR_JOB,
  INPUT_JOB,
  DISPLAY_JOB,
  LOGGING_JOB,
  TASK_COUNT
};

const char *taskNames[] = {
  "Safety",
  "Reactor",
  "Input",
  "Display",
  "Logging"
};

struct Stats {
  uint32_t count;
  uint32_t last;
  uint32_t maximum;
  uint32_t misses;
};

Stats stats[TASK_COUNT]{};

portMUX_TYPE statsLock =
  portMUX_INITIALIZER_UNLOCKED;

uint32_t scramCount = 0;
uint32_t scramLast = 0;
uint32_t scramMax = 0;
uint32_t scramMiss = 0;
uint32_t dropped = 0;

// ==========================================
// SYSTEM EVENT DEFINITIONS
// ==========================================

enum EventType {
  START,
  MANUAL_TRIP,
  AUTO_TRIP,
  RESET_OK,
  RESET_DENIED,
  PUMP_LOST,
  PUMP_RESTORED,
  BACKUP_ON,
  BACKUP_OFF
};

struct Event {
  uint32_t time;
  EventType type;
  uint32_t value;
};

// ==========================================
// TIMING AND LOGGING UTILITIES
// ==========================================

uint32_t nowUs() {
  return (uint32_t)esp_timer_get_time();
}

void event(EventType type, uint32_t value = 0) {

  Event e{millis(), type, value};

  if (xQueueSend(eventQueue, &e, 0) != pdPASS) {

    portENTER_CRITICAL(&statsLock);
    ++dropped;
    portEXIT_CRITICAL(&statsLock);
  }
}

void record(
  TaskId id,
  uint32_t start,
  uint32_t response,
  uint32_t budget
) {

  uint32_t elapsed = nowUs() - start;

  portENTER_CRITICAL(&statsLock);

  Stats &s = stats[id];

  ++s.count;
  s.last = elapsed;

  if (elapsed > s.maximum) {
    s.maximum = elapsed;
  }

  if (response > budget) {
    ++s.misses;
  }

  portEXIT_CRITICAL(&statsLock);
}

void periodicRecord(
  TaskId id,
  uint32_t start,
  TickType_t release,
  uint32_t periodMs
) {

  uint32_t elapsed = nowUs() - start;

  uint32_t ticks =
    (uint32_t)(xTaskGetTickCount() - release);

  uint32_t response =
    ticks * portTICK_PERIOD_MS * 1000UL;

  if (elapsed > response) {
    response = elapsed;
  }

  record(
    id,
    start,
    response,
    periodMs * 1000UL
  );
}

// ==========================================
// SHARED STATE ACCESS
// ==========================================

State snapshot() {

  xSemaphoreTake(stateMutex, portMAX_DELAY);

  State copy = state;

  xSemaphoreGive(stateMutex);

  return copy;
}

// ==========================================
// HARDWARE INPUTS
// ==========================================

Input readInputs() {

  return {
    analogRead(RODS) * 100.0f / 4095.0f,
    analogRead(COOLING) * 100.0f / 4095.0f,

    digitalRead(PUMP_FAIL) == LOW,
    digitalRead(BACKUP) == LOW,
    digitalRead(RESET) == LOW
  };
}

// ==========================================
// LED BAR GRAPH CONTROL
// ==========================================

void bars(float power, float flow) {

  int p = constrain(
    (int)roundf(power / 10), 0, 10
  );

  int f = constrain(
    (int)roundf(flow / 10), 0, 10
  );

  uint32_t bits =
    ((1UL << p) - 1) |
    (((1UL << f) - 1) << 10);

  digitalWrite(LATCH, LOW);

  shiftOut(
    DATA, CLOCK, MSBFIRST,
    (bits >> 16) & 255
  );

  shiftOut(
    DATA, CLOCK, MSBFIRST,
    (bits >> 8) & 255
  );

  shiftOut(
    DATA, CLOCK, MSBFIRST,
    bits & 255
  );

  digitalWrite(LATCH, HIGH);
}

// ==========================================
// SCRAM INTERRUPT SERVICE ROUTINE
// ==========================================

void IRAM_ATTR scramISR() {

  BaseType_t wake = pdFALSE;

  // Notify SafetyTask and transmit interrupt timestamp.
  xTaskNotifyFromISR(
    safetyHandle,
    (uint32_t)esp_timer_get_time(),
    eSetValueWithoutOverwrite,
    &wake
  );

  if (wake) {
    portYIELD_FROM_ISR();
  }
}

// ==========================================
// INPUT TASK
// Priority: 3
// Period: 20 ms
// ==========================================

void InputTask(void *) {

  TickType_t release = xTaskGetTickCount();

  Input prev = readInputs();

  bool stableReset = prev.reset;
  bool candidate = prev.reset;

  uint32_t changed = millis();

  for (;;) {

    uint32_t start = nowUs();

    Input in = readInputs();

    // Debounce reset button.
    if (in.reset != candidate) {
      candidate = in.reset;
      changed = millis();
    }

    if (millis() - changed >= 20) {
      stableReset = candidate;
    }

    in.reset = stableReset;

    // Store most recent operator inputs.
    xQueueOverwrite(inputQueue, &in);

    if (in.failed != prev.failed) {

      event(
        in.failed ? PUMP_LOST : PUMP_RESTORED
      );
    }

    if (in.backup != prev.backup) {

      event(
        in.backup ? BACKUP_ON : BACKUP_OFF
      );
    }

    prev = in;

    periodicRecord(
      INPUT_JOB, start, release, 20
    );

    vTaskDelayUntil(
      &release, pdMS_TO_TICKS(20)
    );
  }
}

// ==========================================
// REACTOR SIMULATION TASK
// Priority: 4
// Period: 100 ms
// ==========================================

void ReactorTask(void *) {

  TickType_t release = xTaskGetTickCount();

  Input in{};

  for (;;) {

    uint32_t start = nowUs();

    xQueuePeek(inputQueue, &in, 0);

    // Copy state before performing calculations.
    State next = snapshot();

    next.rods = in.rods;
    next.demand = in.cooling;

    next.failed = in.failed;
    next.backup = in.backup;

    // Control rod insertion reduces simulated power.
    next.power =
      next.scram ? 0 : 100 - in.rods;

    // Primary and backup cooling.
    float primaryFlow =
      in.failed ? 0.0f : in.cooling;

    float backupFlow =
      in.backup ? 45.0f : 0.0f;

    next.flow = constrain(
      primaryFlow + backupFlow,
      0.0f,
      100.0f
    );

    // Residual heat remains after shutdown.
    if (next.scram) {

      next.residual *= 0.997f;

    } else {

      next.residual = next.power * 0.07f;
    }

    float sum = 0;
    float peak = AMBIENT;
    int count = 0;

    // Update each simulated core region.
    for (int y = 0; y < N; ++y) {

      for (int x = 0; x < N; ++x) {

        float r = hypotf(
          x - 3.5f,
          y - 3.5f
        );

        // Circular core geometry.
        if (r > 4.2f) {

          next.cell[y][x] = AMBIENT;
          continue;
        }

        // Spatial temperature variation.
        float spatial =
          (1.2f - 0.07f * r) *
          (1 + 0.08f *
          sinf(x * 2.1f + y * 1.7f));

        float t = next.cell[y][x];

        // Simplified heat generation.
        float heat =
          0.35f *
          (next.power + next.residual) *
          spatial;

        // Simplified coolant heat removal.
        float cool =
          (0.015f + 0.0015f * next.flow) *
          (t - AMBIENT);

        // Update simulated temperature.
        t = constrain(
          t + DT * (heat - cool),
          AMBIENT,
          1000.0f
        );

        next.cell[y][x] = t;

        sum += t;
        ++count;

        if (t > peak) {
          peak = t;
        }
      }
    }

    next.avg = sum / count;
    next.peak = peak;

    // Publish updated reactor state.
    xSemaphoreTake(
      stateMutex, portMAX_DELAY
    );

    // Prevent overwriting a concurrent SCRAM or reset.
    if (state.safetyEpoch != next.safetyEpoch) {

      next.safetyEpoch = state.safetyEpoch;
      next.scram = state.scram;
      next.power = 0;
      next.residual = state.residual;
    }

    state = next;

    xSemaphoreGive(stateMutex);

    periodicRecord(
      REACTOR_JOB, start, release, 100
    );

    vTaskDelayUntil(
      &release, pdMS_TO_TICKS(100)
    );
  }
}

// ==========================================
// SAFETY TASK
// Priority: 5 (highest)
// Period: 10 ms timeout or interrupt
// ==========================================

void SafetyTask(void *) {

  Input in{};

  bool prevReset = false;

  for (;;) {

    uint32_t irqTime = 0;

    // Block until an interrupt or periodic timeout.
    bool notified = xTaskNotifyWait(
      0,
      UINT32_MAX,
      &irqTime,
      pdMS_TO_TICKS(10)
    ) == pdTRUE;

    uint32_t start = nowUs();

    xQueuePeek(inputQueue, &in, 0);

    bool manual =
      notified || digitalRead(SCRAM) == LOW;

    bool resetEdge =
      in.reset && !prevReset;

    prevReset = in.reset;

    bool tripped = false;
    bool accepted = false;
    bool denied = false;

    uint32_t reason = 0;
    uint32_t latency = 0;

    xSemaphoreTake(
      stateMutex, portMAX_DELAY
    );

    bool hot = state.peak >= TRIP;

    // Manual or automatic simulated shutdown.
    if ((manual || hot) && !state.scram) {

      state.scram = true;
      state.power = 0;

      ++state.safetyEpoch;

      tripped = true;

      if (notified) {

        latency = nowUs() - irqTime;
      }
    }

    // Validate operator reset request.
    if (resetEdge && state.scram) {

      if (manual || hot) {
        reason |= 1;
      }

      if (state.peak >= RESET_LIMIT) {
        reason |= 2;
      }

      if (in.failed) {
        reason |= 4;
      }

      if (in.rods < 95) {
        reason |= 8;
      }

      if (in.cooling < 50) {
        reason |= 16;
      }

      if (!reason) {

        state.scram = false;

        ++state.safetyEpoch;

        accepted = true;

      } else {

        denied = true;
      }
    }

    xSemaphoreGive(stateMutex);

    // Log events outside the mutex.
    if (tripped) {

      event(
        manual ? MANUAL_TRIP : AUTO_TRIP,
        latency
      );

      if (notified) {

        portENTER_CRITICAL(&statsLock);

        ++scramCount;
        scramLast = latency;

        if (latency > scramMax) {
          scramMax = latency;
        }

        if (latency > SCRAM_TARGET_US) {
          ++scramMiss;
        }

        portEXIT_CRITICAL(&statsLock);
      }
    }

    if (accepted) {
      event(RESET_OK);
    }

    if (denied) {
      event(RESET_DENIED, reason);
    }

    record(
      SAFETY_JOB,
      start,
      nowUs() - start,
      10000
    );
  }
}

// ==========================================
// RGB TEMPERATURE VISUALIZATION
// ==========================================

struct ColorStop {
  float t;
  uint8_t r;
  uint8_t g;
  uint8_t b;
};

const ColorStop colors[] = {

  {25,  0,   30,  255},
  {100, 0,   190, 255},
  {180, 0,   255, 80},
  {260, 190, 255, 0},
  {330, 255, 150, 0},
  {400, 255, 0,   0}
};

uint32_t temperatureColor(float t) {

  // Flash critical regions.
  if (t >= TRIP) {

    return pixels.Color(
      (millis() / 250) % 2 ? 35 : 255,
      0,
      0
    );
  }

  // Interpolate between temperature colors.
  for (
    unsigned i = 1;
    i < sizeof(colors) / sizeof(colors[0]);
    ++i
  ) {

    if (t <= colors[i].t) {

      const auto &a = colors[i - 1];
      const auto &b = colors[i];

      float f = constrain(
        (t - a.t) / (b.t - a.t),
        0.0f,
        1.0f
      );

      return pixels.Color(

        a.r + (b.r - a.r) * f,
        a.g + (b.g - a.g) * f,
        a.b + (b.b - a.b) * f
      );
    }
  }

  return pixels.Color(255, 0, 0);
}

// ==========================================
// OPTIMIZED LCD DISPLAY UTILITIES
// ==========================================

// Cache the desired and actual LCD contents.
char lcdTarget[4][21] = {};
char lcdShown[4][21] = {};

void lcdLine(int row, const char *text) {

  snprintf(
    lcdTarget[row],
    sizeof(lcdTarget[row]),
    "%-20.20s",
    text
  );
}

// Write only changed characters in contiguous runs.
// Limit each display iteration to eight characters.
void flushLCD() {

  uint8_t remaining = 8;

  for (int row = 0; row < 4 && remaining; ++row) {

    int col = 0;

    while (col < 20 && remaining) {

      if (lcdShown[row][col] == lcdTarget[row][col]) {

        ++col;
        continue;
      }

      lcd.setCursor(col, row);

      while (
        col < 20 &&
        remaining &&
        lcdShown[row][col] != lcdTarget[row][col]
      ) {

        lcd.write((uint8_t)lcdTarget[row][col]);

        lcdShown[row][col] = lcdTarget[row][col];

        ++col;
        --remaining;
      }
    }
  }
}

void updateLCD(const State &s) {

  char line[32];

  lcdLine(
    0,
    s.scram ?
    "REACTOR: SCRAM" :
    "REACTOR: ONLINE"
  );

  snprintf(
    line,
    sizeof(line),
    "PWR:%3.0f%% FLOW:%3.0f%%",
    s.power,
    s.flow
  );

  lcdLine(1, line);

  snprintf(
    line,
    sizeof(line),
    "AVG:%3.0fC MAX:%3.0fC",
    s.avg,
    s.peak
  );

  lcdLine(2, line);

  if (s.peak >= TRIP) {

    lcdLine(3, "CRITICAL TEMPERATURE");

  } else if (s.backup && s.failed) {

    lcdLine(3, "FAIL: BACKUP ACTIVE");

  } else if (s.failed) {

    lcdLine(3, "PRIMARY PUMP FAILED");

  } else if (s.peak >= WARNING) {

    lcdLine(3, "WARNING: HIGH TEMP");

  } else if (s.backup) {

    lcdLine(3, "BACKUP COOLING ON");

  } else if (s.scram) {

    lcdLine(3, "AWAITING SAFE RESET");

  } else {

    lcdLine(3, "STATUS: NORMAL");
  }
}

// ==========================================
// DISPLAY TASK
// Priority: 2
// Period: 100 ms
// LCD target refresh: 500 ms
// Incremental LCD writes every 100 ms
// ==========================================

void DisplayTask(void *) {

  TickType_t release = xTaskGetTickCount();

  uint32_t lastLCD = millis() - 500;

  for (;;) {

    uint32_t start = nowUs();

    // Obtain consistent state without holding the
    // mutex during display communication.
    State s = snapshot();

    bool warning =
      s.failed || s.peak >= WARNING;

    // Status indicator LEDs.
    digitalWrite(
      GREEN, !warning && !s.scram
    );

    digitalWrite(
      YELLOW, warning && !s.scram
    );

    digitalWrite(RED, s.scram);
    digitalWrite(BLUE, s.backup);

    // Power and coolant flow bar graphs.
    bars(s.power, s.flow);

    // RGB core temperature map.
    for (int y = 0; y < N; ++y) {

      for (int x = 0; x < N; ++x) {

        int index = y * N + x;

        float radius = hypotf(
          x - 3.5f,
          y - 3.5f
        );

        if (radius > 4.2f) {

          pixels.setPixelColor(index, 0);

        } else {

          pixels.setPixelColor(
            index,
            temperatureColor(s.cell[y][x])
          );
        }
      }
    }

    pixels.show();

    // Update the desired LCD contents.
    if (millis() - lastLCD >= 500) {

      updateLCD(s);

      lastLCD = millis();
    }

    // Send a bounded batch of changed LCD characters.
    flushLCD();

    // Optional artificial workload.
    // Used to demonstrate RTOS preemption.
    if (stress.load()) {

      uint32_t begin = nowUs();

      volatile uint32_t work = 1;

      while (nowUs() - begin < 120000) {

        work =
          work * 1664525UL + 1013904223UL;
      }
    }

    periodicRecord(
      DISPLAY_JOB, start, release, 100
    );

    // Prevent continuous catch-up during stress tests.
    if (
      xTaskGetTickCount() - release >=
      pdMS_TO_TICKS(100)
    ) {

      release = xTaskGetTickCount();
    }

    vTaskDelayUntil(
      &release, pdMS_TO_TICKS(100)
    );
  }
}

// ==========================================
// EVENT LOG FORMATTING
// ==========================================

void printEvent(const Event &e) {

  Serial.printf(
    "[EVENT %lu ms] ",
    (unsigned long)e.time
  );

  switch (e.type) {

    case START:

      Serial.println(
        "Startup: SCRAM latched"
      );

      break;

    case MANUAL_TRIP:

      Serial.printf(
        "Manual SCRAM; IRQ latency "
        "(if measured): %lu us\n",
        (unsigned long)e.value
      );

      break;

    case AUTO_TRIP:

      Serial.println(
        "Automatic temperature SCRAM"
      );

      break;

    case RESET_OK:

      Serial.println("Reset accepted");

      break;

    case RESET_DENIED:

      Serial.print("Reset rejected:");

      if (e.value & 1) {
        Serial.print(" active trip;");
      }

      if (e.value & 2) {
        Serial.print(" core too hot;");
      }

      if (e.value & 4) {
        Serial.print(" primary pump failed;");
      }

      if (e.value & 8) {
        Serial.print(" insert rods >=95%;");
      }

      if (e.value & 16) {
        Serial.print(" coolant demand >=50%;");
      }

      Serial.println();

      break;

    case PUMP_LOST:

      Serial.println("Primary pump failed");

      break;

    case PUMP_RESTORED:

      Serial.println("Primary pump restored");

      break;

    case BACKUP_ON:

      Serial.println("Backup cooling enabled");

      break;

    case BACKUP_OFF:

      Serial.println("Backup cooling disabled");

      break;
  }
}

// ==========================================
// OPTIMIZED LOGGING TASK
// Priority: 1 (lowest)
// Period: 100 ms
// Telemetry report: 5000 ms
// Reports distributed across task iterations
// ==========================================

void LoggingTask(void *) {

  TickType_t release = xTaskGetTickCount();

  uint32_t lastReport = millis() - 5000;

  int reportLine = -1;

  State reportState{};
  Stats copy[TASK_COUNT]{};

  uint32_t n = 0;
  uint32_t last = 0;
  uint32_t maxv = 0;
  uint32_t miss = 0;
  uint32_t lost = 0;

  for (;;) {

    uint32_t start = nowUs();

    // Serial command 's' toggles stress testing.
    for (
      int i = 0;
      i < 8 && Serial.available();
      ++i
    ) {

      char c = Serial.read();

      if (c == 's' || c == 'S') {

        stress.store(!stress.load());

        Serial.printf(
          "Stress: %s\n",
          stress.load() ? "ON" : "OFF"
        );
      }
    }

    // Handle at most one event or report line per job.
    Event e;

    if (xQueueReceive(eventQueue, &e, 0) == pdPASS) {

      printEvent(e);

    } else {

      // Capture a new telemetry report every 5 seconds.
      if (
        reportLine < 0 &&
        millis() - lastReport >= 5000
      ) {

        lastReport = millis();

        reportState = snapshot();

        portENTER_CRITICAL(&statsLock);

        for (int i = 0; i < TASK_COUNT; ++i) {

          copy[i] = stats[i];
        }

        n = scramCount;
        last = scramLast;
        maxv = scramMax;
        miss = scramMiss;
        lost = dropped;

        portEXIT_CRITICAL(&statsLock);

        reportLine = 0;
      }

      // Print telemetry.
      if (reportLine == 0) {

        const State &s = reportState;

        Serial.printf(
          "[STATE] Rods %.0f%% | "
          "Power %.0f%% | "
          "Demand %.0f%% | "
          "Flow %.0f%% | "
          "Avg %.1f | "
          "Peak %.1f | "
          "SCRAM %d\n",

          s.rods,
          s.power,
          s.demand,
          s.flow,
          s.avg,
          s.peak,
          s.scram
        );

        ++reportLine;

      // Print one task statistic per iteration.
      } else if (
        reportLine > 0 &&
        reportLine <= TASK_COUNT
      ) {

        int i = reportLine - 1;

        Serial.printf(
          "[RTOS] %s "
          "jobs=%lu "
          "last=%lu us "
          "max=%lu us "
          "misses=%lu\n",

          taskNames[i],

          (unsigned long)copy[i].count,
          (unsigned long)copy[i].last,
          (unsigned long)copy[i].maximum,
          (unsigned long)copy[i].misses
        );

        ++reportLine;

      // Print SCRAM statistics and finish the report.
      } else if (reportLine == TASK_COUNT + 1) {

        Serial.printf(
          "[SCRAM] samples=%lu "
          "last=%lu us "
          "max=%lu us "
          ">20ms=%lu | "
          "dropped events=%lu\n",

          (unsigned long)n,
          (unsigned long)last,
          (unsigned long)maxv,
          (unsigned long)miss,
          (unsigned long)lost
        );

        reportLine = -1;
      }
    }

    periodicRecord(
      LOGGING_JOB, start, release, 100
    );

    vTaskDelayUntil(
      &release, pdMS_TO_TICKS(100)
    );
  }
}

// ==========================================
// INITIALIZATION FAILURE HANDLER
// ==========================================

void failStartup() {

  digitalWrite(RED, HIGH);

  Serial.println(
    "RTOS initialization failed. "
    "Restart simulation."
  );

  for (;;) {
    delay(1000);
  }
}

// ==========================================
// SYSTEM INITIALIZATION
// ==========================================

void setup() {

  Serial.begin(115200);

  analogReadResolution(12);

  // Digital inputs.
  for (
    int p : {
      SCRAM,
      RESET,
      PUMP_FAIL,
      BACKUP
    }
  ) {

    pinMode(p, INPUT_PULLUP);
  }

  // Digital outputs.
  for (
    int p : {
      GREEN,
      YELLOW,
      RED,
      BLUE,
      DATA,
      CLOCK,
      LATCH
    }
  ) {

    pinMode(p, OUTPUT);
  }

  // Initialize status LEDs and bar graphs.
  digitalWrite(RED, HIGH);
  digitalWrite(CLOCK, LOW);

  bars(0, 0);

  // Initialize RGB matrix.
  pixels.begin();
  pixels.setBrightness(225);
  pixels.clear();
  pixels.show();

  // Initialize I2C LCD.
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(400000);

  lcd.init();

  // Reapply the I2C clock after LCD initialization.
  Wire.setClock(400000);

  lcd.backlight();

  // Initialize LCD before periodic tasks start.
  lcd.clear();

  for (int row = 0; row < 4; ++row) {

    lcdLine(row, "");

    memcpy(
      lcdShown[row],
      lcdTarget[row],
      21
    );
  }

  // Initialize simulated reactor state.
  state.scram = true;

  state.avg = AMBIENT;
  state.peak = AMBIENT;

  for (auto &row : state.cell) {

    for (float &t : row) {

      t = AMBIENT;
    }
  }

  // Create FreeRTOS queues.
  inputQueue = xQueueCreate(
    1, sizeof(Input)
  );

  eventQueue = xQueueCreate(
    32, sizeof(Event)
  );

  // Create shared-state mutex.
  stateMutex = xSemaphoreCreateMutex();

  if (
    !inputQueue ||
    !eventQueue ||
    !stateMutex
  ) {

    failStartup();
  }

  // Populate input queue before tasks start.
  Input initial = readInputs();

  xQueueOverwrite(inputQueue, &initial);

  event(START);

  // ========================================
  // CREATE FREERTOS TASKS
  // All application tasks run on core 1.
  // ========================================

  bool ok = true;

  ok &= xTaskCreatePinnedToCore(
    SafetyTask,
    "Safety",
    4096,
    nullptr,
    5,
    &safetyHandle,
    1
  ) == pdPASS;

  ok &= xTaskCreatePinnedToCore(
    ReactorTask,
    "Reactor",
    4096,
    nullptr,
    4,
    nullptr,
    1
  ) == pdPASS;

  ok &= xTaskCreatePinnedToCore(
    InputTask,
    "Input",
    4096,
    nullptr,
    3,
    nullptr,
    1
  ) == pdPASS;

  ok &= xTaskCreatePinnedToCore(
    DisplayTask,
    "Display",
    4096,
    nullptr,
    2,
    nullptr,
    1
  ) == pdPASS;

  ok &= xTaskCreatePinnedToCore(
    LoggingTask,
    "Logging",
    4096,
    nullptr,
    1,
    nullptr,
    1
  ) == pdPASS;

  if (ok) {

    // Attach SCRAM hardware interrupt.
    attachInterrupt(
      digitalPinToInterrupt(SCRAM),
      scramISR,
      FALLING
    );
  }

  if (!ok) {

    failStartup();
  }

  Serial.println(
    "Reactor control system initialized."
  );

  Serial.println(
    "Insert rods fully, set cooling >=50%, "
    "restore pump, and press RESET."
  );

  Serial.println(
    "Send 's' to toggle stress testing."
  );
}

// ==========================================
// MAIN ARDUINO LOOP
// ==========================================

void loop() {

  // All application logic is handled by
  // the five concurrent FreeRTOS tasks.

  vTaskDelay(pdMS_TO_TICKS(1000));
}
