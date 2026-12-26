/*
  ESP32 LINE MAZE ROBOT - Level 1, 2 and 3 in ONE program
  L298N motors + Erovoutika 16-ch arc IR sensor + MPU6050 + 3S LiPo
  Board: "ESP32 Dev Module"

  Sensor: ch0..ch14 on the arc (ch0 = robot's RIGHT end), ch15 alone at the back.
  POWER: buck converter set to 3.24V -> 3.3V rail -> ESP32 3V3 pin + sensor + MPU.
         Sensor S goes STRAIGHT to GPIO 34 (no divider). Never raise the buck above 3.6V
         without putting the voltage divider back, or GPIO 34 can be damaged.

  ------------------------------------------------------------------
  HOW TO RUN
    1. Switch on (or press EN). The LED blinks fast for 6 s = CALIBRATION.
       The motors stay OFF. Slide the robot slowly left/right across the line
       so every sensor passes over black AND white. Keep it ON the surface.
    2. Choose the level (the LED blinks 1, 2 or 3 times to show it):
         - HOLD the BOOT button about 1 second, then let go -> next level
         - or type 1, 2 or 3 + Enter in the Serial Monitor
         - or change START_LEVEL below
    3. Put the robot at the START and SHORT-press BOOT.
         Level 1   : follows the line to the finish square and stops.
         Level 2/3 : EXPLORES with the left-hand rule, stops at the finish
                     and learns the shortest path (LED blinks fast = learned).
                     Put it back at the START, short-press BOOT -> FAST RUN.
    4. Short-press BOOT while it's moving = STOP.
       Changing the level (or EN) forgets the learned path.

  Serial Monitor (115200), only when USB is plugged in:
    c = calibrate again   s = start/stop (same as BOOT)
    1/2/3 = choose level  p = print path   r = forget path (explore again)

  PHONE (Wi-Fi) - new function:
    Connect your phone to the Wi-Fi "Limenho" (password 12345678)
    and open  http://192.168.4.1
      - ROBOT panel: choose the level, START, STOP, see the learned path
      - MAZE MAPPER: draw walls on the 10x10 grid and find the shortest path

  Path letters: L = left, R = right, S = straight, B = back (U-turn at a dead end)
  ------------------------------------------------------------------
*/

#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>

// ======================= PINS =======================
const int ENA = 25, IN1 = 26, IN2 = 27;     // left motor  (L298N OUT1/OUT2)
const int ENB = 13, IN3 = 32, IN4 = 33;     // right motor (L298N OUT3/OUT4)
const int S0 = 16, S1 = 17, S2 = 18, S3 = 19;
const int SIG = 34;                         // sensor S pin, DIRECT (sensor runs on 3.3V, no divider)
const int SDA_PIN = 21, SCL_PIN = 22;       // MPU6050
const int MPU_ADDR = 0x68;
const int BUTTON = 0;                       // BOOT button
const int LED = 2;                          // on-board LED

// ======================= YOUR ROBOT =======================
const int  START_LEVEL    = 1;       // level used after power-on (1, 2 or 3)
const bool INVERT_LEFT    = false;   // flip if the left wheel spins backward
const bool INVERT_RIGHT   = false;   // flip if the right wheel spins backward
const bool REVERSE_ORDER  = true;    // sensor ch0 is on the robot's RIGHT
const bool LINE_HIGH      = true;    // black reads HIGHER than white (your tests)
const bool GYRO_REVERSED  = false;   // mpu_test: turning LEFT gave "+"
const bool USE_LEFT_HAND  = true;    // false = right-hand rule

// ======================= TUNING =======================
float Kp = 0.03;                 // steering strength
float Kd = 0.25;                 // stops wobbling
int   FOLLOW_SPEED  = 90;        // Level 1 speed (0-255)
int   EXPLORE_SPEED = 80;        // Level 2/3 first run: slow and careful
int   FAST_SPEED    = 120;       // Level 2/3 fast run
int   MAX_SPEED     = 160;       // limit for each motor
int   TURN_SPEED    = 90;        // spin speed for turns
int   CAPTURE_SPEED = 60;        // slower spin while finding the new line
int   SEARCH_SPEED  = 90;        // Level 1: spin speed when the line is lost

// Time (at EXPLORE_SPEED) to drive from "junction seen" until the WHEELS are on it.
// Turns too early -> raise it. Turns too late (overshoots) -> lower it.
unsigned long INCH_MS   = 150;
unsigned long IGNORE_MS = 150;   // after a turn, ignore junctions for this long
const float HEADING_KP     = 3.0;   // gyro keeps it straight while crossing a junction
const int   BRAKE_MS       = 40;
const float TURN_EARLY_DEG = 25;    // gyro stops the fast spin this early, then finds the line
const unsigned long TURN90_MS = 350;   // ONLY used if the MPU is missing: rough time for 90 deg

const int   BLACK_TH     = 500;  // 0..1000: above = black
const int   NOISE_LEVEL  = 150;
const int   FINISH_COUNT = 9;    // this many arc sensors black = finish square
const long  DEADEND_TOL  = 2000; // line lost within ~2 sensors of center = dead end
const unsigned long LOST_TIMEOUT_MS     = 800;   // maze: lost off to one side this long = dead end
const unsigned long FOLLOW_LOST_TIMEOUT = 1500;  // Level 1: stop if lost this long

const unsigned long CAL_TIME = 6000;   // calibration time (ms)
const int MIN_RANGE = 80;              // sensor ignored if black/white difference is smaller
const unsigned long LOOP_US = 5000;    // control loop: every 5 ms

const int PWM_FREQ = 1000;             // L298N likes a low PWM frequency
const int PWM_RES  = 8;
const int CH_A = 0, CH_B = 1;          // only used on ESP32 core 2.x

