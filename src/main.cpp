#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>

// ===== 螢幕設定 =====
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);

// ===== 腳位設定（單按鈕極簡版） =====
const int JOY_X_PIN = 34;      // ADC1
const int JOY_Y_PIN = 35;      // ADC1
const int BTN_PIN   = 32;      // 唯一按鈕（接搖桿 SW 或外部按鈕）

// ===== 搖桿校正值 =====
int joyCenterX = 2048;
int joyCenterY = 2048;
const int DEADZONE = 350;

// ===== 技能定義 =====
enum SkillType { SKILL_BLINK = 0, SKILL_CLEAR = 1, SKILL_INVINC = 2 };
SkillType selectedSkill = SKILL_BLINK;
int safe_time_after_blink=700;//單位為毫秒
const char* skillNames[3]    = { "BLINK", "CLEAR", "INVINC" };
String skillDescs[3] = { "Dash + " + String(safe_time_after_blink / 1000.0, 1) + "s Safe", "Wipe All Bullets", "2.5s Invincible" };
const unsigned long skillCDs[3] = { 3000, 6500, 7500 }; // 各技能冷卻時間 (毫秒)

// ===== 子彈結構體 =====
struct Bullet {
  float x, y, vx, vy;
  bool active;
};

const int MAX_P_BULLETS = 15;
const int MAX_E_BULLETS = 45;
Bullet pBullets[MAX_P_BULLETS];
Bullet eBullets[MAX_E_BULLETS];

// ===== 玩家數值 =====
float px = 20, py = 32;
int pHP = 5;
const int P_MAX_HP = 5;
unsigned long lastFireTime = 0;
unsigned long invincUntil = 0;
unsigned long skillReadyTime = 0;  // 單一技能冷卻完成時間
int shockwaveRadius = 0;           // 消彈視覺特效

// ===== Boss 數值（含可破壞部位） =====
struct BossPart {
  int x, y, w, h;
  int hp, maxHp;
  unsigned long lastShot;
};

BossPart bossCore;
BossPart topTurret;
BossPart botTurret;

// ===== 遊戲狀態 =====
enum GameState { SELECT_SKILL, PLAYING, GAME_OVER, VICTORY };
GameState state = SELECT_SKILL;

// 輸入防抖與選單切換冷卻
bool lastBtnState = HIGH;
unsigned long lastMenuMoveTime = 0;
unsigned long lastFrameTime = 0;

// ===== 初始化單局遊戲 =====
void startGame() {
  px = 20; py = 32;
  pHP = P_MAX_HP;
  invincUntil = 0;
  skillReadyTime = 0;
  shockwaveRadius = 0;

  bossCore  = {112, 24, 14, 18, 80, 80, 0}; // 主核心 (80 HP)
  topTurret = {104, 11, 12, 10, 25, 25, 0}; // 上砲台 (25 HP - 散彈)
  botTurret = {104, 45, 12, 10, 25, 25, 0}; // 下砲台 (25 HP - 瞄準彈)

  for (int i = 0; i < MAX_P_BULLETS; i++) pBullets[i].active = false;
  for (int i = 0; i < MAX_E_BULLETS; i++) eBullets[i].active = false;

  state = PLAYING;
}

void spawnPlayerBullet(float x, float y) {
  for (int i = 0; i < MAX_P_BULLETS; i++) {
    if (!pBullets[i].active) {
      pBullets[i] = {x, y, 4.8, 0, true};
      return;
    }
  }
}

void spawnEnemyBullet(float x, float y, float vx, float vy) {
  for (int i = 0; i < MAX_E_BULLETS; i++) {
    if (!eBullets[i].active) {
      eBullets[i] = {x, y, vx, vy, true};
      return;
    }
  }
}

bool hitBox(float bx, float by, int x, int y, int w, int h) {
  return (bx >= x && bx <= x + w && by >= y && by <= y + h);
}

