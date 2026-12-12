#include <errno.h>
#include <linux/kd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "anim/fb.h"
#include "log.h"
#include "macros.h"

// standard VGA palette, ANSI order, used if the real one can't be read
static const uint8_t VGA_PALETTE[16][3] = {
    {0x00, 0x00, 0x00}, {0xaa, 0x00, 0x00}, {0x00, 0xaa, 0x00},
    {0xaa, 0x55, 0x00}, {0x00, 0x00, 0xaa}, {0xaa, 0x00, 0xaa},
    {0x00, 0xaa, 0xaa}, {0xaa, 0xaa, 0xaa}, {0x55, 0x55, 0x55},
    {0xff, 0x55, 0x55}, {0x55, 0xff, 0x55}, {0xff, 0xff, 0x55},
    {0x55, 0x55, 0xff}, {0xff, 0x55, 0xff}, {0x55, 0xff, 0xff},
    {0xff, 0xff, 0xff},
};
// palette used to match colors, and the VT one as found at startup
static uint8_t console_pal[16][3];
static uint8_t orig_pal[16][3];
static bool palette_applied = false;
// VT slots given to animation colors with console_palette, the ones that
// also work as backgrounds go first
static const uint8_t SLOT_ORDER[] = {1, 2, 3, 4, 5, 6, 9, 10, 11, 12, 13, 14};

int fb_init(struct fb* fb, enum fb_color_mode mode, bool console_palette,
            const char* theme_fg, const char* theme_bg) {
  memset(fb, 0, sizeof(*fb));
  fb->mode = mode;
  fb->theme_fg = theme_fg;
  fb->theme_bg = theme_bg;
  for (int i = 0; i < 16; i++) {
    char* fg_sgr = fb->fg_sgr[FB_PAL_NATIVE + i];
    char* bg_sgr = fb->bg_sgr[FB_PAL_NATIVE + i];
    if (i < 8)
      (void)snprintf(fg_sgr, sizeof(fb->fg_sgr[0]), "22;3%d", i);
    else
      (void)snprintf(fg_sgr, sizeof(fb->fg_sgr[0]), "9%d", i - 8);
    (void)snprintf(bg_sgr, sizeof(fb->bg_sgr[0]), "4%d", i % 8);
  }

  if (mode == FB_16COLOR) {
    // GIO_CMAP only works on a linux VT, it's in ANSI order
    if (ioctl(STDOUT_FILENO, GIO_CMAP, orig_pal) == 0) {
      fb->console_palette = console_palette;
    } else {
      memcpy(orig_pal, VGA_PALETTE, sizeof(orig_pal));
      if (console_palette)
        log_puts("[E] anim: console_palette needs a linux VT, ignored\n");
    }
  }
  fb_pal_reset(fb);
  return 0;
}

void fb_palette_apply(struct fb* fb) {
  if (!fb->console_palette) return;
  if (ioctl(STDOUT_FILENO, PIO_CMAP, console_pal) != 0) {
    log_perror("anim PIO_CMAP");
    return;
  }
  palette_applied = true;
}

void fb_palette_restore(void) {
  if (!palette_applied) return;
  if (ioctl(STDOUT_FILENO, PIO_CMAP, orig_pal) != 0)
    log_perror("anim PIO_CMAP restore");
  palette_applied = false;
}

void fb_free(struct fb* fb) {
  free(fb->back);
  free(fb->front);
  free(fb->mask);
  free(fb->dirty_rows);
  fb->back = fb->front = NULL;
  fb->mask = NULL;
  fb->dirty_rows = NULL;
  fb->w = fb->h = 0;
}

int fb_resize(struct fb* fb, uint16_t w, uint16_t h) {
  size_t cells = (size_t)w * h;
  cell_t* back = realloc(fb->back, cells * sizeof(cell_t));
  if (back) fb->back = back;
  cell_t* front = realloc(fb->front, cells * sizeof(cell_t));
  if (front) fb->front = front;
  uint8_t* mask = realloc(fb->mask, cells);
  if (mask) fb->mask = mask;
  bool* dirty_rows = realloc(fb->dirty_rows, h * sizeof(bool));
  if (dirty_rows) fb->dirty_rows = dirty_rows;

  if (cells == 0 || !back || !front || !mask || !dirty_rows) {
    fb_free(fb);
    return -1;
  }

  fb->w = w;
  fb->h = h;
  for (size_t i = 0; i < cells; i++)
    back[i] = front[i] = FB_EMPTY;
  memset(mask, 0, cells);
  fb_damage_all(fb);
  return 0;
}

void fb_pal_reset(struct fb* fb) {
  memcpy(console_pal, orig_pal, sizeof(console_pal));
  fb->next_slot = 0;
  fb->pal_len = 1; // index 0 is the theme, emitted verbatim
  fb->fg_sgr[FB_PAL_THEME][0] = '\0';
  fb->bg_sgr[FB_PAL_THEME][0] = '\0';
}

