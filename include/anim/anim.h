// Background animations, drawn behind the login box.
//
// Coordinates in this API are 1-based terminal coordinates, like the rest of
// the UI code. Built with `make ANIMATIONS=0` every function is a no-op.

#ifndef ANIM_ANIMH_
#define ANIM_ANIMH_

#include <stdbool.h>

#include "config.h"

#ifndef LIDM_NO_ANIMATIONS

// pick the animation from the config, call once after `setup()`
void anim_setup(struct config* config);
// the screen was cleared and redrawn with the given size, drop the mask
void anim_layout(int width, int height);
// area that belongs to the UI and must never be drawn over
void anim_mask(int x, int y, int width, int height);
// something else drew on this row, repaint it on the next frame
void anim_damage_row(int y);
// stop drawing until the next `anim_layout` (e.g. screen too small)
void anim_pause(void);
// draw a frame if one is due, returns true if anything was written
bool anim_tick(void);
// how long the main loop may sleep without missing a frame
long long anim_timeout_ms(long long max_ms);
// restore anything changed on the terminal, safe to call several times
void anim_teardown(void);
// a login attempt failed, may start the cascade easter egg
void anim_auth_failed(void);
// input must be ignored (cascade running)
bool anim_blocking(void);
// true once if the UI has to be fully redrawn (cascade finished)
bool anim_take_redraw(void);

#else

static inline void anim_setup(struct config* config) {
  (void)config;
}
static inline void anim_layout(int width, int height) {
  (void)width;
  (void)height;
}
static inline void anim_mask(int x, int y, int width, int height) {
  (void)x;
  (void)y;
  (void)width;
  (void)height;
}
static inline void anim_damage_row(int y) {
  (void)y;
}
static inline void anim_pause(void) {}
static inline bool anim_tick(void) {
  return false;
}
static inline long long anim_timeout_ms(long long max_ms) {
  return max_ms;
}
static inline void anim_teardown(void) {}
static inline void anim_auth_failed(void) {}
static inline bool anim_blocking(void) {
  return false;
}
static inline bool anim_take_redraw(void) {
  return false;
}

#endif

#endif
