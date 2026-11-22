/* Music+: network places for AuroraOS's Music Player overlay, and music from
 * them onto the SD card.
 *
 *   Home      "+ Add over LAN", then the places in SD:/Aurora/Network.txt.
 *             A opens one, Y removes it, B leaves.
 *   Add over LAN
 *             The console hosts a small page (lanpage.c) while this screen is
 *             open; a laptop or phone on the same Wi-Fi saves a place there,
 *             and it is on the list at once, or sends songs from its own
 *             files to SD:/Music. B stops it.
 *   A place   Its folders and songs (MP3, WAV, AAF). A opens a folder or
 *             downloads a song, X downloads the folder's songs, B goes up.
 *             Songs go to SD:/Music/<Place>/..., as on the share.
 *
 * The Music Player overlay (L + Up + START) plays the places themselves and
 * the songs downloaded. Network places are SMB shares and HTTP folders, read
 * by netfiles.c and netsmb.c, AuroraOS's own code for the overlay. */
#include <aurora_app.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "disco.h"
#include "download.h"
#include "kbd.h"
#include "lanpage.h"
#include "netfiles.h"
#include "osnet.h"
#include "places.h"

#define TW 400
#define BW 320
#define SH 240

#define C_BG    RGB(26, 26, 26)
#define C_CARD  RGB(9, 9, 11)
#define C_ROW   RGB(43, 43, 43)
#define C_BAR   RGB(36, 36, 44)
#define C_TEXT2 RGB(164, 164, 164)
#define C_DIM   RGB(110, 110, 110)
#define C_BAD   RGB(255, 122, 122)

#define ROW_X    10
#define ROW_W    (BW - 20)
#define ROW_H    28
#define ROW_STEP 32
#define ROW_Y0   42
#define VISIBLE  5
#define BTN_Y    206
#define BTN_H    28
#define BTN_W    96

#define LIST_BYTES (64u * 1024u)
#define MAX_ENTS   512
#define QUEUE_MAX  256
#define WORK_US    14000u /* network work a frame, at most */

static const int btn_x[3] = {8, 112, 216};
static uint32_t accent;

enum { V_HOME, V_HOST, V_BROWSE, V_DOWNLOAD, V_FORM, V_FIND };
#define HOME_ADD 3 /* the rows before the places: Find, by hand, over LAN */
static int view = V_HOME, dirty = 1;
static uint32_t drawn_at;

/* Home */
static Place places[PLACES_MAX];
static int nplaces, hsel, htop, confirm = -1;
static int seen_saved, seen_songs;

/* Add by hand: the form, also filled in from Find. */
enum { F_NAME, F_FOLDER, F_USER, F_PASS, F_SAVE, F_ROWS };
static char f_name[40], f_folder[200], f_user[80], f_pass[80];
static int fsel;
static int kb_for = -1; /* what the keyboard types: an F_* field, or K_FIND_* */
enum { K_FIND_USER = 10, K_FIND_PASS };

/* Find on this network: the PCs, then one's shares. */
enum { FD_SEARCH, FD_PCS, FD_LOADING, FD_SHARES };
static int fd_state, fd_sel, fd_top, fd_pc, fd_fresh, fd_nshares;
static char fd_user[80], fd_pass[80], fd_why[120], fd_ip[16];
static char fd_shares[32][64];

/* A place's folder */
typedef struct {
  const char *name;
  int dir;
} Entry;
static char path[256];
static uint8_t *list_buf;
static Entry ents[MAX_ENTS];
static int nents, bsel, btop, listing, list_fresh;
static uint32_t list_prog;
static char list_why[96];

/* Downloads */
static char (*queue)[256];
static int nqueue, qat, dl_fresh, dl_got, dl_had, dl_bad;
static uint32_t dl_done, dl_total;
static char dl_why[96], dl_folder[256];

/* A message over the screen; A or B closes it. */
static char msg_title[64], msg_text[400];
static int msg_on;

/* ---------------------------------------------------------------- helpers */

static void message(const char *title, const char *text) {
  snprintf(msg_title, sizeof(msg_title), "%s", title);
  snprintf(msg_text, sizeof(msg_text), "%s", text ? text : "");
  msg_on = 1;
  dirty = 1;
}

/* `s` cut with "..." to `w` pixels, into `out`. */
static const char *fit(GfxFont f, const char *s, int w, char *out, size_t max) {
  size_t n = strlen(s);
  if (gfx_text_width(f, s) <= w || max < 4) {
    snprintf(out, max, "%s", s);
    return out;
  }
  if (n > max - 4)
    n = max - 4;
  while (n > 0) {
    memcpy(out, s, n);
    memcpy(out + n, "...", 4);
    if (gfx_text_width(f, out) <= w)
      return out;
    n--;
    while (n > 0 && ((unsigned char)s[n] & 0xC0u) == 0x80u)
      n--; /* not inside a character */
  }
  snprintf(out, max, "...");
  return out;
}

static void text_fit(Screen s, int x, int y, GfxFont f, uint32_t c, const char *t, int w) {
  char b[300];
  gfx_print(s, x, y, f, c, "%s", fit(f, t, w, b, sizeof(b)));
}

static void text_mid(Screen s, int cx, int y, GfxFont f, uint32_t c, const char *t, int w) {
  char b[300];
  fit(f, t, w, b, sizeof(b));
  gfx_print(s, cx - gfx_text_width(f, b) / 2, y, f, c, "%s", b);
}

/* Lines of `t` no wider than `w`, broken at spaces; returns the y after. */
static int text_wrap(Screen s, int x, int y, GfxFont f, uint32_t c, const char *t, int w) {
  char line[200];
  int lh = gfx_line_height(f);
  while (*t) {
    int n = 0, best = 0;
    while (t[n] && n < (int)sizeof(line) - 1) {
      line[n] = t[n];
      line[n + 1] = 0;
      if (gfx_text_width(f, line) > w)
        break;
      if (t[n + 1] == ' ' || !t[n + 1])
        best = n + 1;
      n++;
    }
    if (!best)
      best = n ? n : 1;
    memcpy(line, t, (size_t)best);
    line[best] = 0;
    gfx_print(s, x, y, f, c, "%s", line);
    y += lh;
    t += best;
    while (*t == ' ')
      t++;
  }
  return y;
}

