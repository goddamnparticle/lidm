// Color mixing "shader", ported from ly's ColorMix.zig
// (https://codeberg.org/fairyglade/ly, WTFPL).
//
// With `colormix_halfblock` every cell shows two vertical samples using "▀"
// (fg = top, bg = bottom), doubling the vertical resolution.

#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#include "anim/fb.h"
#include "anim/ops.h"

#define PALETTE_LEN 12
#define BLEND_STEPS 4
#define HALF_BLOCK 0x2580 // ▀
#define TWO_PI 6.28318530718F
// ly advances 0.01 per 5ms frame
#define TIME_PER_MS 0.002F

static const uint16_t SHADES[BLEND_STEPS] = {0x2588, 0x2593, 0x2592, 0x2591};

static cell_t palette[PALETTE_LEN];
static uint8_t blend[PALETTE_LEN]; // halfblock mode: palette indices
static bool halfblock;
static float cos_mod;
static float sin_mod;
// per row scratch: palette slots of the sampled points
static uint8_t* slots_top = NULL;
static uint8_t* slots_bottom = NULL;

// Cheap math: the result is quantized to a 12 step palette, so ~0.1%
// accurate approximations look the same as libm while being branchless, which
// lets the compiler vectorize `sample_row` (libm made a frame ~10x slower).
#define PI_F 3.14159265359F
#define SIN_B (4.0F / PI_F)
#define SIN_C (-4.0F / (PI_F * PI_F))
#define SIN_P 0.225F
// arguments stay far below this many turns, keeps the rounding branchless
#define TURNS_BIAS 1024

// parabolic sine approximation, max error ~0.001
static inline float fast_sin(float x) { // NOLINT(readability-identifier-length)
  float turns = x * (1.0F / TWO_PI);
  turns -= (float)((int)(turns + (TURNS_BIAS + 0.5F)) - TURNS_BIAS);
  x = turns * TWO_PI;                             // wrapped into [-pi, pi]
  float y = (SIN_B * x) + (SIN_C * x * fabsf(x)); // NOLINT
  return (SIN_P * ((y * fabsf(y)) - y)) + y;
}

static inline float fast_cos(float x) { // NOLINT(readability-identifier-length)
  return fast_sin(x + (PI_F / 2.0F));
}

// v * 1/sqrt(v), bit trick + 2 newton steps (relative error ~5e-6)
static inline float fast_sqrt(float val) {
  union {
    float f;
    uint32_t i;
  } conv = {.f = val};
  conv.i = 0x5f3759dfU - (conv.i >> 1);
  float inv = conv.f;
  inv *= 1.5F - (0.5F * val * inv * inv);
  inv *= 1.5F - (0.5F * val * inv * inv);
  return val * inv;
}

static void colormix_free(void);

static float randf(void) {
  return (float)(anim_rand() >> 8) / (float)(1U << 24);
}

static struct rgb lerp(struct rgb from, struct rgb to, int step, int steps) {
  return (struct rgb){
      (uint8_t)(from.r + ((to.r - from.r) * step / steps)),
      (uint8_t)(from.g + ((to.g - from.g) * step / steps)),
      (uint8_t)(from.b + ((to.b - from.b) * step / steps)),
  };
}

static int colormix_init(struct fb* fb, const struct table_animation* cfg) {
  slots_top = malloc(fb->w);
  slots_bottom = malloc(fb->w);
  if (!slots_top || !slots_bottom) {
    colormix_free();
    return -1;
  }

  halfblock = cfg->colormix_halfblock;
  cos_mod = randf() * TWO_PI;
  sin_mod = randf() * TWO_PI;

  const char* strs[3] = {cfg->colormix_col1, cfg->colormix_col2,
                         cfg->colormix_col3};
  const char* keys[3] = {"colormix_col1", "colormix_col2", "colormix_col3"};

  if (!halfblock) {
    uint8_t cols[3];
    for (int i = 0; i < 3; i++)
      cols[i] = anim_pal_color(fb, strs[i], keys[i]);
    // shades of colN over colN+1
    for (int i = 0; i < PALETTE_LEN; i++) {
      int pair = i / BLEND_STEPS;
      palette[i] =
          CELL(SHADES[i % BLEND_STEPS], cols[pair], cols[(pair + 1) % 3]);
    }
    return 0;
  }

  struct rgb rgbs[3];
  for (int i = 0; i < 3; i++) {
    if (fb_parse_rgb(strs[i], &rgbs[i]) != 0) rgbs[i] = (struct rgb){0, 0, 0};
  }
  // colN blending into colN+1 in BLEND_STEPS steps
  for (int i = 0; i < PALETTE_LEN; i++) {
    int pair = i / BLEND_STEPS;
    blend[i] = fb_pal_add(fb, lerp(rgbs[pair], rgbs[(pair + 1) % 3],
                                   i % BLEND_STEPS, BLEND_STEPS));
  }
  return 0;
}

