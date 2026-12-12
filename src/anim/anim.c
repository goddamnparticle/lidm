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
// last laid out screen size, also known when no animation runs
static int screen_w;
static int screen_h;

// cascade easter egg state, the fb is created just for it if no animation
// runs (`fb_borrowed`)
#define CASCADE_DELAY_MS 10
#define CASCADE_HOLD_MS 7000
static enum {
  CASCADE_OFF,
  CASCADE_FALLING,
  CASCADE_HOLD
} cascade = CASCADE_OFF;
static long long cascade_hold_until;
static long long auth_fail_count;
static bool fb_borrowed = false;
static bool redraw_requested = false;
static const struct config* NULLABLE gconfig = NULL;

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

static enum fb_color_mode pick_color_mode(void) {
  if (strcmp(cfg->color_mode, "16") == 0) return FB_16COLOR;
  if (strcmp(cfg->color_mode, "auto") == 0) {
    const char* term = getenv("TERM");
    return (!term || strcmp(term, "linux") == 0) ? FB_16COLOR : FB_TRUECOLOR;
  }
  if (strcmp(cfg->color_mode, "truecolor") != 0)
    log_printf("[E] anim: unknown color_mode '%s', using truecolor\n",
               cfg->color_mode);
  return FB_TRUECOLOR;
}

static void disable(const char* why) {
  log_printf("[E] anim: disabled, %s\n", why);
  fb_palette_restore();
  if (ops && ready) ops->free();
  fb_free(&fb);
  active = false;
  ready = false;
}

void anim_setup(struct config* config) {
  gconfig = config;
  cfg = &config->animation;

  if (getrandom(&rng_state, sizeof(rng_state), GRND_NONBLOCK) !=
      sizeof(rng_state))
    rng_state = (uint32_t)now_ns() ^ ((uint32_t)getpid() << 16);
  if (rng_state == 0) rng_state = 1; // xorshift gets stuck on 0

  if (strcmp(cfg->type, "none") == 0) return;
  for (size_t i = 0; i < LEN(ANIMATIONS); i++) {
    if (strcmp(ANIMATIONS[i]->name, cfg->type) == 0) ops = ANIMATIONS[i];
  }
  if (!ops) {
    log_printf("[E] anim: unknown animation type '%s'\n", cfg->type);
    return;
  }

  enum fb_color_mode mode = pick_color_mode();
  fb_init(&fb, mode, cfg->console_palette, config->colors.fg,
          config->colors.bg);

  delay_ms = cfg->frame_delay > 0 ? cfg->frame_delay : ops->default_delay;
  if (delay_ms < MIN_DELAY_MS) delay_ms = MIN_DELAY_MS;
  start_ms = now_ms();
  active = true;
  log_printf("[I] anim: %s, %lldms/frame, %s\n", ops->name, delay_ms,
             mode == FB_16COLOR ? "16 colors" : "truecolor");
}

static void cascade_stop(void) {
  cascade = CASCADE_OFF;
  auth_fail_count = 0;
  if (fb_borrowed) {
    fb_free(&fb);
    fb_borrowed = false;
  }
}

void anim_layout(int width, int height) {
  screen_w = width;
  screen_h = height;
  if (cascade != CASCADE_OFF) cascade_stop(); // screen got redrawn anyways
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
      disable("init failed");
      return;
    }
    ready = true;
  }
  // (re)load it every time, also after the session put the original back
  fb_palette_apply(&fb);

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

static void cascade_start(void) {
  if (screen_w <= 0 || screen_h <= 0 || !gconfig) return;
  if (!ready) {
    // no animation running, set up a framebuffer just for this
    fb_init(&fb, FB_16COLOR, false, gconfig->colors.fg, gconfig->colors.bg);
    if (fb_resize(&fb, (uint16_t)screen_w, (uint16_t)screen_h) != 0) {
      fb_free(&fb);
      return;
    }
    fb_borrowed = true;
  }

  (void)fflush(stdout); // everything must be on screen before reading it
  if (cascade_capture(&fb) != 0) {
    log_puts("[I] cascade: not on a linux VT, skipped\n");
    cascade_stop();
    return;
  }
  fb_mask_clear(&fb);
  cascade = CASCADE_FALLING;
  next_ms = now_ms();
}

static bool cascade_tick(void) {
  long long now = now_ms();
  if (cascade == CASCADE_HOLD) {
    if (now < cascade_hold_until) return false;
    cascade_stop();
    redraw_requested = true;
    return false;
  }

  if (now < next_ms) return false;
  next_ms = now + CASCADE_DELAY_MS;
  if (!cascade_step(&fb)) {
    cascade = CASCADE_HOLD;
    cascade_hold_until = now + CASCADE_HOLD_MS;
    return false;
  }
  return fb_flush(&fb) > 0;
}

bool anim_tick(void) {
  if (cascade != CASCADE_OFF) return cascade_tick();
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
  long long due;
  if (cascade == CASCADE_HOLD)
    due = cascade_hold_until;
  else if (cascade == CASCADE_FALLING || (active && !paused && ready))
    due = next_ms;
  else
    return max_ms;

  long long left = due - now_ms();
  if (left < 0) left = 0;
  return left < max_ms ? left : max_ms;
}

bool anim_blocking(void) {
  return cascade != CASCADE_OFF;
}

bool anim_take_redraw(void) {
  bool ret = redraw_requested;
  redraw_requested = false;
  return ret;
}

void anim_teardown(void) {
  fb_palette_restore();
}

void anim_auth_failed(void) {
  if (!cfg || cfg->auth_fails <= 0 || cascade != CASCADE_OFF) return;
  if (++auth_fail_count >= cfg->auth_fails) cascade_start();
}
