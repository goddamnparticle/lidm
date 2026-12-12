// Cell framebuffer with a diffing renderer for background animations.
//
// Animations write cells into `back`, `fb_flush` compares it against `front`
// (what is believed to be on screen) and only emits the changed, unmasked
// cells, batching everything into as few `write(2)` calls as possible.

#ifndef ANIM_FBH_
#define ANIM_FBH_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "macros.h"

// [31:16] codepoint (BMP only) | [15:8] fg palette index | [7:0] bg palette
typedef uint32_t cell_t;
#define CELL(cp, fg, bg)                                            \
  ((((cell_t)(cp) & 0xffff) << 16) | (((cell_t)(fg) & 0xff) << 8) | \
   ((cell_t)(bg) & 0xff))
#define CELL_CP(c) ((c) >> 16)
#define CELL_FG(c) (((c) >> 8) & 0xff)
#define CELL_BG(c) ((c) & 0xff)

// palette index 0 is the theme (`colors.fg`/`colors.bg`), so an empty cell is
// CELL(' ', 0, 0) and blends with the rest of the UI
#define FB_PAL_THEME 0
#define FB_PAL_MAX 16
// FB_PAL_NATIVE + n is the terminal's own color n (0-15, ANSI order)
#define FB_PAL_NATIVE FB_PAL_MAX
#define FB_PAL_TOTAL (FB_PAL_NATIVE + 16)
#define FB_EMPTY CELL(' ', FB_PAL_THEME, FB_PAL_THEME)

enum fb_color_mode {
  FB_TRUECOLOR,
  // nearest of the 16 console colors (8 for backgrounds, as the linux VT
  // can't do bright backgrounds)
  FB_16COLOR,
};

struct rgb {
  uint8_t r, g, b;
};

struct fb {
  uint16_t w, h;
  cell_t* NULLABLE back;
  cell_t* NULLABLE front;
  // 1 = cell belongs to the UI, never drawn over
  uint8_t* NULLABLE mask;
  // rows whose front buffer can't be trusted anymore (something else drew)
  bool* NULLABLE dirty_rows;
  bool all_dirty;

  enum fb_color_mode mode;
  // write the animation colors into the VT palette (16 color mode on a VT)
  bool console_palette;
  uint8_t next_slot;
  uint8_t pal_len;
  // pre-rendered SGR parameters (without "\x1b[" and "m")
  char fg_sgr[FB_PAL_TOTAL][24];
  char bg_sgr[FB_PAL_TOTAL][24];
  const char* NNULLABLE theme_fg;
  const char* NNULLABLE theme_bg;
};

// `console_palette` is ignored unless in 16 color mode on a linux VT
int fb_init(struct fb* NNULLABLE fb, enum fb_color_mode mode,
            bool console_palette, const char* NNULLABLE theme_fg,
            const char* NNULLABLE theme_bg);
// (re)allocate for a new size, everything becomes empty and dirty
int fb_resize(struct fb* NNULLABLE fb, uint16_t w, uint16_t h);
void fb_free(struct fb* NNULLABLE fb);

// add a palette color, returns its index (or FB_PAL_THEME if full)
uint8_t fb_pal_add(struct fb* NNULLABLE fb, struct rgb color);
void fb_pal_reset(struct fb* NNULLABLE fb);
// load the colors added with console_palette into the VT / undo it
void fb_palette_apply(struct fb* NNULLABLE fb);
void fb_palette_restore(void);
// "#RRGGBB" or "RRGGBB", returns 0 on success
int fb_parse_rgb(const char* NNULLABLE str, struct rgb* NNULLABLE out);

void fb_mask_clear(struct fb* NNULLABLE fb);
// 0-based, clipped to the buffer
void fb_mask_rect(struct fb* NNULLABLE fb, int x, int y, int w, int h);

// force a repaint of a row / everything on next flush
void fb_damage_row(struct fb* NNULLABLE fb, int y);
void fb_damage_all(struct fb* NNULLABLE fb);

// double width codepoints (east asian wide/fullwidth ranges of the BMP)
static inline bool fb_cp_is_wide(uint32_t cp) {
  return (cp >= 0x1100 && cp <= 0x115f) || (cp >= 0x2e80 && cp <= 0xa4cf) ||
         (cp >= 0xac00 && cp <= 0xd7a3) || (cp >= 0xf900 && cp <= 0xfaff) ||
         (cp >= 0xfe30 && cp <= 0xfe4f) || (cp >= 0xff00 && cp <= 0xff60) ||
         (cp >= 0xffe0 && cp <= 0xffe6);
}

static inline void fb_put(struct fb* NNULLABLE fb, uint16_t x, uint16_t y,
                          cell_t cell) {
  if (x < fb->w && y < fb->h) fb->back[((size_t)y * fb->w) + x] = cell;
}

// write changed cells to stdout, returns bytes written (0 if nothing changed)
size_t fb_flush(struct fb* NNULLABLE fb);

#endif
