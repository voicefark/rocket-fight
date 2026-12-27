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
int safe_time_after_blink = 700; // 單位為毫秒
unsigned long hitInvincTime = 600;
const char* skillNames[3] = { "BLINK", "CLEAR", "INVINC" };
String skillDescs[3] = { "Dash + " + String(safe_time_after_blink / 1000.0, 1) + "s Safe", "Wipe All Bullets", "2.5s Invincible" };
const unsigned long skillCDs[3] = { 3000, 6500, 7500 }; // 各技能冷卻時間 (毫秒)

// ===== Boss 種類定義 =====
enum BossType { BOSS_SNIPER = 0, BOSS_BARRAGE = 1 };
BossType currentBoss = BOSS_SNIPER;
bool phase2Triggered = false;
const char* bannerText = "";
unsigned long bannerUntil = 0;
// ===== Boss 難度 =====
const float SNIPER_HARDNESS=3.0f;
const float BARRAG_HARDNESS=2.0f;
float enemyFireRate = BARRAG_HARDNESS;//攻擊頻率倍率（1.0=原速, 1.5=快1.5倍, 0.8=變慢）

// ===== 子彈結構體（一般彈 / 子母彈 / 長時慢速追蹤彈 / 距離鎖定加速彈） =====
enum BulletKind : uint8_t {
  BULLET_NORMAL = 0,
  BULLET_CLUSTER = 1,
  BULLET_HOMING_SLOW = 2,
  BULLET_HOMING_LOCK = 3
};

struct Bullet {
  float x, y, vx, vy;
  bool active;
  BulletKind kind;
  bool locked;              // 距離鎖定加速彈是否已鎖定彈道
  float splitX;             // 子母彈分裂觸發的 X 座標
  unsigned long trackUntil; // 追蹤時限（慢速彈為放棄追蹤時間；鎖定彈為最晚強制鎖定時間）
};

const int MAX_P_BULLETS = 15;
const int MAX_E_BULLETS = 200; // 容納高倍率火力彈幕、子母彈與追蹤彈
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

// ===== 音效與開關腳位設定 =====
const int BUZZER_PIN = 25;              // 串聯 100Ω 電阻接蜂鳴器 +
const int MUTE_BTN_PIN = 27;            // 輕觸按鈕另一腳接 GND

// ===== 聲音開關狀態與防彈跳 =====
bool soundEnabled = true;               // 預設開啟音效
int lastMuteReading = HIGH;
int muteBtnState = HIGH;
unsigned long lastMuteDebounce = 0;
const unsigned long MUTE_DEBOUNCE_MS = 50;

// ===== 8-bit 音效引擎 =====
struct SfxNote {
  uint16_t freq;     // 頻率 Hz（0 代表休止靜音）
  uint16_t duration; // 持續時間 ms
};

enum SfxId {
  SFX_NONE = 0,
  SFX_MENU,
  SFX_SHOOT,
  SFX_LASER_FIRE,
  SFX_SKILL,
  SFX_TURRET_BREAK,
  SFX_PHASE2,
  SFX_PLAYER_HIT,
  SFX_VICTORY,
  SFX_GAME_OVER
};

// 各事件音序表
const SfxNote sfxMenu[]        = {{900, 30}};
const SfxNote sfxShoot[]       = {{1400, 18}, {950, 18}};
const SfxNote sfxLaserFire[]   = {{1800, 40}, {1200, 50}, {750, 70}};
const SfxNote sfxSkill[]       = {{523, 40}, {784, 40}, {1175, 70}};
const SfxNote sfxTurretBreak[] = {{600, 50}, {420, 60}, {240, 90}, {140, 120}};
const SfxNote sfxPhase2[]      = {{880, 70}, {0, 30}, {880, 70}, {0, 30}, {1175, 140}};
const SfxNote sfxPlayerHit[]   = {{220, 60}, {130, 110}};
const SfxNote sfxVictory[]     = {{523, 100}, {659, 100}, {784, 100}, {1047, 260}};
const SfxNote sfxGameOver[]    = {{440, 140}, {392, 140}, {349, 140}, {262, 320}};

const SfxNote* curSfx = nullptr;
int curSfxLen = 0;
int curSfxIdx = 0;
int curSfxPriority = 0;
unsigned long nextNoteTime = 0;

void stopSFX() {
  noTone(BUZZER_PIN);
  digitalWrite(BUZZER_PIN, LOW);        // 確保電磁線圈完全斷電不發熱
  curSfx = nullptr;
  curSfxPriority = 0;
}

void playSFX(SfxId id) {
  if (!soundEnabled) return;            // 靜音狀態直接略過

  const SfxNote* seq = nullptr;
  int len = 0;
  int prio = 0;

  switch (id) {
    case SFX_MENU:         seq = sfxMenu;        len = 1; prio = 1; break;
    case SFX_SHOOT:        seq = sfxShoot;       len = 2; prio = 1; break;
    case SFX_LASER_FIRE:   seq = sfxLaserFire;   len = 3; prio = 3; break;
    case SFX_SKILL:        seq = sfxSkill;       len = 3; prio = 4; break;
    case SFX_TURRET_BREAK: seq = sfxTurretBreak; len = 4; prio = 5; break;
    case SFX_PHASE2:       seq = sfxPhase2;      len = 5; prio = 6; break;
    case SFX_PLAYER_HIT:   seq = sfxPlayerHit;   len = 2; prio = 7; break;
    case SFX_VICTORY:      seq = sfxVictory;     len = 4; prio = 8; break;
    case SFX_GAME_OVER:    seq = sfxGameOver;    len = 4; prio = 8; break;
    default: return;
  }

  // 高優先權音效播放中，不被低優先權音效覆蓋
  if (curSfx != nullptr && prio < curSfxPriority) return;

  curSfx = seq;
  curSfxLen = len;
  curSfxIdx = 0;
  curSfxPriority = prio;

  if (curSfx[0].freq > 0) {
    tone(BUZZER_PIN, curSfx[0].freq);
  } else {
    noTone(BUZZER_PIN);
    digitalWrite(BUZZER_PIN, LOW);
  }
  nextNoteTime = millis() + curSfx[0].duration;
}

void updateSFX(unsigned long now) {
  if (curSfx == nullptr || now < nextNoteTime) return;

  curSfxIdx++;
  if (curSfxIdx >= curSfxLen) {
    stopSFX();
    return;
  }

  if (curSfx[curSfxIdx].freq > 0) {
    tone(BUZZER_PIN, curSfx[curSfxIdx].freq);
  } else {
    noTone(BUZZER_PIN);
    digitalWrite(BUZZER_PIN, LOW);
  }
  nextNoteTime = now + curSfx[curSfxIdx].duration;
}

void updateMuteButton(unsigned long now) {
  int reading = digitalRead(MUTE_BTN_PIN);
  if (reading != lastMuteReading) {
    lastMuteDebounce = now;
  }
  if (now - lastMuteDebounce > MUTE_DEBOUNCE_MS) {
    if (reading != muteBtnState) {
      muteBtnState = reading;
      if (muteBtnState == LOW) {        // 按下按鈕瞬間切換開關
        soundEnabled = !soundEnabled;
        if (!soundEnabled) {
          stopSFX();                    // 關閉音效：立刻靜音
        } else {
          playSFX(SFX_MENU);            // 開啟音效：嗶一聲確認
        }
      }
    }
  }
  lastMuteReading = reading;
}

