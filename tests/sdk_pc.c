/* The C SDK calls Music+'s main.c makes, for the PC: input from a script
 * (test_ui.c), drawing recorded as a list of operations that render.py draws
 * with the Figtree fonts, text measured with the fonts' real advances
 * (metrics.h, made by fonts.py), the network as joined. */
#include <aurora_app.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "metrics.h"

/* test_ui.c */
uint32_t ui_script_keys(void); /* the buttons pressed this frame */
int ui_script_running(void);

static int quit;
static uint64_t micros;
static FILE *ops[2];   /* the screens' operations since their last clear */
static char ops_path[2][300];
char ui_shots_dir[300];

static const int *adv_of(GfxFont f) {
  return f == FONT_SMALL ? adv_small : f == FONT_REGULAR ? adv_regular
         : f == FONT_BOLD ? adv_bold : f == FONT_TITLE ? adv_title : 0;
}

int gfx_text_width(GfxFont f, const char *s) {
  const int *a = adv_of(f);
  int w = 0, best = 0;
  while (*s) {
    unsigned c = (unsigned char)*s++;
    if (c == '\n') {
      best = w > best ? w : best;
      w = 0;
      continue;
    }
    if (c >= 0xC0) { /* two-byte UTF-8: Latin-1 */
      c = (c & 0x1F) << 6 | ((unsigned char)*s++ & 0x3F);
    } else if (c >= 0x80) {
      continue;
    }
    w += a ? (c >= 0x20 && c < 0x100 ? a[c - 0x20] : 0) : 8;
  }
  return w > best ? w : best;
}

int gfx_line_height(GfxFont f) {
  return f == FONT_SMALL ? line_small : f == FONT_REGULAR ? line_regular
         : f == FONT_BOLD ? line_bold : f == FONT_TITLE ? line_title : 8;
}

bool gfx_fonts_loaded(void) { return true; }

static FILE *screen_ops(Screen s) {
  int k = s == SCREEN_TOP ? 0 : 1;
  if (!ops[k]) {
    snprintf(ops_path[k], sizeof ops_path[k], "%s/live-%d.ops", ui_shots_dir, k);
    ops[k] = fopen(ops_path[k], "w");
  }
  return ops[k];
}

/* A full-screen clear starts the screen's list over. */
static void restart(Screen s) {
  int k = s == SCREEN_TOP ? 0 : 1;
  if (ops[k])
    fclose(ops[k]);
  snprintf(ops_path[k], sizeof ops_path[k], "%s/live-%d.ops", ui_shots_dir, k);
  ops[k] = fopen(ops_path[k], "w");
}

static void op(Screen s, const char *fmt, ...) {
  va_list ap;
  FILE *f = screen_ops(s);
  va_start(ap, fmt);
  vfprintf(f, fmt, ap);
  va_end(ap);
  fputc('\n', f);
}

int gfx_width(Screen s) { return s == SCREEN_TOP ? 400 : 320; }

void gfx_clear(Screen s, uint32_t c) {
  restart(s);
  op(s, "rect 0 0 %d 240 %06x", gfx_width(s), c & 0xFFFFFF);
}

void gfx_rect(Screen s, int x, int y, int w, int h, uint32_t c) {
  if (x <= 0 && y <= 0 && x + w >= gfx_width(s) && y + h >= 240)
    restart(s);
  op(s, "rect %d %d %d %d %06x", x, y, w, h, c & 0xFFFFFF);
}

void gfx_rect_blend(Screen s, int x, int y, int w, int h, uint32_t c, int a) {
  op(s, "blend %d %d %d %d %06x %d", x, y, w, h, c & 0xFFFFFF, a);
}

void gfx_rect_outline(Screen s, int x, int y, int w, int h, int t, uint32_t c) {
  op(s, "outline %d %d %d %d %d %06x", x, y, w, h, t, c & 0xFFFFFF);
}

