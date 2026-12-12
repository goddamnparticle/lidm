// CMatrix-like rain, ported from ly's Matrix.zig
// (https://codeberg.org/fairyglade/ly, WTFPL).

#include <stdlib.h>

#include "anim/fb.h"
#include "anim/ops.h"

#define DOT_NONE (-1)
#define DOT_SPACE ' '

struct dot {
  int32_t value; // DOT_NONE, DOT_SPACE or a codepoint
  bool is_head;
};

struct line {
  uint32_t space;
  uint32_t length;
  uint32_t update;
};

static struct dot* dots = NULL; // w * (h + 1), row 0 is offscreen
static struct line* lines = NULL;
static uint16_t width;
static uint16_t height;
static uint32_t frame;
static uint32_t min_cp;
static uint32_t cp_range;
static uint8_t col_fg;
static uint8_t col_head;
static bool first_step;

static inline int32_t random_cp(uint32_t rnd) {
  return (int32_t)((rnd % cp_range) + min_cp);
}

// line length modulus, ly divides by zero on tiny terminals
static inline uint32_t len_mod(void) {
  return height > 3 ? height - 3U : 1U;
}

static int matrix_init(struct fb* fb, const struct table_animation* cfg) {
  width = fb->w;
  height = fb->h;
  dots = malloc(sizeof(struct dot) * width * (height + 1U));
  lines = malloc(sizeof(struct line) * width);
  if (!dots || !lines) {
    free(dots);
    free(lines);
    dots = NULL;
    lines = NULL;
    return -1;
  }

  long long min = cfg->matrix_min_cp;
  long long max = cfg->matrix_max_cp;
  if (min < 0x21) min = 0x21;
  if (max > 0xffff) max = 0xffff;
  if (max <= min) max = min + 1;
  min_cp = (uint32_t)min;
  cp_range = (uint32_t)(max - min);

  col_fg = anim_pal_color(fb, cfg->matrix_fg, "matrix_fg");
  col_head = anim_pal_color(fb, cfg->matrix_head, "matrix_head");

  for (size_t i = 0; i < (size_t)width * (height + 1U); i++)
    dots[i] = (struct dot){.value = DOT_NONE, .is_head = false};
  for (uint16_t x = 0; x < width; x += 2) {
    lines[x].space = (anim_rand() & 0xffff) % height + 1;
    lines[x].length = ((anim_rand() & 0xffff) % len_mod()) + 3;
    lines[x].update = ((anim_rand() & 0xffff) % 3) + 1;
    dots[width + x].value = DOT_SPACE;
  }

  frame = 3;
  first_step = true;
  return 0;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
static void advance(void) {
  frame++;
  if (frame > 4) frame = 1;

  for (uint16_t x = 0; x < width; x += 2) {
    struct line* line = &lines[x];
    if (frame <= line->update) continue;

    if (dots[x].value == DOT_NONE && dots[width + x].value == DOT_SPACE) {
      if (line->space > 0) {
        line->space--;
      } else {
        uint32_t rnd = anim_rand() & 0xffff;
        line->length = (rnd % len_mod()) + 3;
        dots[x].value = random_cp(rnd);
        line->space = rnd % (height + 1U);
      }
    }

    bool first_col = true;
    for (uint32_t y = 0; y <= height; y++) {
      struct dot* dot = &dots[(width * y) + x];
      // skip over spaces
      while (dot->value == DOT_SPACE || dot->value == DOT_NONE) {
        if (++y > height) goto next_column;
        dot = &dots[(width * y) + x];
      }

      // find the head of this column
      uint32_t tail = y;
      uint32_t seg_len = 0;
      while (dot->value != DOT_SPACE && dot->value != DOT_NONE) {
        dot->is_head = false;
        uint32_t rnd = anim_rand() & 0xffff;
        if (rnd % 8 == 0) dot->value = random_cp(rnd); // change mid-scroll
        seg_len++;
        if (++y > height) {
          // head's down offscreen
          dots[(width * tail) + x].value = DOT_SPACE;
          goto next_column;
        }
        dot = &dots[(width * y) + x];
      }

      dot->value = random_cp(anim_rand() & 0xffff);
      dot->is_head = true;
      if (seg_len > line->length || !first_col) {
        dots[(width * tail) + x].value = DOT_SPACE;
        dots[x].value = DOT_NONE;
      }
      first_col = false;
    }
  next_column:;
  }
}

static bool matrix_step(struct fb* fb, long long elapsed_ms) {
  (void)elapsed_ms;
  if (first_step)
    first_step = false;
  else
    advance();

  for (uint16_t x = 0; x < width; x += 2) {
    for (uint16_t y = 1; y <= height; y++) {
      struct dot dot = dots[(width * y) + x];
      if (dot.value == DOT_NONE || dot.value == DOT_SPACE) {
        fb_put(fb, x, y - 1, FB_EMPTY);
        fb_put(fb, x + 1, y - 1, FB_EMPTY);
        continue;
      }
      fb_put(fb, x, y - 1,
             CELL(dot.value, dot.is_head ? col_head : col_fg, FB_PAL_THEME));
      // a wide glyph covers the next column too
      if (!fb_cp_is_wide((uint32_t)dot.value))
        fb_put(fb, x + 1, y - 1, FB_EMPTY);
    }
  }
  return true;
}

static void matrix_free(void) {
  free(dots);
  free(lines);
  dots = NULL;
  lines = NULL;
}

const struct anim_ops ANIM_MATRIX = {
    .name = "matrix",
    .default_delay = 45,
    .init = matrix_init,
    .step = matrix_step,
    .free = matrix_free,
};
