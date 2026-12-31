/**
 * @file dm_game_internal.h
 * @brief Shared helpers between the engine core and the stage scripts.
 */
#pragma once

#include "dm_game.h"

namespace dm {

struct StageSegment {
    const char *banner_top;
    const char *banner_bottom;
    /** Called once per 60 Hz tick with the local segment time. */
    bool (*tick)(Game &g, int t);
};

extern const StageSegment kStage1Segments[];
extern const int kStage1SegmentCount;

/* Bullet helpers ---------------------------------------------------------- */
void add_bullet(Game &g, float x, float y, float angle, float speed,
                const Sprite *spr, uint8_t radius, uint8_t flags);
void add_bullet_ex(Game &g, float x, float y, float angle, float speed,
                   float curve, float accel, const Sprite *spr, uint8_t radius,
                   uint8_t flags, uint8_t life);
void ring_bullets(Game &g, float x, float y, int count, float speed, float offset,
                  const Sprite *spr, uint8_t radius);
void fan_bullets(Game &g, float x, float y, float aim, int count, float spread,
                 float speed, const Sprite *spr, uint8_t radius);
void clear_enemy_bullets(Game &g, bool into_items);

/* Entity helpers ---------------------------------------------------------- */
Enemy *spawn_enemy(Game &g, const Sprite *frames, int frame_count,
                   float x, float y, float vx, float vy, int hp, int pattern,
                   float stop_y, int score);
Enemy *spawn_boss(Game &g, float x, float y, int hp);
Enemy *find_boss(Game &g);
void spawn_item(Game &g, float x, float y, int kind);
Laser *laser_create(Game &g);
void laser_update(Game &g);
void warp_bullets(Game &g, int id);

/* Player shot system (.sht streams) --------------------------------------- */
void shots_load(Game &g);
void shots_reset(Game &g);
void shots_tick(Game &g);
bool shots_ready(const Game &g);
void shots_damage_enemy(Game &g, Enemy &e);
void shots_render(Game &g);

void *game_owned_alloc(size_t size);
int game_save_diff_index(const Game &g);

/* Dialogue (compiled msg*.dat programmes) -------------------------------- */
bool dlg_available(const Game &g);
bool dlg_active(const Game &g);
void dlg_read(Game &g, int entry);
void dlg_tick(Game &g);
void dlg_advance(Game &g);
void dlg_select(Game &g, int index);
void dlg_load_blob(Game &g, const uint8_t *blob);

/* Items / time / gauge ---------------------------------------------------- */
void item_tick(Game &g);
void game_add_time_orbs(Game &g, int value);
void gauge_tick(Game &g);
bool gauge_human_bonus(const Game &g);
bool gauge_youkai_bonus(const Game &g);
struct GaugeCfg { int minimum; int maximum; int human_bonus; int youkai_bonus; int human; int youkai; };
GaugeCfg gauge_config(int character);
void spawn_burst(Game &g, float x, float y, uint16_t color, int count,
                 float speed);
void set_banner(Game &g, const char *top, const char *bottom, int frames);

/* Math -------------------------------------------------------------------- */
float fsin(float degrees);
float fcos(float degrees);
float aim_at(const Game &g, float x, float y);

/* Enemy patterns ---------------------------------------------------------- */
enum PatternId : int {
    P_NONE = 0,
    P_AIM3,
    P_RING,
    P_RICE,
    P_SPIRAL,
    P_MIDBOSS,
    P_BOSS,
};

void enemy_fire(Game &g, Enemy &e);

}  // namespace dm