// ===== Boss 部位結構體（獨立隨機切招、連發與雷射狀態） =====
struct BossPart {
  int x, y, w, h;
  int hp, maxHp;
  unsigned long lastShot;

  int pattern;
  unsigned long nextSwitchTime;

  int burstLeft;
  unsigned long nextBurstTime;
  float burstAngle;
  float waveStep;
  bool altToggle;

  int laserState;              // 0: 無, 1: 預警虛線, 2: 發射光束
  unsigned long laserTimer;    // 雷射階段結束時間
  float laserEndX, laserEndY;  // 延伸至戰場邊界的終點
};

BossPart bossCore;
BossPart topTurret;
BossPart botTurret;

// ===== 遊戲狀態 =====
enum GameState { SELECT_SKILL, PLAYING, END_ANIM, GAME_OVER, VICTORY };
GameState state = SELECT_SKILL;

// 結束動畫控制
bool endIsVictory = false;
unsigned long endAnimStart = 0;
const unsigned long END_ANIM_DURATION = 6000;//動畫總長度（毫秒）

void triggerEndAnim(bool playerWon, unsigned long now) {
  if (state != PLAYING) return; // 防止同一幀同時觸發勝負
  state = END_ANIM;
  endIsVictory = playerWon;
  endAnimStart = now;

  // 清除場上殘留雷射與子彈，讓結束動畫更清楚
  topTurret.laserState = 0;
  botTurret.laserState = 0;
  bossCore.laserState  = 0;
  for (int i = 0; i < MAX_P_BULLETS; i++) pBullets[i].active = false;
  for (int i = 0; i < MAX_E_BULLETS; i++) eBullets[i].active = false;
  playSFX(playerWon ? SFX_VICTORY : SFX_GAME_OVER);
}

// 輸入防抖與選單切換冷卻
bool lastBtnState = HIGH;
unsigned long lastMenuMoveTime = 0;
unsigned long lastFrameTime = 0;

// ===== 工具與子彈生成函式 =====
unsigned long randomSwitchInterval() {
  return 4000 + (esp_random() % 1001); // 4.0 ~ 5.0 秒隨機切換
}

// 將基準冷卻毫秒數依敵人攻擊頻率倍率換算
unsigned long scaleEnemyCD(unsigned long baseMs) {
  float rate = max(0.2f, enemyFireRate); // 防止設到 0 以下導致除以 0
  return max(40UL, (unsigned long)(baseMs / rate)); // 下限鎖在 40ms
}

int pickNextPattern(int currentPat, int numPatterns) {
  if (numPatterns <= 1) return 0;
  int offset = 1 + (esp_random() % (numPatterns - 1));
  return (currentPat + offset) % numPatterns;
}

// SNIPER 各階段招式權重表（總和 = 100，數值即為百分比）
// 砲台：0快狙, 1二連, 2包夾 | 3慢速追蹤, 4鎖定追蹤 | (5雷射)
const int sniperTurretW1[5] = { 10, 10, 10, 35, 35 };
const int sniperTurretW2[6] = {  8,  8,  9, 27, 26, 22 };

// 核心：0三連狙, 1窄角三向 | 2雙慢速追蹤, 3雙鎖定追蹤 | (4雷射)
const int sniperCoreW1[4]   = { 12, 13, 37, 38 };
const int sniperCoreW2[5]   = { 10, 10, 27, 27, 26 };

// 依權重抽選下一招（currentPat 傳入 -1 代表開局初次抽選，不排除任何招式）
int pickWeightedPattern(int currentPat, const int* weights, int count) {
  int total = 0;
  for (int i = 0; i < count; i++) {
    if (i != currentPat) total += weights[i];
  }
  if (total <= 0) return 0;

  int r = esp_random() % total;
  int acc = 0;
  for (int i = 0; i < count; i++) {
    if (i == currentPat) continue;
    acc += weights[i];
    if (r < acc) return i;
  }
  return 0;
}
void spawnPlayerBullet(float x, float y) {
  for (int i = 0; i < MAX_P_BULLETS; i++) {
    if (!pBullets[i].active) {
      pBullets[i] = {x, y, 4.8f, 0.0f, true, BULLET_NORMAL, false, 0.0f, 0};
      return;
    }
  }
}

void spawnEnemyBullet(float x, float y, float vx, float vy) {
  for (int i = 0; i < MAX_E_BULLETS; i++) {
    if (!eBullets[i].active) {
      eBullets[i] = {x, y, vx, vy, true, BULLET_NORMAL, false, 0.0f, 0};
      return;
    }
  }
}

void spawnClusterBullet(float x, float y, float vx, float vy) {
  for (int i = 0; i < MAX_E_BULLETS; i++) {
    if (!eBullets[i].active) {
      float splitPos = 34.0f + (float)(esp_random() % 41); // 於 X=34~74 之間爆裂
      eBullets[i] = {x, y, vx, vy, true, BULLET_CLUSTER, false, splitPos, 0};
      return;
    }
  }
}

// 追蹤彈模式 1：追擊時間長（3.8秒）、飛行速度慢（0.78 px/幀）
void spawnSlowHomingBullet(float x, float y, float initAngle, unsigned long now) {
  for (int i = 0; i < MAX_E_BULLETS; i++) {
    if (!eBullets[i].active) {
      float spd = 0.78f;
      eBullets[i] = {x, y, cos(initAngle) * spd, sin(initAngle) * spd, true, BULLET_HOMING_SLOW, false, 0.0f, now + 3800};
      return;
    }
  }
}

// 追蹤彈模式 2：追蹤至一定距離（34px）時鎖定彈道並高速直衝，之後不再修正軌道
void spawnLockHomingBullet(float x, float y, float initAngle, unsigned long now) {
  for (int i = 0; i < MAX_E_BULLETS; i++) {
    if (!eBullets[i].active) {
      float spd = 0.95f;
      eBullets[i] = {x, y, cos(initAngle) * spd, sin(initAngle) * spd, true, BULLET_HOMING_LOCK, false, 0.0f, now + 1800};
      return;
    }
  }
}

bool hitBox(float bx, float by, int x, int y, int w, int h) {
  return (bx >= x && bx <= x + w && by >= y && by <= y + h);
}

// 點到線段距離平方（用於斜角雷射精準碰撞判定）
float pointToSegmentDistSq(float qx, float qy, float x1, float y1, float x2, float y2) {
  float vx = x2 - x1;
  float vy = y2 - y1;
  float lenSq = vx * vx + vy * vy;
  if (lenSq < 0.0001f) return (qx - x1) * (qx - x1) + (qy - y1) * (qy - y1);
  float t = ((qx - x1) * vx + (qy - y1) * vy) / lenSq;
  t = constrain(t, 0.0f, 1.0f);
  float projX = x1 + t * vx;
  float projY = y1 + t * vy;
  return (qx - projX) * (qx - projX) + (qy - projY) * (qy - projY);
}

