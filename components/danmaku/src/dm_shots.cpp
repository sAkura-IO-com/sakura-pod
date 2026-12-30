/**
 * @file dm_shots.cpp
 * @brief Player shot system driven by the original .sht shot definitions.
 *
 * Mirrors the original shot streams: 128 live shots, stream selection by power,
 * human/focused variant, bomb streams, option shots/lasers and the per-shot
 * update callbacks (homing, accelerating, player laser, option laser).
 */
#include "dm_game_internal.h"

#include <math.h>
#include <string.h>

#include "esp_log.h"

namespace dm {
namespace {

constexpr const char *TAG = "dm_shots";
inline uint16_t C_WHITE_FN() { return rgb(255, 255, 255); }
#define C_WHITE C_WHITE_FN()
inline uint16_t COL(uint8_t r, uint8_t g, uint8_t b) { return rgb(r, g, b); }
constexpr float kPi = 3.14159265358979f;

// Raw 56-byte ShotDefinition layout from the archive.
struct DefView {
    int16_t interval;
    int16_t phase;
    float ox, oy;
    float sx, sy;
    float angle;
    float speed;
    int16_t damage;
    int16_t gauge;
    int16_t option;
    int16_t kind;       // reserved22 -> shot.kind
    int16_t animation;
    int16_t sound;
    uint32_t create;
    uint32_t update;
    uint32_t draw;
    uint32_t hit;
};

inline DefView view(const uint8_t *p)
{
    DefView d{};
    memcpy(&d, p, sizeof(DefView));
    return d;
}

inline float aim_angle(float from_x, float from_y, float to_x, float to_y)
{
    return atan2f(to_y - from_y, to_x - from_x);
}

// The player's forward target: nearest live enemy (used by EnemyAimed).
bool find_enemy_target(const Game &g, float x, float y, float *ox, float *oy)
{
    float best = 1e9f;
    bool found = false;
    for (int i = 0; i < kMaxEnemies; ++i) {
        const Enemy &e = g.enemies[i];
        if (!e.alive) continue;
        const float dx = e.x - x, dy = e.y - y;
        const float d = dx * dx + dy * dy;
        if (d < best) {
            best = d;
            *ox = e.x;
            *oy = e.y;
            found = true;
        }
    }
    return found;
}

bool init_shot(Game &g, PlayerShot &s, const DefView &d)
{
    if (d.option < 0 || d.option > 4) return false;
    if (d.option) {
        s.x = g.player.options[d.option - 1][0] + d.ox;
        s.y = g.player.options[d.option - 1][1] + d.oy;
    } else {
        s.x = g.player.x + d.ox;
        s.y = g.player.y + d.oy;
    }
    s.size_x = d.sx;
    s.size_y = d.sy;
    s.angle = d.angle;
    s.speed = d.speed;
    s.vx = cosf(d.angle) * d.speed;
    s.vy = sinf(d.angle) * d.speed;
    s.timer = 0;
    s.focused = g.player.focus ? 1 : 0;
    s.kind = d.kind;
    s.damage = d.damage;
    s.animation_index = d.animation;
    s.gauge_bonus = (g.character & 1) && d.gauge > 0;
    return true;
}

bool create_shot(Game &g, PlayerShot &s, int frame, const uint8_t *defp)
{
    const DefView d = view(defp);
    if (d.create == 4) {  // Laser
        if (d.phase < 0 || d.phase >= 3) return false;
        PlayerShotLaserSlot &slot = g.player.lasers[d.phase];
        if (slot.shot >= 0) {
            if (slot.def != defp) {
                g.pshots[slot.shot].state = 0;
                slot.shot = -1;
            }
            return false;
        }
        slot.timer = 999;
        slot.shot = int16_t(&s - &g.pshots[0]);
        slot.def = defp;
        s.laser_slot = d.phase;
        s.interval = d.interval;
        if (!init_shot(g, s, d)) return false;
        for (int k = 0; k < 32; ++k) s.history[k * 2] = -999.0f;
        s.x = -999.0f;
        return true;
    }
    if ((d.create == 2 || d.create == 8) && g.player.bombs <= 0 &&
        g.player.death_timer > 0) {
        // Outside bombs are unavailable while bombing; kept simple.
    }
    if (d.interval <= 0) return false;
    if (frame % d.interval != d.phase) return false;
    if (!init_shot(g, s, d)) return false;
    const float half_pi = kPi * 0.5f;
    switch (d.create) {
        case 1:  // EnemyAimed
        case 5: {  // TargetAimed
            float tx = 0, ty = 0;
            if (d.create == 1) {
                if (!find_enemy_target(g, s.x, s.y, &tx, &ty)) return true;
            } else {
                if (!find_enemy_target(g, s.x, s.y, &tx, &ty)) return true;
            }
            const float angle = aim_angle(s.x, s.y, tx, ty) + d.angle + half_pi;
            s.speed = d.speed * 1.5f;
            s.vx = cosf(angle) * s.speed;
            s.vy = sinf(angle) * s.speed;
            s.angle = angle;
            break;
        }
        case 6: {  // OptionAimed
            const float angle = g.player.option_angle + d.angle + half_pi;
            s.vx = cosf(angle) * s.speed;
            s.vy = sinf(angle) * s.speed;
            s.angle = angle;
            break;
        }
        case 7: {  // RandomSpread
            const float a = (float(rand()) / float(RAND_MAX) * 2.0f - 1.0f) *
                            kPi / 48.0f - half_pi;
            s.angle = a;
            s.vx = cosf(a) * s.speed;
            s.vy = sinf(a) * s.speed;
            break;
        }
        case 8: {  // OrbitAimed
            const float angle = g.player.orbit_angle + d.angle;
            s.vx = cosf(angle) * s.speed;
            s.vy = sinf(angle) * s.speed;
            s.angle = angle;
            break;
        }
        default:
            break;
    }
    return true;
}

int select_stream(const Game &g, int focus)
{
    if (!g.shots_ready) return -1;
    const int n = g.shot_stream_count[focus];
    const uint8_t *data = g.shot_data[focus];
    if (data == nullptr || n <= 0) return -1;
    for (int i = 0; i < n; ++i) {
        if (g.player.power < g.shot_streams[focus][i].power_limit) return i;
    }
    return -1;
}

void emit_stream(Game &g, int focus, int frame)
{
    const int sidx = select_stream(g, focus);
    if (sidx < 0) return;
    const ShotStreamRT &st = g.shot_streams[focus][sidx];
    int index = 0;
    for (int i = 0; i < kMaxPlayerShots && index < st.count; ++i) {
        PlayerShot &s = g.pshots[i];
        if (s.state != 0) continue;
        while (index < st.count) {
            const uint8_t *defp = st.defs + size_t(index) * 56;
            ++index;
            if (create_shot(g, s, frame, defp)) {
                s.state = 1;
                s.def = defp;
                s.update = uint8_t(view(defp).update);
                s.draw = uint8_t(view(defp).draw);
                s.hit = uint8_t(view(defp).hit);
                break;
            }
            if (index >= st.count) return;
        }
    }
}

void update_shot(Game &g, PlayerShot &s)
{
    switch (s.update) {
        case 1: {  // Homing
            if (s.state == 1 && s.timer < 40 && (s.timer & 1) == 0) {
                float tx = 0, ty = 0;
                if (find_enemy_target(g, s.x, s.y, &tx, &ty)) {
                    float x = tx - s.x, y = ty - s.y;
                    const float m = sqrtf(x * x + y * y);
                    if (m > 0.01f) {
                        const float sp = s.speed;
                        x = x / m * sp + s.vx;
                        y = y / m * sp + s.vy;
                        const float mag = sqrtf(x * x + y * y);
                        const float sp2 = mag > 10.0f ? 10.0f : (mag < 1.0f ? 1.0f : mag);
                        s.speed = sp2;
                        s.vx = x * sp2 / (mag > 0.001f ? mag : 1.0f);
                        s.vy = y * sp2 / (mag > 0.001f ? mag : 1.0f);
                    }
                }
            } else if (s.speed < 10.0f) {
                s.speed += 0.33333334f;
                const float m = sqrtf(s.vx * s.vx + s.vy * s.vy);
                if (m > 0.001f) {
                    s.vx = s.vx * s.speed / m;
                    s.vy = s.vy * s.speed / m;
                }
            }
            s.angle = atan2f(s.vy, s.vx);
            break;
        }
        case 3:  // Accelerating
            if (s.state == 1) {
                s.vy -= (float(rand()) / float(RAND_MAX)) * 0.1f + 0.27f;
            }
            break;
        case 4: {  // Player laser
            if (s.laser_slot < 0 || s.laser_slot >= 3) break;
            PlayerShotLaserSlot &slot = g.player.lasers[s.laser_slot];
            if (slot.timer <= 0) {
                slot.timer = 0;
                slot.shot = -1;
                s.state = 0;
                break;
            }
            s.x += s.def != nullptr ? float(view(s.def).ox) : 0.0f;
            s.scale_y = s.y / 14.0f;
            s.size_y = s.y;
            s.y = s.y * 0.5f;
            if (slot.timer < 100) slot.timer--;
            if (g.player.focus) { /* gauge tint handled in draw */ }
            break;
        }
        case 5: {  // Option laser
            if (s.laser_slot < 0 || s.laser_slot >= 3) break;
            PlayerShotLaserSlot &slot = g.player.lasers[s.laser_slot];
            const bool option_active = g.character >= 4;
            if (slot.shot != int16_t(&s - &g.pshots[0]) || !option_active ||
                g.player.death_timer > 0) {
                slot.shot = -1;
                s.update = 0;
                if (!option_active) break;
            }
            if (!option_active) {
                slot.shot = -1;
                break;
            }
            for (int k = 31; k > 0; --k) {
                s.history[k * 2] = s.history[(k - 1) * 2];
                s.history[k * 2 + 1] = s.history[(k - 1) * 2 + 1] - 1.0f;
            }
            s.history[0] = s.x;
            s.history[1] = s.y;
            s.x = g.player.options[0][0];
            s.y = g.player.options[0][1] - 208.0f;
            s.size_y = 448.0f;
            break;
        }
        default:
            break;
    }
}

}  // namespace

bool shots_ready(const Game &g) { return g.shots_ready; }

void shots_reset(Game &g)
{
    memset(g.pshots, 0, sizeof(g.pshots));
    for (int i = 0; i < 3; ++i) {
        g.player.lasers[i].timer = 0;
        g.player.lasers[i].shot = -1;
        g.player.lasers[i].def = nullptr;
    }
    g.player.shooting_timer = -1;
    g.shots_ready = false;
    g.shot_stream_count[0] = g.shot_stream_count[1] = 0;
}

void shots_load(Game &g)
{
    g.shot_stream_count[0] = g.shot_stream_count[1] = 0;
    bool ok = true;
    for (int focus = 0; focus < 2; ++focus) {
        const uint8_t *data = g.shot_data[focus];
        if (data == nullptr) {
            ok = false;
            continue;
        }
        uint16_t stream_count = 0;
        memcpy(&stream_count, data + 2, 2);
        if (stream_count == 0 || stream_count > 16) {
            ok = false;
            continue;
        }
        g.shot_stream_count[focus] = stream_count;
        for (int i = 0; i < stream_count; ++i) {
            const uint8_t *table = data + 56 + size_t(i) * 8;
            uint32_t cursor = 0;
            int32_t limit = 0;
            memcpy(&cursor, table, 4);
            memcpy(&limit, table + 4, 4);
            size_t count = 0;
            while (size_t(cursor) + 56 <= 1024 * 1024) {
                int16_t interval = 0;
                memcpy(&interval, data + cursor, 2);
                if (interval < 0) break;
                // Conservatively stop at the next cursor: definitions are
                // contiguous 56-byte records until a negative interval.
                ++count;
                cursor += 56;
                if (count > 64) break;
            }
            g.shot_streams[focus][i].power_limit = limit;
            g.shot_streams[focus][i].defs = data + 0;  // patched below
            g.shot_streams[focus][i].count = int32_t(count);
            // Re-read the real start cursor.
            uint32_t start = 0;
            memcpy(&start, table, 4);
            g.shot_streams[focus][i].defs = data + start;
        }
    }
    g.shots_ready = ok && g.shot_stream_count[0] > 0 && g.shot_stream_count[1] > 0;
    ESP_LOGI(TAG, "shots loaded=%d streams=%d/%d", g.shots_ready ? 1 : 0,
             g.shot_stream_count[0], g.shot_stream_count[1]);
}

void shots_tick(Game &g)
{
    if (!g.shots_ready) return;
    Player &p = g.player;
    // Auto shooting pulse (same 20-frame cadence as the original).
    if (p.shooting_timer < 0) p.shooting_timer = 0;
    const int frame = p.shooting_timer;
    if (p.death_timer == 0) emit_stream(g, p.focus ? 1 : 0, frame);
    p.shooting_timer++;
    if (p.shooting_timer >= 20) p.shooting_timer = -1;
    if (p.shooting_timer < 0) p.shooting_timer = 0;

    // Options follow the player.
    if (g.character >= 4) {
        p.options[0][0] = p.x - 26.0f;
        p.options[0][1] = p.y + 6.0f;
        p.options[1][0] = p.x + 26.0f;
        p.options[1][1] = p.y + 6.0f;
        p.options[2][0] = p.x;
        p.options[2][1] = p.y - 26.0f;
        p.options[3][0] = p.x;
        p.options[3][1] = p.y + 26.0f;
    }

    for (int i = 0; i < kMaxPlayerShots; ++i) {
        PlayerShot &s = g.pshots[i];
        if (s.state == 0) continue;
        update_shot(g, s);
        if (s.state == 0) continue;
        if (s.update != 4 && s.update != 5) {
            const float rate = 1.0f;
            s.x += s.vx * rate;
            s.y += s.vy * rate;
        }
        if (s.update != 4 && s.update != 5 && s.update != 5) {
            if (s.y < -64.0f || s.y > kScreenH + 64.0f || s.x < -64.0f ||
                s.x > kScreenW + 64.0f) {
                s.state = 0;
                continue;
            }
        }
        s.timer++;
    }
}

void shots_damage_enemy(Game &g, Enemy &e)
{
    if (!g.shots_ready) return;
    const float esize = float(e.hit_r) * 2.0f;
    const float ex0 = e.x - esize * 0.5f, ex1 = e.x + esize * 0.5f;
    const float ey0 = e.y - esize * 0.5f, ey1 = e.y + esize * 0.5f;
    int total = 0;
    for (int i = 0; i < kMaxPlayerShots; ++i) {
        PlayerShot &s = g.pshots[i];
        if (s.state != 1) continue;
        bool hit = false;
        if (s.kind == 5) {
            // Option laser: vertical damage strip at the first option.
            const float sx = g.player.options[0][0];
            hit = !(ex1 < sx - 8.0f) && !(ex0 > sx + 8.0f);
        } else {
            const float sx0 = s.x - s.size_x * 0.5f, sx1 = s.x + s.size_x * 0.5f;
            const float sy0 = s.y - s.size_y * 0.5f, sy1 = s.y + s.size_y * 0.5f;
            hit = !(ex1 < sx0) && !(ex0 > sx1) && !(ey1 < sy0) && !(ey0 > sy1);
        }
        if (!hit) continue;
        if ((s.kind == 4 || s.kind == 5) && (s.timer & 1)) continue;
        int dmg = s.damage;
        if (g.player.death_timer > 0 || g.mode != Mode::Playing) continue;
        total += dmg < 1 ? 1 : dmg;
        if (s.kind != 4 && s.kind != 5 && s.kind != 6) {
            if (s.state == 1) {
                s.state = 2;
                if (s.kind != 3) {
                    s.vx /= 8.0f;
                    s.vy /= 8.0f;
                }
            }
        }
    }
    if (gauge_youkai_bonus(g)) total = total * 106 / 100;
    if (total > 0) {
        e.hp -= total;
        e.flash = 3;
        g.sfx_seq[SFX_HIT]++;
    }
}

void shots_render(Game &g)
{
    for (int i = 0; i < kMaxPlayerShots; ++i) {
        const PlayerShot &s = g.pshots[i];
        if (s.state == 0) continue;
        if (s.kind == 5) {
            // Option laser: bright vertical strip from the option upward.
            const float sx = g.player.options[0][0];
            gfx_fill_blend(int(sx) - 5, 42, 10, kScreenH - 72,
                           g.player.focus ? COL(255, 210, 120)
                                          : COL(140, 200, 255), 90);
            gfx_fill_blend(int(sx) - 2, 42, 4, kScreenH - 72, C_WHITE, 170);
            continue;
        }
        if (s.kind == 4) {
            // Player laser: a tall beam over the player.
            gfx_fill_blend(int(s.x) - 4, 42, 8, int(s.size_y),
                           COL(200, 230, 255), 110);
            gfx_fill_blend(int(s.x) - 1, 42, 2, int(s.size_y), C_WHITE, 200);
            continue;
        }
        const Sprite &spr = s.state == 2 ? g.assets.b8[(4 + (i & 3)) % 16]
                                          : g.assets.b8[7];
        const int w = spr.w, h = spr.h;
        gfx_blit(spr, int(s.x) - w / 2, int(s.y) - h / 2);
    }
}

}  // namespace dm