#define LANES 8

// palette slots for row `y` of a `w`x`h` sample grid into `out`.
// `phase` is ly's `time * 0.1`, which only ever appears inside sin/cos
static void sample_row(int y, int w, int h, float phase, uint8_t* out) {
  const float inv_h2 = 1.0F / (float)(h * 2);
  const float uvy0 = (float)((y * 2) - h) / (float)h;

  for (int x0 = 0; x0 < w; x0 += LANES) {
    // LANES independent cells at once, the math is one long dependency chain
    float uvx[LANES];
    float uvy[LANES];
    float uv2x[LANES];
    float uv2y[LANES];
    for (int l = 0; l < LANES; l++) {
      uvx[l] = (float)(((x0 + l) * 2) - w) * inv_h2;
      uvy[l] = uvy0;
      uv2x[l] = uv2y[l] = uvx[l] + uvy[l];
    }

    for (int i = 0; i < 3; i++) {
      for (int l = 0; l < LANES; l++) {
        float len = fast_sqrt((uvx[l] * uvx[l]) + (uvy[l] * uvy[l]));
        uv2x[l] += uvx[l] + len;
        uv2y[l] += uvy[l] + len;
        uvx[l] += 0.5F * fast_cos(cos_mod + (uv2y[l] * 0.2F) + phase);
        uvy[l] += 0.5F * fast_sin(sin_mod + uv2x[l] - phase);
        float shift =
            fast_cos(uvx[l] + uvy[l]) - fast_sin((uvx[l] * 0.7F) - uvy[l]);
        uvx[l] -= shift;
        uvy[l] -= shift;
      }
    }

    for (int l = 0; l < LANES && x0 + l < w; l++) {
      float val = fast_sqrt((uvx[l] * uvx[l]) + (uvy[l] * uvy[l])) * 5.0F;
      if (!(val >= 0.0F && val < 1e6F)) val = 0; // also catches NaN
      out[x0 + l] = (uint8_t)((unsigned int)val % PALETTE_LEN);
    }
  }
}

static bool colormix_step(struct fb* fb, long long elapsed_ms) {
  // wrap the phase in double precision, a float time would get choppy after
  // a few days of uptime
  double phase = (double)elapsed_ms * TIME_PER_MS * 0.1;
  phase -= (double)TWO_PI * (double)(long long)(phase / (double)TWO_PI);
  int w = fb->w; // NOLINT(readability-identifier-length)
  int h = fb->h; // NOLINT(readability-identifier-length)

  for (int y = 0; y < h; y++) {
    cell_t* row = &fb->back[(size_t)y * w];
    if (halfblock) {
      sample_row(y * 2, w, h * 2, (float)phase, slots_top);
      sample_row((y * 2) + 1, w, h * 2, (float)phase, slots_bottom);
      for (int x = 0; x < w; x++)
        row[x] = CELL(HALF_BLOCK, blend[slots_top[x]], blend[slots_bottom[x]]);
    } else {
      sample_row(y, w, h, (float)phase, slots_top);
      for (int x = 0; x < w; x++)
        row[x] = palette[slots_top[x]];
    }
  }
  return true;
}

static void colormix_free(void) {
  free(slots_top);
  free(slots_bottom);
  slots_top = slots_bottom = NULL;
}

const struct anim_ops ANIM_COLORMIX = {
    .name = "colormix",
    .default_delay = 50,
    .init = colormix_init,
    .step = colormix_step,
    .free = colormix_free,
};