// ===== 瞄準預警雷射控制（Sniper 二階段三部位獨立使用） =====
void startAimedLaser(BossPart &part, unsigned long now) {
  float ox = (float)part.x;
  float oy = (float)part.y + part.h / 2.0f;
  float ang = atan2(py - oy, px - ox);
  float dx = cos(ang);
  float dy = sin(ang);

  // 計算雷射射線與戰場邊界 [0..127] x [8..55] 的精確交點，避免蓋到上下 HUD
  float tMin = 200.0f;
  if (dx < -0.0001f) tMin = min(tMin, (0.0f - ox) / dx);
  if (dy < -0.0001f) tMin = min(tMin, (8.0f - oy) / dy);
  if (dy >  0.0001f) tMin = min(tMin, (55.0f - oy) / dy);

  part.laserEndX = constrain(ox + dx * tMin, 0.0f, 127.0f);
  part.laserEndY = constrain(oy + dy * tMin, 8.0f, 55.0f);
  part.laserState = 1;           // 進入預警期
  part.laserTimer = now + 900;   // 預警 0.9 秒
}

void updatePartLaser(BossPart &part, unsigned long now, bool &isInvincible) {
  if (part.hp <= 0) {
    part.laserState = 0; // 砲台被摧毀立即中斷雷射
    return;
  }
  if (part.laserState == 1) {
    if (now >= part.laserTimer) {
      part.laserState = 2;          // 轉為實心光束發射
      playSFX(SFX_LASER_FIRE);
      part.laserTimer = now + 500;  // 持續 0.5 秒
    }
  } else if (part.laserState == 2) {
    float ox = (float)part.x;
    float oy = (float)part.y + part.h / 2.0f;
    // 光束寬度約 3px，判定距離 < 3.0px (平方 < 9.0)
    if (!isInvincible && pointToSegmentDistSq(px, py, ox, oy, part.laserEndX, part.laserEndY) < 9.0f) {
      pHP--;
      if (pHP > 0) playSFX(SFX_PLAYER_HIT);
      invincUntil = now + hitInvincTime;
      isInvincible = true;
      if (pHP <= 0) triggerEndAnim(false, now);
    }
    if (now >= part.laserTimer) {
      part.laserState = 0;
      part.lastShot = now;
    }
  }
}

// ===== 上下砲台共用更新函式（依 Boss 種類分流，SNIPER 含雙模式追蹤彈） =====
void updateTurret(BossPart &part, unsigned long now, bool isRage) {
  if (part.hp <= 0) {
    part.laserState = 0;
    part.burstLeft = 0;
    return;
  }

  float ox = (float)part.x;
  float oy = (float)part.y + part.h / 2.0f;

  // 若正在進行連發，先完成連發
  if (part.burstLeft > 0 && now >= part.nextBurstTime) {
    float ang = atan2(py - oy, px - ox); // 第二發重新微調鎖定
    spawnEnemyBullet(ox, oy, cos(ang) * 1.4f, sin(ang) * 1.4f);
    part.burstLeft--;
    part.nextBurstTime = now + 170;
    return;
  }

  // 雷射啟動期間不切換模式也不發射普通彈
  if (part.laserState != 0) return;

  // 每 4~5 秒獨立隨機切換攻擊模式
  if (now >= part.nextSwitchTime) {
    if (currentBoss == BOSS_SNIPER) {
      part.pattern = isRage
        ? pickWeightedPattern(part.pattern, sniperTurretW2, 6)
        : pickWeightedPattern(part.pattern, sniperTurretW1, 5);
    } else {
      int numPatterns = isRage ? 4 : 3;
      part.pattern = pickNextPattern(part.pattern, numPatterns);
    }
    part.nextSwitchTime = now + randomSwitchInterval();
  }

  if (currentBoss == BOSS_SNIPER) {
    // --- 鎖定型砲台招式池（含兩種追蹤彈） ---
    if (part.pattern == 0) {
      // 模式 0：精準快狙
      unsigned long interval = scaleEnemyCD(isRage ? 1200 : 1400);
      if (now - part.lastShot > interval) {
        float ang = atan2(py - oy, px - ox);
        spawnEnemyBullet(ox, oy, cos(ang) * 1.65f, sin(ang) * 1.65f);
        part.lastShot = now;
      }
    } else if (part.pattern == 1) {
      // 模式 1：鎖定二連點射
      unsigned long interval = scaleEnemyCD(isRage ? 1600 : 1850);
      if (now - part.lastShot > interval) {
        float ang = atan2(py - oy, px - ox);
        spawnEnemyBullet(ox, oy, cos(ang) * 1.4f, sin(ang) * 1.4f);
        part.burstLeft = 1;
        part.nextBurstTime = now + 170;
        part.lastShot = now;
      }
    } else if (part.pattern == 2) {
      // 模式 2：雙發包夾彈
      unsigned long interval = scaleEnemyCD(isRage ? 1500 : 1750);
      if (now - part.lastShot > interval) {
        float baseAng = atan2(py - oy, px - ox);
        spawnEnemyBullet(ox, oy, cos(baseAng - 0.16f) * 1.25f, sin(baseAng - 0.16f) * 1.25f);
        spawnEnemyBullet(ox, oy, cos(baseAng + 0.16f) * 1.25f, sin(baseAng + 0.16f) * 1.25f);
        part.lastShot = now;
      }
    } else if (part.pattern == 3) {
      // 模式 3：長時慢速追蹤彈
      unsigned long interval = scaleEnemyCD(isRage ? 2200 : 2600);
      if (now - part.lastShot > interval) {
        float initAng = (oy < 32.0f) ? (PI - 0.28f) : (PI + 0.28f);
        spawnSlowHomingBullet(ox, oy, initAng, now);
        part.lastShot = now;
      }
    } else if (part.pattern == 4) {
      // 模式 4：距離鎖定加速彈
      unsigned long interval = scaleEnemyCD(isRage ? 1900 : 2300);
      if (now - part.lastShot > interval) {
        float initAng = (oy < 32.0f) ? (PI - 0.22f) : (PI + 0.22f);
        spawnLockHomingBullet(ox, oy, initAng, now);
        part.lastShot = now;
      }
    } else if (part.pattern == 5) {
      // 模式 5（二階段解鎖）：瞄準預警雷射
      if (now - part.lastShot > scaleEnemyCD(1500)) {
        startAimedLaser(part, now);
      }
    }
  } else {
    // --- 火力型砲台招式池（無反彈、無追蹤彈） ---
    if (part.pattern == 0) {
      // 模式 0：5 向慢速扇形彈
      unsigned long interval = scaleEnemyCD(isRage ? 2200 : 2600);
      if (now - part.lastShot > interval) {
        for (int i = -2; i <= 2; i++) {
          float ang = i * 0.22f;
          spawnEnemyBullet(ox, oy, -cos(ang) * 0.95f, sin(ang) * 0.95f);
        }
        part.lastShot = now;
      }
    } else if (part.pattern == 1) {
      // 模式 1：雙排水平封位慢彈
      unsigned long interval = scaleEnemyCD(isRage ? 1450 : 1700);
      if (now - part.lastShot > interval) {
        spawnEnemyBullet(ox, oy - 3.0f, -1.0f, 0.0f);
        spawnEnemyBullet(ox, oy + 3.0f, -1.0f, 0.0f);
        part.lastShot = now;
      }
    } else if (part.pattern == 2) {
      // 模式 2：斜角交錯散射
      unsigned long interval = scaleEnemyCD(isRage ? 1350 : 1600);
      if (now - part.lastShot > interval) {
        if (part.altToggle) {
          spawnEnemyBullet(ox, oy, -0.95f, -0.48f);
          spawnEnemyBullet(ox, oy, -1.05f,  0.00f);
          spawnEnemyBullet(ox, oy, -0.95f,  0.48f);
        } else {
          spawnEnemyBullet(ox, oy, -1.00f, -0.24f);
          spawnEnemyBullet(ox, oy, -1.00f,  0.24f);
          spawnEnemyBullet(ox, oy, -0.88f, -0.62f);
          spawnEnemyBullet(ox, oy, -0.88f,  0.62f);
        }
        part.altToggle = !part.altToggle;
        part.lastShot = now;
      }
    } else if (part.pattern == 3) {
      // 模式 3（二階段解鎖）：分裂子母彈
      if (now - part.lastShot > scaleEnemyCD(2300)) {
        float ang = atan2(py - oy, px - ox);
        spawnClusterBullet(ox, oy, -1.1f, constrain(sin(ang) * 0.45f, -0.35f, 0.35f));
        part.lastShot = now;
      }
    }
  }
}