static const char *place_of(const char *p, char *out, size_t max) {
  const char *s = p + 5, *e = strchr(s, '/');
  size_t n = e ? (size_t)(e - s) : strlen(s);
  if (n >= max)
    n = max - 1;
  memcpy(out, s, n);
  out[n] = 0;
  return out;
}

static const char *last_part(const char *p) {
  const char *f = p;
  for (; *p; p++)
    if (*p == '/' && p[1])
      f = p + 1;
  return f;
}

static int at_place_root(void) { return !strchr(path + 5, '/'); }

static void load_places(void) {
  nplaces = places_load(places, PLACES_MAX);
  if (hsel > HOME_ADD - 1 + nplaces)
    hsel = HOME_ADD - 1 + nplaces;
  dirty = 1;
}

/* Joins the saved Wi-Fi network, with a spinner meanwhile. */
static const char *joining_what = "";
static void waiting(uint32_t ms) {
  int a = (int)(ms / 100u) % 8;
  gfx_rect(SCREEN_BOTTOM, 0, 0, BW, SH, C_BG);
  text_mid(SCREEN_BOTTOM, BW / 2, 70, FONT_BOLD, COLOR_WHITE, joining_what, BW - 40);
  for (int i = 0; i < 8; i++)
    gfx_circle(SCREEN_BOTTOM, BW / 2 + (i % 4 - 2) * 18 + 9, 130 + (i / 4) * 18 - 9, 6,
               i == a ? accent : RGB(70, 74, 84));
  gfx_print(SCREEN_BOTTOM, 16, 214, FONT_SMALL, C_TEXT2, "%u.%u s",
            (unsigned)(ms / 1000u), (unsigned)(ms / 100u % 10u));
  gfx_present();
}

static int online(void) {
  if (!net_available()) {
    message("No network here", net_error());
    return 0;
  }
  joining_what = "Joining Wi-Fi...";
  if (!net_connect()) {
    message("Could not join Wi-Fi", net_error());
    return 0;
  }
  dirty = 1;
  return 1;
}

/* ---------------------------------------------------------------- views */

static void open_folder(const char *p) {
  if (p != path)
    snprintf(path, sizeof(path), "%s", p);
  nents = 0;
  bsel = btop = 0;
  listing = 1;
  list_fresh = 1;
  list_prog = 0;
  list_why[0] = 0;
  view = V_BROWSE;
  dirty = 1;
}

static void open_place(int i) {
  char p[256];
  if (!online())
    return;
  snprintf(p, sizeof(p), "net:/%s", places[i].name);
  open_folder(p);
}

static void go_up(void) {
  char *s;
  if (listing)
    netfiles_drop(); /* a listing under way is let go */
  if (at_place_root()) {
    view = V_HOME;
    listing = 0;
    dirty = 1;
    return;
  }
  s = strrchr(path, '/');
  *s = 0;
  open_folder(path);
}

static int cmp_ent(const void *a, const void *b) {
  const Entry *x = a, *y = b;
  if (x->dir != y->dir)
    return y->dir - x->dir;
  return strcasecmp(x->name, y->name);
}

static void listed(uint32_t count) {
  const uint8_t *p = list_buf;
  nents = 0;
  for (uint32_t i = 0; i < count && nents < MAX_ENTS; i++) {
    int dir = p[0] & AURORA_FILE_DIR;
    const char *name = (const char *)p + 1;
    if (dir || download_is_song(name))
      ents[nents++] = (Entry){name, dir};
    p += 2 + strlen(name);
  }
  qsort(ents, (size_t)nents, sizeof(Entry), cmp_ent);
}

static void start_host(void) {
  if (!online())
    return;
  netfiles_drop(); /* channel 0 rests while the page is up */
  {
    const char *ip = net_address();
    if (!ip || !ip[0] || !strcmp(ip, "0.0.0.0")) { /* no address: no page to open */
      message("Wi-Fi is not connected",
              "The 3DS has no address on the network. Check Settings > Wi-Fi, then try again.");
      return;
    }
  }
  if (!lanpage_start()) {
    message("Add over LAN could not start", lanpage_why());
    return;
  }
  seen_saved = seen_songs = 0;
  view = V_HOST;
  dirty = 1;
}

static void stop_host(void) {
  lanpage_stop();
  load_places();
  if (lanpage_saved())
    for (int i = 0; i < nplaces; i++)
      if (!strcasecmp(places[i].name, lanpage_last()))
        hsel = i + HOME_ADD;
  view = V_HOME;
  dirty = 1;
}

/* `path`/`name` into `out` (256 bytes): 0 when it does not fit. */
static int join(char *out, const char *name) {
  if (strlen(path) + 1 + strlen(name) >= 256)
    return 0;
  strcpy(out, path);
  strcat(out, "/");
  strcat(out, name);
  return 1;
}

static void queue_song(const char *name) {
  if (nqueue < QUEUE_MAX && join(queue[nqueue], name))
    nqueue++;
}

static void start_downloads(void) {
  char d[256];
  if (!nqueue) {
    message("No songs here", "This folder has no MP3, WAV or AAF files.");
    return;
  }
  qat = 0;
  dl_fresh = 1;
  dl_got = dl_had = dl_bad = 0;
  dl_done = dl_total = 0;
  dl_why[0] = 0;
  download_dest(queue[0], d, sizeof(d));
  snprintf(dl_folder, sizeof(dl_folder), "%s", d);
  *strrchr(dl_folder, '/') = 0;
  view = V_DOWNLOAD;
  dirty = 1;
}

static void downloads_over(int stopped) {
  char t[400];
  int n = snprintf(t, sizeof(t), "%d downloaded", dl_got);
  if (dl_had)
    n += snprintf(t + n, sizeof(t) - (size_t)n, ", %d already there", dl_had);
  if (dl_bad)
    n += snprintf(t + n, sizeof(t) - (size_t)n, ", %d failed (%s)", dl_bad, dl_why);
  if (stopped)
    n += snprintf(t + n, sizeof(t) - (size_t)n, ". The rest carries on next time.");
  else
    snprintf(t + n, sizeof(t) - (size_t)n, ". In SD:%s", dl_folder);
  message(stopped ? "Stopped" : dl_bad && !dl_got && !dl_had ? "Not downloaded" : "Downloaded", t);
  view = V_BROWSE;
  nqueue = 0;
  dirty = 1;
}

/* ---------------------------------------------------------------- by hand */

