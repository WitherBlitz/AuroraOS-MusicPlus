/* kbd.c: see kbd.h. Five rows on the 320x240 bottom screen: digits, three
 * of letters (or of symbols), then shift, symbols, space, delete and done. */
#include "kbd.h"

#include <aurora_app.h>
#include <string.h>

#define KW   28 /* a key */
#define KH   28
#define GAP  3
#define TOP  76 /* the first row */
#define BOX_Y 40
#define NROW 5

enum { K_CHAR, K_SHIFT, K_SYM, K_SPACE, K_DEL, K_DONE };

static const char *const letters[4] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"};
static const char *const symbols[4] = {"1234567890", "\\/:.-_@#$%", "!&*()+=?'", ";,~^[]{}"};

static char text[KBD_MAX + 1], title[64];
static int len, max_len, secret, on, shift, sym, row, col;

const char *kbd_text(void) { return text; }
int kbd_on(void) { return on; }

void kbd_open(const char *t, const char *initial, int max, int is_secret) {
  int i = 0;
  for (; t[i] && i < (int)sizeof(title) - 1; i++)
    title[i] = t[i];
  title[i] = 0;
  max_len = max > KBD_MAX ? KBD_MAX : max;
  for (len = 0; initial && initial[len] && len < max_len; len++)
    text[len] = initial[len];
  text[len] = 0;
  secret = is_secret;
  on = 1;
  shift = sym = 0;
  row = 1;
  col = 0;
}

/* The keys of row `r`: how many, and key `c`'s place and what it is. */
static int keys_in(int r) {
  if (r == 4)
    return 5;
  return (int)strlen((sym ? symbols : letters)[r]);
}

static void key_rect(int r, int c, int *x, int *w) {
  if (r == 4) { /* shift, symbols, space, delete, done */
    static const int ws[5] = {46, 46, 108, 46, 54};
    int at = (320 - (46 + 46 + 108 + 46 + 54 + 4 * GAP)) / 2;
    for (int i = 0; i < c; i++)
      at += ws[i] + GAP;
    *x = at;
    *w = ws[c];
    return;
  }
  {
    int n = keys_in(r), total = n * KW + (n - 1) * GAP;
    *x = (320 - total) / 2 + c * (KW + GAP);
    *w = KW;
  }
}

static int key_kind(int r, int c, char *ch) {
  if (r == 4) {
    static const int kinds[5] = {K_SHIFT, K_SYM, K_SPACE, K_DEL, K_DONE};
    return kinds[c];
  }
  *ch = (sym ? symbols : letters)[r][c];
  if (shift && !sym && *ch >= 'a' && *ch <= 'z')
    *ch = (char)(*ch - 'a' + 'A');
  return K_CHAR;
}

static void type_char(char ch) {
  if (len < max_len) {
    text[len++] = ch;
    text[len] = 0;
  }
  shift = 0; /* one capital, as phones do */
}

/* Presses key (r, c): 1 when that was done. */
static int press(int r, int c) {
  char ch = 0;
  switch (key_kind(r, c, &ch)) {
  case K_CHAR:
    type_char(ch);
    break;
  case K_SHIFT:
    shift = !shift;
    break;
  case K_SYM:
    sym = !sym;
    if (col >= keys_in(row))
      col = keys_in(row) - 1;
    break;
  case K_SPACE:
    type_char(' ');
    break;
  case K_DEL:
    if (len)
      text[--len] = 0;
    break;
  case K_DONE:
    return 1;
  }
  return 0;
}

/* The column in row `to` under the middle of key (from, c). */
static int under(int from, int c, int to) {
  int x, w, best = 0, bd = 1 << 30;
  key_rect(from, c, &x, &w);
  x += w / 2;
  for (int i = 0; i < keys_in(to); i++) {
    int kx, kw, d;
    key_rect(to, i, &kx, &kw);
    d = kx + kw / 2 - x;
    if (d < 0)
      d = -d;
    if (d < bd) {
      bd = d;
      best = i;
    }
  }
  return best;
}

