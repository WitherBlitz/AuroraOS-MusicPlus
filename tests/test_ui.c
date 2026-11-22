/* Music+'s screens on the PC: the real main.c, places.c, lanpage.c,
 * download.c and AuroraOS's netfiles.c/netsmb.c, with the SDK's drawing and
 * buttons standing in (sdk_pc.c) and a script pressing the buttons, while a
 * thread plays the laptop on the Add over LAN page and a local SMB server
 * plays the PC with the music. Screenshots go to <work>/shots (render.py).
 *
 *   test_ui <work folder> <media folder> <smb port> */
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <winsock2.h>
#include <windows.h>

#include "lanpage.h"
#include "osnet.h"
#include "places.h"

int musicplus_main(void);
void ui_shot(const char *name);
int ui_shows(const char *text);
extern char ui_shots_dir[300];
extern char mp_root[260];
void net_pc_init(void);
int net_pc_port_open(u32 port);

#define KEY_A    (1u << 0)
#define KEY_B    (1u << 1)
#define KEY_X    (1u << 10)
#define KEY_Y    (1u << 11)
#define KEY_DOWN (1u << 7)
#define KEY_UP   (1u << 6)
#define KEY_START (1u << 3)

static int checks, fails, smb_port;
static char media[260];

#define CHECK(c, ...)                                                          \
  do {                                                                         \
    checks++;                                                                  \
    if (!(c)) {                                                                \
      fails++;                                                                 \
      printf("  FAIL line %d: ", __LINE__);                                    \
      printf(__VA_ARGS__);                                                     \
      printf("\n");                                                            \
    }                                                                          \
  } while (0)

/* ---- the laptop */

static volatile int laptop_done, laptop_status;

static DWORD WINAPI laptop(LPVOID arg) {
  char body[512], req[1024], resp[8192];
  struct sockaddr_in sa;
  SOCKET s;
  int n = 0, r;
  DWORD to = 8000;
  (void)arg;
  snprintf(body, sizeof body,
           "code=%u&name=PC+music&path=smb%%3A%%2F%%2F127.0.0.1%%3A%d%%2FMUSIC"
           "&user=tester&pass=Test-Pass-1",
           (unsigned)lanpage_code(), smb_port);
  snprintf(req, sizeof req,
           "POST /save HTTP/1.1\r\nHost: 3ds\r\nContent-Type: application/x-www-form-urlencoded\r\n"
           "Content-Length: %u\r\n\r\n%s",
           (unsigned)strlen(body), body);
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons(LANPAGE_PORT);
  sa.sin_addr.s_addr = htonl(0x7F000001u);
  s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
  if (connect(s, (struct sockaddr *)&sa, sizeof sa) == 0) {
    send(s, req, (int)strlen(req), 0);
    while ((r = recv(s, resp + n, (int)sizeof(resp) - 1 - n, 0)) > 0)
      n += r;
  }
  resp[n] = 0;
  closesocket(s);
  laptop_status = n > 12 ? atoi(resp + 9) : -1;
  laptop_done = 1;
  return 0;
}

/* A song from the laptop's files, sent as the page sends it: 1 MB, slowly
 * enough to see it come in. */
#define SONG_BYTES (1u << 20)
static volatile int song_done, song_status;
static char *song;

static DWORD WINAPI laptop_song(LPVOID arg) {
  char req[512], resp[2048];
  struct sockaddr_in sa;
  SOCKET s;
  int n = 0, r;
  DWORD to = 8000;
  (void)arg;
  song = malloc(SONG_BYTES);
  for (uint32_t i = 0; i < SONG_BYTES; i++)
    song[i] = (char)(i * 7u + (i >> 9));
  snprintf(req, sizeof req,
           "POST /upload?code=%u&folder=From%%20PC&name=My%%20Song.mp3 HTTP/1.1\r\nHost: 3ds\r\n"
           "Content-Length: %u\r\n\r\n",
           (unsigned)lanpage_code(), SONG_BYTES);
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons(LANPAGE_PORT);
  sa.sin_addr.s_addr = htonl(0x7F000001u);
  s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
  if (connect(s, (struct sockaddr *)&sa, sizeof sa) == 0) {
    send(s, req, (int)strlen(req), 0);
    for (uint32_t at = 0; at < SONG_BYTES; at += 65536u) {
      send(s, song + at, 65536, 0);
      Sleep(60);
    }
    while ((r = recv(s, resp + n, (int)sizeof(resp) - 1 - n, 0)) > 0)
      n += r;
  }
  resp[n] = 0;
  closesocket(s);
  song_status = n > 12 ? atoi(resp + 9) : -1;
  song_done = 1;
  return 0;
}