static void wipe(char *p, size_t n) {
  volatile char *v = p;
  while (n--)
    *v++ = 0;
}

static void open_form(void) {
  view = V_FORM;
  fsel = f_name[0] && f_folder[0] ? F_SAVE : F_NAME;
  dirty = 1;
}

static void form_clear(void) {
  f_name[0] = f_folder[0] = f_user[0] = 0;
  wipe(f_pass, sizeof(f_pass));
}

static void form_field(int f) {
  static const char *const titles[] = {"Name", "Folder", "User", "Password"};
  static char *const fields[] = {f_name, f_folder, f_user, f_pass};
  static const int sizes[] = {sizeof(f_name), sizeof(f_folder), sizeof(f_user), sizeof(f_pass)};
  kb_for = f;
  kbd_open(titles[f], fields[f], sizes[f] - 1, f == F_PASS);
}

/* Save: the same checks as Add over LAN's form (places.c). */
static void form_save(void) {
  char nm[40], addr[200], t[120];
  const char *e = 0;
  if (!places_name(f_name, nm, sizeof(nm))) {
    message("The place needs a name", "Type a name for it, such as PC music.");
    return;
  }
  if (!places_address(f_folder, addr, sizeof(addr), &e)) {
    message("That folder cannot be used", e);
    return;
  }
  if (!places_save(nm, addr, f_user, f_pass, &e)) {
    message("Not saved", e);
    return;
  }
  form_clear();
  load_places();
  for (int i = 0; i < nplaces; i++)
    if (!strcasecmp(places[i].name, nm))
      hsel = i + HOME_ADD;
  view = V_HOME;
  snprintf(t, sizeof(t), "\"%s\" is on the list, and in the Music Player.", nm);
  message("Saved", t);
}

/* ---------------------------------------------------------------- Find */

static void start_find(void) {
  if (!online())
    return;
  netfiles_drop(); /* the PCs' answers come while nothing else runs */
  fd_why[0] = 0;
  fd_sel = fd_top = 0;
  view = V_FIND;
  dirty = 1;
  if (!disco_start()) {
    snprintf(fd_why, sizeof(fd_why), "%s", disco_why());
    fd_state = FD_PCS;
    return;
  }
  fd_state = FD_SEARCH;
}

static void find_pick_pc(int i) {
  const DiscoPc *pc = disco_pc(i);
  char t[64];
  if (!pc)
    return;
  fd_pc = i;
  snprintf(fd_ip, sizeof(fd_ip), "%u.%u.%u.%u", (unsigned)(pc->ip >> 24), (unsigned)(pc->ip >> 16 & 255u),
           (unsigned)(pc->ip >> 8 & 255u), (unsigned)(pc->ip & 255u));
  snprintf(t, sizeof(t), "User on %s", pc->name[0] ? pc->name : fd_ip);
  kb_for = K_FIND_USER;
  kbd_open(t, fd_user, sizeof(fd_user) - 1, 0);
}

static void find_shares_done(uint32_t st, uint32_t count) {
  const uint8_t *e = list_buf;
  fd_nshares = 0;
  fd_sel = fd_top = 0;
  if (st != AURORA_FILE_OK) {
    snprintf(fd_why, sizeof(fd_why), "%s", netfiles_why());
  } else {
    fd_why[0] = 0;
    for (uint32_t i = 0; i < count && fd_nshares < 32; i++) {
      snprintf(fd_shares[fd_nshares++], sizeof(fd_shares[0]), "%s", (const char *)e + 1);
      e += 2 + strlen((const char *)e + 1);
    }
    if (!fd_nshares)
      snprintf(fd_why, sizeof(fd_why), "Signed in, but the PC shares no folders.");
  }
  netfiles_drop();
  fd_state = FD_SHARES;
  dirty = 1;
}

/* The keyboard was done (1) or cancelled (-1). */
static void kb_done(int r) {
  int f = kb_for;
  kb_for = -1;
  dirty = 1;
  if (f >= F_NAME && f <= F_PASS) {
    static char *const fields[] = {f_name, f_folder, f_user, f_pass};
    static const int sizes[] = {sizeof(f_name), sizeof(f_folder), sizeof(f_user), sizeof(f_pass)};
    if (r > 0) {
      snprintf(fields[f], (size_t)sizes[f], "%s", kbd_text());
      fsel = f + 1; /* on to the next, and from the password to Save */
    }
  } else if (f == K_FIND_USER && r > 0) {
    snprintf(fd_user, sizeof(fd_user), "%s", kbd_text());
    kb_for = K_FIND_PASS;
    kbd_open("Password", "", sizeof(fd_pass) - 1, 1);
  } else if (f == K_FIND_PASS && r > 0) {
    snprintf(fd_pass, sizeof(fd_pass), "%s", kbd_text());
    fd_state = FD_LOADING;
    fd_fresh = 1;
  }
}

/* ---------------------------------------------------------------- the work */

#define WIFI_LOST "The 3DS is not on Wi-Fi any more, so the page cannot be reached. Check Settings > Wi-Fi, then try again."

/* While the page is up, the Wi-Fi is looked at once a second: when it went,
 * the page stops and says so rather than showing an address nothing answers. */
static int wifi_gone(void) {
  static uint32_t looked;
  const char *ip;
  if (sys_millis() - looked < 1000u)
    return 0;
  looked = sys_millis();
  ip = net_address();
  return !ip || !ip[0] || !strcmp(ip, "0.0.0.0");
}