static int color_dist(const uint8_t a[3], struct rgb b) {
  // "redmean" weighted distance, good enough and cheap
  int rmean = (a[0] + b.r) / 2;
  int dr = a[0] - b.r;
  int dg = a[1] - b.g;
  int db = a[2] - b.b;
  return (((512 + rmean) * dr * dr) >> 8) + (4 * dg * dg) +
         (((767 - rmean) * db * db) >> 8);
}

static int nearest_console_color(struct rgb color, int ncolors) {
  int best = 0;
  int best_dist = color_dist(console_pal[0], color);
  for (int i = 1; i < ncolors; i++) {
    int dist = color_dist(console_pal[i], color);
    if (dist < best_dist) {
      best = i;
      best_dist = dist;
    }
  }
  return best;
}

uint8_t fb_pal_add(struct fb* fb, struct rgb color) {
  if (fb->pal_len >= FB_PAL_MAX) return FB_PAL_THEME;
  uint8_t idx = fb->pal_len++;

  if (fb->mode == FB_TRUECOLOR) {
    (void)snprintf(fb->fg_sgr[idx], sizeof(fb->fg_sgr[idx]), "38;2;%u;%u;%u",
                   color.r, color.g, color.b);
    (void)snprintf(fb->bg_sgr[idx], sizeof(fb->bg_sgr[idx]), "48;2;%u;%u;%u",
                   color.r, color.g, color.b);
  } else {
    // bright fg sets the "intensity" attribute on the VT, so normal colors
    // must explicitly clear it again
    int fg;
    if (fb->console_palette && fb->next_slot < LEN(SLOT_ORDER)) {
      // exact color: redefine a slot of the VT palette
      fg = SLOT_ORDER[fb->next_slot++];
      console_pal[fg][0] = color.r;
      console_pal[fg][1] = color.g;
      console_pal[fg][2] = color.b;
    } else {
      fg = nearest_console_color(color, 16);
    }
    if (fg < 8)
      (void)snprintf(fb->fg_sgr[idx], sizeof(fb->fg_sgr[idx]), "22;3%d", fg);
    else
      (void)snprintf(fb->fg_sgr[idx], sizeof(fb->fg_sgr[idx]), "9%d", fg - 8);
    // the VT has no bright backgrounds
    (void)snprintf(fb->bg_sgr[idx], sizeof(fb->bg_sgr[idx]), "4%d",
                   fg < 8 ? fg : nearest_console_color(color, 8));
  }
  return idx;
}

static int hexval(char chr) {
  if (chr >= '0' && chr <= '9') return chr - '0';
  if (chr >= 'a' && chr <= 'f') return chr - 'a' + 10;
  if (chr >= 'A' && chr <= 'F') return chr - 'A' + 10;
  return -1;
}

int fb_parse_rgb(const char* str, struct rgb* out) {
  if (*str == '#') str++;
  uint8_t vals[3];
  for (size_t i = 0; i < 3; i++) {
    int hi = hexval(str[i * 2]);
    if (hi < 0) return -1;
    int lo = hexval(str[(i * 2) + 1]);
    if (lo < 0) return -1;
    vals[i] = (uint8_t)((hi << 4) | lo);
  }
  if (str[6] != '\0') return -1;
  *out = (struct rgb){vals[0], vals[1], vals[2]};
  return 0;
}

void fb_mask_clear(struct fb* fb) {
  if (fb->mask) memset(fb->mask, 0, (size_t)fb->w * fb->h);
}

void fb_mask_rect(struct fb* fb, int x, int y, int w, int h) {
  if (!fb->mask) return;
  int x0 = x < 0 ? 0 : x;
  int y0 = y < 0 ? 0 : y;
  int x1 = x + w > fb->w ? fb->w : x + w;
  int y1 = y + h > fb->h ? fb->h : y + h;
  for (int row = y0; row < y1; row++) {
    if (x1 > x0) memset(&fb->mask[((size_t)row * fb->w) + x0], 1, x1 - x0);
  }
}

void fb_damage_row(struct fb* fb, int y) {
  if (fb->dirty_rows && y >= 0 && y < fb->h) fb->dirty_rows[y] = true;
}

void fb_damage_all(struct fb* fb) {
  fb->all_dirty = true;
}

//// OUTPUT
#define OUTBUF_SIZE 0x10000

static char outbuf[OUTBUF_SIZE];
static size_t outlen;
static size_t outtotal;

static void out_write(void) {
  size_t done = 0;
  while (done < outlen) {
    ssize_t ret = write(STDOUT_FILENO, outbuf + done, outlen - done);
    if (ret < 0) {
      if (errno == EINTR) continue;
      log_perror("anim write");
      break;
    }
    done += (size_t)ret;
  }
  outtotal += outlen;
  outlen = 0;
}