// ======================= WIFI + MAZE MAPPER =======================
const char* AP_SSID = "Limenho";
const char* AP_PASSWORD = "12345678";

const int ROWS = 10;
const int COLS = 10;
const int TOTAL = ROWS * COLS;
bool walls[TOTAL];
int startCell = 0;
int finishCell = TOTAL - 1;

WebServer server(80);
Preferences preferences;

// robot <-> phone
volatile bool webStart = false;   // START pressed on the phone
volatile bool webStop  = false;   // STOP pressed on the phone
int  pendingLevel = 0;            // level chosen on the phone (0 = none)
bool running = false;
String robotMsg = "Ready";

// ======================= STATE =======================
const int  NUM_CH  = 16;
const int  ARC_N   = 15;
const int  BACK_CH = 15;
const long MAX_POS = (ARC_N - 1) * 1000L;   // 14000
const long CENTER  = MAX_POS / 2;           // 7000

int  raw[NUM_CH], calMin[NUM_CH], calMax[NUM_CH], norm[NUM_CH];
int  arc[ARC_N];          // arc[0] = robot's LEFT end ... arc[14] = RIGHT end (0 white .. 1000 black)
int  back = 0;            // back sensor, same scale
bool onLine = false;
long lastPosition = CENTER;
long lastError = 0;

bool  mpuOK = false;
float gyroBiasZ = 0;
float yaw = 0;            // degrees, + = turned left
unsigned long lastMicros = 0;

const int MAX_PATH = 128;
char path[MAX_PATH];      // shortest path
int  pathLen = 0;
char rawPath[MAX_PATH];   // everything done while exploring
int  rawLen = 0;
bool pathLearned = false;

int level = START_LEVEL;
unsigned long lastPrint = 0;

struct Event {
  bool left, straight, right, finish, deadEnd, stopped;
};

// =====================================================================
//                               PWM / MOTORS
// =====================================================================
void pwmSetup() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(ENA, PWM_FREQ, PWM_RES);
  ledcAttach(ENB, PWM_FREQ, PWM_RES);
#else
  ledcSetup(CH_A, PWM_FREQ, PWM_RES);
  ledcSetup(CH_B, PWM_FREQ, PWM_RES);
  ledcAttachPin(ENA, CH_A);
  ledcAttachPin(ENB, CH_B);
#endif
}

void pwmWrite(int pin, int duty) {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(pin, duty);
#else
  ledcWrite(pin == ENA ? CH_A : CH_B, duty);
#endif
}

void motor(int en, int inA, int inB, bool invert, int speed) {
  speed = constrain(speed, -255, 255);
  if (invert) speed = -speed;
  digitalWrite(inA, speed > 0 ? HIGH : LOW);
  digitalWrite(inB, speed < 0 ? HIGH : LOW);
  pwmWrite(en, abs(speed));
}

// speed: -MAX_SPEED (reverse) ... 0 (stop) ... +MAX_SPEED (forward)
void drive(int left, int right) {
  left  = constrain(left,  -MAX_SPEED, MAX_SPEED);
  right = constrain(right, -MAX_SPEED, MAX_SPEED);
  motor(ENA, IN1, IN2, INVERT_LEFT,  left);
  motor(ENB, IN3, IN4, INVERT_RIGHT, right);
}

// L298N quick stop: both inputs HIGH with the enable on
void brake(int ms) {
  digitalWrite(IN1, HIGH); digitalWrite(IN2, HIGH);
  digitalWrite(IN3, HIGH); digitalWrite(IN4, HIGH);
  pwmWrite(ENA, 255);
  pwmWrite(ENB, 255);
  delay(ms);
  drive(0, 0);
}

// =====================================================================
//                               SENSOR
// =====================================================================
void selectChannel(int ch) {
  digitalWrite(S0, ch & 1);
  digitalWrite(S1, (ch >> 1) & 1);
  digitalWrite(S2, (ch >> 2) & 1);
  digitalWrite(S3, (ch >> 3) & 1);
}

void readRaw() {
  for (int i = 0; i < NUM_CH; i++) {
    selectChannel(i);
    delayMicroseconds(30);           // let the signal settle
    analogRead(SIG);                 // throw-away read
    int a = analogRead(SIG);
    int b = analogRead(SIG);
    raw[i] = (a + b) / 2;            // average of 2 = less noise
  }
}

void readSensors() {
  readRaw();
  for (int i = 0; i < NUM_CH; i++) {
    int range = calMax[i] - calMin[i];
    int v = 0;                                   // not calibrated -> always "white"
    if (range >= MIN_RANGE) {
      v = (long)(raw[i] - calMin[i]) * 1000 / range;
      v = constrain(v, 0, 1000);
      if (!LINE_HIGH) v = 1000 - v;
    }
    norm[i] = v;
  }
  for (int i = 0; i < ARC_N; i++) {
    int ch = REVERSE_ORDER ? (ARC_N - 1 - i) : i;
    arc[i] = norm[ch];
  }
  back = norm[BACK_CH];
}

int countBlack(int from, int to) {
  int c = 0;
  for (int i = from; i <= to; i++) if (arc[i] > BLACK_TH) c++;
  return c;
}

// Reads the sensors. 0 = line far LEFT, 7000 = center, 14000 = far RIGHT.
// If the line is lost, returns the edge it was last seen on (so PID turns that way).
long readPosition() {
  readSensors();
  int best = 0, bestVal = 0;
  for (int i = 0; i < ARC_N; i++) {
    if (arc[i] > bestVal) { bestVal = arc[i]; best = i; }
  }
  onLine = bestVal > BLACK_TH;
  if (!onLine) return (lastPosition < CENTER) ? 0 : MAX_POS;

  int l = best, r = best;
  while (l > 0 && arc[l - 1] > NOISE_LEVEL) l--;
  while (r < ARC_N - 1 && arc[r + 1] > NOISE_LEVEL) r++;
  long w = 0, s = 0;
  for (int i = l; i <= r; i++) {
    w += (long)arc[i] * i * 1000L;
    s += arc[i];
  }
  if (s > 0) lastPosition = w / s;
  return lastPosition;
}