static void work(void) {
  uint64_t t0 = sys_micros();
  if (view == V_HOST && wifi_gone()) {
    lanpage_stop();
    message("Wi-Fi disconnected", WIFI_LOST);
    view = V_HOME;
    load_places();
    return;
  }
  do {
    if (view == V_HOST) {
      lanpage_step();
      if (!lanpage_on()) {
        const char *ip = net_address();
        if (!ip || !ip[0])
          message("Wi-Fi disconnected", WIFI_LOST);
        else
          message("Add over LAN stopped", lanpage_why());
        view = V_HOME;
        load_places();
        return;
      }
      if (lanpage_saved() != seen_saved) {
        seen_saved = lanpage_saved();
        load_places();
      }
      if (lanpage_songs() != seen_songs) {
        seen_songs = lanpage_songs();
        dirty = 1;
      }
    } else if (view == V_FIND && fd_state == FD_SEARCH) {
      if (disco_step()) {
        snprintf(fd_why, sizeof(fd_why), "%s", disco_why());
        fd_state = FD_PCS;
        dirty = 1;
        return;
      }
    } else if (view == V_FIND && fd_state == FD_LOADING && kb_for < 0) {
      uint32_t st = 0, res = 0;
      int done = netfiles_shares_step(fd_fresh, fd_ip, fd_user, fd_pass, list_buf, LIST_BYTES,
                                      &st, &res);
      fd_fresh = 0;
      if (done) {
        find_shares_done(st, res);
        return;
      }
    } else if (view == V_BROWSE && listing) {
      uint32_t st = 0, res = 0;
      int done = netfiles_step(list_fresh, path, AURORA_FILE_LIST, 0, list_buf,
                               LIST_BYTES, &list_prog, &st, &res);
      list_fresh = 0;
      if (done) {
        listing = 0;
        dirty = 1;
        if (st == AURORA_FILE_OK)
          listed(res);
        else
          snprintf(list_why, sizeof(list_why), "%s", netfiles_why());
        return;
      }
    } else if (view == V_DOWNLOAD) {
      char d[256];
      int r;
      if (!download_dest(queue[qat], d, sizeof(d))) {
        r = DL_FAILED;
      } else {
        r = download_step(dl_fresh, queue[qat], d, &dl_done, &dl_total);
        dl_fresh = 0;
      }
      if (r != DL_RUNNING) {
        if (r == DL_DONE)
          dl_got++;
        else if (r == DL_SKIPPED)
          dl_had++;
        else {
          dl_bad++;
          snprintf(dl_why, sizeof(dl_why), "%s", download_why());
        }
        dirty = 1;
        if (++qat >= nqueue) {
          downloads_over(0);
          return;
        }
        dl_fresh = 1;
      }
    } else {
      return;
    }
  } while (sys_micros() - t0 < WORK_US);
}

/* ---------------------------------------------------------------- drawing */

static void bar_top(const char *sub) {
  gfx_rect(SCREEN_TOP, 0, 0, TW, 24, C_BAR);
  gfx_rect(SCREEN_TOP, 0, 24, TW, 2, accent);
  gfx_print(SCREEN_TOP, 10, 4, FONT_BOLD, COLOR_WHITE, "Music+");
  if (sub)
    text_fit(SCREEN_TOP, 10 + gfx_text_width(FONT_BOLD, "Music+") + 10, 6, FONT_SMALL,
             C_TEXT2, sub, TW - 120);
}

static void card(int y, int h) { gfx_round_rect(SCREEN_TOP, 24, y, TW - 48, h, 14, C_CARD); }

