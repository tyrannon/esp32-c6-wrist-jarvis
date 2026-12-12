#include "watch_sun.h"

ws_face_t ws_face_next(ws_face_t face)
{
    return (ws_face_t)(((unsigned)face + 1u) % WS_FACE_COUNT);
}

static bool inside(int x, int y, int w, int h)
{
    return x >= 0 && y >= 0 && x < w && y < h;
}

bool ws_core_zone(int x, int y, int w, int h, int cx, int cy, int size)
{
    int left = cx - size / 2;
    int top = cy - size / 2;

    return inside(x, y, w, h) && x >= left && x < left + size && y >= top && y < top + size;
}

bool ws_tap_turns(ws_face_t face, int x, int y, int w, int h, int cx, int cy, int size)
{
    if (face > WS_FACE_HOME && face < WS_FACE_COUNT) {
        return inside(x, y, w, h);
    }
    return face == WS_FACE_HOME && ws_core_zone(x, y, w, h, cx, cy, size);
}

bool ws_is_tap(uint32_t held_ms)
{
    return held_ms < WS_TAP_MAX_MS;
}

bool ws_hold_records(ws_face_t face)
{
    return face == WS_FACE_HOME;
}

/* Bhaskara's approximation (within 0.2% of the true sine), in whole numbers. */
int ws_sin1000(int deg)
{
    int sign = 1;

    deg %= 360;
    if (deg < 0) {
        deg += 360;
    }
    if (deg >= 180) {
        deg -= 180;
        sign = -1;
    }
    int p = deg * (180 - deg);
    return sign * (4000 * p / (40500 - p));
}

static int phase_deg(uint32_t ms, uint32_t period_ms)
{
    return (int)((ms % period_ms) * 360u / period_ms);
}

int ws_turn_angle(uint32_t ms)
{
    return (int)((ms % WS_TURN_MS) / (WS_TURN_MS / 3600u));
}

int ws_breath_scale(uint32_t ms)
{
    int cos1000 = ws_sin1000(phase_deg(ms, WS_BREATH_MS) + 90);

    return WS_SCALE_MIN + ((WS_SCALE_MAX - WS_SCALE_MIN) * (1000 - cos1000) + 1000) / 2000;
}

static int drift_axis(uint32_t ms, uint32_t period_ms)
{
    int v = WS_DRIFT_PX * ws_sin1000(phase_deg(ms, period_ms));

    return (v + (v >= 0 ? 500 : -500)) / 1000;
}

void ws_drift(uint32_t ms, int *dx, int *dy)
{
    *dx = drift_axis(ms, WS_DRIFT_X_MS);
    *dy = drift_axis(ms, WS_DRIFT_Y_MS);
}

bool ws_anim_runs(bool sun_view, bool screen_off)
{
    return sun_view && !screen_off;
}

uint32_t ws_frame_period(uint32_t render_ms)
{
    if (render_ms > WS_FRAME_MAX_MS * 2u / 3u) {
        return WS_FRAME_MAX_MS;
    }
    uint32_t period = render_ms + render_ms / 2u;

    return period < WS_FRAME_MS ? WS_FRAME_MS : period;
}

uint16_t ws_recolor565(uint16_t px, uint32_t rgb, uint8_t mix)
{
    uint32_t inv = 255u - mix;
    uint32_t r = (((rgb >> 16) & 0xFF) >> 3) * mix + ((px >> 11) & 0x1F) * inv;
    uint32_t g = (((rgb >> 8) & 0xFF) >> 2) * mix + ((px >> 5) & 0x3F) * inv;
    uint32_t b = ((rgb & 0xFF) >> 3) * mix + (px & 0x1F) * inv;

    return (uint16_t)(((r >> 8) << 11) | ((g >> 8) << 5) | (b >> 8));
}

void ws_rgb565_to_888(uint16_t px, int *r, int *g, int *b)
{
    int r5 = (px >> 11) & 0x1F;
    int g6 = (px >> 5) & 0x3F;
    int b5 = px & 0x1F;

    *r = (r5 << 3) | (r5 >> 2);
    *g = (g6 << 2) | (g6 >> 4);
    *b = (b5 << 3) | (b5 >> 2);
}

bool ws_is_warm565(uint16_t px)
{
    int r, g, b;

    ws_rgb565_to_888(px, &r, &g, &b);
    return r >= g && g >= b;
}