void gfx_round_rect(Screen s, int x, int y, int w, int h, int r, uint32_t c) {
  op(s, "round %d %d %d %d %d %06x", x, y, w, h, r, c & 0xFFFFFF);
}

void gfx_circle(Screen s, int cx, int cy, int r, uint32_t c) {
  op(s, "circle %d %d %d %06x", cx, cy, r, c & 0xFFFFFF);
}

static int text_op(Screen s, int x, int y, int font, int scale, uint32_t c, const char *fmt,
                   va_list ap) {
  char t[1024];
  vsnprintf(t, sizeof t, fmt, ap);
  for (char *p = t; *p; p++)
    if (*p == '\n')
      *p = '\x1f';
  op(s, "text %d %d %d %d %06x %s", x, y, font, scale, c & 0xFFFFFF, t);
  return font ? gfx_text_width((GfxFont)font, t) : (int)strlen(t) * 8 * scale;
}

int gfx_print(Screen s, int x, int y, GfxFont f, uint32_t c, const char *fmt, ...) {
  va_list ap;
  int w;
  va_start(ap, fmt);
  w = text_op(s, x, y, (int)f, 1, c, fmt, ap);
  va_end(ap);
  return w;
}

int gfx_text_scaled(Screen s, int x, int y, int scale, uint32_t c, const char *fmt, ...) {
  va_list ap;
  int w;
  va_start(ap, fmt);
  w = text_op(s, x, y, 0, scale, c, fmt, ap);
  va_end(ap);
  return w;
}

/* What is on both screens now, as two files render.py draws. */
void ui_shot(const char *name) {
  for (int k = 0; k < 2; k++) {
    char to[400];
    if (ops[k])
      fflush(ops[k]);
    snprintf(to, sizeof to, "%s/%s-%s.ops", ui_shots_dir, name, k ? "bottom" : "top");
    CopyFileA(ops_path[k], to, FALSE);
  }
}

/* Does the screen show `text` (on either screen)? */
int ui_shows(const char *text) {
  int found = 0;
  for (int k = 0; k < 2 && !found; k++) {
    FILE *f;
    char line[1200];
    if (!ops[k])
      continue;
    fflush(ops[k]);
    f = fopen(ops_path[k], "r");
    while (f && fgets(line, sizeof line, f))
      if (!strncmp(line, "text ", 5) && strstr(line, text))
        found = 1;
    if (f)
      fclose(f);
  }
  return found;
}

void gfx_present(void) {}

static uint32_t keys;
static int touch_on, touch_x, touch_y;
/* The script's tap this frame, if any (test_ui.c). */
int ui_script_touch(int *x, int *y);

bool app_loop(void) {
  if (quit || !ui_script_running())
    return false;
  Sleep(16); /* a frame */
  micros += 16667;
  keys = ui_script_keys();
  touch_on = ui_script_touch(&touch_x, &touch_y);
  return true;
}

void app_quit(void) { quit = 1; }
uint32_t hid_keys_down(void) { return keys; }
bool hid_touch_down(void) { return touch_on != 0; }
int hid_touch_x(void) { return touch_on ? touch_x : -1; }
int hid_touch_y(void) { return touch_on ? touch_y : -1; }
bool hid_touch_in(int x, int y, int w, int h) {
  return touch_on && touch_x >= x && touch_x < x + w && touch_y >= y && touch_y < y + h;
}
uint32_t hid_wait(uint32_t k) { return k; }

uint32_t sys_accent(void) { return 0x64E8C8u; }
uint32_t sys_millis(void) { return (uint32_t)(micros / 1000u); }
uint64_t sys_micros(void) { return micros += 50; }

bool net_available(void) { return true; }
bool net_connect(void) { return true; }
const char *net_error(void) { return ""; }
const char *pc_address = "192.168.50.123"; /* "" plays a Wi-Fi gone */
const char *net_address(void) { return pc_address; }
void net_on_wait(void (*fn)(uint32_t ms)) { (void)fn; }
bool fs_mkdir(const char *p) {
  (void)p;
  return true;
}