static void draw_top(void) {
  char b[300];
  gfx_clear(SCREEN_TOP, C_BG);
  if (view == V_HOME) {
    bar_top("Network places");
    card(40, 150);
    if (hsel == 0) {
      gfx_print(SCREEN_TOP, 40, 54, FONT_TITLE, COLOR_WHITE, "Find on this network");
      text_wrap(SCREEN_TOP, 40, 86, FONT_REGULAR, COLOR_WHITE,
                "Looks for Windows PCs on this Wi-Fi, then lists a PC's shared "
                "folders once you type its user name and password.",
                TW - 80);
    } else if (hsel == 1) {
      gfx_print(SCREEN_TOP, 40, 54, FONT_TITLE, COLOR_WHITE, "Add by hand");
      text_wrap(SCREEN_TOP, 40, 86, FONT_REGULAR, COLOR_WHITE,
                "Type a shared folder's address (\\\\PC\\Share), its user and "
                "password on the 3DS's keyboard.",
                TW - 80);
    } else if (hsel == 2) {
      gfx_print(SCREEN_TOP, 40, 54, FONT_TITLE, COLOR_WHITE, "Add over LAN");
      text_wrap(SCREEN_TOP, 40, 86, FONT_REGULAR, COLOR_WHITE,
                "Add a network place from a laptop or phone on the same Wi-Fi: "
                "Music+ shows a web address to open there, and a code to type.",
                TW - 80);
    } else {
      const Place *p = &places[hsel - HOME_ADD];
      text_fit(SCREEN_TOP, 40, 54, FONT_TITLE, COLOR_WHITE, p->name, TW - 80);
      text_fit(SCREEN_TOP, 40, 84, FONT_REGULAR, C_TEXT2, p->address, TW - 80);
      if (p->user[0]) {
        snprintf(b, sizeof(b), "Signs in as %s%s%s", p->domain, p->domain[0] ? "\\" : "",
                 p->user);
        text_fit(SCREEN_TOP, 40, 106, FONT_SMALL, C_TEXT2, b, TW - 80);
      }
      snprintf(b, sizeof(b), "Songs you download go to SD:%s/%s", DOWNLOAD_DIR, p->name);
      text_fit(SCREEN_TOP, 40, 150, FONT_SMALL, COLOR_WHITE, b, TW - 80);
    }
    text_mid(SCREEN_TOP, TW / 2, 206, FONT_SMALL, C_TEXT2,
             "The Music Player overlay (L + Up + START) plays these places,", TW - 32);
    text_mid(SCREEN_TOP, TW / 2, 220, FONT_SMALL, C_TEXT2,
             "and the songs you download.", TW - 32);
  } else if (view == V_FORM) {
    bar_top("Add by hand");
    card(40, 170);
    gfx_print(SCREEN_TOP, 40, 50, FONT_TITLE, COLOR_WHITE, "A shared folder");
    text_wrap(SCREEN_TOP, 40, 82, FONT_SMALL, COLOR_WHITE,
              "Folder: \\\\PC\\Share\\Folder, best with the PC's IP address "
              "(ipconfig on the PC shows it), such as \\\\192.168.1.20\\Music. "
              "A drive letter such as Z: only works on that PC: use the address "
              "File Explorer shows beside it. An HTTP folder (http://...) works too.",
              TW - 80);
    text_wrap(SCREEN_TOP, 40, 150, FONT_SMALL, C_TEXT2,
              "User: PC\\name for an account on that PC, or a Microsoft account's "
              "email. Empty for a guest share. The password is kept on the SD card.",
              TW - 80);
  } else if (view == V_FIND) {
    bar_top("Find on this network");
    card(40, 170);
    if (fd_state == FD_SEARCH) {
      gfx_print(SCREEN_TOP, 40, 54, FONT_TITLE, COLOR_WHITE, "Looking for PCs...");
      text_wrap(SCREEN_TOP, 40, 90, FONT_REGULAR, COLOR_WHITE,
                "Windows PCs with file sharing on, on this Wi-Fi, answer in a few seconds.",
                TW - 80);
    } else if (fd_state == FD_PCS) {
      gfx_print(SCREEN_TOP, 40, 54, FONT_TITLE, COLOR_WHITE, "Pick a PC");
      text_wrap(SCREEN_TOP, 40, 90, FONT_REGULAR, COLOR_WHITE,
                "Then type its user name (PC\\name, or a Microsoft account's email) and "
                "password to see its shared folders.",
                TW - 80);
    } else {
      const DiscoPc *pc = disco_pc(fd_pc);
      snprintf(b, sizeof(b), "%s", pc && pc->name[0] ? pc->name : fd_ip);
      text_fit(SCREEN_TOP, 40, 54, FONT_TITLE, COLOR_WHITE, b, TW - 80);
      snprintf(b, sizeof(b), "\\\\%s, as %s", fd_ip, fd_user[0] ? fd_user : "a guest");
      text_fit(SCREEN_TOP, 40, 86, FONT_REGULAR, C_TEXT2, b, TW - 80);
      text_wrap(SCREEN_TOP, 40, 116, FONT_REGULAR, COLOR_WHITE,
                fd_state == FD_LOADING ? "Signing in..." : "Pick a shared folder to add it.",
                TW - 80);
    }
  } else if (view == V_HOST) {
    const char *ip = net_address();
    bar_top("Add over LAN");
    card(40, 170);
    gfx_print(SCREEN_TOP, 40, 50, FONT_REGULAR, C_TEXT2,
              "On a laptop or phone on this Wi-Fi, open");
    snprintf(b, sizeof(b), "http://%s:%u/", ip && ip[0] ? ip : "?", (unsigned)LANPAGE_PORT);
    text_fit(SCREEN_TOP, 40, 74, FONT_TITLE, accent, b, TW - 80);
    gfx_print(SCREEN_TOP, 40, 108, FONT_REGULAR, C_TEXT2, "and type this code there:");
    snprintf(b, sizeof(b), "%04u", (unsigned)lanpage_code());
    gfx_text_scaled(SCREEN_TOP, 40, 132, 4, COLOR_WHITE, "%s", b);
    text_wrap(SCREEN_TOP, 40, 172, FONT_SMALL, C_TEXT2,
              "A place saved there shows up here, in Music+ and the Music "
              "Player at once. Songs sent from there go to SD:/Music.", TW - 80);
  } else {
    char place[48];
    place_of(path, place, sizeof(place));
    bar_top(place);
    card(40, 150);
    if (view == V_DOWNLOAD) {
      snprintf(b, sizeof(b), "Downloading %d of %d", qat + 1, nqueue);
      gfx_print(SCREEN_TOP, 40, 54, FONT_TITLE, COLOR_WHITE, "%s", b);
      text_fit(SCREEN_TOP, 40, 86, FONT_REGULAR, COLOR_WHITE, last_part(queue[qat]),
               TW - 80);
      snprintf(b, sizeof(b), "To SD:%s", dl_folder);
      text_fit(SCREEN_TOP, 40, 108, FONT_SMALL, C_TEXT2, b, TW - 80);
    } else {
      const char *where = strchr(path + 5, '/');
      text_fit(SCREEN_TOP, 40, 54, FONT_TITLE, COLOR_WHITE,
               bsel > 0 && bsel - 1 < nents ? ents[bsel - 1].name : (where ? last_part(path) : place),
               TW - 80);
      text_fit(SCREEN_TOP, 40, 84, FONT_SMALL, C_TEXT2, where ? where : "/", TW - 80);
      if (bsel > 0 && bsel - 1 < nents && !ents[bsel - 1].dir)
        gfx_print(SCREEN_TOP, 40, 116, FONT_REGULAR, COLOR_WHITE, "A downloads this song");
      else if (bsel > 0 && bsel - 1 < nents)
        gfx_print(SCREEN_TOP, 40, 116, FONT_REGULAR, COLOR_WHITE, "A opens this folder");
      gfx_print(SCREEN_TOP, 40, 138, FONT_REGULAR, COLOR_WHITE,
                "X downloads the songs in this folder");
      snprintf(b, sizeof(b), "Into SD:%s/%s%s", DOWNLOAD_DIR, place, where ? where : "");
      text_fit(SCREEN_TOP, 40, 166, FONT_SMALL, C_TEXT2, b, TW - 80);
    }
  }
}

static void button(int i, const char *key, const char *label) {
  char t[48];
  if (!label)
    return;
  snprintf(t, sizeof(t), "%s  %s", key, label);
  gfx_round_rect(SCREEN_BOTTOM, btn_x[i], BTN_Y, BTN_W, BTN_H, 9, C_ROW);
  text_mid(SCREEN_BOTTOM, btn_x[i] + BTN_W / 2, BTN_Y + 8, FONT_SMALL, COLOR_WHITE, t, BTN_W - 8);
}

static void row(int r, const char *left, const char *right, int selected, uint32_t lc) {
  int y = ROW_Y0 + r * ROW_STEP, rw = right ? gfx_text_width(FONT_SMALL, right) : 0;
  gfx_round_rect(SCREEN_BOTTOM, ROW_X, y, ROW_W, ROW_H, 8, C_ROW);
  text_fit(SCREEN_BOTTOM, ROW_X + 12, y + 7, FONT_REGULAR, lc, left, ROW_W - 34 - rw);
  if (right)
    gfx_print(SCREEN_BOTTOM, ROW_X + ROW_W - 10 - rw, y + 8, FONT_SMALL, C_TEXT2, "%s", right);
  if (selected)
    gfx_rect_outline(SCREEN_BOTTOM, ROW_X - 2, y - 2, ROW_W + 4, ROW_H + 4, 3, accent);
}

static void header(const char *title) {
  gfx_round_rect(SCREEN_BOTTOM, 8, 6, BW - 16, 28, 9, C_CARD);
  text_fit(SCREEN_BOTTOM, 18, 12, FONT_BOLD, COLOR_WHITE, title, BW - 36);
}

