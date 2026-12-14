#include "dm_game.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <new>

#include "dm_game_internal.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

namespace dm {
namespace {

constexpr const char *TAG = "danmaku";

#define RGB565(r, g, b) \
    uint16_t((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3))
#define SWAP565(v) uint16_t((((v) >> 8) | ((v) << 8)))
#define COL(r, g, b) SWAP565(RGB565(r, g, b))

constexpr uint16_t C_BLACK = 0x0000;
constexpr uint16_t C_WHITE = COL(255, 255, 255);
constexpr uint16_t C_GRAY = COL(150, 150, 155);
constexpr uint16_t C_DIM = COL(90, 90, 96);
constexpr uint16_t C_RED = COL(240, 70, 90);
constexpr uint16_t C_GREEN = COL(90, 230, 140);
constexpr uint16_t C_BLUE = COL(90, 170, 255);
constexpr uint16_t C_CYAN = COL(90, 240, 240);
constexpr uint16_t C_YELLOW = COL(255, 220, 80);
constexpr uint16_t C_ORANGE = COL(255, 160, 60);
constexpr uint16_t C_MAGENTA = COL(240, 110, 220);
constexpr uint16_t C_PURPLE = COL(170, 120, 255);

constexpr int kBossHp[4] = {600, 900, 900, 900};
constexpr int kBossTime[4] = {60 * 22, 60 * 22, 60 * 22, 60 * 22};
const char *const kBossSpell[4] = {
    "WRIGGLE NIGHTBUG",
    "FIREFLY SIGN \"COMET ON EARTH\"",
    "WRIGGLE SIGN \"NIGHTBUG TORNADO\"",
    "INSECT SIGN \"FLY OF THE NIGHT\"",
};

Game *s_game = nullptr;
float s_sin[1024];

struct PackEntryRaw {
    char name[16];
    uint16_t w, h;
    uint32_t pix, mask;
    uint32_t reserved;
};

inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

inline int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

inline float length2(float x, float y) { return x * x + y * y; }

bool load_sprite(const Game &g, const uint8_t *data, const PackEntryRaw *entries,
                 uint32_t count, const char *name, Sprite &out)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (strncmp(entries[i].name, name, 16) != 0) continue;
        out.pix = reinterpret_cast<const uint16_t *>(data + entries[i].pix);
        out.mask = entries[i].mask ? data + entries[i].mask : nullptr;
        out.w = entries[i].w;
        out.h = entries[i].h;
        return true;
    }
    ESP_LOGE(TAG, "sprite missing: %s", name);
    return false;
}

}  // namespace

/* ------------------------------------------------------------------------- */
/* Math                                                                      */
/* ------------------------------------------------------------------------- */

float fsin(float degrees)
{
    const int index = int(degrees * (1024.0f / 360.0f));
    return s_sin[index & 1023];
}

float fcos(float degrees) { return fsin(degrees + 90.0f); }

float aim_at(const Game &g, float x, float y)
{
    return atan2f(g.player.y - y, g.player.x - x) * (180.0f / 3.14159265f);
}

/* ------------------------------------------------------------------------- */
/* Init / pack                                                               */
/* ------------------------------------------------------------------------- */