// ===== Boss 主核心更新函式（SNIPER 含雙模式追蹤彈） =====
void updateBossCore(BossPart &core, unsigned long now, bool isRage) {
  if (core.hp <= 0) {
    core.laserState = 0;
    core.burstLeft = 0;
    return;
  }

  float ox = (float)core.x;
  float oy = (float)core.y + core.h / 2.0f;

  // 若正在進行核心三連狙擊，繼續射出剩餘發數
  if (core.burstLeft > 0 && now >= core.nextBurstTime) {
    spawnEnemyBullet(ox, oy, cos(core.burstAngle) * 1.5f, sin(core.burstAngle) * 1.5f);
    core.burstLeft--;
    core.nextBurstTime = now + 130;
    return;
  }

  if (core.laserState != 0) return;

  // 每 4~5 秒獨立隨機切換核心模式
  if (now >= core.nextSwitchTime) {
    if (currentBoss == BOSS_SNIPER) {
      core.pattern = isRage
        ? pickWeightedPattern(core.pattern, sniperCoreW2, 5)
        : pickWeightedPattern(core.pattern, sniperCoreW1, 4);
    } else {
      int numPatterns = isRage ? 4 : 3;
      core.pattern = pickNextPattern(core.pattern, numPatterns);
    }
    core.nextSwitchTime = now + randomSwitchInterval();
  }

  if (currentBoss == BOSS_SNIPER) {
    // --- 鎖定型主核心 ---
    if (core.pattern == 0) {
      // 模式 0：延遲三連直線狙擊
      unsigned long interval = scaleEnemyCD(isRage ? 1750 : 2100);
      if (now - core.lastShot > interval) {
        core.burstAngle = atan2(py - oy, px - ox);
        spawnEnemyBullet(ox, oy, cos(core.burstAngle) * 1.5f, sin(core.burstAngle) * 1.5f);
        core.burstLeft = 2; // 再補 2 顆共 3 連發
        core.nextBurstTime = now + 130;
        core.lastShot = now;
      }
    } else if (core.pattern == 1) {
      // 模式 1：鎖定窄角三向彈
      unsigned long interval = scaleEnemyCD(isRage ? 1400 : 1650);
      if (now - core.lastShot > interval) {
        float baseAng = atan2(py - oy, px - ox);
        for (int i = -1; i <= 1; i++) {
          float ang = baseAng + i * 0.14f;
          spawnEnemyBullet(ox, oy, cos(ang) * 1.3f, sin(ang) * 1.3f);
        }
        core.lastShot = now;
      }
    } else if (core.pattern == 2) {
      // 模式 2：雙發長時慢速追蹤彈（上下弧線包夾）
      unsigned long interval = scaleEnemyCD(isRage ? 2500 : 3000);
      if (now - core.lastShot > interval) {
        spawnSlowHomingBullet(ox, oy - 4.0f, PI + 0.55f, now);
        spawnSlowHomingBullet(ox, oy + 4.0f, PI - 0.55f, now);
        core.lastShot = now;
      }
    } else if (core.pattern == 3) {
      // 模式 3：雙發距離鎖定加速彈（接近後鎖定突刺）
      unsigned long interval = scaleEnemyCD(isRage ? 2200 : 2650);
      if (now - core.lastShot > interval) {
        spawnLockHomingBullet(ox, oy - 4.0f, PI + 0.40f, now);
        spawnLockHomingBullet(ox, oy + 4.0f, PI - 0.40f, now);
        core.lastShot = now;
      }
    } else if (core.pattern == 4) {
      // 模式 4（二階段解鎖）：瞄準預警雷射
      if (now - core.lastShot > scaleEnemyCD(1500)) {
        startAimedLaser(core, now);
      }
    }
  } else {
    // --- 火力型主核心 ---
    if (core.pattern == 0) {
      // 模式 0：密集缺口彈牆
      unsigned long interval = scaleEnemyCD(isRage ? 2300 : 2750);
      if (now - core.lastShot > interval) {
        int gapY = 18 + (esp_random() % 29); // 安全缺口中心 Y=18~46
        for (int y = 10; y <= 54; y += 4) {
          if (abs(y - gapY) >= 7) {
            spawnEnemyBullet(ox, (float)y, -0.85f, 0.0f);
          }
        }
        core.lastShot = now;
      }
    } else if (core.pattern == 1) {
      // 模式 1：7 向密集半圓爆發
      unsigned long interval = scaleEnemyCD(isRage ? 2000 : 2400);
      if (now - core.lastShot > interval) {
        for (int i = -3; i <= 3; i++) {
          float ang = i * 0.23f;
          spawnEnemyBullet(ox, oy, -cos(ang) * 0.95f, sin(ang) * 0.95f);
        }
        core.lastShot = now;
      }
    } else if (core.pattern == 2) {
      // 模式 2：正弦波浪掃射
      unsigned long interval = scaleEnemyCD(isRage ? 230 : 290);
      if (now - core.lastShot > interval) {
        core.waveStep += 0.55f;
        spawnEnemyBullet(ox, oy, -1.15f, sin(core.waveStep) * 0.85f);
        core.lastShot = now;
      }
    } else if (core.pattern == 3) {
      // 模式 3（二階段解鎖）：雙發分裂子母彈
      if (now - core.lastShot > scaleEnemyCD(2400)) {
        spawnClusterBullet(ox, oy - 5.0f, -1.1f, -0.22f);
        spawnClusterBullet(ox, oy + 5.0f, -1.1f,  0.22f);
        core.lastShot = now;
      }
    }
  }
}

// ===== 繪圖輔助函式 =====
void drawDashedLine(float x0, float y0, float x1, float y1, int phase) {
  float dx = x1 - x0;
  float dy = y1 - y0;
  float dist = sqrt(dx * dx + dy * dy);
  int steps = (int)dist;
  if (steps <= 0) return;
  for (int i = 0; i <= steps; i++) {
    if (((i + phase) / 4) % 2 == 0) {
      int xi = (int)(x0 + dx * i / dist);
      int yi = (int)(y0 + dy * i / dist);
      if (xi >= 0 && xi < SCREEN_WIDTH && yi >= 8 && yi <= 55) {
        display.drawPixel(xi, yi, SSD1306_WHITE);
      }
    }
  }
}