int kbd_input(uint32_t keys) {
  if (!on)
    return -1;
  if (hid_touch_down()) {
    int tx = hid_touch_x(), ty = hid_touch_y();
    if (ty >= 6 && ty < 34 && tx >= 240) { /* "Cancel" in the header */
      on = 0;
      return -1;
    }
    for (int r = 0; r < NROW; r++) {
      int y = TOP + r * (KH + GAP);
      if (ty < y || ty >= y + KH)
        continue;
      for (int c = 0; c < keys_in(r); c++) {
        int x, w;
        key_rect(r, c, &x, &w);
        if (tx >= x && tx < x + w) {
          row = r;
          col = c;
          if (press(r, c)) {
            on = 0;
            return 1;
          }
        }
      }
    }
  }
  if (keys & KEY_SELECT) {
    on = 0;
    return -1;
  }
  if (keys & KEY_START) {
    on = 0;
    return 1;
  }
  if (keys & KEY_B && len)
    text[--len] = 0;
  if (keys & KEY_Y)
    shift = !shift;
  if (keys & KEY_LEFT)
    col = col > 0 ? col - 1 : keys_in(row) - 1;
  if (keys & KEY_RIGHT)
    col = col + 1 < keys_in(row) ? col + 1 : 0;
  if (keys & KEY_UP && row > 0) {
    col = under(row, col, row - 1);
    row--;
  }
  if (keys & KEY_DOWN && row + 1 < NROW) {
    col = under(row, col, row + 1);
    row++;
  }
  if (keys & KEY_A && press(row, col)) {
    on = 0;
    return 1;
  }
  return 0;
}

void kbd_draw(uint32_t accent) {
  static const uint32_t bg = RGB(26, 26, 26), keyc = RGB(52, 52, 58), special = RGB(40, 40, 48);
  char shown[KBD_MAX + 2];
  int n = 0, tw, x0;
  gfx_rect(SCREEN_BOTTOM, 0, 0, 320, 240, bg);
  gfx_round_rect(SCREEN_BOTTOM, 8, 6, 304, 28, 9, RGB(9, 9, 11));
  gfx_print(SCREEN_BOTTOM, 18, 12, FONT_BOLD, COLOR_WHITE, "%s", title);
  gfx_print(SCREEN_BOTTOM, 252, 13, FONT_SMALL, RGB(164, 164, 164), "Cancel");
  /* The box: the end of the text when it is longer than the box. */
  for (int i = 0; i < len; i++)
    shown[n++] = secret && i < len - 1 ? '*' : text[i];
  shown[n++] = '_';
  shown[n] = 0;
  gfx_round_rect(SCREEN_BOTTOM, 8, BOX_Y, 304, 28, 8, RGB(43, 43, 43));
  x0 = 0;
  while ((tw = gfx_text_width(FONT_REGULAR, shown + x0)) > 284 && shown[x0])
    x0++;
  gfx_print(SCREEN_BOTTOM, 18, BOX_Y + 6, FONT_REGULAR, COLOR_WHITE, "%s", shown + x0);
  for (int r = 0; r < NROW; r++) {
    int y = TOP + r * (KH + GAP);
    for (int c = 0; c < keys_in(r); c++) {
      int x, w;
      char ch = 0, label[8];
      int kind = key_kind(r, c, &ch);
      key_rect(r, c, &x, &w);
      gfx_round_rect(SCREEN_BOTTOM, x, y, w, KH, 6,
                     kind == K_DONE ? accent : (kind == K_SHIFT && shift) ? accent
                     : kind == K_CHAR ? keyc : special);
      if (kind == K_CHAR) {
        label[0] = ch;
        label[1] = 0;
      } else {
        static const char *const names[] = {"", "Shift", "", "Space", "Del", "Done"};
        const char *s = kind == K_SYM ? (sym ? "abc" : "#+=") : names[kind];
        int i = 0;
        for (; s[i] && i < 7; i++)
          label[i] = s[i];
        label[i] = 0;
      }
      tw = gfx_text_width(FONT_REGULAR, label);
      gfx_print(SCREEN_BOTTOM, x + (w - tw) / 2, y + 6, FONT_REGULAR,
                kind == K_DONE ? RGB(16, 36, 31) : COLOR_WHITE, "%s", label);
      if (r == row && c == col)
        gfx_rect_outline(SCREEN_BOTTOM, x - 2, y - 2, w + 4, KH + 4, 2, COLOR_WHITE);
    }
  }
}