/* ---- the script: a phase at a time, each waiting for what it needs */

enum { S_HOME, S_TO_LAN, S_HOST, S_SAVED, S_SONG, S_SONG_DONE, S_BACK, S_PLACE, S_BROWSE,
       S_DOWNLOADING, S_DONE, S_SUB, S_UP, S_HOME2, S_CONFIRM, S_REMOVED, S_NOWIFI, S_WIFI_BACK,
       S_HOST2, S_LOST, S_FORM, S_KB_NAME, S_NAMED, S_FOLDERED, S_USERED, S_PASSED, S_HAND_SAVED,
       S_FIND, S_FIND_PCS, S_FIND_USER, S_FIND_PASS, S_FIND_SHARES, S_FIND_FORM, S_FIND_SAVED,
       S_END };

/* ---- typing on the on-screen keyboard by tapping its keys (kbd.c's layout) */
static const char *const kb_rows[2][4] = {
    {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"},
    {"1234567890", "\\/:.-_@#$%", "!&*()+=?'", ";,~^[]{}"}};
static int taps[256][2], ntaps, tap_at, tap_gap, kb_sym;

static void tap_key(int r, int c) {
  int x, n;
  if (r == 4) {
    static const int ws[5] = {46, 46, 108, 46, 54};
    x = 4;
    for (int i = 0; i < c; i++)
      x += ws[i] + 3;
    x += ws[c] / 2;
  } else {
    n = (int)strlen(kb_rows[kb_sym][r]);
    x = (320 - (n * 28 + (n - 1) * 3)) / 2 + c * 31 + 14;
  }
  taps[ntaps][0] = x;
  taps[ntaps][1] = 76 + r * 31 + 14;
  ntaps++;
}

/* Taps for `t`, then Done. */
static void type_text(const char *t) {
  ntaps = tap_at = 0;
  kb_sym = 0;
  for (; *t; t++) {
    char ch = *t, low = (char)(ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch);
    int found = 0;
    if (ch == ' ') {
      tap_key(4, 2);
      continue;
    }
    for (int page = 0; page < 2 && !found; page++)
      for (int r = 0; r < 4 && !found; r++) {
        const char *k = strchr(kb_rows[page][r], page ? ch : low);
        if (!k)
          continue;
        if (kb_sym != page) {
          tap_key(4, 1); /* the other page */
          kb_sym = page;
        }
        if (ch != low)
          tap_key(4, 0); /* shift, for one capital */
        tap_key(r, (int)(k - kb_rows[page][r]));
        found = 1;
      }
  }
  tap_key(4, 4); /* Done */
}

int ui_script_touch(int *x, int *y) {
  if (tap_at >= ntaps)
    return 0;
  if (tap_gap) { /* a frame up between taps */
    tap_gap = 0;
    return 0;
  }
  *x = taps[tap_at][0];
  *y = taps[tap_at][1];
  tap_at++;
  tap_gap = 1;
  return 1;
}

static int typing(void) { return tap_at < ntaps; }

static PROCESS_INFORMATION pi; /* the stand-in PC (nbns_pc.py), stopped at the end */
extern const char *pc_address; /* sdk_pc.c: the console's address, "" for none */
static int phase, frames, timeout_shown;
static HANDLE th;

static int seen; /* frames since the phase's screen came up */

static void next(int p) {
  phase = p;
  frames = 0;
  seen = 0;
}

static char *card_read(const char *rel) {
  FILE *f = fopen(mp_sd(rel), "rb");
  static char t[8192];
  size_t n = 0;
  t[0] = 0;
  if (f) {
    n = fread(t, 1, sizeof t - 1, f);
    fclose(f);
  }
  t[n] = 0;
  return t;
}

static int same_file(const char *a, const char *b) {
  FILE *x = fopen(a, "rb"), *y = fopen(b, "rb");
  int ok = x && y, ca, cb;
  while (ok) {
    ca = fgetc(x);
    cb = fgetc(y);
    if (ca != cb)
      ok = 0;
    if (ca == EOF || cb == EOF)
      break;
  }
  if (x)
    fclose(x);
  if (y)
    fclose(y);
  return ok;
}

int ui_script_running(void) { return phase != S_END; }

uint32_t ui_script_keys(void) {
  frames++;
  if (frames > 60 * 40) { /* 40 s in any one phase */
    if (!timeout_shown) {
      CHECK(0, "phase %d timed out", phase);
      printf("  laptop done %d, status %d; Network.txt: %s\n", laptop_done, laptop_status,
             card_read(PLACES_FILE));
    }
    timeout_shown = 1;
    next(S_END);
    return KEY_B;
  }
  switch (phase) {
  case S_HOME:
    if (frames < 5)
      return 0;
    ui_shot("1-home-empty");
    CHECK(ui_shows("+ Find on this network") && ui_shows("+ Add by hand") &&
              ui_shows("+ Add over LAN") && ui_shows("No places yet"),
          "the empty home, with the three ways to add");
    next(S_TO_LAN);
    return 0;
  case S_TO_LAN: /* the third row */
    if (frames == 2 || frames == 4)
      return KEY_DOWN;
    if (frames < 6)
      return 0;
    next(S_HOST);
    return KEY_A;
  case S_HOST:
    if (!ui_shows("type this code"))
      return 0;
    ui_shot("2-host");
    CHECK(net_pc_port_open(LANPAGE_PORT), "the page is up");
    th = CreateThread(NULL, 0, laptop, NULL, 0, NULL);
    next(S_SAVED);
    return 0;
  case S_SAVED:
    if (!laptop_done || !ui_shows("PC music"))
      return 0;
    ui_shot("3-host-saved");
    CHECK(laptop_status == 200, "the laptop's save: %d", laptop_status);
    CHECK(strstr(card_read(PLACES_FILE), "[PC music]") != 0, "in Network.txt");
    CHECK(ui_shows("1 place saved, 0 songs received"), "the count");
    th = CreateThread(NULL, 0, laptop_song, NULL, 0, NULL);
    next(S_SONG);
    return 0;
  case S_SONG:
    if (!ui_shows("Receiving:"))
      return 0;
    ui_shot("3b-host-receiving");
    CHECK(ui_shows("My Song.mp3"), "the song's name while it comes in");
    next(S_SONG_DONE);
    return 0;
  case S_SONG_DONE: {
    char p[300];
    if (!song_done || !ui_shows("1 song received"))
      return 0;
    ui_shot("3c-host-song");
    snprintf(p, sizeof p, "%s", mp_sd("/Music/From PC/My Song.mp3"));
    {
      FILE *f = fopen(p, "rb");
      char *d = malloc(SONG_BYTES + 1);
      size_t n = f ? fread(d, 1, SONG_BYTES + 1, f) : 0;
      CHECK(song_status == 200 && n == SONG_BYTES && !memcmp(d, song, SONG_BYTES),
            "the song on the card: %d, %u bytes", song_status, (unsigned)n);
      if (f)
        fclose(f);
      free(d);
    }
    next(S_BACK);
    return KEY_B;
  }
  case S_BACK:
    if (frames < 3)
      return 0;
    CHECK(!net_pc_port_open(LANPAGE_PORT), "B stopped the page");
    ui_shot("4-home-places");
    CHECK(ui_shows("PC music") && !ui_shows("No places yet"), "the place on the list");
    next(S_PLACE);
    return KEY_DOWN;
  case S_PLACE:
    if (frames < 3)
      return 0;
    ui_shot("5-place-selected");
    CHECK(ui_shows("smb://127.0.0.1") && ui_shows("Signs in as tester"), "its details on top");
    next(S_BROWSE);
    return KEY_A;
  case S_BROWSE:
    if (ui_shows("Loading...") || !ui_shows("01-first.mp3"))
      return 0;
    ui_shot("6-browse");
    CHECK(ui_shows("Sub/") && ui_shows("02-second.mp3"), "the share's folder, then its songs");
    next(S_DOWNLOADING);
    return KEY_X;
  case S_DOWNLOADING:
    if (frames == 2 && ui_shows("Downloading"))
      ui_shot("7-downloading");
    if (!ui_shows("In SD:"))
      return 0;
    ui_shot("8-downloaded");
    {
      static const char *songs[] = {"01-first.mp3", "02-second.mp3", "03-third.mp3",
                                    "aurora-song.mp3", "long.mp3"};
      for (int i = 0; i < 5; i++) {
        char a[600], b[600];
        snprintf(a, sizeof a, "%s/%s", media, songs[i]);
        snprintf(b, sizeof b, "/Music/PC music/%s", songs[i]);
        CHECK(same_file(a, mp_sd(b)), "%s downloaded whole", songs[i]);
      }
    }
    CHECK(ui_shows("5 downloaded"), "the summary");
    next(S_DONE);
    return KEY_A;
  case S_DONE:
    if (frames < 3)
      return 0;
    next(S_SUB);
    return KEY_DOWN; /* to "Sub/", the first entry */
  case S_SUB:
    if (frames == 3)
      return KEY_A; /* "Sub/", the first entry */
    if (frames < 4 || ui_shows("Loading...") || !ui_shows("My Song.mp3"))
      return 0;
    ui_shot("9-browse-sub");
    next(S_UP);
    return KEY_B;
  case S_UP:
    if (frames < 3 || ui_shows("Loading..."))
      return 0;
    next(S_HOME2);
    return KEY_B;
  case S_HOME2:
    if (frames < 3 || !ui_shows("+ Add over LAN"))
      return 0;
    next(S_CONFIRM);
    return KEY_DOWN;
  case S_CONFIRM:
    if (frames == 2)
      return KEY_Y;
    if (frames < 5)
      return 0;
    ui_shot("10-confirm");
    CHECK(ui_shows("Remove PC music?"), "asks first");
    next(S_REMOVED);
    return KEY_A;
  case S_REMOVED:
    if (frames < 3)
      return 0;
    ui_shot("11-home-removed");
    CHECK(!strstr(card_read(PLACES_FILE), "[PC music]") && ui_shows("No places yet"),
          "removed");
    next(S_NOWIFI);
    return 0;
  /* No address on the network: it says so, and hosts nothing. */
  case S_NOWIFI:
    if (frames == 2) {
      pc_address = "";
      return KEY_A; /* + Add over LAN */
    }
    if (frames < 3 || !ui_shows("Wi-Fi is not connected"))
      return 0;
    ui_shot("12-no-wifi");
    CHECK(!net_pc_port_open(LANPAGE_PORT) && !ui_shows("http://"),
          "no page and no address when the 3DS has none");
    next(S_WIFI_BACK);
    return KEY_A; /* the message goes */
  case S_WIFI_BACK:
    if (frames < 3)
      return 0;
    pc_address = "192.168.50.123";
    next(S_HOST2);
    return KEY_A;
  /* The address, with its port; then the Wi-Fi goes while the page is up. */
  case S_HOST2: {
    char want[64];
    if (!ui_shows("type this code"))
      return 0;
    snprintf(want, sizeof want, "http://192.168.50.123:%u/", (unsigned)LANPAGE_PORT);
    ui_shot("13-host-port");
    CHECK(ui_shows(want), "the address with its port: %s", want);
    pc_address = "";
    next(S_LOST);
    return 0;
  }
  case S_LOST:
    if (!ui_shows("Wi-Fi disconnected"))
      return 0;
    ui_shot("14-wifi-lost");
    CHECK(!net_pc_port_open(LANPAGE_PORT) && ui_shows("not on Wi-Fi any more"),
          "the page stopped and says why");
    pc_address = "192.168.50.123";
    next(S_FORM);
    return KEY_A;
  /* Add by hand, every field typed on the keyboard. */
  case S_FORM:
    if (frames == 3)
      return KEY_UP; /* Add over LAN, then Add by hand */
    if (frames == 5)
      return KEY_A;
    if (frames < 7 || !ui_shows("Name: -"))
      return 0;
    ui_shot("15-form");
    next(S_KB_NAME);
    return KEY_A;
  case S_KB_NAME:
    if (seen == 0 && !ui_shows("Cancel"))
      return 0;
    if (++seen == 1) {
      ui_shot("16-keyboard");
      CHECK(ui_shows("qwer") || ui_shows("q"), "the keyboard's letters");
      type_text("Hand music");
    }
    if (typing())
      return 0;
    next(S_NAMED);
    return 0;
  case S_NAMED:
    if (seen == 0 && !ui_shows("Name: Hand music"))
      return 0;
    if (++seen == 1) /* on to Folder, which the form went to */
      return KEY_A;
    if (seen == 3)
      type_text("smb://127.0.0.1:4445/music");
    if (seen < 4 || typing())
      return 0;
    next(S_FOLDERED);
    return 0;
  case S_FOLDERED:
    if (seen == 0 && !ui_shows("Folder: smb://127.0.0.1:4445/music"))
      return 0;
    if (++seen == 1)
      return KEY_A;
    if (seen == 3)
      type_text("tester");
    if (seen < 4 || typing())
      return 0;
    next(S_USERED);
    return 0;
  case S_USERED:
    if (seen == 0 && !ui_shows("User: tester"))
      return 0;
    if (++seen == 1)
      return KEY_A;
    if (seen == 3) {
      type_text("Test-Pass-1");
      ntaps--; /* not Done yet: a look first */
    }
    if (seen < 4 || typing())
      return 0;
    if (seen < 40)
      return 0;
    ui_shot("17-password");
    CHECK(!ui_shows("Test-Pass") && ui_shows("**********1"), "the password as dots, the last letter shown");
    next(S_PASSED);
    return KEY_START; /* Done */
  case S_PASSED:
    if (!ui_shows("Password: ***********"))
      return 0;
    ui_shot("18-form-filled");
    CHECK(ui_shows("Save"), "Save comes next");
    next(S_HAND_SAVED);
    return KEY_A;
  case S_HAND_SAVED: {
    const char *t;
    if (!ui_shows("Saved"))
      return 0;
    ui_shot("19-hand-saved");
    t = card_read(PLACES_FILE);
    CHECK(strstr(t, "[Hand music]") && strstr(t, "address = smb://127.0.0.1:4445/music") &&
              strstr(t, "user = tester") && strstr(t, "password = Test-Pass-1"),
          "typed by hand, in Network.txt: %s", t);
    next(S_FIND);
    return KEY_A;
  }
  /* Find on this network: the stand-in PC, its shares, one added. */
  case S_FIND:
    if (frames >= 2 && frames <= 8 && frames % 2 == 0)
      return KEY_UP; /* up to the first row */
    if (frames == 10)
      return KEY_A;
    if (frames < 11 || !ui_shows("Pick a PC"))
      return 0;
    next(S_FIND_PCS);
    return 0;
  case S_FIND_PCS:
    if (frames < 3)
      return 0;
    ui_shot("20-find-pcs");
    CHECK(ui_shows("TESTPC") && ui_shows("127.0.0.1") && ui_shows("Search again"),
          "the PC that answered, by name");
    next(S_FIND_USER);
    return KEY_A;
  case S_FIND_USER:
    if (seen == 0 && !ui_shows("User on TESTPC"))
      return 0;
    if (++seen == 1)
      type_text("tester");
    if (typing())
      return 0;
    next(S_FIND_PASS);
    return 0;
  case S_FIND_PASS:
    if (seen == 0 && (!ui_shows("Password") || !ui_shows("Cancel")))
      return 0;
    if (++seen == 1)
      type_text("Test-Pass-1");
    if (typing())
      return 0;
    next(S_FIND_SHARES);
    return 0;
  case S_FIND_SHARES:
    if (!ui_shows("MUSIC") && !ui_shows("Could not list"))
      return 0;
    ui_shot("21-find-shares");
    CHECK(ui_shows("MUSIC") && !ui_shows("IPC$") && !ui_shows("Could not list"),
          "the PC's shares, not IPC$");
    next(S_FIND_FORM);
    return KEY_A;
  case S_FIND_FORM:
    if (!ui_shows("Folder: \\\\127.0.0.1\\MUSIC"))
      return 0;
    ui_shot("22-find-form");
    CHECK(ui_shows("Name: MUSIC") && ui_shows("User: tester"), "the form, filled in from the share");
    next(S_FIND_SAVED);
    return KEY_A; /* Save */
  case S_FIND_SAVED: {
    const char *t;
    if (!ui_shows("Saved"))
      return 0;
    t = card_read(PLACES_FILE);
    CHECK(strstr(t, "[MUSIC]") && strstr(t, "address = smb://127.0.0.1/MUSIC"),
          "found, in Network.txt: %s", t);
    next(S_END);
    return KEY_A;
  }
  }
  return 0;
}

int main(int argc, char **argv) {
  if (argc < 4) {
    printf("usage: test_ui <work folder> <media folder> <smb port>\n");
    return 2;
  }
  _mkdir(argv[1]);
  snprintf(mp_root, sizeof mp_root, "%s/card", argv[1]);
  _mkdir(mp_root);
  snprintf(ui_shots_dir, sizeof ui_shots_dir, "%s/shots", argv[1]);
  _mkdir(ui_shots_dir);
  snprintf(media, sizeof media, "%s", argv[2]);
  smb_port = atoi(argv[3]);
  remove(mp_sd(PLACES_FILE));
  net_pc_init();
  {
    char cmd[700];
    STARTUPINFOA si;
    ZeroMemory(&si, sizeof si);
    si.cb = sizeof si;
    snprintf(cmd, sizeof cmd, "python -I \"%s/nbns_pc.py\" 13700 240", TESTS_DIR);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
      printf("could not start the stand-in PC\n");
    Sleep(800);
  }
  setvbuf(stdout, NULL, _IONBF, 0);
  musicplus_main();
  CHECK(phase == S_END, "the script ran to its end (phase %d)", phase);
  TerminateProcess(pi.hProcess, 0);
  CHECK(!net_pc_port_open(LANPAGE_PORT), "nothing hosted after leaving");
  if (th)
    CloseHandle(th);
  printf("%d checks, %d failed\n", checks, fails);
  return fails != 0;
}