void pidStep(int base, long pos) {
  long error = pos - CENTER;              // - = line on the left, + = line on the right
  long d = error - lastError;
  lastError = error;
  float corr = Kp * error + Kd * d;
  drive(base + (int)corr, base - (int)corr);
}

void printSensorBar() {
  long pos = readPosition();
  for (int i = 0; i < ARC_N; i++) Serial.print(arc[i] > BLACK_TH ? '#' : '.');
  Serial.printf("  back:%c  L%d %s", back > BLACK_TH ? '#' : '.', level,
                pathLearned ? "(path learned)" : "");
  if (!onLine) { Serial.println("  LINE LOST"); return; }
  long err = pos - CENTER;
  if (countBlack(0, ARC_N - 1) >= FINISH_COUNT) Serial.println("  FINISH/ALL BLACK");
  else if (err < -1500) Serial.println("  line on LEFT");
  else if (err >  1500) Serial.println("  line on RIGHT");
  else                  Serial.println("  CENTER");
}

// Hand calibration: motors OFF, slide the robot across the line
void calibrate() {
  drive(0, 0);
  Serial.println();
  Serial.println(">>> CALIBRATION in 2 s - slide the robot left/right across the line");
  Serial.println("    (keep it ON the surface, don't lift it)");
  delay(2000);

  for (int i = 0; i < NUM_CH; i++) { calMin[i] = 4095; calMax[i] = 0; }
  unsigned long t0 = millis();
  while (millis() - t0 < CAL_TIME) {
    readRaw();
    for (int i = 0; i < NUM_CH; i++) {
      if (raw[i] < calMin[i]) calMin[i] = raw[i];
      if (raw[i] > calMax[i]) calMax[i] = raw[i];
    }
    digitalWrite(LED, (millis() / 150) % 2);
  }
  digitalWrite(LED, LOW);

  int weak = 0;
  Serial.println(">>> Calibration done.");
  for (int i = 0; i < NUM_CH; i++) {
    if (calMax[i] - calMin[i] < MIN_RANGE) {
      Serial.printf("    ch %d NOT calibrated (range %d)\n", i, calMax[i] - calMin[i]);
      weak++;
    }
  }
  if (weak > 0) Serial.println(">>> Some sensors didn't see the line. Type c + Enter to try again.");
  lastPosition = CENTER;
}

// =====================================================================
//                         MPU6050 (gyro Z only)
// =====================================================================
void mpuWrite(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(reg);
  Wire.write(value);
  Wire.endTransmission();
}

int16_t readGyroZRaw() {
  Wire.beginTransmission(MPU_ADDR);
  Wire.write(0x47);
  Wire.endTransmission(false);
  Wire.requestFrom(MPU_ADDR, 2);
  uint8_t hi = Wire.read();
  uint8_t lo = Wire.read();
  return (int16_t)((hi << 8) | lo);
}

bool mpuBegin() {
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(400000);
  Wire.beginTransmission(MPU_ADDR);
  if (Wire.endTransmission() != 0) return false;
  mpuWrite(0x6B, 0x00);   // wake up
  delay(100);
  mpuWrite(0x1A, 0x03);   // low-pass filter ~44 Hz
  mpuWrite(0x1B, 0x08);   // +-500 deg/s
  return true;
}

void calibrateGyro() {
  if (!mpuOK) return;
  long sum = 0;
  const int samples = 500;
  for (int i = 0; i < samples; i++) { sum += readGyroZRaw(); delay(1); }
  gyroBiasZ = (float)sum / samples;
}

void resetYaw() {
  yaw = 0;
  lastMicros = micros();
}

void updateYaw() {
  if (!mpuOK) return;
  unsigned long now = micros();
  float dt = (now - lastMicros) / 1000000.0;
  lastMicros = now;
  float rate = (readGyroZRaw() - gyroBiasZ) / 65.5;
  if (GYRO_REVERSED) rate = -rate;
  yaw += rate * dt;
}

// =====================================================================
//                              BUTTON
// =====================================================================
void serviceWeb() {
  server.handleClient();
}

// true if BOOT (or STOP on the phone) was pressed during a run
bool stopPressed() {
  serviceWeb();                       // keep the phone page working while driving
  if (webStop) {
    webStop = false;
    drive(0, 0);
    return true;
  }
  if (digitalRead(BUTTON) == LOW) {
    drive(0, 0);
    while (digitalRead(BUTTON) == LOW) delay(5);
    delay(50);
    return true;
  }
  return false;
}

void showLevel() {
  for (int i = 0; i < level; i++) {
    digitalWrite(LED, HIGH); delay(250);
    digitalWrite(LED, LOW);  delay(250);
  }
}

void setLevel(int l) {
  level = l;
  pathLearned = false;
  pathLen = 0;
  rawLen = 0;
  robotMsg = "Level " + String(level) + " selected";
  Serial.printf(">>> LEVEL %d selected%s\n", level,
                level == 1 ? " (follow the line to the finish)" : " (maze: explore, then fast run)");
  showLevel();
}

// =====================================================================
//                              LEVEL 1
// =====================================================================
// Drives straight a little and checks if it's still mostly black (finish square)
bool confirmFinish(int base) {
  unsigned long t0 = millis();
  unsigned long ms = INCH_MS * EXPLORE_SPEED / base;
  while (millis() - t0 < ms) drive(base, base);
  readSensors();
  return countBlack(0, ARC_N - 1) >= FINISH_COUNT;
}