void drawPartLaser(const BossPart &part, unsigned long now) {
  if (part.hp <= 0 || part.laserState == 0) return;
  float ox = (float)part.x;
  float oy = (float)part.y + part.h / 2.0f;

  if (part.laserState == 1) {
    // 最後 0.3 秒急閃提示即將發射
    bool urgent = (part.laserTimer > now && part.laserTimer - now < 300);
    if (!urgent || (now / 45) % 2 == 0) {
      drawDashedLine(ox, oy, part.laserEndX, part.laserEndY, (now / 40) % 8);
    }
    if ((now / 70) % 2 == 0) {
      display.drawCircle((int)ox, (int)oy, 2, SSD1306_WHITE);
    }
  } else if (part.laserState == 2) {
    // 實心 3px 粗雷射光束
    int x0 = (int)ox, y0 = (int)oy;
    int x1 = (int)part.laserEndX, y1 = (int)part.laserEndY;
    display.drawLine(x0, y0, x1, y1, SSD1306_WHITE);
    display.drawLine(x0, constrain(y0 - 1, 8, 55), x1, constrain(y1 - 1, 8, 55), SSD1306_WHITE);
    display.drawLine(x0, constrain(y0 + 1, 8, 55), x1, constrain(y1 + 1, 8, 55), SSD1306_WHITE);
    display.fillCircle(x0, y0, 2, SSD1306_WHITE);
  }
}

void drawTurretSprite(const BossPart &t, unsigned long now, bool isRage) {
  if (t.hp <= 0) {
    // 癱瘓殘骸 X
    display.drawLine(t.x, t.y, t.x + t.w - 1, t.y + t.h - 1, SSD1306_WHITE);
    display.drawLine(t.x + t.w - 1, t.y, t.x, t.y + t.h - 1, SSD1306_WHITE);
    return;
  }

  if (currentBoss == BOSS_SNIPER) {
    // 鎖定型砲台：細長狙擊砲管
    display.drawRect(t.x, t.y + 1, t.w, t.h - 2, SSD1306_WHITE);
    display.drawFastHLine(t.x - 4, t.y + 4, 5, SSD1306_WHITE);
    display.drawFastHLine(t.x - 4, t.y + 5, 5, SSD1306_WHITE);
    if (isRage) {
      display.drawLine(t.x + 2, t.y, t.x + t.w, t.y, SSD1306_WHITE);
      display.drawLine(t.x + 2, t.y + t.h - 1, t.x + t.w, t.y + t.h - 1, SSD1306_WHITE);
      if ((now / 120) % 2 == 0) display.fillRect(t.x + 4, t.y + 4, 3, 2, SSD1306_WHITE);
    }
  } else {
    // 火力型砲台：厚重寬口砲
    display.drawRect(t.x, t.y, t.w, t.h, SSD1306_WHITE);
    display.fillRect(t.x - 2, t.y + 3, 4, 4, SSD1306_WHITE);
    if (isRage) {
      display.drawFastHLine(t.x - 3, t.y + 1, 3, SSD1306_WHITE);
      display.drawFastHLine(t.x - 3, t.y + t.h - 2, 3, SSD1306_WHITE);
      if ((now / 120) % 2 == 0) display.fillRect(t.x + 4, t.y + 3, 4, 4, SSD1306_WHITE);
    }
  }
}

void drawBossCoreSprite(unsigned long now, bool isRage) {
  int cx = bossCore.x, cy = bossCore.y, cw = bossCore.w, ch = bossCore.h;

  if (currentBoss == BOSS_SNIPER) {
    if (!isRage) {
      // 鎖定型一階段：尖錐楔形裝甲
      display.fillTriangle(cx, cy + ch / 2, cx + cw, cy, cx + cw, cy + ch, SSD1306_WHITE);
      display.fillRect(cx + 7, cy + 7, 4, 4, SSD1306_BLACK);
    } else {
      // 鎖定型二階段：展開上下尖刺翼片＋閃爍狙擊核心
      display.drawTriangle(cx - 2, cy + ch / 2, cx + cw, cy - 3, cx + cw, cy + ch + 3, SSD1306_WHITE);
      display.drawLine(cx + 3, cy + 4, cx + cw, cy + 4, SSD1306_WHITE);
      display.drawLine(cx + 3, cy + ch - 4, cx + cw, cy + ch - 4, SSD1306_WHITE);
      if ((now / 110) % 2 == 0) {
        display.fillCircle(cx + 9, cy + ch / 2, 3, SSD1306_WHITE);
      } else {
        display.drawCircle(cx + 9, cy + ch / 2, 3, SSD1306_WHITE);
      }
    }
  } else {
    if (!isRage) {
      // 火力型一階段：寬厚實心裝甲
      display.fillRect(cx, cy, cw, ch, SSD1306_WHITE);
      display.fillRect(cx + 3, cy + 5, 5, 8, SSD1306_BLACK);
    } else {
      // 火力型二階段：裝甲裂開成雙層框＋露出脈動能源球
      display.drawRect(cx, cy - 1, cw, ch + 2, SSD1306_WHITE);
      display.drawRect(cx + 2, cy + 1, cw - 4, ch - 2, SSD1306_WHITE);
      display.drawFastHLine(cx - 2, cy + 2, 3, SSD1306_WHITE);
      display.drawFastHLine(cx - 2, cy + ch - 2, 3, SSD1306_WHITE);
      int r = 2 + ((now / 140) % 2);
      display.fillCircle(cx + 7, cy + ch / 2, r, SSD1306_WHITE);
    }
  }
}

// ===== 初始化單局遊戲 =====
void startGame() {
  unsigned long now = millis();
  px = 20; py = 32;
  pHP = P_MAX_HP;
  invincUntil = 0;
  skillReadyTime = 0;
  shockwaveRadius = 0;
  phase2Triggered = false;

  // 開局使用 ESP32 硬體亂數隨機抽出敵人種類
  currentBoss = (BossType)(esp_random() % 2);
  bannerText  = (currentBoss == BOSS_SNIPER) ? "BOSS: SNIPER" : "BOSS: BARRAGE";
  bannerUntil = now + 1300;
  enemyFireRate = (currentBoss == BOSS_SNIPER) ? SNIPER_HARDNESS : BARRAG_HARDNESS;

  int coreHP        = (currentBoss == BOSS_SNIPER) ? 80 : 100;
  int turretHP      = (currentBoss == BOSS_SNIPER) ? 25 : 30;
  int coreInitMax   = (currentBoss == BOSS_SNIPER) ? 4 : 3;
  int turretInitMax = (currentBoss == BOSS_SNIPER) ? 5 : 3;

  // 初始化三部位並錯開初次切換時間
  bossCore  = {112, 24, 14, 18, coreHP, coreHP, now, (int)(esp_random() % coreInitMax), now + randomSwitchInterval(), 0, 0, 0.0f, 0.0f, false, 0, 0, 0.0f, 0.0f};
  topTurret = {104, 11, 12, 10, turretHP, turretHP, now + 300, (int)(esp_random() % turretInitMax), now + randomSwitchInterval(), 0, 0, 0.0f, 0.0f, false, 0, 0, 0.0f, 0.0f};
  botTurret = {104, 45, 12, 10, turretHP, turretHP, now + 600, (int)(esp_random() % turretInitMax), now + randomSwitchInterval(), 0, 0, 0.0f, 0.0f, true,  0, 0, 0.0f, 0.0f};

  for (int i = 0; i < MAX_P_BULLETS; i++) pBullets[i].active = false;
  for (int i = 0; i < MAX_E_BULLETS; i++) eBullets[i].active = false;

  state = PLAYING;
}