static void scroll_to(int *s, int *t, int n) {
  if (*s >= n)
    *s = n ? n - 1 : 0;
  if (*s < *t)
    *t = *s;
  if (*s >= *t + VISIBLE)
    *t = *s - VISIBLE + 1;
}

static void draw_bottom(void) {
  if (kbd_on() && !msg_on) {
    kbd_draw(accent);
    return;
  }
  gfx_rect(SCREEN_BOTTOM, 0, 0, BW, SH, C_BG);
  if (view == V_HOME) {
    static const char *const adds[HOME_ADD] = {"+ Find on this network", "+ Add by hand",
                                               "+ Add over LAN"};
    int n = HOME_ADD + nplaces;
    header("Music+");
    scroll_to(&hsel, &htop, n);
    for (int r = 0; r < VISIBLE && htop + r < n; r++) {
      int i = htop + r;
      if (i < HOME_ADD)
        row(r, adds[i], 0, hsel == i, accent);
      else
        row(r, places[i - HOME_ADD].name,
            !strncasecmp(places[i - HOME_ADD].address, "smb://", 6) ? "Share" : "HTTP",
            hsel == i, COLOR_WHITE);
    }
    if (!nplaces && htop == 0)
      text_mid(SCREEN_BOTTOM, BW / 2, ROW_Y0 + HOME_ADD * ROW_STEP + 12, FONT_SMALL, C_TEXT2,
               "No places yet: add one above.", BW - 40);
    button(0, "B", "Leave");
    button(1, "A", "Open");
    button(2, "Y", hsel >= HOME_ADD ? "Remove" : 0);
  } else if (view == V_FORM) {
    static const char *const labels[F_ROWS] = {"Name", "Folder", "User", "Password", "Save"};
    header("Add by hand");
    for (int r = 0; r < F_ROWS; r++) {
      char v[200];
      if (r == F_SAVE) {
        row(r, "Save", 0, fsel == r, accent);
        continue;
      }
      if (r == F_PASS) {
        size_t k = strlen(f_pass);
        if (k > 20)
          k = 20;
        memset(v, '*', k);
        v[k] = 0;
      } else {
        snprintf(v, sizeof(v), "%s", r == F_NAME ? f_name : r == F_FOLDER ? f_folder : f_user);
      }
      {
        char t[260];
        snprintf(t, sizeof(t), "%s: %s", labels[r], v[0] ? v : "-");
        row(r, t, 0, fsel == r, v[0] ? COLOR_WHITE : C_TEXT2);
      }
    }
    button(0, "B", "Back");
    button(1, "A", fsel == F_SAVE ? "Save" : "Type");
  } else if (view == V_FIND) {
    header(fd_state == FD_SHARES || fd_state == FD_LOADING ? "Shared folders" : "Windows PCs");
    if (fd_state == FD_SEARCH || fd_state == FD_LOADING) {
      text_mid(SCREEN_BOTTOM, BW / 2, 110, FONT_REGULAR, C_TEXT2,
               fd_state == FD_SEARCH ? "Looking..." : "Signing in...", BW - 40);
    } else if (fd_state == FD_PCS) {
      int n = disco_count() + 1;
      scroll_to(&fd_sel, &fd_top, n);
      for (int r = 0; r < VISIBLE && fd_top + r < n; r++) {
        int i = fd_top + r;
        if (i == disco_count()) {
          row(r, "Search again", 0, fd_sel == i, accent);
        } else {
          const DiscoPc *pc = disco_pc(i);
          char ip[16];
          snprintf(ip, sizeof(ip), "%u.%u.%u.%u", (unsigned)(pc->ip >> 24),
                   (unsigned)(pc->ip >> 16 & 255u), (unsigned)(pc->ip >> 8 & 255u),
                   (unsigned)(pc->ip & 255u));
          row(r, pc->name[0] ? pc->name : ip, pc->name[0] ? ip : 0, fd_sel == i, COLOR_WHITE);
        }
      }
      if (!disco_count() && fd_why[0])
        text_wrap(SCREEN_BOTTOM, 20, ROW_Y0 + ROW_STEP + 10, FONT_SMALL, C_TEXT2, fd_why, BW - 40);
    } else {
      scroll_to(&fd_sel, &fd_top, fd_nshares ? fd_nshares : 1);
      for (int r = 0; r < VISIBLE && fd_top + r < fd_nshares; r++)
        row(r, fd_shares[fd_top + r], 0, fd_sel == fd_top + r, COLOR_WHITE);
      if (fd_why[0]) {
        text_mid(SCREEN_BOTTOM, BW / 2, ROW_Y0 + 8, FONT_SMALL, C_BAD, "Could not list them:", BW - 40);
        text_wrap(SCREEN_BOTTOM, 20, ROW_Y0 + 24, FONT_SMALL, C_TEXT2, fd_why, BW - 40);
      }
    }
    button(0, "B", "Back");
    button(1, "A", fd_state == FD_PCS ? "Open" : fd_state == FD_SHARES ? (fd_why[0] ? "Sign in" : "Add") : 0);
  } else if (view == V_HOST) {
    char t[96];
    const char *in_name;
    uint32_t in_done, in_total;
    header("Add over LAN");
    snprintf(t, sizeof(t), "%d place%s saved, %d song%s received, %d visit%s", lanpage_saved(),
             lanpage_saved() == 1 ? "" : "s", lanpage_songs(), lanpage_songs() == 1 ? "" : "s",
             lanpage_visits(), lanpage_visits() == 1 ? "" : "s");
    gfx_print(SCREEN_BOTTOM, 16, 46, FONT_SMALL, C_TEXT2, "%s", t);
    if (lanpage_receiving(&in_name, &in_done, &in_total)) {
      int w = in_total ? (int)((uint64_t)(BW - 40) * in_done / in_total) : 0;
      text_fit(SCREEN_BOTTOM, 20, 80, FONT_REGULAR, COLOR_WHITE, in_name, BW - 40);
      gfx_round_rect(SCREEN_BOTTOM, 20, 104, BW - 40, 10, 5, C_ROW);
      if (w > 0)
        gfx_round_rect(SCREEN_BOTTOM, 20, 104, w, 10, 5, accent);
      snprintf(t, sizeof(t), "Receiving: %u of %u KB", (unsigned)(in_done / 1024u),
               (unsigned)(in_total / 1024u));
      gfx_print(SCREEN_BOTTOM, 20, 122, FONT_SMALL, C_TEXT2, "%s", t);
    } else {
      for (int i = 0, r = 0; i < nplaces && r < 4; i++, r++)
        row(r + 1, places[i].name,
            !strcasecmp(places[i].name, lanpage_last()) && lanpage_saved() ? "new" : 0, 0,
            COLOR_WHITE);
      if (!nplaces)
        text_mid(SCREEN_BOTTOM, BW / 2, 100, FONT_REGULAR, C_TEXT2,
                 "Waiting for a place or songs...", BW - 40);
    }
    button(0, "B", "Stop");
  } else if (view == V_BROWSE) {
    char t[64];
    int n = 1 + nents;
    header(at_place_root() ? path + 5 : last_part(path));
    if (listing) {
      text_mid(SCREEN_BOTTOM, BW / 2, 110, FONT_REGULAR, C_TEXT2, "Loading...", BW - 40);
    } else {
      scroll_to(&bsel, &btop, n);
      for (int r = 0; r < VISIBLE && btop + r < n; r++) {
        int i = btop + r;
        if (i == 0) {
          row(r, "..", at_place_root() ? "places" : "up a folder", bsel == 0, COLOR_WHITE);
        } else {
          snprintf(t, sizeof(t), "%s%s", ents[i - 1].name, ents[i - 1].dir ? "/" : "");
          row(r, t, 0, bsel == i, ents[i - 1].dir ? COLOR_WHITE : RGB(220, 240, 235));
        }
      }
      if (list_why[0]) {
        text_mid(SCREEN_BOTTOM, BW / 2, ROW_Y0 + ROW_STEP + 8, FONT_SMALL, C_BAD,
                 "Could not open this:", BW - 40);
        text_wrap(SCREEN_BOTTOM, 20, ROW_Y0 + ROW_STEP + 24, FONT_SMALL, C_TEXT2, list_why, BW - 40);
      } else if (!nents) {
        text_mid(SCREEN_BOTTOM, BW / 2, ROW_Y0 + ROW_STEP + 12, FONT_SMALL, C_TEXT2,
                 "No folders or songs here.", BW - 40);
      }
    }
    button(0, "B", "Back");
    button(1, "A", bsel == 0 ? "Up" : bsel - 1 < nents && ents[bsel - 1].dir ? "Open" : "Download");
    button(2, "X", "All songs");
  } else {
    char t[80];
    uint32_t pct = dl_total ? (uint32_t)((uint64_t)dl_done * 100u / dl_total) : 0;
    header("Downloading");
    snprintf(t, sizeof(t), "Song %d of %d", qat + 1, nqueue);
    gfx_print(SCREEN_BOTTOM, 20, 56, FONT_BOLD, COLOR_WHITE, "%s", t);
    text_fit(SCREEN_BOTTOM, 20, 80, FONT_REGULAR, C_TEXT2, last_part(queue[qat]), BW - 40);
    gfx_round_rect(SCREEN_BOTTOM, 20, 112, BW - 40, 10, 5, C_ROW);
    if (pct)
      gfx_round_rect(SCREEN_BOTTOM, 20, 112, (BW - 40) * (int)pct / 100, 10, 5, accent);
    snprintf(t, sizeof(t), "%u of %u KB", (unsigned)(dl_done / 1024u), (unsigned)(dl_total / 1024u));
    gfx_print(SCREEN_BOTTOM, 20, 130, FONT_SMALL, C_TEXT2, "%s", t);
    snprintf(t, sizeof(t), "%d done, %d already there, %d failed", dl_got, dl_had, dl_bad);
    gfx_print(SCREEN_BOTTOM, 20, 152, FONT_SMALL, C_TEXT2, "%s", t);
    button(0, "B", "Stop");
  }
  if (confirm >= 0) {
    char t[80];
    gfx_rect_blend(SCREEN_BOTTOM, 0, 0, BW, SH, COLOR_BLACK, 150);
    gfx_round_rect(SCREEN_BOTTOM, 28, 66, BW - 56, 108, 14, C_BAR);
    snprintf(t, sizeof(t), "Remove %s?", places[confirm].name);
    text_mid(SCREEN_BOTTOM, BW / 2, 84, FONT_BOLD, accent, t, BW - 80);
    text_mid(SCREEN_BOTTOM, BW / 2, 110, FONT_SMALL, C_TEXT2,
             "Songs already downloaded stay.", BW - 80);
    text_mid(SCREEN_BOTTOM, BW / 2, 142, FONT_REGULAR, COLOR_WHITE, "A  Remove      B  Keep", BW - 80);
  } else if (msg_on) {
    int y;
    gfx_rect_blend(SCREEN_BOTTOM, 0, 0, BW, SH, COLOR_BLACK, 150);
    gfx_round_rect(SCREEN_BOTTOM, 20, 50, BW - 40, 140, 14, C_BAR);
    text_mid(SCREEN_BOTTOM, BW / 2, 64, FONT_BOLD, accent, msg_title, BW - 72);
    y = text_wrap(SCREEN_BOTTOM, 36, 90, FONT_SMALL, COLOR_WHITE, msg_text, BW - 72);
    (void)y;
    text_mid(SCREEN_BOTTOM, BW / 2, 168, FONT_SMALL, C_TEXT2, "A  OK", BW - 72);
  }
}