bool runLevel1() {
  Serial.println(">>> LEVEL 1: following the line");
  lastError = 0;
  lastPosition = CENTER;
  unsigned long lostSince = 0;
  unsigned long lastTick = micros();

  while (true) {
    if (stopPressed()) { Serial.println(">>> STOPPED"); return false; }
    if (micros() - lastTick < LOOP_US) continue;
    lastTick = micros();

    long pos = readPosition();

    if (countBlack(0, ARC_N - 1) >= FINISH_COUNT) {
      if (confirmFinish(FOLLOW_SPEED)) {
        brake(BRAKE_MS);
        Serial.println(">>> FINISH!");
        return true;
      }
      continue;
    }

    if (!onLine) {
      if (lostSince == 0) lostSince = millis();
      if (millis() - lostSince > FOLLOW_LOST_TIMEOUT) {
        brake(BRAKE_MS);
        Serial.println(">>> Line lost too long - stopped.");
        return false;
      }
      if (lastPosition > CENTER) drive(SEARCH_SPEED, -SEARCH_SPEED);   // line was on the right
      else                       drive(-SEARCH_SPEED, SEARCH_SPEED);   // line was on the left
      continue;
    }
    lostSince = 0;
    pidStep(FOLLOW_SPEED, pos);
  }
}

// =====================================================================
//                          LEVEL 2 / 3 (MAZE)
// =====================================================================
// angle > 0 = left, angle < 0 = right
void turnBy(float angle) {
  brake(BRAKE_MS);
  int dir = (angle > 0) ? 1 : -1;
  float a = fabs(angle);
  resetYaw();

  // 1) fast spin most of the way (gyro), or for a rough time if there's no MPU
  drive(-dir * TURN_SPEED, dir * TURN_SPEED);
  unsigned long t0 = millis();
  if (mpuOK) {
    while (fabs(yaw) < a - TURN_EARLY_DEG && millis() - t0 < 2500) updateYaw();
  } else {
    unsigned long need = (unsigned long)(TURN90_MS * a / 90.0);
    while (millis() - t0 < need) delay(1);
  }

  // 2) slow spin until the line is under the middle sensors
  drive(-dir * CAPTURE_SPEED, dir * CAPTURE_SPEED);
  t0 = millis();
  while (millis() - t0 < 1500) {
    updateYaw();
    readSensors();
    if (countBlack(6, 8) > 0) break;
    if (mpuOK && fabs(yaw) > a + 40) break;   // safety: spun way too far
  }
  brake(BRAKE_MS);
  lastError = 0;
  lastPosition = CENTER;
}

void doTurn(char t) {
  switch (t) {
    case 'L': turnBy(90);  break;
    case 'R': turnBy(-90); break;
    case 'B': turnBy(180); break;
    default:  break;       // 'S' = keep going
  }
}

// Drive straight (gyro holds the heading) until the wheels are on the junction,
// still watching both ends of the arc for branches. Then look straight ahead.
Event checkJunction(int base, bool leftSeen, bool rightSeen) {
  Event e = {};
  e.left = leftSeen;
  e.right = rightSeen;

  unsigned long inchMs = INCH_MS * EXPLORE_SPEED / base;
  resetYaw();
  unsigned long t0 = millis();
  while (millis() - t0 < inchMs) {
    int corr = 0;
    if (mpuOK) { updateYaw(); corr = (int)(HEADING_KP * yaw); }   // turned left -> steer right
    drive(base + corr, base - corr);
    readSensors();
    if (countBlack(0, 2) > 0)                 e.left = true;
    if (countBlack(ARC_N - 3, ARC_N - 1) > 0) e.right = true;
  }

  readSensors();
  if (countBlack(0, ARC_N - 1) >= FINISH_COUNT) {   // still all black = finish square
    brake(BRAKE_MS);
    e.finish = true;
    return e;
  }
  e.straight = countBlack(3, ARC_N - 4) > 0;
  return e;
}

// Follow the line (curves and plain corners too) until a junction, dead end or finish
Event followUntilEvent(int base) {
  Event e = {};
  unsigned long segStart = millis();
  unsigned long lastTick = micros();
  unsigned long lostSince = 0;

  while (true) {
    if (stopPressed()) { e.stopped = true; return e; }
    if (micros() - lastTick < LOOP_US) continue;
    lastTick = micros();

    long pos = readPosition();
    bool settled  = (millis() - segStart) > IGNORE_MS;
    int  nBlack   = countBlack(0, ARC_N - 1);
    bool leftEnd  = countBlack(0, 2) > 0;
    bool rightEnd = countBlack(ARC_N - 3, ARC_N - 1) > 0;
    bool center   = countBlack(6, 8) > 0;

    // 1) A real choice (or maybe the finish square): go check it
    bool tOrCross  = leftEnd && rightEnd;              // black at both ends
    bool sideSplit = (leftEnd || rightEnd) && center;  // one end + line still ahead
    if (nBlack >= FINISH_COUNT || (settled && (tOrCross || sideSplit))) {
      return checkJunction(base, leftEnd, rightEnd);
    }

    // 2) Line lost
    if (nBlack == 0) {
      if (lostSince == 0) lostSince = millis();
      bool wasCentered = labs(lastPosition - CENTER) <= DEADEND_TOL;
      if (wasCentered) {
        // line ended straight ahead: creep until the back sensor leaves it too
        if (back <= BLACK_TH) {
          brake(BRAKE_MS);
          e.deadEnd = true;
          return e;
        }
        drive(base / 2, base / 2);
        continue;
      }
      // last seen off to one side = sharp corner: PID keeps turning that way
      if (millis() - lostSince > LOST_TIMEOUT_MS) {
        brake(BRAKE_MS);
        e.deadEnd = true;
        return e;
      }
    } else {
      lostSince = 0;
    }

    pidStep(base, pos);
  }
}

