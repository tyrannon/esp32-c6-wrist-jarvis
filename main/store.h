#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "watch_clip.h"
#include "watch_faces.h"
#include "watch_glance.h"

#define STORE_PATH_LEN 48

/* NVS: the boot counter (+1 now) and the saved UTC offset. Call once, first. */
void store_init(void);
uint32_t store_boot(void);
int store_offset_min(void);
void store_set_offset_min(int off_min);

/* Mounts the clip storage (formats it the first time: that can take a while), deletes unfinished files and counts
 * the finished clips. Call before any task records or syncs. */
bool store_mount(void);
bool store_ready(void);
unsigned long store_free_bytes(void);
unsigned store_clip_count(void);

void store_clip_path(char *buf, size_t len, uint32_t boot, uint32_t id);

/* The writer task's side: the id being written now (0 = none), and "a finished clip was added". */
void store_set_recording(uint32_t id);
/* A clip whose flash copy fails its CRC: renamed to <name>.bad (kept for a human), no longer counted or sent. */
bool store_set_aside_clip(const char *path);
void store_clip_added(void);

/* The sync's side. Finds the oldest finished clip whose key is above *floor (start with 0); unfinished files are
 * deleted on the way, except the one being recorded. On true, *floor is that clip's key (so the next call moves on
 * if the clip is still there). */
bool store_next_clip(uint64_t *floor, watch_clip_hdr_t *hdr, char *path, size_t path_len);
/* Deletes a clip that the Mac has ACKed. */
bool store_delete_clip(const char *path);

/* ---- 0.5.1 (NVS) ----
 * The orientation she chose, 0..3 (watch_layout.h; 0 = as today, also when never saved). */
uint8_t store_rot(void);
void store_set_rot(uint8_t rot);
/* The Mac's last glance: kept in RAM and in NVS (a reboot still shows it). seq changes with every new one
 * (0 = none yet). Only a glance that passes wg_valid is ever kept or given. */
uint32_t store_glance_seq(void);
void store_glance_get(wg_glance_t *out);
void store_glance_set(const wg_glance_t *glance);

/* ---- 0.5.2 (RAM only) ----
 * The Mac's last CREW and DAY lines (watch_faces.h). seq changes with every new one (0 = none yet). */
uint32_t store_crew_seq(void);
void store_crew_get(wf_crew_t *out);
void store_crew_set(const wf_crew_t *crew);
uint32_t store_day_seq(void);
void store_day_get(wf_day_t *out);
void store_day_set(const wf_day_t *day);

/* ---- 0.6.0 (NVS): Settings ----
 * The brightness in percent (40 / 60 / 80 / 100; never saved = 60, as before) and the night face (never saved = on).
 * The keys and the rules are watch_nav.h's. */
int store_bright(void);
void store_set_bright(int percent);
bool store_nightf(void);
void store_set_nightf(bool on);
/* 0.6.8: "Voice replies" (never saved = Off). */
bool store_voice(void);
void store_set_voice(bool on);
