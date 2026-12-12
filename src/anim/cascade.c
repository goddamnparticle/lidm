// "Cascade" easter egg played after too many failed logins: everything on
// screen falls down. Ported from ly's Cascade.zig
// (https://codeberg.org/fairyglade/ly, WTFPL).
//
// lidm doesn't keep track of what it printed, so the screen is read back from
// the VT through /dev/vcsuN (characters) and /dev/vcsaN (attributes). Outside
// of a linux VT this does nothing.

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "anim/fb.h"
#include "anim/ops.h"
#include "log.h"

#define VCSA_HEADER 4
#define FALL_CHANCE 8 // out of 10

// VGA attribute order to ANSI order (it's its own inverse)
static const uint8_t VGA_TO_ANSI[8] = {0, 4, 2, 6, 1, 5, 3, 7};

static int read_full(const char* path, void* buf, size_t len) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    log_perror(path);
    return -1;
  }
  size_t done = 0;
  while (done < len) {
    ssize_t ret = read(fd, (char*)buf + done, len - done);
    if (ret < 0 && errno == EINTR) continue;
    if (ret <= 0) break;
    done += (size_t)ret;
  }
  (void)close(fd);
  return done == len ? 0 : -1;
}

static inline bool is_blank(uint32_t cp) {
  return cp == ' ' || cp == 0;
}

int cascade_capture(struct fb* fb) {
  const char* tty = ttyname(STDOUT_FILENO);
  const char* prefix = "/dev/tty";
  if (!tty || strncmp(tty, prefix, strlen(prefix)) != 0) return -1;
  const char* num = tty + strlen(prefix);
  if (*num < '1' || *num > '9') return -1;

  size_t cells = (size_t)fb->w * fb->h;
  uint32_t* chars = malloc(cells * sizeof(uint32_t));
  uint8_t* attrs = malloc(VCSA_HEADER + (cells * 2));
  char path[32];
  int ret = -1;
  if (!chars || !attrs) goto out;

  (void)snprintf(path, sizeof(path), "/dev/vcsa%s", num);
  if (read_full(path, attrs, VCSA_HEADER + (cells * 2)) != 0) goto out;
  // header: lines, columns, cursor x, cursor y (bytes, so truncated)
  if (attrs[0] != (fb->h & 0xff) || attrs[1] != (fb->w & 0xff)) {
    log_puts("[E] cascade: vcsa size doesn't match the screen\n");
    goto out;
  }
  (void)snprintf(path, sizeof(path), "/dev/vcsu%s", num);
  if (read_full(path, chars, cells * sizeof(uint32_t)) != 0) goto out;

  for (size_t i = 0; i < cells; i++) {
    uint8_t attr = attrs[VCSA_HEADER + (i * 2) + 1];
    uint8_t fg = VGA_TO_ANSI[attr & 0x07] | (attr & 0x08);
    uint8_t bg = VGA_TO_ANSI[(attr >> 4) & 0x07];
    uint32_t cp = chars[i] > 0xffff ? '?' : chars[i];
    fb->back[i] = fb->front[i] =
        CELL(cp, FB_PAL_NATIVE + fg, FB_PAL_NATIVE + bg);
  }
  ret = 0;

out:
  free(chars);
  free(attrs);
  return ret;
}

bool cascade_step(struct fb* fb) {
  bool changed = false;
  for (size_t y = fb->h - 1U; y > 0; y--) {
    cell_t* row = &fb->back[y * fb->w];
    cell_t* above = &fb->back[(y - 1) * fb->w];
    for (size_t x = 0; x < fb->w; x++) {
      if (is_blank(CELL_CP(above[x])) || !is_blank(CELL_CP(row[x]))) continue;
      changed = true;
      if (anim_rand_below(10) >= FALL_CHANCE) continue;
      cell_t under = row[x];
      row[x] = above[x];
      above[x] = CELL(' ', CELL_FG(under), CELL_BG(under));
    }
  }
  return changed;
}