char chooseTurn(const Event &e) {
  if (e.deadEnd) return 'B';
  if (USE_LEFT_HAND) {
    if (e.left)     return 'L';
    if (e.straight) return 'S';
    if (e.right)    return 'R';
  } else {
    if (e.right)    return 'R';
    if (e.straight) return 'S';
    if (e.left)     return 'L';
  }
  return 'B';
}

// Replace "x B y" with the one turn that does the same thing (shortest path)
void simplifyPath() {
  if (pathLen < 3 || path[pathLen - 2] != 'B') return;
  int angle = 0;
  for (int i = 1; i <= 3; i++) {
    switch (path[pathLen - i]) {
      case 'R': angle += 90;  break;
      case 'L': angle += 270; break;
      case 'B': angle += 180; break;
      default:  break;
    }
  }
  angle %= 360;
  char r = 'S';
  if (angle == 90)       r = 'R';
  else if (angle == 180) r = 'B';
  else if (angle == 270) r = 'L';
  path[pathLen - 3] = r;
  pathLen -= 2;
}

void addTurn(char t) {
  if (rawLen < MAX_PATH)  rawPath[rawLen++] = t;
  if (pathLen < MAX_PATH) path[pathLen++] = t;
  simplifyPath();
}

void printPaths() {
  Serial.print("Explored: ");
  for (int i = 0; i < rawLen; i++) Serial.print(rawPath[i]);
  Serial.println();
  Serial.print("Shortest: ");
  for (int i = 0; i < pathLen; i++) Serial.print(path[i]);
  Serial.println();
}

bool runMaze(bool fast) {
  calibrateGyro();                         // robot must be still here (~0.5 s)
  if (!fast) { pathLen = 0; rawLen = 0; }
  int step = 0;
  int base = fast ? FAST_SPEED : EXPLORE_SPEED;
  lastError = 0;
  lastPosition = CENTER;
  Serial.printf(">>> LEVEL %d: %s\n", level, fast ? "FAST RUN" : "EXPLORING");

  while (true) {
    Event e = followUntilEvent(base);

    if (e.stopped) { Serial.println(">>> STOPPED"); return false; }

    if (e.finish) {
      drive(0, 0);
      Serial.println(">>> FINISH!");
      if (!fast) printPaths();
      return true;
    }

    if (!e.left && !e.right && !e.deadEnd) continue;   // false alarm: just a straight line

    char t;
    if (fast) {
      if (e.deadEnd || step >= pathLen) {
        drive(0, 0);
        Serial.println(">>> Lost on the fast run. Type r (or change level) and explore again.");
        return false;
      }
      t = path[step++];
    } else {
      t = chooseTurn(e);
      addTurn(t);
      Serial.printf("Junction L%d S%d R%d dead%d -> %c\n",
                    e.left, e.straight, e.right, e.deadEnd, t);
    }
    doTurn(t);
  }
}

// =====================================================================
//                              START
// =====================================================================
void startRun() {
  Serial.println(">>> START in 1 s - hands off!");
  for (int i = 0; i < 5; i++) {
    digitalWrite(LED, HIGH); delay(100);
    digitalWrite(LED, LOW);  delay(100);
  }
  digitalWrite(LED, HIGH);
  running = true;
  webStop = false;

  if (level == 1) {
    robotMsg = "Following the line...";
    robotMsg = runLevel1() ? "FINISH!" : "Stopped (STOP pressed or line lost)";
  } else if (!pathLearned) {
    robotMsg = "Exploring...";
    if (runMaze(false)) {
      pathLearned = true;
      robotMsg = "FINISH! Path learned. Put me at the START and press START for the fast run.";
      Serial.println(">>> Path learned! Put me back at the START and press BOOT for the FAST RUN.");
    } else {
      robotMsg = "Stopped while exploring";
    }
  } else {
    robotMsg = "Fast run...";
    robotMsg = runMaze(true) ? "FAST RUN FINISHED!" : "Fast run stopped or lost";
    Serial.println(">>> Press BOOT for another fast run, or r to explore again.");
  }
  drive(0, 0);
  running = false;
}

// =====================================================================
//                 WEBSITE (new function): robot panel + maze mapper
// =====================================================================
const char webpage[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Limenho Maze Mapper</title>

<style>
* {
  box-sizing: border-box;
}

body {
  margin: 0;
  padding: 15px;
  background: #101827;
  color: white;
  font-family: Arial, sans-serif;
  text-align: center;
}

h2 {
  margin-bottom: 5px;
}

.subtitle {
  color: #aab6c8;
  font-size: 13px;
}

.panel {
  max-width: 500px;
  margin: 15px auto;
  padding: 15px;
  background: #1d293b;
  border-radius: 14px;
}

.tools {
  display: grid;
  grid-template-columns: repeat(2, 1fr);
  gap: 8px;
  margin-bottom: 12px;
}

button {
  border: 0;
  padding: 12px 8px;
  border-radius: 9px;
  font-size: 14px;
  font-weight: bold;
  background: #33445d;
  color: white;
  cursor: pointer;
}

button.active {
  background: #2563eb;
}

button.action {
  background: #16865b;
}

button.danger {
  background: #a83243;
}

#grid {
  display: grid;
  grid-template-columns: repeat(10, 1fr);
  gap: 3px;
  width: 100%;
  max-width: 440px;
  margin: auto;
}