static inline void out_str(const char* str) {
  size_t len = strlen(str);
  memcpy(outbuf + outlen, str, len);
  outlen += len;
}

static inline void out_uint(unsigned int num) {
  char tmp[10];
  size_t len = 0;
  do {
    tmp[len++] = (char)('0' + (num % 10));
    num /= 10;
  } while (num);
  while (len)
    outbuf[outlen++] = tmp[--len];
}

static inline void out_utf8(uint32_t cp) {
  if (cp < 0x80) {
    outbuf[outlen++] = (char)cp;
  } else if (cp < 0x800) {
    outbuf[outlen++] = (char)(0xc0 | (cp >> 6));
    outbuf[outlen++] = (char)(0x80 | (cp & 0x3f));
  } else {
    outbuf[outlen++] = (char)(0xe0 | (cp >> 12));
    outbuf[outlen++] = (char)(0x80 | ((cp >> 6) & 0x3f));
    outbuf[outlen++] = (char)(0x80 | (cp & 0x3f));
  }
}

static inline bool pal_valid(struct fb* fb, uint8_t idx) {
  return (idx != FB_PAL_THEME && idx < fb->pal_len) ||
         (idx >= FB_PAL_NATIVE && idx < FB_PAL_TOTAL);
}

static inline const char* fg_of(struct fb* fb, uint8_t idx) {
  return pal_valid(fb, idx) ? fb->fg_sgr[idx] : fb->theme_fg;
}

static inline const char* bg_of(struct fb* fb, uint8_t idx) {
  return pal_valid(fb, idx) ? fb->bg_sgr[idx] : fb->theme_bg;
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
size_t fb_flush(struct fb* fb) {
  if (!fb->back) return 0;
  (void)fflush(stdout); // keep ordering with stdio based UI output

  // worst case for a single cell: CUP + SGR(bg;fg) + 3 byte glyph, the theme
  // strings are user provided so account for their length
  size_t cell_max = 64 + strlen(fb->theme_fg) + strlen(fb->theme_bg) +
                    sizeof(fb->fg_sgr[0]) + sizeof(fb->bg_sgr[0]);
  if (cell_max > OUTBUF_SIZE / 2) return 0;

  outlen = 0;
  outtotal = 0;
  bool emitted = false;
  int cur_fg = -1;
  int cur_bg = -1;
  int cur_x = -1;
  int cur_y = -1;

  for (uint16_t y = 0; y < fb->h; y++) {
    bool row_dirty = fb->all_dirty || fb->dirty_rows[y];
    size_t row = (size_t)y * fb->w;
    cell_t* back = &fb->back[row];
    cell_t* front = &fb->front[row];
    const uint8_t* mask = &fb->mask[row];
    fb->dirty_rows[y] = false;

    if (!row_dirty && memcmp(back, front, fb->w * sizeof(cell_t)) == 0)
      continue;

    for (uint16_t x = 0; x < fb->w; x++) {
      cell_t cell = back[x];
      if (mask[x] || (!row_dirty && cell == front[x])) continue;
      front[x] = cell;

      if (outlen > OUTBUF_SIZE - cell_max) out_write();
      if (!emitted) {
        out_str("\x1b[?25l");
        emitted = true;
      }

      if (cur_y != y || cur_x != x) {
        if (cur_y == y && x > cur_x) {
          out_str("\x1b[");
          out_uint(x - cur_x);
          out_str("C");
        } else {
          out_str("\x1b[");
          out_uint(y + 1);
          out_str(";");
          out_uint(x + 1);
          out_str("H");
        }
      }

      int fg = CELL_FG(cell);
      int bg = CELL_BG(cell);
      if (fg != cur_fg || bg != cur_bg) {
        out_str("\x1b[");
        // bg first, the theme fg is expected to reset attributes
        if (bg != cur_bg) {
          out_str(bg_of(fb, bg));
          if (fg != cur_fg) out_str(";");
        }
        if (fg != cur_fg) out_str(fg_of(fb, fg));
        out_str("m");
        cur_fg = fg;
        cur_bg = bg;
      }

      out_utf8(CELL_CP(cell));
      cur_x = x + 1;
      cur_y = y;
      // terminals disagree on wide glyphs, don't guess where the cursor is
      if (fb_cp_is_wide(CELL_CP(cell))) cur_y = -1;
    }
  }
  fb->all_dirty = false;

  if (!emitted) return 0;

  // leave the terminal with the theme colors, the UI relies on them
  if (outlen > OUTBUF_SIZE - cell_max) out_write();
  out_str("\x1b[");
  out_str(fb->theme_bg);
  out_str("m\x1b[");
  out_str(fb->theme_fg);
  out_str("m");
  out_write();
  return outtotal;
}