void setup() {
  Serial.begin(115200);
  pinMode(BTN_PIN, INPUT_PULLUP);

  Wire.begin(21, 22);
  Wire.setClock(400000);

  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    for (;;); // 若螢幕沒亮可改試 0x3D
  }

  // 自動校正搖桿中心點（開機瞬間勿碰搖桿）
  long sumX = 0, sumY = 0;
  for (int i = 0; i < 10; i++) {
    sumX += analogRead(JOY_X_PIN);
    sumY += analogRead(JOY_Y_PIN);
    delay(10);
  }
  joyCenterX = sumX / 10;
  joyCenterY = sumY / 10;
}

void loop() {
  unsigned long now = millis();
  if (now - lastFrameTime < 33) return; // 鎖定約 30 FPS
  lastFrameTime = now;

  // ====== 從這裡開始替換 ======
  // 讀取搖桿與單一按鈕
  int valX = analogRead(JOY_X_PIN);
  int valY = analogRead(JOY_Y_PIN);
  int rawX = valX - joyCenterX;
  int rawY = valY - joyCenterY;
  bool curBtn = digitalRead(BTN_PIN);

  // <--- 加上這行來即時監看數值
  Serial.printf("X:%4d (偏移:%5d) | Y:%4d (偏移:%5d) | 按鈕:%d\n", valX, rawX, valY, rawY, curBtn);

  bool btnPressed = (lastBtnState == HIGH && curBtn == LOW);
  lastBtnState = curBtn;
  // ==========================================
  // 狀態 1：開局前選擇技能
  // ==========================================
  if (state == SELECT_SKILL) {
    // 上下推搖桿切換技能（每 400ms 觸發一次避免跳太快）
    if (now - lastMenuMoveTime > 400) {
      if (rawY > 800) {
        selectedSkill = (SkillType)((selectedSkill + 1) % 3);
        lastMenuMoveTime = now;
      } else if (rawY < -800) {
        selectedSkill = (SkillType)((selectedSkill + 2) % 3);
        lastMenuMoveTime = now;
      }
    }

    // 繪製技能選擇畫面
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(16, 2);
    display.println("== SELECT SKILL ==");
    display.drawFastHLine(0, 11, 128, SSD1306_WHITE);

    for (int i = 0; i < 3; i++) {
      int yPos = 15 + i * 11;
      if (i == selectedSkill) {
        display.fillRect(6, yPos - 1, 116, 10, SSD1306_WHITE);
        display.setTextColor(SSD1306_BLACK);
      } else {
        display.setTextColor(SSD1306_WHITE);
      }
      display.setCursor(12, yPos);
      display.print(i == selectedSkill ? "> " : "  ");
      display.print(skillNames[i]);
      display.print(" (");
      display.print(skillCDs[i] / 1000.0, 1);
      display.print("s)");
    }

    // 底部顯示目前選中技能的說明
    display.setTextColor(SSD1306_WHITE);
    display.drawFastHLine(0, 50, 128, SSD1306_WHITE);
    display.setCursor(4, 54);
    display.print(skillDescs[selectedSkill]);
    display.display();

    if (btnPressed) {
      startGame();
    }
    return;
  }

  // ==========================================
  // 狀態 2：結算畫面 (勝利 / 失敗)
  // ==========================================
  if (state == GAME_OVER || state == VICTORY) {
    display.clearDisplay();
    display.setTextSize(2);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(state == VICTORY ? 20 : 10, 16);
    display.println(state == VICTORY ? "VICTORY!" : "GAME OVER");
    display.setTextSize(1);
    display.setCursor(10, 44);
    display.println("Press Btn for Menu");
    display.display();

    if (btnPressed) {
      state = SELECT_SKILL;
    }
    return;
  }

  // ==========================================
  // 狀態 3：遊戲進行中 (PLAYING)
  // ==========================================
  // 若搖桿方向相反，可在下方加上負號修正
  float dx = (abs(rawX) > DEADZONE) ? -(float)rawX / 2048.0 : 0;
  float dy = (abs(rawY) > DEADZONE) ? (float)rawY / 2048.0 : 0;

  float mag = sqrt(dx * dx + dy * dy);
  if (mag > 1.0) { dx /= mag; dy /= mag; }

  float moveSpeed = 2.4;
  px = constrain(px + dx * moveSpeed, 4, 92);
  py = constrain(py + dy * moveSpeed, 11, 53);

  // 單鍵施放開局選擇的技能
  if (btnPressed && now >= skillReadyTime) {
    if (selectedSkill == SKILL_BLINK) {
      float bx = (mag > 0.1) ? dx : 1.0;
      float by = (mag > 0.1) ? dy : 0.0;
      px = constrain(px + bx * 26.0, 4, 92);
      py = constrain(py + by * 26.0, 11, 53);
      invincUntil = max(invincUntil, now + safe_time_after_blink);
    } else if (selectedSkill == SKILL_CLEAR) {
      for (int i = 0; i < MAX_E_BULLETS; i++) eBullets[i].active = false;
      shockwaveRadius = 4;
    } else if (selectedSkill == SKILL_INVINC) {
      invincUntil = now + 2500;
    }
    skillReadyTime = now + skillCDs[selectedSkill];
  }

  // 我方自動連射高速彈
  if (now - lastFireTime > 140) {
    spawnPlayerBullet(px + 4, py);
    lastFireTime = now;
  }

  // Boss 各部位攻擊（血量歸零即癱瘓）
  if (topTurret.hp > 0 && now - topTurret.lastShot > 1500) {
    spawnEnemyBullet(topTurret.x, topTurret.y + 5, -1.1, -0.45);
    spawnEnemyBullet(topTurret.x, topTurret.y + 5, -1.2, 0.0);
    spawnEnemyBullet(topTurret.x, topTurret.y + 5, -1.1, 0.45);
    topTurret.lastShot = now;
  }

  if (botTurret.hp > 0 && now - botTurret.lastShot > 1200) {
    float angle = atan2(py - (botTurret.y + 5), px - botTurret.x);
    spawnEnemyBullet(botTurret.x, botTurret.y + 5, cos(angle) * 1.15, sin(angle) * 1.15);
    botTurret.lastShot = now;
  }

  if (bossCore.hp > 0 && now - bossCore.lastShot > 1000) {
    spawnEnemyBullet(bossCore.x, bossCore.y + 4, -1.3, 0);
    spawnEnemyBullet(bossCore.x, bossCore.y + 14, -1.3, 0);
    bossCore.lastShot = now;
  }

  // 更新我方子彈與部位破壞判定
  for (int i = 0; i < MAX_P_BULLETS; i++) {
    if (!pBullets[i].active) continue;
    pBullets[i].x += pBullets[i].vx;
    if (pBullets[i].x > SCREEN_WIDTH) { pBullets[i].active = false; continue; }

    if (topTurret.hp > 0 && hitBox(pBullets[i].x, pBullets[i].y, topTurret.x, topTurret.y, topTurret.w, topTurret.h)) {
      topTurret.hp--; pBullets[i].active = false;
    } else if (botTurret.hp > 0 && hitBox(pBullets[i].x, pBullets[i].y, botTurret.x, botTurret.y, botTurret.w, botTurret.h)) {
      botTurret.hp--; pBullets[i].active = false;
    } else if (hitBox(pBullets[i].x, pBullets[i].y, bossCore.x, bossCore.y, bossCore.w, bossCore.h)) {
      bossCore.hp--; pBullets[i].active = false;
      if (bossCore.hp <= 0) state = VICTORY;
    }
  }

  // 更新敵方子彈與玩家受擊判定
  bool isInvincible = (now < invincUntil);
  for (int i = 0; i < MAX_E_BULLETS; i++) {
    if (!eBullets[i].active) continue;
    eBullets[i].x += eBullets[i].vx;
    eBullets[i].y += eBullets[i].vy;
    if (eBullets[i].x < 0 || eBullets[i].y < 8 || eBullets[i].y > 55) {
      eBullets[i].active = false; continue;
    }
    if (!isInvincible && abs(eBullets[i].x - px) < 2.5 && abs(eBullets[i].y - py) < 2.5) {
      eBullets[i].active = false;
      pHP--;
      invincUntil = now + 1000;
      if (pHP <= 0) state = GAME_OVER;
    }
  }

  // ===== 繪製遊戲畫面 =====
  display.clearDisplay();

  // [頂部 HUD] 玩家血格 & Boss 核心血條
  for (int i = 0; i < pHP; i++) display.fillRect(2 + i * 6, 1, 4, 4, SSD1306_WHITE);
  display.drawRect(56, 1, 70, 5, SSD1306_WHITE);
  int bossBarW = map(max(0, bossCore.hp), 0, bossCore.maxHp, 0, 68);
  display.fillRect(57, 2, bossBarW, 3, SSD1306_WHITE);
  display.drawFastHLine(0, 7, 128, SSD1306_WHITE);

  // [底部 HUD] 顯示目前攜帶技能名稱 ＋ 視覺化冷卻進度條
  display.drawFastHLine(0, 56, 128, SSD1306_WHITE);
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(2, 57);
  display.print(skillNames[selectedSkill]);

  display.drawRect(44, 58, 50, 5, SSD1306_WHITE);
  if (now >= skillReadyTime) {
    display.fillRect(45, 59, 48, 3, SSD1306_WHITE);
    display.setCursor(98, 57);
    display.print("READY");
  } else {
    unsigned long remain = skillReadyTime - now;
    int barW = map(skillCDs[selectedSkill] - remain, 0, skillCDs[selectedSkill], 0, 48);
    display.fillRect(45, 59, constrain(barW, 0, 48), 3, SSD1306_WHITE);
    display.setCursor(98, 57);
    display.print(remain / 1000.0, 1);
    display.print("s");
  }

  // [繪製玩家]
  if (!isInvincible || (now / 80) % 2 == 0) {
    display.fillTriangle(px + 4, py, px - 3, py - 3, px - 3, py + 3, SSD1306_WHITE);
  }
  if (isInvincible) {
    display.drawCircle(px, py, 6, SSD1306_WHITE);
  }

  // [繪製消彈衝擊波]
  if (shockwaveRadius > 0) {
    display.drawCircle(px, py, shockwaveRadius, SSD1306_WHITE);
    shockwaveRadius += 7;
    if (shockwaveRadius > 140) shockwaveRadius = 0;
  }

  // [繪製 Boss 核心與上下砲台]
  display.fillRect(bossCore.x, bossCore.y, bossCore.w, bossCore.h, SSD1306_WHITE);
  display.fillRect(bossCore.x + 3, bossCore.y + 5, 5, 8, SSD1306_BLACK);

  if (topTurret.hp > 0) {
    display.drawRect(topTurret.x, topTurret.y, topTurret.w, topTurret.h, SSD1306_WHITE);
    display.fillRect(topTurret.x - 2, topTurret.y + 3, 4, 4, SSD1306_WHITE);
  } else {
    display.drawLine(topTurret.x, topTurret.y, topTurret.x + topTurret.w, topTurret.y + topTurret.h, SSD1306_WHITE);
    display.drawLine(topTurret.x + topTurret.w, topTurret.y, topTurret.x, topTurret.y + topTurret.h, SSD1306_WHITE);
  }

  if (botTurret.hp > 0) {
    display.drawRect(botTurret.x, botTurret.y, botTurret.w, botTurret.h, SSD1306_WHITE);
    display.fillRect(botTurret.x - 2, botTurret.y + 3, 4, 4, SSD1306_WHITE);
  } else {
    display.drawLine(botTurret.x, botTurret.y, botTurret.x + botTurret.w, botTurret.y + botTurret.h, SSD1306_WHITE);
    display.drawLine(botTurret.x + botTurret.w, botTurret.y, botTurret.x, botTurret.y + botTurret.h, SSD1306_WHITE);
  }

  // [繪製子彈]
  for (int i = 0; i < MAX_P_BULLETS; i++) {
    if (pBullets[i].active) display.drawFastHLine(pBullets[i].x, pBullets[i].y, 4, SSD1306_WHITE);
  }
  for (int i = 0; i < MAX_E_BULLETS; i++) {
    if (eBullets[i].active) display.fillCircle(eBullets[i].x, eBullets[i].y, 1, SSD1306_WHITE);
  }

  display.display();
}