.cell {
  aspect-ratio: 1 / 1;
  background: #f0f0f0;
  border-radius: 3px;
  color: #111;
  display: flex;
  align-items: center;
  justify-content: center;
  font-size: clamp(10px, 3vw, 17px);
  font-weight: bold;
  cursor: pointer;
  user-select: none;
}

.wall {
  background: #111827;
}

.start {
  background: #16a34a;
  color: white;
}

.finish {
  background: #eab308;
  color: #111;
}

.path {
  background: #38bdf8;
  color: #111;
}

.info {
  color: #b8c6d9;
  font-size: 13px;
  line-height: 1.6;
}

.robotTools {
  display: grid;
  grid-template-columns: repeat(3, 1fr);
  gap: 8px;
  margin-bottom: 8px;
}

.robotRow {
  display: grid;
  grid-template-columns: repeat(2, 1fr);
  gap: 8px;
  margin-bottom: 8px;
}

button.wide {
  width: 100%;
}

#robotStatus {
  margin-top: 12px;
  color: #7dd3fc;
  font-size: 15px;
  font-weight: bold;
}

#status {
  margin-top: 12px;
  min-height: 22px;
  color: #7dd3fc;
  font-size: 14px;
}

</style>
</head>

<body>

<h2> L I M E N H O </h2>
<div class="subtitle">ESP32 Line Maze Robot + Manual Maze Mapping</div>

<div class="panel">
  <div class="robotTools">
    <button id="lv1" onclick="robot('level',1)">LEVEL 1</button>
    <button id="lv2" onclick="robot('level',2)">LEVEL 2</button>
    <button id="lv3" onclick="robot('level',3)">LEVEL 3</button>
  </div>
  <div class="robotRow">
    <button class="action" onclick="robot('start')">START</button>
    <button class="danger" onclick="robot('stop')">STOP</button>
  </div>
  <button class="wide" onclick="robot('forget')">FORGET PATH (EXPLORE AGAIN)</button>
  <div id="robotStatus">Robot: connecting...</div>
  <div id="robotPath" class="info"></div>
</div>

<div class="panel">

  <div class="tools">
    <button id="wallBtn" class="active"
      onclick="setTool('wall')"> WALL </button>

    <button id="eraseBtn"
      onclick="setTool('erase')"> ERASE </button>

    <button id="startBtn"
      onclick="setTool('start')"> SET START </button>

    <button id="finishBtn"
      onclick="setTool('finish')"> SET FINISH </button>
  </div>

  <div id="grid"></div>

  <p class="info">
    Tap a cell to edit it.<br>
    Green = Start | Yellow = Finish<br>
    Black = Wall | Blue = Shortest path
  </p>

  <div class="tools">
    <button class="action" onclick="solveMaze()">
      FIND SHORTEST PATH
    </button>

    <button onclick="clearPath()">
      CLEAR PATH
    </button>

    <button class="danger" onclick="resetMaze()">
      RESET MAZE
    </button>

    <button onclick="loadMap()">
      RELOAD MAP
    </button>
  </div>

  <div id="status">Connecting to ESP32...</div>

</div>

<script>
const TOTAL = 100;

let walls = Array(TOTAL).fill(false);
let startCell = 0;
let finishCell = 99;
let path = [];

let tool = "wall";

function setTool(value) {
  tool = value;

  document.querySelectorAll(".tools button")
    .forEach(b => b.classList.remove("active"));

  const ids = {
    wall: "wallBtn",
    erase: "eraseBtn",
    start: "startBtn",
    finish: "finishBtn"
  };

  document.getElementById(ids[value])
    .classList.add("active");

  showStatus("Selected: " + value.toUpperCase());
}

function showStatus(message) {
  document.getElementById("status").innerText = message;
}

function renderGrid() {
  const grid = document.getElementById("grid");
  grid.innerHTML = "";

  for (let i = 0; i < TOTAL; i++) {
    const cell = document.createElement("div");
    cell.className = "cell";

    if (walls[i]) {
      cell.classList.add("wall");
    }

    if (path.includes(i)) {
      cell.classList.add("path");
    }

    if (i === startCell) {
      cell.className = "cell start";
      cell.innerText = "S";
    } else if (i === finishCell) {
      cell.className = "cell finish";
      cell.innerText = "F";
    }

    cell.onclick = () => editCell(i);
    grid.appendChild(cell);
  }
}

async function editCell(i) {
  path = [];

  if (tool === "wall" || tool === "erase") {
    if (i === startCell || i === finishCell) return;

    const value = tool === "wall";

    try {
      const response = await fetch(
        `/api/cell?i=${i}&wall=${value ? 1 : 0}`
      );

      if (!response.ok) throw new Error();

      walls[i] = value;
      showStatus(value ? "Wall added." : "Cell cleared.");
    } catch {
      showStatus("Could not update cell.");
    }
  }

  if (tool === "start" || tool === "finish") {
    if (walls[i]) {
      showStatus("Choose an empty cell.");
      return;
    }

    try {
      const response = await fetch(
        `/api/marker?type=${tool}&i=${i}`
      );

      if (!response.ok) throw new Error();

      if (tool === "start") startCell = i;
      else finishCell = i;

      showStatus(tool.toUpperCase() + " position updated.");
    } catch {
      showStatus("Could not update marker.");
    }
  }

  renderGrid();
}

async function loadMap() {
  try {
    const response = await fetch("/api/map");
    if (!response.ok) throw new Error();

    const data = await response.json();

    walls = Array(TOTAL).fill(false);

    data.walls.forEach(i => {
      walls[i] = true;
    });

    startCell = data.start;
    finishCell = data.finish;
    path = [];

    renderGrid();
    showStatus("Map loaded from ESP32.");
  } catch {
    showStatus("Connection error. Reload the page.");
  }
}

