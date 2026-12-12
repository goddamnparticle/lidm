// Internal interface implemented by every animation.

#ifndef ANIM_OPSH_
#define ANIM_OPSH_

#include <stdbool.h>
#include <stdint.h>

#include "anim/fb.h"
#include "config.h"

struct anim_ops {
  const char* NNULLABLE name;
  // frame delay (ms) used when the config leaves it at 0
  long long default_delay;
  // (re)initialize for the current fb size, also sets up the fb palette.
  // Called again after every resize, `free` is always called before.
  int (*NNULLABLE init)(struct fb* NNULLABLE fb,
                        const struct table_animation* NNULLABLE cfg);
  // advance one frame and write it into `fb->back`, return false if nothing
  // changed. `elapsed_ms` is the time since the animation started.
  bool (*NNULLABLE step)(struct fb* NNULLABLE fb, long long elapsed_ms);
  void (*NNULLABLE free)(void);
};

extern const struct anim_ops ANIM_MATRIX;
extern const struct anim_ops ANIM_COLORMIX;
extern const struct anim_ops ANIM_GAMEOFLIFE;

// cascade easter egg: read the VT screen into back+front (-1 if not on a
// VT), and let everything fall one step (false once nothing can move)
int cascade_capture(struct fb* NNULLABLE fb);
bool cascade_step(struct fb* NNULLABLE fb);

// xorshift32, seeded in anim_setup
uint32_t anim_rand(void);
// uniform-ish in [0, n), 0 if n == 0
static inline uint32_t anim_rand_below(uint32_t n) {
  return n ? anim_rand() % n : 0;
}
// adds a color parsed from the config, logs and falls back to the theme
uint8_t anim_pal_color(struct fb* NNULLABLE fb, const char* NNULLABLE str,
                       const char* NNULLABLE key);

#endif