bool game_init(const uint8_t *pack, size_t pack_size)
{
    for (int i = 0; i < 1024; ++i) {
        s_sin[i] = sinf(float(i) * (2.0f * 3.14159265f / 1024.0f));
    }
    if (s_game != nullptr) return true;
    if (pack == nullptr || pack_size < 32 || memcmp(pack, "DMPK", 4) != 0) {
        ESP_LOGE(TAG, "invalid pack");
        return false;
    }
    const uint16_t version = uint16_t(pack[4] | (pack[5] << 8));
    const uint16_t count = uint16_t(pack[6] | (pack[7] << 8));
    const uint32_t total = uint32_t(pack[8]) | (uint32_t(pack[9]) << 8) |
                           (uint32_t(pack[10]) << 16) | (uint32_t(pack[11]) << 24);
    const uint32_t font_offset = uint32_t(pack[12]) | (uint32_t(pack[13]) << 8) |
                                 (uint32_t(pack[14]) << 16) |
                                 (uint32_t(pack[15]) << 24);
    if (version != 1 || count == 0 || total > pack_size ||
        font_offset + 7 > pack_size) {
        ESP_LOGE(TAG, "pack header invalid v%u n%u", version, count);
        return false;
    }
    const PackEntryRaw *entries =
        reinterpret_cast<const PackEntryRaw *>(pack + 24);
    if (24 + size_t(count) * sizeof(PackEntryRaw) > pack_size) return false;

    void *storage = heap_caps_calloc(1, sizeof(Game), MALLOC_CAP_SPIRAM);
    if (storage == nullptr) {
        ESP_LOGE(TAG, "out of PSRAM for game state");
        return false;
    }
    s_game = new (storage) Game();
    Game &g = *s_game;
    Assets &a = g.assets;

    bool ok = true;
    for (int i = 0; i < 8; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "b8_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.b8[i]);
        snprintf(name, sizeof(name), "b16_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.b16[i]);
        snprintf(name, sizeof(name), "br_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.br[i]);
        snprintf(name, sizeof(name), "bo_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.bo[i]);
        snprintf(name, sizeof(name), "bg_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.bg[i]);
        snprintf(name, sizeof(name), "fairy_blue%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.fairy_blue[i]);
        snprintf(name, sizeof(name), "fairy_red%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.fairy_red[i]);
        snprintf(name, sizeof(name), "fairy_yel%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.fairy_yel[i]);
    }
    for (int i = 0; i < 6; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "bk_%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.bk[i]);
    }
    for (int i = 0; i < 9; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "boss%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.boss[i]);
    }
    for (int i = 0; i < 4; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "eff_ring%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.eff_ring[i]);
    }
    for (int i = 0; i < 4; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "pl%d", i);
        ok &= load_sprite(g, pack, entries, count, name, a.pl[i]);
    }
    ok &= load_sprite(g, pack, entries, count, "item_point", a.item_point);
    ok &= load_sprite(g, pack, entries, count, "item_power", a.item_power);
    ok &= load_sprite(g, pack, entries, count, "item_big", a.item_big);
    ok &= load_sprite(g, pack, entries, count, "eff_magic", a.eff_magic);
    ok &= load_sprite(g, pack, entries, count, "logo", a.logo);
    ok &= load_sprite(g, pack, entries, count, "bg", a.bg_screen);

    uint16_t glyph_count = uint16_t(pack[font_offset] | (pack[font_offset + 1] << 8));
    uint16_t glyph_w = uint16_t(pack[font_offset + 2] | (pack[font_offset + 3] << 8));
    uint16_t glyph_h = uint16_t(pack[font_offset + 4] | (pack[font_offset + 5] << 8));
    const uint8_t first = pack[font_offset + 6];
    if (glyph_count == 0 || glyph_w == 0 || glyph_h == 0 ||
        font_offset + 7 + size_t(glyph_count) * glyph_w * glyph_h > pack_size) {
        ok = false;
    } else {
        a.font.glyphs = pack + font_offset + 7;
        a.font.count = glyph_count;
        a.font.w = uint8_t(glyph_w);
        a.font.h = uint8_t(glyph_h);
        a.font.first = first;
    }
    a.valid = ok;
    if (!ok) {
        ESP_LOGE(TAG, "pack content incomplete");
        return false;
    }
    // The sprite pack is mapped from flash. Streaming the 423 KB background
    // out of XIP every frame costs more than the rest of the renderer put
    // together, so materialise it (and the semi-transparent HUD bands) in
    // PSRAM once at start-up.
    {
        const size_t bg_bytes = size_t(kScreenW) * kScreenH * 2;
        uint16_t *bg = static_cast<uint16_t *>(
            heap_caps_malloc(bg_bytes, MALLOC_CAP_SPIRAM));
        if (bg == nullptr) {
            ESP_LOGE(TAG, "no PSRAM for background");
            return false;
        }
        memcpy(bg, a.bg_screen.pix, bg_bytes);
        a.bg_ram = bg;
        a.bg_screen.pix = bg;

        const int top_rows = 42;
        const int bottom_rows = 30;
        uint16_t *top = static_cast<uint16_t *>(
            heap_caps_malloc(size_t(kScreenW) * top_rows * 2, MALLOC_CAP_SPIRAM));
        uint16_t *bottom = static_cast<uint16_t *>(
            heap_caps_malloc(size_t(kScreenW) * bottom_rows * 2, MALLOC_CAP_SPIRAM));
        if (top == nullptr || bottom == nullptr) {
            ESP_LOGE(TAG, "no PSRAM for HUD bands");
            return false;
        }
        memcpy(top, bg, size_t(kScreenW) * top_rows * 2);
        memcpy(bottom, bg + size_t(kScreenH - bottom_rows) * kScreenW,
               size_t(kScreenW) * bottom_rows * 2);
        gfx_bind(top);
        gfx_fill_blend(0, 0, kScreenW, top_rows, C_BLACK, 150);
        gfx_bind(bottom);
        gfx_fill_blend(0, 0, kScreenW, bottom_rows, C_BLACK, 170);
        a.hud_top.pix = top;
        a.hud_top.w = kScreenW;
        a.hud_top.h = top_rows;
        a.hud_bottom.pix = bottom;
        a.hud_bottom.w = kScreenW;
        a.hud_bottom.h = bottom_rows;
        gfx_bind(nullptr);
    }
    s_game->high_score = 0;
    game_reset_to_title();
    ESP_LOGI(TAG, "pack ready: %u sprites, font %ux%u", unsigned(count),
             unsigned(glyph_w), unsigned(glyph_h));
    return true;
}

Game &game() { return *s_game; }

void game_set_high_score(uint32_t value) { s_game->high_score = value; }

bool game_exit_requested()
{
    if (s_game == nullptr) return false;
    if (s_game->exit_requested) {
        s_game->exit_requested = false;
        return true;
    }
    return false;
}

void game_set_autoplay(bool on)
{
    if (s_game == nullptr) return;
    s_game->autoplay = on;
    if (on) game_start_stage();
}

/* ------------------------------------------------------------------------- */
/* Spawning helpers                                                          */
/* ------------------------------------------------------------------------- */

void add_bullet_ex(Game &g, float x, float y, float angle, float speed,
                   float curve, float accel, const Sprite *spr, uint8_t radius,
                   uint8_t flags, uint8_t life)
{
    if (g.bullet_count >= kMaxBullets) return;
    Bullet &b = g.bullets[g.bullet_count++];
    b.x = x;
    b.y = y;
    b.angle = angle;
    b.speed = speed;
    b.vx = fcos(angle) * speed;
    b.vy = fsin(angle) * speed;
    b.curve = curve;
    b.accel = accel;
    b.spr = spr;
    b.r = radius;
    b.flags = flags;
    b.life = life;
    b.alive = 1;
}

void add_bullet(Game &g, float x, float y, float angle, float speed,
                const Sprite *spr, uint8_t radius, uint8_t flags)
{
    add_bullet_ex(g, x, y, angle, speed, 0.0f, 0.0f, spr, radius, flags, 0);
}

void ring_bullets(Game &g, float x, float y, int count, float speed,
                  float offset, const Sprite *spr, uint8_t radius)
{
    if (count <= 0) return;
    const float step = 360.0f / float(count);
    for (int i = 0; i < count; ++i) {
        add_bullet(g, x, y, offset + step * float(i), speed, spr, radius,
                   BF_GRAZE);
    }
}

void fan_bullets(Game &g, float x, float y, float aim, int count, float spread,
                 float speed, const Sprite *spr, uint8_t radius)
{
    if (count <= 0) return;
    const float start = aim - spread * 0.5f * float(count - 1);
    for (int i = 0; i < count; ++i) {
        add_bullet(g, x, y, start + spread * float(i), speed, spr, radius,
                   BF_GRAZE);
    }
}

Enemy *spawn_enemy(Game &g, const Sprite *frames, int frame_count,
                   float x, float y, float vx, float vy, int hp, int pattern,
                   float stop_y, int score)
{
    for (int i = 0; i < kMaxEnemies; ++i) {
        Enemy &e = g.enemies[i];
        if (e.alive) continue;
        memset(&e, 0, sizeof(e));
        e.x = x;
        e.base_x = x;
        e.y = y;
        e.vx = vx;
        e.vy = vy;
        e.hp = hp;
        e.maxhp = hp;
        e.frames = frames;
        e.frame_count = frame_count;
        e.pattern = pattern;
        e.stop_y = stop_y;
        e.score = score;
        e.state = stop_y > y ? 0 : 1;
        e.alive = 1;
        e.hit_r = 15;
        return &e;
    }
    return nullptr;
}

Enemy *spawn_boss(Game &g, float x, float y, int hp)
{
    Enemy *e = spawn_enemy(g, g.assets.boss, 9, x, y, 0, 1.0f, hp, P_BOSS,
                           105.0f, 100000);
    if (e == nullptr) return nullptr;
    e->boss = 1;
    e->hit_r = 26;
    e->maxhp = hp;
    e->hp = kBossHp[0];
    e->phase = 0;
    e->phase_timer = 0;
    g.boss_alive = 1;
    return e;
}

Enemy *find_boss(Game &g)
{
    for (int i = 0; i < kMaxEnemies; ++i) {
        if (g.enemies[i].alive && g.enemies[i].boss) return &g.enemies[i];
    }
    return nullptr;
}

void spawn_item(Game &g, float x, float y, int kind)
{
    for (int i = 0; i < kMaxItems; ++i) {
        Item &it = g.items[i];
        if (it.alive) continue;
        memset(&it, 0, sizeof(it));
        it.x = x;
        it.y = y;
        it.vx = (float((i * 2654435761u) % 200) - 100.0f) * 0.005f;
        it.vy = -1.2f - float((i * 7) % 5) * 0.05f;
        it.kind = uint8_t(kind);
        it.spr = kind == 0 ? &g.assets.item_point : &g.assets.item_power;
        it.alive = 1;
        return;
    }
}

void spawn_burst(Game &g, float x, float y, uint16_t color, int count,
                 float speed)
{
    for (int i = 0; i < count; ++i) {
        for (int p = 0; p < kMaxParticles; ++p) {
            Particle &pt = g.particles[p];
            if (pt.life > 0) continue;
            const float angle = float((i * 47 + p * 13) % 360);
            const float s = speed * (0.4f + float((p * 29) % 100) / 160.0f);
            pt.x = x;
            pt.y = y;
            pt.vx = fcos(angle) * s;
            pt.vy = fsin(angle) * s;
            pt.max_life = 18 + int((p * 17) % 14);
            pt.life = pt.max_life;
            pt.color = color;
            pt.size = uint8_t(2 + (p % 3));
            pt.add = 1;
            break;
        }
    }
}

void set_banner(Game &g, const char *top, const char *bottom, int frames)
{
    g.banner_top = top;
    g.banner_bottom = bottom;
    g.banner_timer = frames;
}

void clear_enemy_bullets(Game &g, bool into_items)
{
    int converted = 0;
    for (int i = 0; i < g.bullet_count; ++i) {
        Bullet &b = g.bullets[i];
        if (into_items && (converted++ % 9) == 0) {
            spawn_item(g, b.x, b.y, 0);
        }
        if ((i & 3) == 0) {
            spawn_burst(g, b.x, b.y, C_YELLOW, 1, 1.5f);
        }
    }
    g.bullet_count = 0;
}

/* ------------------------------------------------------------------------- */
/* Reset                                                                     */
/* ------------------------------------------------------------------------- */

void game_reset_to_title()
{
    Game &g = *s_game;
    g.mode = Mode::Title;
    g.title_frame = 0;
    g.bullet_count = 0;
    g.shot_count = 0;
    memset(g.enemies, 0, sizeof(g.enemies));
    memset(g.items, 0, sizeof(g.items));
    memset(g.particles, 0, sizeof(g.particles));
    g.boss_alive = 0;
    g.midboss_alive = 0;
    g.flash_timer = 0;
    g.stage_phase = 0;
    g.phase_frame = 0;
    g.frame = 0;
    g.banner_timer = 0;
    g.spell_timer = 0;
    g.spell_name = nullptr;
    g.dragging = false;
    g.player.focus = false;
}

void game_start_stage()
{
    Game &g = *s_game;
    game_reset_to_title();
    g.mode = Mode::Playing;
    g.score = 0;
    g.frame = 0;
    g.stage_phase = 0;
    g.phase_frame = 0;
    g.player.x = 230.0f;
    g.player.y = 400.0f;
    g.player.lives = 3;
    g.player.bombs = 3;
    g.player.power = 0;
    g.player.graze = 0;
    g.player.invuln = 120;
    g.player.shot_timer = 0;
    g.player.anim_timer = 0;
    g.player.death_timer = 0;
    const StageSegment &seg = kStage1Segments[0];
    set_banner(g, seg.banner_top, seg.banner_bottom, 150);
    ESP_LOGI(TAG, "stage start");
}

/* ------------------------------------------------------------------------- */
/* Player                                                                    */
/* ------------------------------------------------------------------------- */

namespace {

void fire_player_shots(Game &g)
{
    if (g.shot_count + 3 > kMaxShots) return;
    const int shots = g.player.power >= 64 ? 3 : 2;
    g.sfx_seq[SFX_SHOT]++;
    for (int i = 0; i < shots; ++i) {
        Shot &s = g.shots[g.shot_count++];
        s.x = g.player.x + (i - (shots - 1) * 0.5f) * 11.0f;
        s.y = g.player.y - 18.0f;
        s.vy = -15.0f;
        s.dmg = 2 + g.player.power / 48;
    }
}

void player_bomb(Game &g)
{
    if (g.player.bombs <= 0 || g.player.death_timer > 0) return;
    g.player.bombs--;
    g.player.invuln = 200;
    g.flash_timer = 12;
    g.sfx_seq[SFX_BOMB]++;
    clear_enemy_bullets(g, true);
    for (int i = 0; i < kMaxEnemies; ++i) {
        Enemy &e = g.enemies[i];
        if (!e.alive) continue;
        e.hp -= 160;
        e.flash = 6;
    }
    spawn_burst(g, g.player.x, g.player.y, C_CYAN, 18, 7.0f);
}

void kill_player(Game &g)
{
    if (g.player.invuln > 0 || g.player.death_timer > 0) return;
    spawn_burst(g, g.player.x, g.player.y, C_RED, 14, 5.0f);
    g.sfx_seq[SFX_PLAYER_DEATH]++;
    g.player.lives--;
    g.player.bombs = 3;
    g.player.power = g.player.power > 32 ? g.player.power - 32 : 0;
    g.player.invuln = 220;
    g.player.death_timer = 28;
    g.player.focus = false;
    clear_enemy_bullets(g, true);
    g.player.x = 230.0f;
    g.player.y = 400.0f;
    if (g.player.lives < 0) {
        g.mode = Mode::GameOver;
        g.gameover_frame = 0;
        if (g.score > g.high_score) g.high_score = g.score;
    }
}

void update_player(Game &g)
{
    Player &p = g.player;
    if (p.invuln > 0) p.invuln--;
    if (p.death_timer > 0) p.death_timer--;
    if (p.power > 128) p.power = 128;

    if (g.autoplay) {
        g.autoplay_t++;
        const int t = g.autoplay_t;
        p.x = 230.0f + 120.0f * fsin(float(t) * 1.7f);
        p.y = 360.0f + 60.0f * fsin(float(t) * 2.3f + 40.0f);
        p.invuln = 2;
    } else {
        p.x = clampf(p.x, 14.0f, kScreenW - 14.0f);
        p.y = clampf(p.y, 56.0f, kScreenH - 14.0f);
    }

    p.shot_timer++;
    p.anim_timer++;
    if (p.shot_timer >= 4) {
        p.shot_timer = 0;
        if (p.death_timer == 0) fire_player_shots(g);
    }
    for (int i = 0; i < g.shot_count; ++i) {
        Shot &s = g.shots[i];
        s.y += s.vy;
    }
    int dst = 0;
    for (int i = 0; i < g.shot_count; ++i) {
        if (g.shots[i].y < -20.0f) continue;
        if (dst != i) g.shots[dst] = g.shots[i];
        ++dst;
    }
    g.shot_count = dst;
}

}  // namespace

/* ------------------------------------------------------------------------- */
/* Enemy patterns                                                            */
/* ------------------------------------------------------------------------- */

void enemy_fire(Game &g, Enemy &e)
{
    const Sprite *spr16 = g.assets.b16;
    const Sprite *rice = g.assets.br;
    const Sprite *small = g.assets.b8;
    switch (e.pattern) {
        case P_AIM3:
            if (e.t % 70 == 30) {
                fan_bullets(g, e.x, e.y, aim_at(g, e.x, e.y), 3, 13.0f, 2.4f,
                            &spr16[2], 4);
            }
            break;
        case P_RING:
            if (e.t == 40 || e.t % 120 == 0) {
                ring_bullets(g, e.x, e.y, 12, 1.7f, float(e.t * 13), &spr16[4],
                             4);
            }
            break;
        case P_RICE:
            if (e.t % 55 == 10) {
                const float aim = aim_at(g, e.x, e.y);
                add_bullet(g, e.x, e.y, aim - 4.0f, 3.4f, &rice[1], 3,
                           BF_GRAZE);
                add_bullet(g, e.x, e.y, aim + 4.0f, 3.4f, &rice[1], 3,
                           BF_GRAZE);
            }
            break;
        case P_SPIRAL:
            if (e.t % 7 == 0) {
                add_bullet(g, e.x, e.y, float(e.t) * 16.0f + e.wave_phase, 2.0f,
                           &small[3], 3, BF_GRAZE);
            }
            break;
        case P_MIDBOSS:
            if (e.t % 90 == 20) {
                ring_bullets(g, e.x, e.y, 14, 1.8f, float(e.t * 7), &spr16[5],
                             4);
            }
            if (e.t % 45 == 0) {
                fan_bullets(g, e.x, e.y, aim_at(g, e.x, e.y), 3, 16.0f, 2.6f,
                            &rice[0], 3);
            }
            break;
        default:
            break;
    }
}

namespace {

void boss_fire(Game &g, Enemy &e)
{
    const int t = e.phase_timer;
    const Sprite *b16 = g.assets.b16;
    const Sprite *big = g.assets.bg;
    const Sprite *rice = g.assets.br;
    const Sprite *small = g.assets.b8;
    switch (e.phase) {
        case 0:
            if (t % 46 == 20) {
                fan_bullets(g, e.x, e.y, aim_at(g, e.x, e.y), 5, 9.0f, 2.3f,
                            &b16[5], 4);
            }
            if (t % 120 == 0) {
                ring_bullets(g, e.x, e.y, 24, 1.5f, float(t * 5), &b16[7], 4);
            }
            break;
        case 1:
            if (t % 72 == 0) {
                ring_bullets(g, e.x, e.y, 16, 1.35f, float(t * 11), &big[3], 6);
                ring_bullets(g, e.x, e.y, 16, 2.2f, float(t * 11) + 15.0f,
                             &b16[3], 4);
            }
            if (t % 26 == 8) {
                fan_bullets(g, e.x, e.y, aim_at(g, e.x, e.y), 3, 7.0f, 2.7f,
                            &rice[3], 3);
            }
            break;
        case 2:
            if (t % 6 == 0) {
                for (int k = 0; k < 3; ++k) {
                    add_bullet_ex(g, e.x, e.y, float(t) * 4.2f + float(k) * 120.0f,
                                  1.7f, (k == 1 ? 0.55f : -0.55f), 0.0f,
                                  &b16[6], 4, BF_GRAZE, 0);
                }
            }
            if (t % 120 == 60) {
                ring_bullets(g, e.x, e.y, 20, 1.9f, float(t * 3), &small[2], 3);
            }
            break;
        default:
            if (t % 95 == 0) {
                ring_bullets(g, e.x, e.y, 24, 1.45f, float(t * 9), &b16[2], 4);
                ring_bullets(g, e.x, e.y, 24, 2.05f, float(t * 9) + 9.0f,
                             &b16[6], 4);
            }
            if (t % 32 == 16) {
                fan_bullets(g, e.x, e.y, aim_at(g, e.x, e.y), 3, 11.0f, 3.1f,
                            &rice[2], 3);
            }
            break;
    }
}

void boss_advance(Game &g, Enemy &e)
{
    clear_enemy_bullets(g, true);
    e.phase++;
    e.phase_timer = 0;
    spawn_burst(g, e.x, e.y, C_MAGENTA, 20, 6.0f);
    if (e.phase >= 4) {
        spawn_burst(g, e.x, e.y, C_WHITE, 40, 9.0f);
        e.alive = 0;
        g.boss_alive = 0;
        g.score += 200000;
        for (int i = 0; i < 14; ++i) spawn_item(g, e.x, e.y, i % 3 == 0 ? 1 : 0);
        set_banner(g, "BOSS DOWN", nullptr, 120);
        return;
    }
    e.hp = kBossHp[e.phase];
    e.maxhp = e.hp;
    g.sfx_seq[SFX_SPELL]++;
    g.spell_name = kBossSpell[e.phase];
    g.spell_timer = 260;
    ESP_LOGI(TAG, "boss phase %u", unsigned(e.phase));
}

void update_boss(Game &g, Enemy &e)
{
    e.phase_timer++;
    const float t = float(e.phase_timer);
    e.x = 230.0f + 105.0f * fsin(t * 0.55f);
    e.y = 112.0f + 16.0f * fsin(t * 0.9f);
    boss_fire(g, e);
    if (e.hp <= 0 || e.phase_timer > kBossTime[e.phase]) {
        boss_advance(g, e);
    }
}

void update_enemies(Game &g)
{
    for (int i = 0; i < kMaxEnemies; ++i) {
        Enemy &e = g.enemies[i];
        if (!e.alive) continue;
        e.t++;
        e.frame_timer++;
        if (e.flash > 0) e.flash--;

        if (e.state == 0) {
            e.x += e.vx;
            e.y += e.vy;
            if (e.y >= e.stop_y) {
                e.y = e.stop_y;
                e.base_x = e.x;
                e.state = 1;
                e.vx = 0;
                e.vy = 0;
            }
        } else if (e.state == 1) {
            if (e.boss) {
                update_boss(g, e);
            } else {
                if (e.amp != 0.0f) {
                    e.x = e.base_x + e.amp * fsin(e.wave_phase + e.freq * float(e.t));
                } else {
                    e.x += e.vx;
                    e.y += e.vy;
                }
                enemy_fire(g, e);
                // Ordinary fairies eventually leave so waves do not pile up.
                if (e.t > 480) {
                    e.state = 2;
                    e.vy = 1.8f;
                }
            }
        } else {
            e.y += e.vy;
        }
        if (!e.alive) continue;
        if (!e.boss && (e.y > kScreenH + 60.0f || e.y < -140.0f ||
                        e.x < -80.0f || e.x > kScreenW + 80.0f)) {
            e.alive = 0;
        }
        if (e.hp <= 0 && e.alive) {
            if (e.boss) {
                boss_advance(g, e);
            } else {
                spawn_burst(g, e.x, e.y, C_ORANGE, 6, 3.2f);
                g.sfx_seq[SFX_ENEMY_DEATH]++;
                g.score += uint32_t(e.score);
                for (int k = 0; k < 2; ++k) spawn_item(g, e.x, e.y, k == 0 ? 0 : 1);
                e.alive = 0;
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Bullets                                                                   */
/* ------------------------------------------------------------------------- */

void update_bullets(Game &g)
{
    Player &p = g.player;
    for (int i = 0; i < g.bullet_count;) {
        Bullet &b = g.bullets[i];
        if (b.curve != 0.0f) {
            b.angle += b.curve;
            b.vx = fcos(b.angle) * b.speed;
            b.vy = fsin(b.angle) * b.speed;
        } else if (b.accel != 0.0f) {
            b.speed += b.accel;
            b.vx = fcos(b.angle) * b.speed;
            b.vy = fsin(b.angle) * b.speed;
        }
        b.x += b.vx;
        b.y += b.vy;
        if (b.life > 0 && --b.life == 0) {
            g.bullets[i] = g.bullets[--g.bullet_count];
            continue;
        }
        if (b.x < -40.0f || b.x > kScreenW + 40.0f || b.y < -60.0f ||
            b.y > kScreenH + 40.0f) {
            g.bullets[i] = g.bullets[--g.bullet_count];
            continue;
        }
        if (p.death_timer == 0) {
            const float dx = b.x - p.x;
            const float dy = b.y - p.y;
            const float dist2 = length2(dx, dy);
            const float hit_r = float(b.r) + 3.0f;
            if (dist2 < hit_r * hit_r) {
                // Dying clears the whole field, so the dense array is no
                // longer valid here.
                kill_player(g);
                return;
            }
            if ((b.flags & BF_GRAZE) && !(b.flags & BF_GRAZED)) {
                if (dist2 < 26.0f * 26.0f) {
                    b.flags |= BF_GRAZED;
                    p.graze++;
                    g.score += 120;
                    g.sfx_seq[SFX_GRAZE]++;
                }
            }
        }
        ++i;
    }
}

void update_shots(Game &g)
{
    for (int i = 0; i < g.shot_count; ++i) {
        Shot &s = g.shots[i];
        for (int j = 0; j < kMaxEnemies; ++j) {
            Enemy &e = g.enemies[j];
            if (!e.alive) continue;
            const float dx = e.x - s.x;
            const float dy = e.y - s.y;
            const float r = float(e.hit_r) + 6.0f;
            if (length2(dx, dy) < r * r) {
                e.hp -= s.dmg;
                e.flash = 3;
                g.sfx_seq[SFX_HIT]++;
                s.y = -100.0f;
                break;
            }
        }
    }
    int dst = 0;
    for (int i = 0; i < g.shot_count; ++i) {
        if (g.shots[i].y < -20.0f) continue;
        if (dst != i) g.shots[dst] = g.shots[i];
        ++dst;
    }
    g.shot_count = dst;
}

void update_items(Game &g)
{
    for (int i = 0; i < kMaxItems; ++i) {
        Item &it = g.items[i];
        if (!it.alive) continue;
        it.t++;
        const bool collect = g.player.y < 150.0f || g.player.death_timer > 0;
        if (collect) {
            const float dx = g.player.x - it.x;
            const float dy = g.player.y - it.y;
            const float dist = sqrtf(dx * dx + dy * dy) + 0.001f;
            it.x += dx / dist * 7.0f;
            it.y += dy / dist * 7.0f;
        } else {
            it.vy += 0.045f;
            if (it.vy > 2.4f) it.vy = 2.4f;
            it.x += it.vx;
            it.y += it.vy;
        }
        const float dx = it.x - g.player.x;
        const float dy = it.y - g.player.y;
        if (length2(dx, dy) < 22.0f * 22.0f) {
            it.alive = 0;
            if (it.kind == 0) {
                g.score += 1200;
                g.sfx_seq[SFX_ITEM]++;
            } else {
                g.player.power += it.kind == 2 ? 8 : 1;
                g.sfx_seq[SFX_POWER]++;
                if (g.player.power > 128) g.player.power = 128;
                g.score += 200;
            }
            continue;
        }
        if (it.y > kScreenH + 20.0f) it.alive = 0;
    }
}

void update_particles(Game &g)
{
    for (int i = 0; i < kMaxParticles; ++i) {
        Particle &p = g.particles[i];
        if (p.life <= 0) continue;
        p.life--;
        p.x += p.vx;
        p.y += p.vy;
        p.vx *= 0.96f;
        p.vy *= 0.96f;
    }
}

/* ------------------------------------------------------------------------- */
/* Stage / mode handling                                                     */
/* ------------------------------------------------------------------------- */

void advance_stage(Game &g)
{
    if (g.stage_phase >= kStage1SegmentCount) {
        if (g.mode == Mode::Playing) {
            g.mode = Mode::Clear;
            g.clear_frame = 0;
            if (g.score > g.high_score) g.high_score = g.score;
        }
        return;
    }
    const StageSegment &seg = kStage1Segments[g.stage_phase];
    if (seg.tick(g, g.phase_frame)) {
        g.stage_phase++;
        g.phase_frame = 0;
        if (g.stage_phase < kStage1SegmentCount) {
            const StageSegment &next = kStage1Segments[g.stage_phase];
            if (next.banner_top != nullptr) {
                set_banner(g, next.banner_top, next.banner_bottom, 140);
            }
        }
    } else {
        g.phase_frame++;
    }
}

}  // namespace

/* ------------------------------------------------------------------------- */
/* Input                                                                     */
/* ------------------------------------------------------------------------- */

namespace {

constexpr float kBtnBombX = 58.0f;
constexpr float kBtnBombY = 392.0f;
constexpr float kBtnSlowX = 402.0f;
constexpr float kBtnSlowY = 392.0f;
constexpr float kBtnR = 42.0f;

inline bool on_button(float x, float y, float bx, float by)
{
    return length2(x - bx, y - by) < kBtnR * kBtnR;
}

void handle_input(Game &g, const Input &in)
{
    if (g.mode == Mode::Title) {
        if (in.pressed) game_start_stage();
        return;
    }
    if (g.mode == Mode::GameOver) {
        g.gameover_frame++;
        if (in.pressed && g.gameover_frame > 40) {
            game_start_stage();
        }
        return;
    }
    if (g.mode == Mode::Clear) {
        g.clear_frame++;
        if (in.pressed && g.clear_frame > 60) game_reset_to_title();
        return;
    }
    if (g.mode == Mode::Paused) {
        if (in.pressed) {
            if (length2(in.x - 230.0f, in.y - 280.0f) < 100.0f * 28.0f) {
                g.mode = Mode::Playing;
            } else if (length2(in.x - 230.0f, in.y - 350.0f) < 100.0f * 28.0f) {
                g.exit_requested = true;
            }
        }
        return;
    }

    // Playing
    if (in.pause_pressed || (in.pressed && in.y < 44.0f && in.x > 380.0f)) {
        g.mode = Mode::Paused;
        g.dragging = false;
        return;
    }
    if (in.pressed) {
        if (on_button(in.x, in.y, kBtnBombX, kBtnBombY)) {
            player_bomb(g);
            g.dragging = false;
            return;
        }
        if (on_button(in.x, in.y, kBtnSlowX, kBtnSlowY)) {
            g.player.focus = !g.player.focus;
            g.dragging = false;
            return;
        }
        g.dragging = true;
        g.touch_x = in.x;
        g.touch_y = in.y;
    }
    if (in.touch_down && g.dragging && !g.autoplay) {
        const float scale = g.player.focus ? 0.45f : 1.0f;
        g.player.x += (in.x - g.touch_x) * scale;
        g.player.y += (in.y - g.touch_y) * scale;
        g.touch_x = in.x;
        g.touch_y = in.y;
    }
    if (in.released) g.dragging = false;
}

}  // namespace

/* ------------------------------------------------------------------------- */
/* Update                                                                    */
/* ------------------------------------------------------------------------- */

void game_update(const Input &input)
{
    if (s_game == nullptr) return;
    Game &g = *s_game;
    handle_input(g, input);

    switch (g.mode) {
        case Mode::Title:
            g.title_frame++;
            break;
        case Mode::Playing:
            g.frame++;
            update_player(g);
            update_enemies(g);
            update_bullets(g);
            update_shots(g);
            update_items(g);
            update_particles(g);
            if (g.mode == Mode::Playing) advance_stage(g);
            if (g.flash_timer > 0) g.flash_timer--;
            if (g.banner_timer > 0) g.banner_timer--;
            if (g.spell_timer > 0) g.spell_timer--;
            if (g.frame % 30 == 0 && g.score > g.high_score) {
                g.high_score = g.score;
            }
            break;
        case Mode::Paused:
            break;
        case Mode::GameOver:
            update_particles(g);
            break;
        case Mode::Clear:
            update_particles(g);
            break;
    }
}

/* ------------------------------------------------------------------------- */
/* Rendering                                                                 */
/* ------------------------------------------------------------------------- */

namespace {

void draw_hud(Game &g)
{
    const Font &font = g.assets.font;
    char buffer[64];

    gfx_text(font, "SCORE", 8, 3, C_GRAY);
    snprintf(buffer, sizeof(buffer), "%08u", unsigned(g.score));
    gfx_text(font, buffer, 8, 18, C_WHITE);

    gfx_text(font, "HI", 250, 3, C_GRAY);
    snprintf(buffer, sizeof(buffer), "%08u", unsigned(g.high_score));
    gfx_text(font, buffer, 250, 18, C_WHITE);

    // right side status (two rows)
    snprintf(buffer, sizeof(buffer), "LIFE %d", g.player.lives);
    gfx_text(font, buffer, 356, 3, g.player.lives > 0 ? C_GREEN : C_RED);
    snprintf(buffer, sizeof(buffer), "BOMB %d", g.player.bombs);
    gfx_text(font, buffer, 356, 18, C_CYAN);

    // bottom status bar / touch buttons
    if (g.mode == Mode::Playing || g.mode == Mode::Paused) {
        snprintf(buffer, sizeof(buffer), "POWER %d%%", g.player.power * 100 / 128);
        gfx_text(font, buffer, 8, kScreenH - 22, C_YELLOW);
        snprintf(buffer, sizeof(buffer), "GRAZE %d", g.player.graze);
        gfx_text(font, buffer, 150, kScreenH - 22, C_PURPLE);
        snprintf(buffer, sizeof(buffer), "%d FPS", g.fps_display);
        gfx_text(font, buffer, kScreenW - 8 - 6 * 8, kScreenH - 22,
                 g.fps_display >= 30 ? C_GREEN : C_RED);
    }

    if (g.mode == Mode::Playing) {
        // bomb button
        gfx_fill_blend(int(kBtnBombX) - 30, int(kBtnBombY) - 30, 60, 60, C_BLACK,
                       120);
        gfx_text_center(font, "BOMB", int(kBtnBombX), int(kBtnBombY) - 7, C_CYAN);
        // slow/focus button
        gfx_fill_blend(int(kBtnSlowX) - 30, int(kBtnSlowY) - 30, 60, 60, C_BLACK,
                       120);
        gfx_text_center(font, g.player.focus ? "FAST" : "SLOW", int(kBtnSlowX),
                        int(kBtnSlowY) - 7, g.player.focus ? C_YELLOW : C_WHITE);
    }

    // Boss gauge
    Enemy *boss = find_boss(g);
    if (boss != nullptr && boss->alive) {
        const int x = 40, y = 48, w = kScreenW - 80, h = 8;
        gfx_fill(x - 2, y - 2, w + 4, h + 4, COL(40, 20, 30));
        int fill = int(float(w) * float(boss->hp) / float(boss->maxhp));
        fill = fill < 0 ? 0 : (fill > w ? w : fill);
        gfx_fill(x, y, fill, h, C_RED);
        const char *name = kBossSpell[boss->phase < 4 ? boss->phase : 0];
        gfx_text_center(font, name, kScreenW / 2, y + 14, C_WHITE);
    }
    if (g.spell_timer > 0 && g.spell_name != nullptr) {
        gfx_text_center(font, g.spell_name, kScreenW / 2, 120, C_MAGENTA, 1);
    }
}

void draw_banner(Game &g)
{
    if (g.banner_timer <= 0) return;
    if (g.banner_top != nullptr) {
        gfx_text_center(g.assets.font, g.banner_top, kScreenW / 2, 150, C_WHITE,
                        2);
    }
    if (g.banner_bottom != nullptr) {
        gfx_text_center(g.assets.font, g.banner_bottom, kScreenW / 2, 190, C_GRAY,
                        1);
    }
}

void draw_player(Game &g)
{
    const Player &p = g.player;
    const bool blink = p.invuln > 0 && ((g.frame / 3) & 1) != 0;
    const int frame = (p.anim_timer / 6) & 3;
    const Sprite &spr = g.assets.pl[frame];
    if (!blink) {
        gfx_blit(spr, int(p.x) - spr.w / 2, int(p.y) - spr.h / 2 - 6);
    }
    // hitbox
    gfx_fill(int(p.x) - 2, int(p.y) - 2, 4, 4, C_WHITE);
    gfx_fill(int(p.x) - 1, int(p.y) - 1, 2, 2, C_RED);
    if (p.focus) {
        gfx_fill_blend(int(p.x) - 10, int(p.y) - 10, 20, 20, C_WHITE, 40);
    }
}

void draw_title(Game &g)
{
    const Font &font = g.assets.font;
    gfx_blit(g.assets.bg_screen, 0, 0);
    gfx_fill_blend(0, 0, kScreenW, kScreenH, C_BLACK, 120);
    const Sprite &logo = g.assets.logo;
    gfx_blit_dim(logo, (kScreenW - logo.w) / 2, 40, 235);
    gfx_text_center(font, "TH08 TOUHOU EIYASHO", kScreenW / 2, 320, C_WHITE, 1);
    gfx_text_center(font, "SAKURA ENGINE", kScreenW / 2, 340, C_GRAY, 1);
    if ((g.title_frame / 30) % 2 == 0) {
        gfx_text_center(font, "TOUCH TO START", kScreenW / 2, 390, C_YELLOW, 2);
    }
    char buffer[48];
    snprintf(buffer, sizeof(buffer), "HI SCORE %08u", unsigned(g.high_score));
    gfx_text_center(font, buffer, kScreenW / 2, 430, C_GRAY, 1);
}

void draw_overlay_text(Game &g, const char *title, const char *hint)
{
    gfx_fill_blend(0, 0, kScreenW, kScreenH, C_BLACK, 170);
    gfx_text_center(g.assets.font, title, kScreenW / 2, 180, C_WHITE, 3);
    if (hint != nullptr) {
        gfx_text_center(g.assets.font, hint, kScreenW / 2, 260, C_GRAY, 1);
    }
}

}  // namespace

void game_render(uint16_t *framebuffer)
{
    if (s_game == nullptr) return;
    Game &g = *s_game;
    gfx_bind(framebuffer);

    if (g.mode == Mode::Title) {
        draw_title(g);
        return;
    }

    gfx_copy_rows(g.assets.bg_ram, 42, kScreenH - 30);

    // items
    for (int i = 0; i < kMaxItems; ++i) {
        const Item &it = g.items[i];
        if (!it.alive) continue;
        gfx_blit(*it.spr, int(it.x) - 8, int(it.y) - 8);
    }

    // enemies
    for (int i = 0; i < kMaxEnemies; ++i) {
        Enemy &e = g.enemies[i];
        if (!e.alive) continue;
        int frame = 0;
        if (e.frame_count > 1) frame = (e.frame_timer / 5) % e.frame_count;
        const Sprite &spr = e.frames[frame];
        gfx_blit(spr, int(e.x) - spr.w / 2, int(e.y) - spr.h / 2);
    }

    // player shots
    for (int i = 0; i < g.shot_count; ++i) {
        const Shot &s = g.shots[i];
        const Sprite &spr = g.assets.b8[7];
        gfx_blit(spr, int(s.x) - 4, int(s.y) - 4);
    }

    draw_player(g);

    // Enemy bullets, drawn in horizontal bands. Grouping by y keeps the
    // destination rows hot in cache even when hundreds of sprites overlap.
    constexpr int kBandH = 10;
    constexpr int kBands = (kScreenH + kBandH - 1) / kBandH;
    for (int band = 0; band < kBands; ++band) {
        const int y0 = band * kBandH;
        const int y1 = y0 + kBandH;
        for (int i = 0; i < g.bullet_count; ++i) {
            const Bullet &b = g.bullets[i];
            if (int(b.y) < y0 || int(b.y) >= y1) continue;
            const int x = int(b.x) - b.spr->w / 2;
            const int y = int(b.y) - b.spr->h / 2;
            if (b.flags & BF_ADD) {
                gfx_blit_add(*b.spr, x, y);
            } else {
                gfx_blit(*b.spr, x, y);
            }
        }
    }

    // particles
    for (int i = 0; i < kMaxParticles; ++i) {
        const Particle &p = g.particles[i];
        if (p.life <= 0) continue;
        const int size = p.size;
        if (p.add) {
            for (int dy = 0; dy < size; ++dy) {
                for (int dx = 0; dx < size; ++dx) {
                    gfx_add_px(int(p.x) + dx, int(p.y) + dy, p.color);
                }
            }
        } else {
            gfx_fill(int(p.x), int(p.y), size, size, p.color);
        }
    }

    if (g.flash_timer > 0) {
        // Cheap bomb flash: bright frame instead of a full-screen blend.
        const int inset = g.flash_timer * 3;
        gfx_fill(0, 0, kScreenW, inset > 24 ? 24 : inset, C_CYAN);
        gfx_fill(0, kScreenH - (inset > 24 ? 24 : inset), kScreenW,
                 inset > 24 ? 24 : inset, C_CYAN);
    }

    gfx_copy_strip(g.assets.hud_top.pix, kScreenW, 0, 42);
    gfx_copy_strip(g.assets.hud_bottom.pix, kScreenW, kScreenH - 30, 30);
    draw_hud(g);
    draw_banner(g);

    if (g.mode == Mode::Paused) {
        draw_overlay_text(g, "PAUSED", nullptr);
        gfx_fill_blend(130, 270, 200, 40, COL(40, 40, 48), 220);
        gfx_text_center(g.assets.font, "RESUME", kScreenW / 2, 281, C_WHITE, 2);
        gfx_fill_blend(130, 340, 200, 40, COL(48, 30, 30), 220);
        gfx_text_center(g.assets.font, "QUIT", kScreenW / 2, 351, C_RED, 2);
    } else if (g.mode == Mode::GameOver) {
        draw_overlay_text(g, "GAME OVER", "TOUCH TO RETRY");
        char buffer[48];
        snprintf(buffer, sizeof(buffer), "SCORE %08u", unsigned(g.score));
        gfx_text_center(g.assets.font, buffer, kScreenW / 2, 340, C_WHITE, 1);
    } else if (g.mode == Mode::Clear) {
        draw_overlay_text(g, "STAGE CLEAR", "TOUCH TO CONTINUE");
        char buffer[48];
        snprintf(buffer, sizeof(buffer), "SCORE %08u", unsigned(g.score));
        gfx_text_center(g.assets.font, buffer, kScreenW / 2, 340, C_WHITE, 1);
    }
}

const char *game_debug_summary(char *buffer, size_t size)
{
    if (s_game == nullptr) return "";
    Game &g = *s_game;
    const Enemy *boss = nullptr;
    for (int i = 0; i < kMaxEnemies; ++i) {
        if (g.enemies[i].alive && g.enemies[i].boss) boss = &g.enemies[i];
    }
    snprintf(buffer, size,
             "mode=%d frame=%d bullets=%d enemies=%d items=%d score=%u "
             "lives=%d bombs=%d power=%d graze=%d boss=%d phase=%d pframe=%d "
             "bhp=%d bphase=%d bt=%d",
             int(g.mode), g.frame, g.bullet_count, [] {
                 int n = 0;
                 for (int i = 0; i < kMaxEnemies; ++i) n += s_game->enemies[i].alive;
                 return n;
             }(), [] {
                 int n = 0;
                 for (int i = 0; i < kMaxItems; ++i) n += s_game->items[i].alive;
                 return n;
             }(), unsigned(g.score), g.player.lives, g.player.bombs,
             g.player.power, g.player.graze, g.boss_alive, g.stage_phase,
             g.phase_frame, boss != nullptr ? boss->hp : 0,
             boss != nullptr ? int(boss->phase) : -1,
             boss != nullptr ? boss->phase_timer : 0);
    return buffer;
}

}  // namespace dm