async function solveMaze() {
  showStatus("Finding shortest path...");

  try {
    const response = await fetch("/api/solve");
    if (!response.ok) throw new Error();

    const data = await response.json();

    path = data.path || [];

    renderGrid();

    if (data.found) {
      showStatus(
        "Path found! " + path.length +
        " cells, including start and finish."
      );
    } else {
      showStatus("No path found. Check your walls.");
    }
  } catch {
    showStatus("Could not solve maze.");
  }
}

async function clearPath() {
  path = [];
  renderGrid();
  showStatus("Path display cleared.");
}

async function resetMaze() {
  if (!confirm("Reset the entire maze?")) return;

  try {
    const response = await fetch("/api/reset");

    if (!response.ok) throw new Error();

    await loadMap();
    showStatus("Maze reset successfully.");
  } catch {
    showStatus("Could not reset maze.");
  }
}

// ----- ROBOT PANEL -----
async function robot(cmd, n) {
  try {
    const response = await fetch(`/api/robot?cmd=${cmd}` + (n ? `&n=${n}` : ""));
    if (!response.ok) throw new Error();
    updateRobot();
  } catch {
    document.getElementById("robotStatus").innerText = "Robot: no connection";
  }
}

async function updateRobot() {
  try {
    const response = await fetch("/api/status");
    const s = await response.json();
    for (let i = 1; i <= 3; i++) {
      document.getElementById("lv" + i).classList.toggle("active", s.level === i);
    }
    document.getElementById("robotStatus").innerText =
      "Level " + s.level + " | " + (s.running ? "RUNNING" : "STOPPED") + " | " + s.msg;
    document.getElementById("robotPath").innerHTML = s.level === 1 ? "" :
      "Explored: " + (s.explored || "-") + "<br>Shortest: " + (s.shortest || "-");
  } catch {}
}

setInterval(updateRobot, 1000);
updateRobot();

loadMap();
</script>

</body>
</html>
)rawliteral";

// ==========================================
// SAVE MAP TO ESP32
// ==========================================
void saveMap() {
  preferences.putBytes("walls", walls, sizeof(walls));
  preferences.putInt("start", startCell);
  preferences.putInt("finish", finishCell);
}

// ==========================================
// LOAD MAP FROM ESP32
// ==========================================
void loadSavedMap() {
  size_t savedSize = preferences.getBytesLength("walls");

  if (savedSize == sizeof(walls)) {
    preferences.getBytes("walls", walls, sizeof(walls));
  } else {
    memset(walls, 0, sizeof(walls));
  }

  startCell = preferences.getInt("start", 0);
  finishCell = preferences.getInt("finish", TOTAL - 1);

  if (startCell < 0 || startCell >= TOTAL) startCell = 0;
  if (finishCell < 0 || finishCell >= TOTAL) finishCell = TOTAL - 1;

  walls[startCell] = false;
  walls[finishCell] = false;
}

// ==========================================
// MAP JSON
// ==========================================
void handleMap() {
  String json = "{\"walls\":[";

  bool first = true;

  for (int i = 0; i < TOTAL; i++) {
    if (walls[i]) {
      if (!first) json += ",";
      json += String(i);
      first = false;
    }
  }

  json += "],\"start\":";
  json += String(startCell);
  json += ",\"finish\":";
  json += String(finishCell);
  json += "}";

  server.send(200, "application/json", json);
}

// ==========================================
// EDIT CELL
// ==========================================
void handleCell() {
  if (!server.hasArg("i") || !server.hasArg("wall")) {
    server.send(400, "text/plain", "Missing parameters");
    return;
  }

  int i = server.arg("i").toInt();
  int value = server.arg("wall").toInt();

  if (i < 0 || i >= TOTAL) {
    server.send(400, "text/plain", "Invalid cell");
    return;
  }

  if (i == startCell || i == finishCell) {
    server.send(400, "text/plain", "Cannot block marker");
    return;
  }

  walls[i] = value == 1;

  saveMap();

  server.send(200, "text/plain", "OK");
}

// ==========================================
// SET START / FINISH
// ==========================================
void handleMarker() {
  if (!server.hasArg("i") || !server.hasArg("type")) {
    server.send(400, "text/plain", "Missing parameters");
    return;
  }

  int i = server.arg("i").toInt();
  String type = server.arg("type");

  if (i < 0 || i >= TOTAL || walls[i]) {
    server.send(400, "text/plain", "Invalid cell");
    return;
  }

  if (type == "start") {
    startCell = i;
  } else if (type == "finish") {
    finishCell = i;
  } else {
    server.send(400, "text/plain", "Invalid marker");
    return;
  }

  saveMap();

  server.send(200, "text/plain", "OK");
}

// ==========================================
// SHORTEST PATH - BFS
// ==========================================
void handleSolve() {
  int queue[TOTAL];
  int previous[TOTAL];

  bool visited[TOTAL] = {false};

  for (int i = 0; i < TOTAL; i++) {
    previous[i] = -1;
  }

  int front = 0;
  int tail = 0;

  queue[tail++] = startCell;
  visited[startCell] = true;

  const int dr[4] = {-1, 1, 0, 0};
  const int dc[4] = {0, 0, -1, 1};

  while (front < tail) {
    int current = queue[front++];

    if (current == finishCell) {
      break;
    }

    int row = current / COLS;
    int col = current % COLS;

    for (int d = 0; d < 4; d++) {
      int nr = row + dr[d];
      int nc = col + dc[d];

      if (
        nr < 0 || nr >= ROWS ||
        nc < 0 || nc >= COLS
      ) {
        continue;
      }

      int next = nr * COLS + nc;

      if (walls[next] || visited[next]) {
        continue;
      }

      visited[next] = true;
      previous[next] = current;
      queue[tail++] = next;
    }
  }

  bool found = visited[finishCell];

  int result[TOTAL];
  int count = 0;

  if (found) {
    int current = finishCell;

    while (current != -1 && count < TOTAL) {
      result[count++] = current;
      current = previous[current];
    }
  }

  String json = "{\"found\":";
  json += found ? "true" : "false";
  json += ",\"path\":[";

  for (int i = count - 1; i >= 0; i--) {
    json += String(result[i]);

    if (i > 0) json += ",";
  }

  json += "]}";

  server.send(200, "application/json", json);
}