void setup() {
  Serial.begin(115200);
  pinMode(BTN_PIN, INPUT_PULLUP);
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  pinMode(MUTE_BTN_PIN, INPUT_PULLUP);
  Wire.begin(21, 22);
  // Wire.setClock(400000);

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
  updateSFX(now);                       // 新增：背景推進音符
  updateMuteButton(now);                // 新增：偵測聲音開關按鈕
  if (now - lastFrameTime < 33) return; // 鎖定約 30 FPS
  lastFrameTime = now;

  // 讀取搖桿與單一按鈕
  int valX = analogRead(JOY_X_PIN);
  int valY = analogRead(JOY_Y_PIN);
  int rawX = valX - joyCenterX;
  int rawY = valY - joyCenterY;
  bool curBtn = digitalRead(BTN_PIN);

  Serial.printf("X:%4d (偏移:%5d) | Y:%4d (偏移:%5d) | 按鈕:%d\n", valX, rawX, valY, rawY, curBtn);

  bool btnPressed = (lastBtnState == HIGH && curBtn == LOW);
  lastBtnState = curBtn;

  // ==========================================
  // 狀態 1：開局前選擇技能
  // ==========================================
  if (state == SELECT_SKILL) {
    if (now - lastMenuMoveTime > 400) {
      if (rawY > 800) {
        selectedSkill = (SkillType)((selectedSkill + 1) % 3);
        lastMenuMoveTime = now;
        playSFX(SFX_MENU);
      } else if (rawY < -800) {
        selectedSkill = (SkillType)((selectedSkill + 2) % 3);
        lastMenuMoveTime = now;
        playSFX(SFX_MENU);
      }
    }

    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(2, 2);                    
    display.println("SELECT SKILL");            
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

    display.setTextColor(SSD1306_WHITE);
    display.drawFastHLine(0, 50, 128, SSD1306_WHITE);
    display.setCursor(4, 54);
    display.print(skillDescs[selectedSkill]);
    display.setTextSize(1);
    display.setCursor(102, 2);
    display.print(soundEnabled ? "SFX" : "OFF");
    display.display();

    if (btnPressed) {
      startGame();
    }
    return;
  }
// ==========================================
  // 狀態 1.5：結束過場動畫（敗方閃爍＋爆破，按 BTN 可跳過）
  // ==========================================
  if (state == END_ANIM) {
    unsigned long elapsed = now - endAnimStart;

    // 過 200ms 後按 BTN 可立刻跳過，或等動畫播完自動進入結算
    if ((btnPressed && elapsed > 200) || elapsed >= END_ANIM_DURATION) {
      state = endIsVictory ? VICTORY : GAME_OVER;
      return;
    }

    display.clearDisplay();
    bool isRage = phase2Triggered;
    bool blinkOn = (elapsed / 90) % 2 == 0; // 每 90ms 閃爍一次

    if (endIsVictory) {
      // ===== 勝利動畫時間軸（單位：毫秒，可直接改這裡微調節奏） =====
      const unsigned long TURRET_END      = 2100; // 砲台閃爍結束
      const unsigned long BOSS_BLINK_END  = 2500; // Boss 閃爍與小爆炸圈結束（原 1750）
      const unsigned long SHOCKWAVE_START = 2650; // 大衝擊波開始時間（比小爆炸晚 150ms 蓄力停頓）
      const unsigned long SHOCKWAVE_END   = 3950; // 大衝擊波結束時間（持續 1300ms）

      // 玩家保持完整
      display.fillTriangle(px + 4, py, px - 3, py - 3, px - 3, py + 3, SSD1306_WHITE);

      int origX = bossCore.x, origY = bossCore.y;
      if (blinkOn && elapsed < BOSS_BLINK_END) {
        bossCore.x += (int)(esp_random() % 3) - 1;
        bossCore.y += (int)(esp_random() % 3) - 1;
        drawBossCoreSprite(now, isRage);
        bossCore.x = origX;
        bossCore.y = origY;
      }
      if (blinkOn && elapsed < TURRET_END) {
        drawTurretSprite(topTurret, now, isRage);
        drawTurretSprite(botTurret, now, isRage);
      }

      // 階段 1：小爆炸圈（最多 2 個交錯）
      if (elapsed < BOSS_BLINK_END) {
        for (int k = 0; k < 2; k++) {
          int t = (int)elapsed - k * 320;
          if (t < 0) continue;
          int cycle = t % 640;
          if (cycle < 400) {
            int r = cycle / 36;
            int seed = t / 640;
            int ex = origX + 2 + ((k * 7 + seed * 5) % 11);
            int ey = origY + 2 + ((k * 9 + seed * 7) % 15);
            display.drawCircle(ex, ey, r, SSD1306_WHITE);
          }
        }
      }

      // 階段 2：最後一道大爆破衝擊波
      if (elapsed >= SHOCKWAVE_START && elapsed < SHOCKWAVE_END) {
        int bigR = (int)(elapsed - SHOCKWAVE_START) / 10;
        display.drawCircle(origX + bossCore.w / 2, origY + bossCore.h / 2, bigR, SSD1306_WHITE);
      }

      // 階段 3（SHOCKWAVE_END ~ END_ANIM_DURATION）：戰場完全清空留白
    } else {
      // 【戰敗動畫】Boss 保持完整，玩家閃爍震動＋炸散碎片
      drawBossCoreSprite(now, isRage);
      drawTurretSprite(topTurret, now, isRage);
      drawTurretSprite(botTurret, now, isRage);

      if (blinkOn && elapsed < 1650) {
        float jx = (float)((int)(esp_random() % 3) - 1);
        float jy = (float)((int)(esp_random() % 3) - 1);
        display.fillTriangle(px + jx + 4, py + jy, px + jx - 3, py + jy - 3, px + jx - 3, py + jy + 3, SSD1306_WHITE);
      }

      if (elapsed > 550) {
        float prog = (elapsed - 550) / 1000.0f;
        int r = (int)(prog * 22.0f);
        if (r < 28) display.drawCircle((int)px, (int)py, r, SSD1306_WHITE);
        for (int k = 0; k < 8; k++) {
          float ang = k * (PI / 4.0f) + 0.3f;
          int sx = (int)(px + cos(ang) * prog * 28.0f);
          int sy = (int)(py + sin(ang) * prog * 28.0f);
          if (sx >= 0 && sx < SCREEN_WIDTH && sy >= 8 && sy <= 55) {
            display.fillRect(sx, sy, 2, 2, SSD1306_WHITE);
          }
        }
      }
    }

    // 重繪頂部 HUD（順便遮罩超出戰場邊界的爆炸圓）
    display.fillRect(0, 0, 128, 7, SSD1306_BLACK);
    for (int i = 0; i < pHP; i++) display.fillRect(2 + i * 6, 1, 4, 4, SSD1306_WHITE);
    display.setTextSize(1);                     // ← 新增這 4 行
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(34, 0);
    display.print(soundEnabled ? "SFX" : "OFF");
    display.drawRect(56, 1, 70, 5, SSD1306_WHITE);
    int bossBarW = map(max(0, bossCore.hp), 0, bossCore.maxHp, 0, 68);
    display.fillRect(57, 2, bossBarW, 3, SSD1306_WHITE);
    display.drawFastHLine(0, 7, 128, SSD1306_WHITE);

    // 底部提示可按 BTN 跳過
    display.fillRect(0, 56, 128, 8, SSD1306_BLACK);
    display.drawFastHLine(0, 56, 128, SSD1306_WHITE);
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(13, 57);
    display.print("Press BTN to Skip");

    display.display();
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
    display.setTextSize(1);
    display.setCursor(102, 2);
    display.print(soundEnabled ? " SFX" : " OFF");
    display.display();

    if (btnPressed) {
      state = SELECT_SKILL;
    }
    return;
  }

  // ==========================================
  // 狀態 3：遊戲進行中 (PLAYING)
  // ==========================================
  float dx = (abs(rawX) > DEADZONE) ? -(float)rawX / 2048.0f : 0.0f;
  float dy = (abs(rawY) > DEADZONE) ?  (float)rawY / 2048.0f : 0.0f;

  float mag = sqrt(dx * dx + dy * dy);
  if (mag > 1.0f) { dx /= mag; dy /= mag; }

  float moveSpeed = 2.4f;
  px = constrain(px + dx * moveSpeed, 4.0f, 92.0f);
  py = constrain(py + dy * moveSpeed, 11.0f, 53.0f);

  // 單鍵施放開局選擇的技能
  if (btnPressed && now >= skillReadyTime) {
    if (selectedSkill == SKILL_BLINK) {
      float bx = (mag > 0.1f) ? dx : 1.0f;
      float by = (mag > 0.1f) ? dy : 0.0f;
      px = constrain(px + bx * 26.0f, 4.0f, 92.0f);
      py = constrain(py + by * 26.0f, 11.0f, 53.0f);
      invincUntil = max(invincUntil, now + (unsigned long)safe_time_after_blink);
    } else if (selectedSkill == SKILL_CLEAR) {
      for (int i = 0; i < MAX_E_BULLETS; i++) eBullets[i].active = false;
      shockwaveRadius = 4;
    } else if (selectedSkill == SKILL_INVINC) {
      invincUntil = now + 2500;
    }
    skillReadyTime = now + skillCDs[selectedSkill];
    playSFX(SFX_SKILL);
  }

  // 我方自動連射高速彈
  if (now - lastFireTime > 140) {
    spawnPlayerBullet(px + 4, py);
    // playSFX(SFX_SHOOT);
    lastFireTime = now;
  }

  // 檢查是否進入半血二階段
  int destroyedTurrets = (topTurret.hp <= 0 ? 1 : 0) + (botTurret.hp <= 0 ? 1 : 0);
  // 0座=剩50%觸發、1座=剩75%觸發、2座全毀=100%（滿血也立刻進二階段）
  int phase2ThresholdHP = bossCore.maxHp * (2 + destroyedTurrets) / 4;
  bool isRage = phase2Triggered || (bossCore.hp <= phase2ThresholdHP);
  if (isRage && !phase2Triggered) {
    phase2Triggered = true;
    playSFX(SFX_PHASE2);
    bannerText = "PHASE 2!";
    bannerUntil = now + 1300;
    bossCore.nextSwitchTime  = min(bossCore.nextSwitchTime,  now + 400 + (esp_random() % 600));
    topTurret.nextSwitchTime = min(topTurret.nextSwitchTime, now + 700 + (esp_random() % 800));
    botTurret.nextSwitchTime = min(botTurret.nextSwitchTime, now + 1000 + (esp_random() % 800));
  }

  // 更新 Boss 三部位攻擊（各自獨立隨機切招）
  updateTurret(topTurret, now, isRage);
  updateTurret(botTurret, now, isRage);
  updateBossCore(bossCore, now, isRage);

  // 更新我方子彈與部位破壞判定（不會打爆敵方追蹤彈）
  for (int i = 0; i < MAX_P_BULLETS; i++) {
    if (!pBullets[i].active) continue;
    pBullets[i].x += pBullets[i].vx;
    if (pBullets[i].x > SCREEN_WIDTH) { pBullets[i].active = false; continue; }

    if (topTurret.hp > 0 && hitBox(pBullets[i].x, pBullets[i].y, topTurret.x, topTurret.y, topTurret.w, topTurret.h)) {
      topTurret.hp--; pBullets[i].active = false;
      if (topTurret.hp <= 0) playSFX(SFX_TURRET_BREAK);
    } else if (botTurret.hp > 0 && hitBox(pBullets[i].x, pBullets[i].y, botTurret.x, botTurret.y, botTurret.w, botTurret.h)) {
      botTurret.hp--; pBullets[i].active = false;
      if (botTurret.hp <= 0) playSFX(SFX_TURRET_BREAK);
    } else if (hitBox(pBullets[i].x, pBullets[i].y, bossCore.x, bossCore.y, bossCore.w, bossCore.h)) {
      bossCore.hp--; pBullets[i].active = false;
      if (bossCore.hp <= 0) triggerEndAnim(true, now);
    }
  }

  // 更新三部位預警雷射與碰撞判定
  bool isInvincible = (now < invincUntil);
  updatePartLaser(topTurret, now, isInvincible);
  updatePartLaser(botTurret, now, isInvincible);
  updatePartLaser(bossCore,  now, isInvincible);

  // 更新敵方子彈（含兩種追蹤彈與子母彈）與玩家受擊判定
  for (int i = 0; i < MAX_E_BULLETS; i++) {
    if (!eBullets[i].active) continue;

    if (eBullets[i].kind == BULLET_HOMING_SLOW) {
      // 模式 1：追擊時間長、慢速緩慢轉向
      if (now < eBullets[i].trackUntil) {
        float curAng = atan2(eBullets[i].vy, eBullets[i].vx);
        float targetAng = atan2(py - eBullets[i].y, px - eBullets[i].x);
        float diff = targetAng - curAng;
        while (diff >  PI) diff -= 2.0f * PI;
        while (diff < -PI) diff += 2.0f * PI;

        const float maxTurn = 0.045f; // 每幀最大轉向角約 2.6 度
        curAng += constrain(diff, -maxTurn, maxTurn);
        const float slowSpd = 0.78f;
        eBullets[i].vx = cos(curAng) * slowSpd;
        eBullets[i].vy = sin(curAng) * slowSpd;
      }
    } else if (eBullets[i].kind == BULLET_HOMING_LOCK && !eBullets[i].locked) {
      // 模式 2：進入鎖定距離（34px）或超時後鎖定彈道並高速直衝，不再修正
      float dxP = px - eBullets[i].x;
      float dyP = py - eBullets[i].y;
      float distSq = dxP * dxP + dyP * dyP;
      const float lockDistSq = 34.0f * 34.0f;

      if (distSq <= lockDistSq || now >= eBullets[i].trackUntil) {
        float lockAng = atan2(dyP, dxP);
        const float dashSpd = 2.25f;
        eBullets[i].vx = cos(lockAng) * dashSpd;
        eBullets[i].vy = sin(lockAng) * dashSpd;
        eBullets[i].locked = true;
      } else {
        float curAng = atan2(eBullets[i].vy, eBullets[i].vx);
        float targetAng = atan2(dyP, dxP);
        float diff = targetAng - curAng;
        while (diff >  PI) diff -= 2.0f * PI;
        while (diff < -PI) diff += 2.0f * PI;

        const float maxTurn = 0.06f;
        curAng += constrain(diff, -maxTurn, maxTurn);
        const float trackSpd = 0.95f;
        eBullets[i].vx = cos(curAng) * trackSpd;
        eBullets[i].vy = sin(curAng) * trackSpd;
      }
    }

    eBullets[i].x += eBullets[i].vx;
    eBullets[i].y += eBullets[i].vy;

    // 出界回收
    if (eBullets[i].x < 0 || eBullets[i].x > SCREEN_WIDTH || eBullets[i].y < 8 || eBullets[i].y > 55) {
      eBullets[i].active = false;
      continue;
    }

    // 火力型二階段子母彈：飛至觸發線自動分裂為 6 顆放射狀子彈
    if (eBullets[i].kind == BULLET_CLUSTER && eBullets[i].x <= eBullets[i].splitX) {
      float bx = eBullets[i].x;
      float by = eBullets[i].y;
      eBullets[i].active = false;
      float randOffset = (float)(esp_random() % 628) / 100.0f;
      for (int k = 0; k < 6; k++) {
        float ang = randOffset + k * (PI / 3.0f);
        spawnEnemyBullet(bx, by, cos(ang) * 1.05f, sin(ang) * 1.05f);
      }
      continue;
    }

    float hitRadius = 2.5f;
    if (eBullets[i].kind == BULLET_CLUSTER) hitRadius = 3.5f;
    else if (eBullets[i].kind == BULLET_HOMING_SLOW || eBullets[i].kind == BULLET_HOMING_LOCK) hitRadius = 2.8f;

    if (!isInvincible && abs(eBullets[i].x - px) < hitRadius && abs(eBullets[i].y - py) < hitRadius) {
      eBullets[i].active = false;
      pHP--;
      if (pHP > 0) playSFX(SFX_PLAYER_HIT);
      invincUntil = now + hitInvincTime;
      isInvincible = true;
      if (pHP <= 0) triggerEndAnim(false, now); 
    }
  }

  // ===== 繪製遊戲畫面 =====
  display.clearDisplay();

  // [頂部 HUD] 玩家血格 & Boss 核心血條
  for (int i = 0; i < pHP; i++) display.fillRect(2 + i * 6, 1, 4, 4, SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(34, 0);
  display.print(soundEnabled ? "SFX" : "OFF");
  display.drawRect(56, 1, 70, 5, SSD1306_WHITE);
  int bossBarW = map(max(0, bossCore.hp), 0, bossCore.maxHp, 0, 68);
  display.fillRect(57, 2, bossBarW, 3, SSD1306_WHITE);
  // 一階段時在血條上顯示二階段門檻刻度線
  if (!isRage) {
    int threshX = 57 + map(phase2ThresholdHP, 0, bossCore.maxHp, 0, 68);
    display.drawFastVLine(threshX, 2, 3, SSD1306_BLACK); // 血條內部切開黑線
    display.drawPixel(threshX, 0, SSD1306_WHITE);        // 上方突出白點
    display.drawPixel(threshX, 6, SSD1306_WHITE);        // 下方突出白點
  }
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

  // [繪製三部位預警雷射與光束]
  drawPartLaser(topTurret, now);
  drawPartLaser(botTurret, now);
  drawPartLaser(bossCore,  now);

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

  // [繪製 Boss 核心與上下砲台（依 Boss 種類與半血變形）]
  drawBossCoreSprite(now, isRage);
  drawTurretSprite(topTurret, now, isRage);
  drawTurretSprite(botTurret, now, isRage);

  // [繪製子彈]
  for (int i = 0; i < MAX_P_BULLETS; i++) {
    if (pBullets[i].active) display.drawFastHLine(pBullets[i].x, pBullets[i].y, 4, SSD1306_WHITE);
  }
  for (int i = 0; i < MAX_E_BULLETS; i++) {
    if (!eBullets[i].active) continue;
    int bx = (int)eBullets[i].x;
    int by = (int)eBullets[i].y;

    if (eBullets[i].kind == BULLET_CLUSTER) {
      // 子母彈：外圈空心圓＋中央閃爍核
      display.drawCircle(bx, by, 3, SSD1306_WHITE);
      if ((now / 90) % 2 == 0) display.fillCircle(bx, by, 1, SSD1306_WHITE);
    } else if (eBullets[i].kind == BULLET_HOMING_SLOW) {
      // 模式 1（長時慢速追蹤彈）：空心菱形＋追蹤期中心閃爍點
      display.drawLine(bx, constrain(by - 2, 8, 55), bx + 2, by, SSD1306_WHITE);
      display.drawLine(bx + 2, by, bx, constrain(by + 2, 8, 55), SSD1306_WHITE);
      display.drawLine(bx, constrain(by + 2, 8, 55), bx - 2, by, SSD1306_WHITE);
      display.drawLine(bx - 2, by, bx, constrain(by - 2, 8, 55), SSD1306_WHITE);
      if (now < eBullets[i].trackUntil && (now / 100) % 2 == 0) {
        display.drawPixel(bx, by, SSD1306_WHITE);
      }
    } else if (eBullets[i].kind == BULLET_HOMING_LOCK) {
      // 模式 2（距離鎖定加速彈）
      if (!eBullets[i].locked) {
        // 追蹤瞄準期：空心準星方框＋閃爍中心點
        display.drawRect(bx - 2, constrain(by - 2, 8, 51), 5, 5, SSD1306_WHITE);
        if ((now / 70) % 2 == 0) display.drawPixel(bx, by, SSD1306_WHITE);
      } else {
        // 已鎖定高速突刺期：實心彈頭＋拖曳尾跡線
        int tx = constrain((int)(eBullets[i].x - eBullets[i].vx * 2.2f), 0, SCREEN_WIDTH - 1);
        int ty = constrain((int)(eBullets[i].y - eBullets[i].vy * 2.2f), 8, 55);
        display.fillCircle(bx, by, 1, SSD1306_WHITE);
        display.drawLine(bx, by, tx, ty, SSD1306_WHITE);
      }
    } else {
      display.fillCircle(bx, by, 1, SSD1306_WHITE);
    }
  }

  // [開局 Boss 種類 / 進入二階段 提示橫幅]
  if (now < bannerUntil) {
    int textLen = strlen(bannerText) * 6;
    int bx = (128 - textLen) / 2;
    display.fillRect(bx - 3, 9, textLen + 5, 10, SSD1306_WHITE);
    display.setTextSize(1);
    display.setTextColor(SSD1306_BLACK);
    display.setCursor(bx, 10);
    display.print(bannerText);
    display.setTextColor(SSD1306_WHITE);
  }
  
  display.display();
}