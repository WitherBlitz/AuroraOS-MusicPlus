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

enum { S_HOME, S_HOST, S_SAVED, S_SONG, S_SONG_DONE, S_BACK, S_PLACE, S_BROWSE, S_DOWNLOADING,
       S_DONE, S_SUB, S_UP, S_HOME2, S_CONFIRM, S_REMOVED, S_NOWIFI, S_WIFI_BACK, S_HOST2,
       S_LOST, S_END };
extern const char *pc_address; /* sdk_pc.c: the console's address, "" for none */
static int phase, frames, timeout_shown;
static HANDLE th;

static void next(int p) {
  phase = p;
  frames = 0;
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
    CHECK(ui_shows("+ Add over LAN") && ui_shows("No places yet"), "the empty home");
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
    next(S_END);
    return KEY_A;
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
  setvbuf(stdout, NULL, _IONBF, 0);
  musicplus_main();
  CHECK(phase == S_END, "the script ran to its end (phase %d)", phase);
  CHECK(!net_pc_port_open(LANPAGE_PORT), "nothing hosted after leaving");
  if (th)
    CloseHandle(th);
  printf("%d checks, %d failed\n", checks, fails);
  return fails != 0;
}