// ==========================================
// RESET MAP
// ==========================================
void handleReset() {
  memset(walls, 0, sizeof(walls));

  startCell = 0;
  finishCell = TOTAL - 1;

  saveMap();

  server.send(200, "text/plain", "RESET OK");
}

// ==========================================
// ROBOT CONTROL FROM THE PHONE
// ==========================================
void handleRobot() {
  String cmd = server.arg("cmd");
  if (cmd == "start") {
    if (!running) webStart = true;
  } else if (cmd == "stop") {
    webStop = true;
  } else if (cmd == "level") {
    int n = server.arg("n").toInt();
    if (n >= 1 && n <= 3 && !running) pendingLevel = n;
  } else if (cmd == "forget") {
    if (!running) {
      pathLearned = false;
      pathLen = 0;
      rawLen = 0;
      robotMsg = "Path forgotten - next run explores.";
    }
  } else {
    server.send(400, "text/plain", "Unknown command");
    return;
  }
  server.send(200, "text/plain", "OK");
}

void handleStatus() {
  String json = "{\"level\":" + String(level);
  json += ",\"running\":";
  json += running ? "true" : "false";
  json += ",\"learned\":";
  json += pathLearned ? "true" : "false";
  json += ",\"explored\":\"";
  for (int i = 0; i < rawLen; i++) json += rawPath[i];
  json += "\",\"shortest\":\"";
  for (int i = 0; i < pathLen; i++) json += path[i];
  json += "\",\"msg\":\"" + robotMsg + "\"}";
  server.send(200, "application/json", json);
}

void setupWeb() {
  preferences.begin("maze-map", false);
  loadSavedMap();

  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASSWORD);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);   // lower Wi-Fi power = less current (fine for a few meters)

  Serial.print("WiFi name: ");
  Serial.println(AP_SSID);
  Serial.print("Website: http://");
  Serial.println(WiFi.softAPIP());

  server.on("/", HTTP_GET, []() {
    server.send_P(200, "text/html", webpage);
  });
  server.on("/api/map",    HTTP_GET, handleMap);
  server.on("/api/cell",   HTTP_GET, handleCell);
  server.on("/api/marker", HTTP_GET, handleMarker);
  server.on("/api/solve",  HTTP_GET, handleSolve);
  server.on("/api/reset",  HTTP_GET, handleReset);
  server.on("/api/robot",  HTTP_GET, handleRobot);
  server.on("/api/status", HTTP_GET, handleStatus);
  server.begin();
  Serial.println("Website server started.");
}

// =====================================================================
//                           SETUP / LOOP
// =====================================================================
void setup() {
  Serial.begin(115200);
  pinMode(IN1, OUTPUT); pinMode(IN2, OUTPUT);
  pinMode(IN3, OUTPUT); pinMode(IN4, OUTPUT);
  pinMode(S0, OUTPUT); pinMode(S1, OUTPUT);
  pinMode(S2, OUTPUT); pinMode(S3, OUTPUT);
  pinMode(LED, OUTPUT);
  pinMode(BUTTON, INPUT_PULLUP);
  analogReadResolution(12);

  pwmSetup();
  drive(0, 0);
  delay(500);

  Serial.println();
  Serial.println("=== ESP32 LINE MAZE ROBOT (Level 1-3) ===");
  mpuOK = mpuBegin();
  Serial.println(mpuOK ? "MPU6050 OK" : "MPU6050 NOT FOUND - turns will use timing (less accurate)");

  setupWeb();

  calibrate();
  setLevel(START_LEVEL);
  Serial.println(">>> Put the robot at the START and press BOOT.");
}

void loop() {
  serviceWeb();
  if (pendingLevel != 0) { setLevel(pendingLevel); pendingLevel = 0; }
  if (webStart)          { webStart = false; startRun(); return; }

  // LED: on = ready, fast blink = path learned (ready for the fast run)
  if (pathLearned) digitalWrite(LED, (millis() / 150) % 2);
  else             digitalWrite(LED, HIGH);

  // BOOT button: short press = start, hold ~1 s = next level
  if (digitalRead(BUTTON) == LOW) {
    unsigned long t0 = millis();
    while (digitalRead(BUTTON) == LOW) {
      if (millis() - t0 > 1000) digitalWrite(LED, LOW);   // LED goes off = let go now
      delay(5);
    }
    unsigned long held = millis() - t0;
    delay(50);
    if (held > 1000)    setLevel(level % 3 + 1);
    else if (held > 30) startRun();
    return;
  }

  // Serial commands
  while (Serial.available()) {
    char c = Serial.read();
    if (c == 'c' || c == 'C')      calibrate();
    else if (c == 's' || c == 'S') startRun();
    else if (c >= '1' && c <= '3') setLevel(c - '0');
    else if (c == 'p' || c == 'P') printPaths();
    else if (c == 'r' || c == 'R') { pathLearned = false; pathLen = 0; rawLen = 0;
                                     robotMsg = "Path forgotten - next run explores.";
                                     Serial.println(">>> Path forgotten - next run explores."); }
  }

  // While waiting: show what the sensor sees
  if (millis() - lastPrint > 300) {
    lastPrint = millis();
    printSensorBar();
  }
}