static void draw(void) {
  draw_top();
  draw_bottom();
  dirty = 0;
  drawn_at = sys_millis();
}

/* ---------------------------------------------------------------- input */

static int tapped_row(int top, int n) {
  int ty, r;
  if (!hid_touch_down())
    return -1;
  ty = hid_touch_y();
  r = (ty - ROW_Y0) / ROW_STEP;
  if (ty < ROW_Y0 || r >= VISIBLE || top + r >= n)
    return -1;
  return top + r;
}

static uint32_t tapped_button(void) {
  if (!hid_touch_down())
    return 0;
  for (int i = 0; i < 3; i++)
    if (hid_touch_in(btn_x[i], BTN_Y, BTN_W, BTN_H))
      return i == 0 ? KEY_B : i == 1 ? KEY_A : (view == V_HOME ? KEY_Y : KEY_X);
  return 0;
}

static void input(uint32_t k) {
  int t;
  if (kbd_on() && !msg_on) {
    int r = kbd_input(k);
    if (r)
      kb_done(r);
    if (k || hid_touch_down())
      dirty = 1;
    return;
  }
  if (msg_on) {
    if (k & (KEY_A | KEY_B) || hid_touch_down()) {
      msg_on = 0;
      dirty = 1;
    }
    return;
  }
  if (confirm >= 0) {
    if (k & KEY_A) {
      places_remove(places[confirm].name);
      load_places();
    }
    if (k & (KEY_A | KEY_B)) {
      confirm = -1;
      dirty = 1;
    }
    return;
  }
  k |= tapped_button();
  if (k)
    dirty = 1;
  switch (view) {
  case V_HOME:
    if ((t = tapped_row(htop, HOME_ADD + nplaces)) >= 0) {
      if (t == hsel)
        k |= KEY_A;
      hsel = t;
      dirty = 1;
    }
    if (k & KEY_UP && hsel > 0)
      hsel--;
    if (k & KEY_DOWN && hsel < HOME_ADD - 1 + nplaces)
      hsel++;
    if (k & (KEY_B | KEY_START))
      app_quit();
    else if (k & KEY_A && hsel == 0)
      start_find();
    else if (k & KEY_A && hsel == 1) {
      form_clear();
      open_form();
    } else if (k & KEY_A && hsel == 2)
      start_host();
    else if (k & KEY_A)
      open_place(hsel - HOME_ADD);
    else if (k & KEY_Y && hsel >= HOME_ADD)
      confirm = hsel - HOME_ADD;
    break;
  case V_FORM:
    if ((t = tapped_row(0, F_ROWS)) >= 0) {
      if (t == fsel)
        k |= KEY_A;
      fsel = t;
    }
    if (k & KEY_UP && fsel > 0)
      fsel--;
    if (k & KEY_DOWN && fsel < F_ROWS - 1)
      fsel++;
    if (k & KEY_B) {
      form_clear();
      view = V_HOME;
    } else if (k & KEY_A) {
      if (fsel == F_SAVE)
        form_save();
      else
        form_field(fsel);
    }
    break;
  case V_FIND:
    if (k & KEY_B) {
      if (fd_state == FD_SHARES || fd_state == FD_LOADING) {
        netfiles_drop();
        fd_state = FD_PCS;
        fd_sel = fd_pc;
      } else {
        disco_stop();
        view = V_HOME;
      }
      wipe(fd_pass, sizeof(fd_pass));
      break;
    }
    if (fd_state == FD_PCS) {
      int n = disco_count() + 1;
      if ((t = tapped_row(fd_top, n)) >= 0) {
        if (t == fd_sel)
          k |= KEY_A;
        fd_sel = t;
      }
      if (k & KEY_UP && fd_sel > 0)
        fd_sel--;
      if (k & KEY_DOWN && fd_sel < n - 1)
        fd_sel++;
      if (k & KEY_A) {
        if (fd_sel == disco_count())
          start_find();
        else
          find_pick_pc(fd_sel);
      }
    } else if (fd_state == FD_SHARES) {
      if (fd_why[0]) {
        if (k & KEY_A)
          find_pick_pc(fd_pc); /* sign in again */
        break;
      }
      if ((t = tapped_row(fd_top, fd_nshares)) >= 0) {
        if (t == fd_sel)
          k |= KEY_A;
        fd_sel = t;
      }
      if (k & KEY_UP && fd_sel > 0)
        fd_sel--;
      if (k & KEY_DOWN && fd_sel < fd_nshares - 1)
        fd_sel++;
      if (k & KEY_A && fd_nshares) {
        snprintf(f_name, sizeof(f_name), "%s", fd_shares[fd_sel]);
        snprintf(f_folder, sizeof(f_folder), "\\\\%s\\%s", fd_ip, fd_shares[fd_sel]);
        snprintf(f_user, sizeof(f_user), "%s", fd_user);
        snprintf(f_pass, sizeof(f_pass), "%s", fd_pass);
        wipe(fd_pass, sizeof(fd_pass));
        open_form(); /* a look, a name, then Save */
      }
    }
    break;
  case V_HOST:
    if (k & KEY_B)
      stop_host();
    break;
  case V_BROWSE:
    if (!listing && (t = tapped_row(btop, 1 + nents)) >= 0) {
      if (t == bsel)
        k |= KEY_A;
      bsel = t;
      dirty = 1;
    }
    if (k & KEY_B) {
      go_up();
      break;
    }
    if (listing)
      break;
    if (k & KEY_UP && bsel > 0)
      bsel--;
    if (k & KEY_DOWN && bsel < nents)
      bsel++;
    if (k & KEY_A) {
      if (bsel == 0) {
        go_up();
      } else if (ents[bsel - 1].dir) {
        char p[256];
        if (join(p, ents[bsel - 1].name))
          open_folder(p);
        else
          message("Too deep", "That folder's path is too long to open.");
      } else {
        nqueue = 0;
        queue_song(ents[bsel - 1].name);
        start_downloads();
      }
    } else if (k & KEY_X && !list_why[0]) {
      nqueue = 0;
      for (int i = 0; i < nents; i++)
        if (!ents[i].dir)
          queue_song(ents[i].name);
      start_downloads();
    }
    break;
  case V_DOWNLOAD:
    if (k & KEY_B) {
      download_stop();
      netfiles_drop();
      downloads_over(1);
    }
    break;
  }
}

/* HOME, or leaving: nothing stays hosted, no connection stays open. */
static void leave(void) {
  disco_stop();
  lanpage_stop();
  download_stop();
  netfiles_drop();
}

int main(void) {
  accent = sys_accent();
  if (!accent)
    accent = COLOR_AURORA;
  list_buf = malloc(LIST_BYTES);
  queue = malloc(sizeof(*queue) * QUEUE_MAX);
  if (!list_buf || !queue) {
    printf("Not enough memory.\nSTART to leave.\n");
    hid_wait(KEY_START);
    return 0;
  }
  atexit(leave);
  net_on_wait(waiting);
  load_places();
  while (app_loop()) {
    input(hid_keys_down());
    work();
    if (dirty || ((view == V_DOWNLOAD || view == V_HOST || listing ||
                   (view == V_FIND && (fd_state == FD_SEARCH || fd_state == FD_LOADING))) &&
                  sys_millis() - drawn_at >= 250u))
      draw();
  }
  return 0;
}
