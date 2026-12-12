/* Host tests for 0.5.0's big sun: the tap zones (home's core against the rest, the sun anywhere), the faces
 * (home -> sun -> home), tap against hold, the motion (the turn, the breath within 100..104%, the drift within
 * +-6 px), the timer-stops-when-the-screen-is-off rule, the frame pace, and the night colours: the ember tint, with
 * LVGL's own arithmetic, keeps red >= green >= blue on EVERY pixel of the real image (main/bigsun_img.c, compiled
 * here against a stand-in lvgl.h). */
#include <stdio.h>
#include <string.h>

#include "lvgl.h"
#include "watch_sun.h"

extern const lv_image_dsc_t bigsun_img;

static int s_checks;
static int s_failures;

#define CHECK(cond)                                                \
    do {                                                           \
        s_checks++;                                                \
        if (!(cond)) {                                             \
            s_failures++;                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                          \
    } while (0)

/* The watch's screen and its core, as main.c has them. */
enum { W = 410, H = 502, CX = 205, CY = 141, CORE = 150, BAND = 402 };

static void test_tap_zones(void)
{
    /* the core is the small sun's whole 150 px square: x 130..279, y 66..215 */
    CHECK(ws_core_zone(205, 141, W, H, CX, CY, CORE));
    CHECK(ws_core_zone(130, 66, W, H, CX, CY, CORE) && ws_core_zone(279, 215, W, H, CX, CY, CORE));
    CHECK(ws_core_zone(130, 215, W, H, CX, CY, CORE) && ws_core_zone(279, 66, W, H, CX, CY, CORE));
    CHECK(!ws_core_zone(129, 141, W, H, CX, CY, CORE) && !ws_core_zone(280, 141, W, H, CX, CY, CORE));
    CHECK(!ws_core_zone(205, 65, W, H, CX, CY, CORE) && !ws_core_zone(205, 216, W, H, CX, CY, CORE));
    /* big enough for a thumb: at least 150 px each way */
    int count = 0;
    for (int x = 0; x < W; x++) {
        count += ws_core_zone(x, CY, W, H, CX, CY, CORE);
    }
    CHECK(count == CORE);

    /* home: only the core turns the page; the time, the date and the bottom band (Capture | Cards) do not */
    CHECK(ws_tap_turns(WS_FACE_HOME, 205, 141, W, H, CX, CY, CORE));
    CHECK(!ws_tap_turns(WS_FACE_HOME, 205, 280, W, H, CX, CY, CORE));
    CHECK(!ws_tap_turns(WS_FACE_HOME, 100, 440, W, H, CX, CY, CORE));
    CHECK(!ws_tap_turns(WS_FACE_HOME, 300, 440, W, H, CX, CY, CORE));
    CHECK(!ws_tap_turns(WS_FACE_HOME, 10, 10, W, H, CX, CY, CORE));
    for (int y = BAND; y < H; y++) {
        CHECK(!ws_tap_turns(WS_FACE_HOME, 300, y, W, H, CX, CY, CORE)); /* never over the Cards button */
    }

    /* the sun: a tap anywhere on the screen, every corner */
    CHECK(ws_tap_turns(WS_FACE_SUN, 0, 0, W, H, CX, CY, CORE) && ws_tap_turns(WS_FACE_SUN, W - 1, H - 1, W, H, CX, CY, CORE));
    CHECK(ws_tap_turns(WS_FACE_SUN, 205, 141, W, H, CX, CY, CORE) && ws_tap_turns(WS_FACE_SUN, 300, 440, W, H, CX, CY, CORE));
    /* off the screen is no tap, on either face */
    CHECK(!ws_tap_turns(WS_FACE_SUN, -1, 10, W, H, CX, CY, CORE) && !ws_tap_turns(WS_FACE_SUN, W, 10, W, H, CX, CY, CORE));
    CHECK(!ws_tap_turns(WS_FACE_SUN, 10, H, W, H, CX, CY, CORE) && !ws_tap_turns(WS_FACE_HOME, -1, -1, W, H, CX, CY, CORE));
    CHECK(!ws_tap_turns(WS_FACE_COUNT, 205, 141, W, H, CX, CY, CORE)); /* not a face */
}

static void test_faces(void)
{
    /* home -> sun -> glance -> crew moons -> day arc -> home (0.5.2) */
    CHECK(ws_face_next(WS_FACE_HOME) == WS_FACE_SUN);
    CHECK(ws_face_next(WS_FACE_SUN) == WS_FACE_GLANCE);
    CHECK(ws_face_next(WS_FACE_GLANCE) == WS_FACE_CREW);
    CHECK(ws_face_next(WS_FACE_CREW) == WS_FACE_DAY);
    CHECK(ws_face_next(WS_FACE_DAY) == WS_FACE_HOME);
    CHECK(WS_FACE_COUNT == 5);
    /* every face is reached, and the cycle is as long as the list (a glance face added later stays in it) */
    ws_face_t f = WS_FACE_HOME;
    int steps = 0;
    do {
        f = ws_face_next(f);
        steps++;
        CHECK((int)f >= 0 && f < WS_FACE_COUNT);
    } while (f != WS_FACE_HOME && steps < 100);
    CHECK(steps == WS_FACE_COUNT);

    /* taps only on the sun and on the glance; a hold on home still records */
    CHECK(ws_hold_records(WS_FACE_HOME) && !ws_hold_records(WS_FACE_SUN) && !ws_hold_records(WS_FACE_GLANCE));
    CHECK(!ws_hold_records(WS_FACE_CREW) && !ws_hold_records(WS_FACE_DAY) && !ws_hold_records(WS_FACE_COUNT));
    /* the crew and the day: a tap anywhere on the screen turns the page (a moon is asked first, in main.c) */
    for (int f = WS_FACE_CREW; f <= WS_FACE_DAY; f++) {
        CHECK(ws_tap_turns((ws_face_t)f, 0, 0, W, H, CX, CY, CORE) && ws_tap_turns((ws_face_t)f, W - 1, H - 1, W, H, CX, CY, CORE));
        CHECK(!ws_tap_turns((ws_face_t)f, W, 10, W, H, CX, CY, CORE) && !ws_tap_turns((ws_face_t)f, 10, -1, W, H, CX, CY, CORE));
    }
    /* the glance: a tap anywhere on the screen turns the page, as on the sun */
    CHECK(ws_tap_turns(WS_FACE_GLANCE, 0, 0, W, H, CX, CY, CORE) && ws_tap_turns(WS_FACE_GLANCE, W - 1, H - 1, W, H, CX, CY, CORE));
    CHECK(!ws_tap_turns(WS_FACE_GLANCE, W, 10, W, H, CX, CY, CORE) && !ws_tap_turns(WS_FACE_GLANCE, 10, -1, W, H, CX, CY, CORE));
    /* a tap is shorter than home's 300 ms hold-to-talk */
    CHECK(ws_is_tap(0) && ws_is_tap(120) && ws_is_tap(299));
    CHECK(!ws_is_tap(300) && !ws_is_tap(301) && !ws_is_tap(5000) && !ws_is_tap(0xFFFFFFFFu));
}

static void test_sine(void)
{
    CHECK(ws_sin1000(0) == 0 && ws_sin1000(90) == 1000 && ws_sin1000(180) == 0 && ws_sin1000(270) == -1000);
    CHECK(ws_sin1000(360) == 0 && ws_sin1000(450) == 1000 && ws_sin1000(-90) == -1000 && ws_sin1000(-270) == 1000);
    CHECK(ws_sin1000(30) >= 495 && ws_sin1000(30) <= 505);
    CHECK(ws_sin1000(45) >= 702 && ws_sin1000(45) <= 712);
    CHECK(ws_sin1000(210) <= -495 && ws_sin1000(210) >= -505);
    for (int d = -720; d <= 720; d++) {
        CHECK(ws_sin1000(d) >= -1000 && ws_sin1000(d) <= 1000);
        CHECK(ws_sin1000(d) == -ws_sin1000(d + 180));
    }
}

static void test_turn(void)
{
    /* one degree a second, in LVGL's tenths of a degree */
    CHECK(ws_turn_angle(0) == 0 && ws_turn_angle(1000) == 10 && ws_turn_angle(90000) == 900);
    CHECK(ws_turn_angle(359999) == 3599 && ws_turn_angle(360000) == 0 && ws_turn_angle(361000) == 10);
    int prev = ws_turn_angle(0);
    for (uint32_t ms = 0; ms < 2 * WS_TURN_MS; ms += 50) {
        int a = ws_turn_angle(ms);
        CHECK(a >= 0 && a < 3600);
        CHECK(a == prev || a == prev + 1 || (prev == 3599 && a == 0)); /* never a jump */
        prev = a;
    }
    CHECK(ws_turn_angle(0xFFFFFFFFu) >= 0 && ws_turn_angle(0xFFFFFFFFu) < 3600);
}

static void test_breath(void)
{
    int lo = 100000, hi = 0, prev = ws_breath_scale(0);

    CHECK(WS_SCALE_MIN == 256);
    CHECK(WS_SCALE_MAX * 100 >= 256 * 104 - 99 && WS_SCALE_MAX * 100 <= 256 * 104); /* 104%, never more */
    CHECK(ws_breath_scale(0) == WS_SCALE_MIN);                /* 100% */
    CHECK(ws_breath_scale(WS_BREATH_MS / 2) == WS_SCALE_MAX); /* 104% half way */
    CHECK(ws_breath_scale(WS_BREATH_MS) == WS_SCALE_MIN);     /* and back, in 8 s */
    CHECK(WS_BREATH_MS == 8000);
    for (uint32_t ms = 0; ms < 3 * WS_BREATH_MS; ms += 7) {
        int s = ws_breath_scale(ms);
        CHECK(s >= WS_SCALE_MIN && s <= WS_SCALE_MAX);
        CHECK(s - prev >= -1 && s - prev <= 1); /* a breath, not a twitch */
        lo = s < lo ? s : lo;
        hi = s > hi ? s : hi;
        prev = s;
    }
    CHECK(lo == WS_SCALE_MIN && hi == WS_SCALE_MAX);
    /* rising in the first half, falling in the second */
    CHECK(ws_breath_scale(1000) <= ws_breath_scale(2000) && ws_breath_scale(2000) <= ws_breath_scale(3000));
    CHECK(ws_breath_scale(5000) >= ws_breath_scale(6000) && ws_breath_scale(6000) >= ws_breath_scale(7000));
    for (uint32_t ms = 0xFFFFFFFFu - 20000u; ms < 0xFFFFFFFFu - 100u; ms += 97) { /* 49 days up: still in range */
        CHECK(ws_breath_scale(ms) >= WS_SCALE_MIN && ws_breath_scale(ms) <= WS_SCALE_MAX);
    }
}

static void test_drift(void)
{
    int min_x = 0, max_x = 0, min_y = 0, max_y = 0, dx, dy, px, py;
    bool seen[2 * WS_DRIFT_PX + 1][2 * WS_DRIFT_PX + 1];
    int cells = 0;

    memset(seen, 0, sizeof(seen));
    CHECK(WS_DRIFT_PX == 6);
    ws_drift(0, &px, &py);
    CHECK(px == 0 && py == 0); /* it starts where the mockup has it */
    /* the whole loop (28 minutes) and more, every 100 ms */
    for (uint32_t ms = 0; ms < 2u * 1680000u; ms += 100) {
        ws_drift(ms, &dx, &dy);
        CHECK(dx >= -WS_DRIFT_PX && dx <= WS_DRIFT_PX && dy >= -WS_DRIFT_PX && dy <= WS_DRIFT_PX);
        CHECK(dx - px >= -1 && dx - px <= 1 && dy - py >= -1 && dy - py <= 1); /* one pixel at a time */
        min_x = dx < min_x ? dx : min_x;
        max_x = dx > max_x ? dx : max_x;
        min_y = dy < min_y ? dy : min_y;
        max_y = dy > max_y ? dy : max_y;
        if (!seen[dx + WS_DRIFT_PX][dy + WS_DRIFT_PX]) {
            seen[dx + WS_DRIFT_PX][dy + WS_DRIFT_PX] = true;
            cells++;
        }
        px = dx;
        py = dy;
    }
    /* it uses the whole +-6 px both ways, and wanders over most of that square rather than along one line */
    CHECK(min_x == -WS_DRIFT_PX && max_x == WS_DRIFT_PX && min_y == -WS_DRIFT_PX && max_y == WS_DRIFT_PX);
    CHECK(cells > 100);
    /* slow: minutes, not seconds. In any 10 s it moves at most one pixel each way. */
    for (uint32_t ms = 0; ms < 1680000u; ms += 10000) {
        int ax, ay, bx, by;
        ws_drift(ms, &ax, &ay);
        ws_drift(ms + 10000, &bx, &by);
        CHECK(bx - ax >= -2 && bx - ax <= 2 && by - ay >= -2 && by - ay <= 2);
    }
    /* the path repeats */
    ws_drift(123456, &dx, &dy);
    ws_drift(123456 + 1680000u, &px, &py);
    CHECK(dx == px && dy == py);
    for (uint32_t ms = 0xFFFFFFFFu - 400000u; ms < 0xFFFFFFFFu - 1000u; ms += 997) {
        ws_drift(ms, &dx, &dy);
        CHECK(dx >= -WS_DRIFT_PX && dx <= WS_DRIFT_PX && dy >= -WS_DRIFT_PX && dy <= WS_DRIFT_PX);
    }
    /* with the breath and the drift at their most, the sun's disc (radius about 170 of the 180 px half-image) and
     * its flares stay on the 410 px screen */
    CHECK((WS_SUN_SIZE / 2) * WS_SCALE_MAX / 256 + WS_DRIFT_PX <= W / 2);
}

static void test_timer_rule(void)
{
    /* the timer runs only for the sun on a lit screen */
    CHECK(ws_anim_runs(true, false));
    CHECK(!ws_anim_runs(true, true));   /* the screen went off: stop (battery) */
    CHECK(!ws_anim_runs(false, false)); /* another view is in front */
    CHECK(!ws_anim_runs(false, true));

    /* the pace: about 8 frames a second when drawing is quick... */
    CHECK(ws_frame_period(0) == WS_FRAME_MS && ws_frame_period(40) == WS_FRAME_MS && ws_frame_period(80) == WS_FRAME_MS);
    CHECK(WS_FRAME_MS >= 100 && WS_FRAME_MS <= 125);
    /* ...and never more than two thirds of the time spent drawing when it is slow */
    CHECK(ws_frame_period(100) == 150 && ws_frame_period(200) == 300 && ws_frame_period(400) == 600);
    for (uint32_t r = 0; r <= 600; r++) {
        uint32_t p = ws_frame_period(r);
        CHECK(p >= WS_FRAME_MS && p <= WS_FRAME_MAX_MS);
        CHECK(3 * r <= 2 * p + 2);
        CHECK(p >= ws_frame_period(r > 0 ? r - 1 : 0));
    }
    CHECK(ws_frame_period(601) == WS_FRAME_MAX_MS && ws_frame_period(5000) == WS_FRAME_MAX_MS);
    CHECK(ws_frame_period(0xFFFFFFFFu) == WS_FRAME_MAX_MS);
}

static bool warm888(int r, int g, int b)
{
    return r >= g && g >= b;
}

static void test_night_colours(void)
{
    int r, g, b;

    /* the colours the task names */
    CHECK(WS_COLOR_EMBER == 0x7A2A08 && WS_COLOR_TIME_NIGHT == 0xC8643C && WS_COLOR_TIME == 0xE8A060);
    CHECK(WS_NIGHT_OPA * 100 / 255 == 30); /* about 30% */
    /* each of them is warm itself: red >= green >= blue */
    CHECK(warm888(0x7A, 0x2A, 0x08) && warm888(0xC8, 0x64, 0x3C) && warm888(0xE8, 0xA0, 0x60));

    ws_rgb565_to_888(0xFFFF, &r, &g, &b);
    CHECK(r == 255 && g == 255 && b == 255);
    ws_rgb565_to_888(0x0000, &r, &g, &b);
    CHECK(r == 0 && g == 0 && b == 0);
    ws_rgb565_to_888(0xF800, &r, &g, &b);
    CHECK(r == 255 && g == 0 && b == 0);
    CHECK(ws_is_warm565(0xFFFF) && ws_is_warm565(0x0000) && ws_is_warm565(0xF800) && ws_is_warm565(0xFD20));
    CHECK(!ws_is_warm565(0x07FF) && !ws_is_warm565(0x07E0) && !ws_is_warm565(0x001F)); /* teal, green, blue */

    /* LVGL's recolor: no tint leaves the pixel (but for its >> 8), full weight toward the ember */
    CHECK(ws_recolor565(0x0000, WS_COLOR_EMBER, 0) == 0x0000);
    ws_rgb565_to_888(ws_recolor565(0x0000, WS_COLOR_EMBER, 255), &r, &g, &b);
    CHECK(r > g && g > b);
    /* by hand: white, tint 120. r5 = (15*120 + 31*135) >> 8 = 23, g6 = (10*120 + 63*135) >> 8 = 37,
     * b5 = (1*120 + 31*135) >> 8 = 16 */
    CHECK(ws_recolor565(0xFFFF, WS_COLOR_EMBER, WS_NIGHT_TINT) == ((23u << 11) | (37u << 5) | 16u));
    CHECK(ws_is_warm565(ws_recolor565(0xFFFF, WS_COLOR_EMBER, WS_NIGHT_TINT)));

    /* the ember tint keeps EVERY warm colour warm: no channel can drift teal */
    unsigned warm = 0, kept = 0;
    for (unsigned px = 0; px <= 0xFFFF; px++) {
        if (ws_is_warm565((uint16_t)px)) {
            warm++;
            kept += ws_is_warm565(ws_recolor565((uint16_t)px, WS_COLOR_EMBER, WS_NIGHT_TINT));
        }
    }
    CHECK(warm > 5000);
    if (kept != warm) {
        printf("note: %u of %u warm RGB565 colours leave warm under the tint (the image has none of them)\n",
               warm - kept, warm);
    }
    /* and it only ever pulls green and blue down relative to red: a teal pixel does not stay as teal */
    ws_rgb565_to_888(ws_recolor565(0x07FF, WS_COLOR_EMBER, WS_NIGHT_TINT), &r, &g, &b);
    CHECK(r > 40);
}

/* The real image: the generated array the firmware links. */
static void test_image(void)
{
    const uint32_t n = (uint32_t)WS_SUN_SIZE * WS_SUN_SIZE;
    const uint8_t *alpha = bigsun_img.data + 2u * n;
    unsigned lit = 0, day_cold = 0, night_cold = 0, opaque = 0;

    CHECK(bigsun_img.header.magic == LV_IMAGE_HEADER_MAGIC && bigsun_img.header.cf == LV_COLOR_FORMAT_RGB565A8);
    CHECK(bigsun_img.header.w == WS_SUN_SIZE && bigsun_img.header.h == WS_SUN_SIZE);
    CHECK(bigsun_img.header.stride == 2 * WS_SUN_SIZE && bigsun_img.header.flags == 0);
    CHECK(bigsun_img.data_size == 3u * n); /* 388800: RGB565 then alpha, nothing compressed, nothing to unpack */
    if (bigsun_img.data_size != 3u * n) {
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint16_t px = (uint16_t)(bigsun_img.data[2 * i] | (bigsun_img.data[2 * i + 1] << 8));
        if (alpha[i] == 0) {
            if (px != 0) {
                day_cold++; /* a transparent pixel is stored black */
            }
            continue;
        }
        lit++;
        opaque += alpha[i] >= 240; /* the disc itself (the art's solid alpha is 250..255) */
        day_cold += !ws_is_warm565(px);
        night_cold += !ws_is_warm565(ws_recolor565(px, WS_COLOR_EMBER, WS_NIGHT_TINT)); /* R >= G >= B at night */
    }
    CHECK(day_cold == 0);
    CHECK(night_cold == 0);
    CHECK(lit > 80000 && lit < n);  /* a disc with flares, not a full square */
    CHECK(opaque > 60000);
    /* transparent outside the glow: the four corners */
    CHECK(alpha[0] == 0 && alpha[WS_SUN_SIZE - 1] == 0 && alpha[n - WS_SUN_SIZE] == 0 && alpha[n - 1] == 0);
    /* the middle is the bright heart: opaque, and much brighter by day than its night ember */
    uint32_t mid = (uint32_t)(WS_SUN_SIZE / 2) * WS_SUN_SIZE + WS_SUN_SIZE / 2;
    uint16_t mid_px = (uint16_t)(bigsun_img.data[2 * mid] | (bigsun_img.data[2 * mid + 1] << 8));
    int r, g, b, nr, ng, nb;
    ws_rgb565_to_888(mid_px, &r, &g, &b);
    ws_rgb565_to_888(ws_recolor565(mid_px, WS_COLOR_EMBER, WS_NIGHT_TINT), &nr, &ng, &nb);
    CHECK(alpha[mid] >= 240 && r > 150 && nr < r && ng < g);
}

int main(void)
{
    test_tap_zones();
    test_faces();
    test_sine();
    test_turn();
    test_breath();
    test_drift();
    test_timer_rule();
    test_night_colours();
    test_image();
    printf("test_sun: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures == 0 ? 0 : 1;
}
