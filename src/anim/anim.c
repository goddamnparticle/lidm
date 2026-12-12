// Background animations, the algorithms are ported from ly
// (https://codeberg.org/fairyglade/ly, WTFPL).

#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#include "anim/anim.h"
#include "anim/fb.h"
#include "anim/ops.h"
#include "log.h"
#include "macros.h"

static const struct anim_ops* const ANIMATIONS[] = {
    &ANIM_MATRIX,
    &ANIM_COLORMIX,
    &ANIM_GAMEOFLIFE,
};

#define MS_PER_S 1000LL
#define NS_PER_MS 1000000LL
#define NS_PER_US 1000LL
#define MIN_DELAY_MS 5
#define STATS_EVERY 200

static struct fb fb;
static const struct anim_ops* NULLABLE ops = NULL;
static const struct table_animation* NULLABLE cfg = NULL;
// animating at all / temporarily not drawing / initialized for current size
static bool active = false;
static bool paused = true;
static bool ready = false;

static long long delay_ms;
static long long start_ms;
static long long next_ms;

static uint32_t rng_state = 0x9e3779b9;

// per frame statistics, only gathered for the log
static long long stat_frames;
static long long stat_step_ns;
static long long stat_flush_ns;
static long long stat_bytes;

uint32_t anim_rand(void) {
  uint32_t x = rng_state; // NOLINT(readability-identifier-length)
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  rng_state = x;
  return x;
}

static long long now_ns(void) {
  struct timespec ts; // NOLINT(readability-identifier-length)
  (void)clock_gettime(CLOCK_MONOTONIC, &ts);
  return ((long long)ts.tv_sec * MS_PER_S * NS_PER_MS) + ts.tv_nsec;
}

static long long now_ms(void) {
  return now_ns() / NS_PER_MS;
}

uint8_t anim_pal_color(struct fb* fbuf, const char* str, const char* key) {
  struct rgb color;
  if (fb_parse_rgb(str, &color) != 0) {
    log_printf("[E] anim: invalid color for %s: '%s'\n", key, str);
    return FB_PAL_THEME;
  }
  return fb_pal_add(fbuf, color);
}

static void disable(const char* why) {
  log_printf("[E] anim: disabled, %s\n", why);
  if (ops && ready) ops->free();
  fb_free(&fb);
  active = false;
  ready = false;
}

void anim_setup(struct config* config) {
  cfg = &config->animation;
  if (strcmp(cfg->type, "none") == 0) return;

  for (size_t i = 0; i < LEN(ANIMATIONS); i++) {
    if (strcmp(ANIMATIONS[i]->name, cfg->type) == 0) ops = ANIMATIONS[i];
  }
  if (!ops) {
    log_printf("[E] anim: unknown animation type '%s'\n", cfg->type);
    return;
  }

  enum fb_color_mode mode = FB_TRUECOLOR;
  if (strcmp(cfg->color_mode, "16") == 0) {
    mode = FB_16COLOR;
  } else if (strcmp(cfg->color_mode, "auto") == 0) {
    const char* term = getenv("TERM");
    if (!term || strcmp(term, "linux") == 0) mode = FB_16COLOR;
  } else if (strcmp(cfg->color_mode, "truecolor") != 0) {
    log_printf("[E] anim: unknown color_mode '%s', using truecolor\n",
               cfg->color_mode);
  }
  fb_init(&fb, mode, config->colors.fg, config->colors.bg);

  if (getrandom(&rng_state, sizeof(rng_state), GRND_NONBLOCK) !=
      sizeof(rng_state))
    rng_state = (uint32_t)now_ns() ^ ((uint32_t)getpid() << 16);
  if (rng_state == 0) rng_state = 1; // xorshift gets stuck on 0

  delay_ms = cfg->frame_delay > 0 ? cfg->frame_delay : ops->default_delay;
  if (delay_ms < MIN_DELAY_MS) delay_ms = MIN_DELAY_MS;
  start_ms = now_ms();
  active = true;
  log_printf("[I] anim: %s, %lldms/frame, %s\n", ops->name, delay_ms,
             mode == FB_16COLOR ? "16 colors" : "truecolor");
}

void anim_layout(int width, int height) {
  if (!active) return;
  if (width <= 0 || height <= 0) {
    anim_pause();
    return;
  }

  if (!ready || width != fb.w || height != fb.h) {
    if (ready) ops->free();
    ready = false;
    if (fb_resize(&fb, (uint16_t)width, (uint16_t)height) != 0) {
      disable("allocation failure");
      return;
    }
    fb_pal_reset(&fb);
    if (ops->init(&fb, cfg) != 0) {
      fb_free(&fb);
      active = false;
      log_puts("[E] anim: init failed, disabled\n");
      return;
    }
    ready = true;
  }

  // the screen was just cleared
  fb_damage_all(&fb);
  fb_mask_clear(&fb);
  paused = false;
  next_ms = now_ms();
}

void anim_mask(int x, int y, int width, int height) {
  if (ready) fb_mask_rect(&fb, x - 1, y - 1, width, height);
}

void anim_damage_row(int y) {
  if (ready) fb_damage_row(&fb, y - 1);
}

void anim_pause(void) {
  paused = true;
}

bool anim_tick(void) {
  if (!active || paused || !ready) return false;

  long long now = now_ms();
  if (cfg->timeout > 0 && now - start_ms > cfg->timeout * MS_PER_S) {
    // leave the last frame on screen
    log_puts("[I] anim: timeout reached\n");
    active = false;
    return false;
  }
  if (now < next_ms) return false;
  next_ms += delay_ms;
  if (next_ms <= now) next_ms = now + delay_ms; // fell behind, don't burst

  long long begin = now_ns();
  bool changed = ops->step(&fb, now - start_ms);
  long long stepped = now_ns();
  size_t bytes = changed ? fb_flush(&fb) : 0;

  stat_step_ns += stepped - begin;
  stat_flush_ns += now_ns() - stepped;
  stat_bytes += (long long)bytes;
  if (++stat_frames == STATS_EVERY) {
    log_printf("[I] anim: avg step %lldus, flush %lldus, %lld bytes (%dx%d)\n",
               stat_step_ns / stat_frames / NS_PER_US,
               stat_flush_ns / stat_frames / NS_PER_US,
               stat_bytes / stat_frames, fb.w, fb.h);
    stat_frames = stat_step_ns = stat_flush_ns = stat_bytes = 0;
  }
  return bytes > 0;
}

long long anim_timeout_ms(long long max_ms) {
  if (!active || paused || !ready) return max_ms;
  long long left = next_ms - now_ms();
  if (left < 0) left = 0;
  return left < max_ms ? left : max_ms;
}

void anim_teardown(void) {
  // nothing changed on the terminal state yet (console palette comes later)
}

void anim_auth_failed(void) {}
