// Conway's Game of Life on a torus, ported from ly's GameOfLife.zig
// (https://codeberg.org/fairyglade/ly, WTFPL).

#include <stdlib.h>
#include <string.h>

#include "anim/fb.h"
#include "anim/ops.h"

#define ALIVE_CHAR 0x2588 // █
#define ENTROPY_CLUSTERS 2
#define ENTROPY_CHANCE 40 // %

static uint8_t* grid = NULL; // 0 dead, 1 alive
static uint8_t* next = NULL;
static uint16_t width;
static uint16_t height;
// bit N set: a cell with N neighbors survives / is born
static uint16_t survival;
static uint16_t birth;
static uint64_t generation;
static long long entropy_interval;
static uint8_t col_fg;
static bool first_step;

static uint16_t parse_rule(const char* rule) {
  uint16_t mask = 0;
  for (; *rule; rule++) {
    if (*rule >= '0' && *rule <= '8') mask |= 1U << (*rule - '0');
  }
  return mask;
}

static int gol_init(struct fb* fb, const struct table_animation* cfg) {
  width = fb->w;
  height = fb->h;
  size_t cells = (size_t)width * height;
  grid = malloc(cells);
  next = malloc(cells);
  if (!grid || !next) {
    free(grid);
    free(next);
    grid = next = NULL;
    return -1;
  }

  survival = parse_rule(cfg->gol_survival);
  birth = parse_rule(cfg->gol_birth);
  entropy_interval = cfg->gol_entropy;
  col_fg = anim_pal_color(fb, cfg->gol_fg, "gol_fg");

  uint32_t density = cfg->gol_density < 0     ? 0
                     : cfg->gol_density > 100 ? 100
                                              : (uint32_t)cfg->gol_density;
  for (size_t i = 0; i < cells; i++)
    grid[i] = anim_rand_below(100) < density;

  generation = 0;
  first_step = true;
  return 0;
}

static void update_generation(void) {
  for (uint16_t y = 0; y < height; y++) {
    const uint8_t* up = &grid[(size_t)(y == 0 ? height - 1 : y - 1) * width];
    const uint8_t* mid = &grid[(size_t)y * width];
    const uint8_t* down = &grid[(size_t)(y + 1 == height ? 0 : y + 1) * width];
    uint8_t* out = &next[(size_t)y * width];

    for (uint16_t x = 0; x < width; x++) {
      uint16_t left = x == 0 ? width - 1 : x - 1;
      uint16_t right = x + 1 == width ? 0 : x + 1;
      unsigned int neighbors = up[left] + up[x] + up[right] + mid[left] +
                               mid[right] + down[left] + down[x] + down[right];
      uint16_t rule = mid[x] ? survival : birth;
      out[x] = (rule >> neighbors) & 1U;
    }
  }

  uint8_t* tmp = grid;
  grid = next;
  next = tmp;
}

static void add_entropy(void) {
  if (width < 3 || height < 3) return;
  for (int i = 0; i < ENTROPY_CLUSTERS; i++) {
    // small random cluster around a point
    uint32_t cx = anim_rand_below(width - 2U) + 1;
    uint32_t cy = anim_rand_below(height - 2U) + 1;
    for (uint32_t dy = 0; dy < 3; dy++) {
      for (uint32_t dx = 0; dx < 3; dx++) {
        if (anim_rand_below(100) >= ENTROPY_CHANCE) continue;
        uint32_t px = (cx + dx) % width;
        uint32_t py = (cy + dy) % height;
        grid[((size_t)py * width) + px] = 1;
      }
    }
  }
}

static bool gol_step(struct fb* fb, long long elapsed_ms) {
  (void)elapsed_ms;
  if (first_step) {
    first_step = false;
  } else {
    update_generation();
    generation++;
    if (entropy_interval > 0 && generation % (uint64_t)entropy_interval == 0)
      add_entropy();
  }

  const cell_t alive = CELL(ALIVE_CHAR, col_fg, FB_PAL_THEME);
  size_t cells = (size_t)width * height;
  for (size_t i = 0; i < cells; i++)
    fb->back[i] = grid[i] ? alive : FB_EMPTY;
  return true;
}

static void gol_free(void) {
  free(grid);
  free(next);
  grid = next = NULL;
}

const struct anim_ops ANIM_GAMEOFLIFE = {
    .name = "gameoflife",
    .default_delay = 50,
    .init = gol_init,
    .step = gol_step,
    .free = gol_free,
};
