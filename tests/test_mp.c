/* PC tests for Music+'s places, Add over LAN page and downloads, with the
 * real code (places.c, lanpage.c, download.c, and AuroraOS's netfiles.c and
 * netsmb.c) over real sockets on 127.0.0.1: an HTTP client in a thread plays
 * the laptop, and a local SMB server (impacket, a made-up account) and HTTP
 * folder (python -m http.server) play the PC with the music.
 *
 *   test_mp <work folder> <media folder> <smb port> <http port> */
#include <direct.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <winsock2.h>
#include <windows.h>

#include "download.h"
#include "lanpage.h"
#include "netfiles.h"
#include "osnet.h"
#include "places.h"

extern char mp_root[260];
extern u32 net_pc_listen_timeout_ms;
extern int net_pc_listens, net_pc_accepts;
void net_pc_init(void);
int net_pc_port_open(u32 port);

static int checks, fails;
static char media[260];
static int smb_port, http_port;

#define CHECK(c, ...)                                                          \
  do {                                                                         \
    checks++;                                                                  \
    if (!(c)) {                                                                \
      fails++;                                                                 \
      printf("  FAIL %s:%d: ", __func__, __LINE__);                            \
      printf(__VA_ARGS__);                                                     \
      printf("\n");                                                            \
    }                                                                          \
  } while (0)

/* ---- the card */

static char *slurp(const char *path, long *n) {
  FILE *f = fopen(path, "rb");
  char *d;
  if (!f)
    return NULL;
  fseek(f, 0, SEEK_END);
  *n = ftell(f);
  fseek(f, 0, SEEK_SET);
  d = malloc((size_t)*n + 1);
  *n = (long)fread(d, 1, (size_t)*n, f);
  d[*n] = 0;
  fclose(f);
  return d;
}

static char *card_read(const char *rel) {
  long n;
  return slurp(mp_sd(rel), &n);
}

static void card_write(const char *rel, const char *text) {
  FILE *f;
  mp_mkdirs(rel);
  f = fopen(mp_sd(rel), "wb");
  fputs(text, f);
  fclose(f);
}

static int card_has(const char *rel) {
  struct stat st;
  return stat(mp_sd(rel), &st) == 0;
}

static void rmtree(const char *p) {
  DIR *d = opendir(p);
  struct dirent *e;
  if (!d) {
    remove(p);
    return;
  }
  while ((e = readdir(d))) {
    char q[600];
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
      continue;
    snprintf(q, sizeof q, "%s/%s", p, e->d_name);
    rmtree(q);
  }
  closedir(d);
  _rmdir(p);
}

static void fresh_card(void) {
  rmtree(mp_root);
  _mkdir(mp_root);
  card_write("/Aurora/x", "");
  remove(mp_sd("/Aurora/x"));
}

/* ---- places */

static void test_address(void) {
  static const struct { const char *in, *out; } good[] = {
      {"\\\\192.168.50.58\\D\\A - PLEX MUSIC", "smb://192.168.50.58/D/A - PLEX MUSIC"},
      {"//pc/share/", "smb://pc/share"},
      {"  \"\\\\pc\\share\"  ", "smb://pc/share"},
      {"smb://pc/share/x", "smb://pc/share/x"},
      {"SMB://PC/Share", "SMB://PC/Share"},
      {"http://192.168.1.2:8000/music/", "http://192.168.1.2:8000/music"},
      {"http://nas/", "http://nas"},
  };
  static const char *bad[] = {"Z:\\A - PLEX MUSIC", "Z:", "z:/music", "https://x/",
                              "smb://pc", "\\\\pc", "music", "http://", "", "smb:///share"};
  char out[200];
  const char *why;
  for (unsigned i = 0; i < sizeof good / sizeof *good; i++) {
    int ok = places_address(good[i].in, out, sizeof out, &why);
    CHECK(ok && !strcmp(out, good[i].out), "'%s' -> '%s' (%s)", good[i].in, ok ? out : "",
          ok ? "" : why);
  }
  for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
    why = "";
    CHECK(!places_address(bad[i], out, sizeof out, &why) && why[0], "'%s' taken", bad[i]);
  }
  places_address("Z:\\A - PLEX MUSIC", out, sizeof out, &why);
  CHECK(strstr(why, "drive letter") != 0, "the drive letter is explained: %s", why);
  CHECK(places_name("  My [PC]/Music:  ", out, sizeof out) && !strcmp(out, "My -PC--Music-"),
        "name '%s'", out);
  CHECK(!places_name("  \t ", out, sizeof out), "an empty name");
}

static void test_save(void) {
  Place p[PLACES_MAX + 2];
  const char *why = "";
  char *t;
  int n;
  fresh_card();
  CHECK(places_load(p, PLACES_MAX) == 0, "no file: no places");
  CHECK(places_save("First", "smb://pc/share", "", "", &why), "save on no file: %s", why);
  card_write(PLACES_FILE, "# My places\n\n[Old]\naddress = smb://10.0.0.1/old\nuser = bob\n"
                          "password = hunter2\n\n[Broken]\nuser = x\n");
  CHECK(places_save("New", "smb://10.0.0.2/new/Music", "PLEXPC\\Wither", "p&ss=w%rd", &why),
        "save: %s", why);
  n = places_load(p, PLACES_MAX);
  CHECK(n == 2, "%d places", n);
  CHECK(!strcmp(p[0].name, "Old") && p[0].has_password && !strcmp(p[0].user, "bob"), "old kept");
  CHECK(!strcmp(p[1].name, "New") && !strcmp(p[1].user, "Wither") &&
            !strcmp(p[1].domain, "PLEXPC") && p[1].has_password &&
            !strcmp(p[1].address, "smb://10.0.0.2/new/Music"),
        "new: %s %s %s", p[1].name, p[1].domain, p[1].user);
  t = card_read(PLACES_FILE);
  CHECK(t && strstr(t, "# My places") && strstr(t, "[Broken]") && strstr(t, "password = p&ss=w%rd"),
        "the rest of the file stays, the password is kept: %s", t ? t : "");
  free(t);
  CHECK(!card_has(PLACES_FILE ".new"), "no .new left");
  /* the same name in another case replaces it */
  CHECK(places_save("NEW", "http://10.0.0.3:8000/x", "", "", &why), "replace: %s", why);
  n = places_load(p, PLACES_MAX);
  CHECK(n == 2 && !strcmp(p[1].name, "NEW") && !strcmp(p[1].address, "http://10.0.0.3:8000/x") &&
            !p[1].has_password && !p[1].user[0],
        "replaced: %d %s %s", n, p[1].name, p[1].address);
  CHECK(places_remove("old") && places_load(p, PLACES_MAX) == 1, "removed");
  t = card_read(PLACES_FILE);
  CHECK(t && strstr(t, "# My places") && !strstr(t, "hunter2"), "removed with its password");
  free(t);
  t = card_read(PLACES_FILE);
  CHECK(!places_remove("not there"), "removing what is not there");
  {
    char *u = card_read(PLACES_FILE);
    CHECK(u && t && !strcmp(t, u), "the file is untouched");
    free(u);
  }
  free(t);
  /* eight at most */
  for (int i = 0; i < 7; i++) {
    char nm[16];
    snprintf(nm, sizeof nm, "P%d", i);
    CHECK(places_save(nm, "smb://pc/s", "", "", &why), "save %s: %s", nm, why);
  }
  CHECK(places_load(p, PLACES_MAX + 2) == 8, "eight");
  why = "";
  CHECK(!places_save("Ninth", "smb://pc/s", "", "", &why) && strstr(why, "8 places"),
        "a ninth is refused: %s", why);
  CHECK(places_save("P3", "smb://pc/other", "", "", &why), "replacing one of eight: %s", why);
  /* the file's size */
  {
    char big[200];
    memset(big, 'a', sizeof big - 1);
    big[sizeof big - 1] = 0;
    fresh_card();
    for (int i = 0; i < 8; i++) {
      char nm[16];
      snprintf(nm, sizeof nm, "Q%d", i);
      why = "";
      if (!places_save(nm, "smb://pc/s", big, big, &why)) {
        CHECK(strstr(why, "too long") != 0, "full file refused with a reason: %s", why);
        break;
      }
    }
    t = card_read(PLACES_FILE);
    CHECK(t && strlen(t) <= 4095, "the file stays readable whole: %u", (unsigned)(t ? strlen(t) : 0));
    free(t);
  }
}

/* ---- the Add over LAN page, through an HTTP client in a thread */

typedef struct {
  const char *req;
  int len, cut; /* cut: send this much, then hang up without an answer */
  int pause;    /* send this much, wait a while, then the rest */
  int early;    /* with pause: an answer came before the rest was sent */
  char resp[32768];
  int n, done, connected;
} Http;

static DWORD WINAPI http_thread(LPVOID arg) {
  Http *h = arg;
  struct sockaddr_in sa;
  SOCKET s = INVALID_SOCKET;
  DWORD t0 = GetTickCount(), to = 8000;
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons(LANPAGE_PORT);
  sa.sin_addr.s_addr = htonl(0x7F000001u);
  while (GetTickCount() - t0 < 4000) {
    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (connect(s, (struct sockaddr *)&sa, sizeof sa) == 0)
      break;
    closesocket(s);
    s = INVALID_SOCKET;
    Sleep(20);
  }
  if (s != INVALID_SOCKET && h->cut) {
    h->connected = 1;
    send(s, h->req, h->cut, 0);
    closesocket(s);
    s = INVALID_SOCKET;
  }
  if (s != INVALID_SOCKET) {
    h->connected = 1;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof to);
    if (h->pause) {
      fd_set r;
      struct timeval tv = {0, 600000};
      send(s, h->req, h->pause, 0);
      FD_ZERO(&r);
      FD_SET(s, &r);
      h->early = select(0, &r, NULL, NULL, &tv) > 0;
      send(s, h->req + h->pause, h->len - h->pause, 0);
    } else if (h->len) {
      send(s, h->req, h->len, 0);
    }
    for (;;) {
      int r = recv(s, h->resp + h->n, (int)sizeof(h->resp) - 1 - h->n, 0);
      if (r <= 0)
        break;
      h->n += r;
    }
    h->resp[h->n] = 0;
    closesocket(s);
  }
  h->done = 1;
  return 0;
}

static Http hx;
static int next_cut;           /* the next request is cut off after this much */
static int next_pause;         /* the next request waits a while after this much */
static u32 seen_in, seen_size; /* what lanpage_receiving() said on the way */

/* Sends `req` and serves it; the status code, the reply in hx.resp. */
static int http(const char *req, int len) {
  HANDLE th;
  DWORD t0 = GetTickCount();
  memset(&hx, 0, sizeof hx);
  hx.req = req;
  hx.len = len < 0 ? (int)strlen(req) : len;
  hx.cut = next_cut;
  hx.pause = next_pause;
  next_cut = next_pause = 0;
  seen_in = seen_size = 0;
  th = CreateThread(NULL, 0, http_thread, &hx, 0, NULL);
  while (!hx.done && GetTickCount() - t0 < 15000) {
    const char *nm;
    u32 d, t;
    lanpage_step();
    if (lanpage_receiving(&nm, &d, &t) && d < t) {
      seen_in = d;
      seen_size = t;
    }
    Sleep(1);
  }
  WaitForSingleObject(th, 2000);
  CloseHandle(th);
  for (int i = 0; i < 50; i++) { /* the page closes and listens again */
    lanpage_step();
    Sleep(1);
  }
  return hx.n > 12 ? atoi(hx.resp + 9) : 0;
}

static int post(const char *code, const char *name, const char *path, const char *user,
                const char *pass) {
  static char body[1024], req[2048];
  snprintf(body, sizeof body, "code=%s&name=%s&path=%s&user=%s&pass=%s", code, name, path, user,
           pass);
  snprintf(req, sizeof req,
           "POST /save HTTP/1.1\r\nHost: 3ds\r\nContent-Type: application/x-www-form-urlencoded\r\n"
           "Content-Length: %u\r\n\r\n%s",
           (unsigned)strlen(body), body);
  return http(req, -1);
}

/* The place `name` lists through netfiles.c: it is usable at once. */
static int lists(const char *name, char *first) {
  static uint8_t buf[16384];
  char p[64];
  u32 prog = 0, st = 0, res = 0;
  DWORD t0 = GetTickCount();
  int fresh = 1;
  snprintf(p, sizeof p, "net:/%s", name);
  while (!netfiles_step(fresh, p, AURORA_FILE_LIST, 0, buf, sizeof buf, &prog, &st, &res)) {
    fresh = 0;
    if (GetTickCount() - t0 > 15000)
      return -1;
  }
  if (first)
    snprintf(first, 64, "%s", (char *)buf + 1);
  return st == AURORA_FILE_OK ? (int)res : -1;
}

static void test_page(void) {
  char code[8], path[96], first[64] = "";
  char *t;
  u32 c0;
  int st;
  fresh_card();
  card_write(PLACES_FILE, "[Old]\naddress = smb://10.0.0.1/old\n");
  CHECK(!net_pc_port_open(LANPAGE_PORT), "nothing on the port before");
  CHECK(lanpage_start() && lanpage_on(), "started: %s", lanpage_why());
  CHECK(lanpage_code() >= 1000 && lanpage_code() <= 9999, "a code: %u", (unsigned)lanpage_code());
  snprintf(code, sizeof code, "%u", (unsigned)lanpage_code());

  st = http("GET / HTTP/1.1\r\nHost: 3ds\r\n\r\n", -1);
  CHECK(st == 200 && strstr(hx.resp, "Add a network place") && strstr(hx.resp, "Old") &&
            strstr(hx.resp, "name=code") && strstr(hx.resp, "Connection: close"),
        "the page: %d %.200s", st, hx.resp);

  st = post("1234", "Mine", "%5C%5C127.0.0.1%5CMUSIC", "", "");
  if (lanpage_code() == 1234)
    st = post("4321", "Mine", "%5C%5C127.0.0.1%5CMUSIC", "", "");
  t = card_read(PLACES_FILE);
  CHECK(st == 200 && strstr(hx.resp, "not the one") && t && !strstr(t, "Mine"),
        "a wrong code saves nothing: %d", st);
  free(t);

  st = post(code, "Z", "Z%3A%5CA+-+PLEX+MUSIC", "", "");
  CHECK(st == 200 && strstr(hx.resp, "drive letter") && strstr(hx.resp, "class=bad"),
        "a drive letter is explained");
  CHECK(strstr(hx.resp, "value=\"Z:\\A - PLEX MUSIC\"") != 0, "and the form keeps what was typed");

  /* The test SMB server, with its port: it lists at once. */
  snprintf(path, sizeof path, "smb%%3A%%2F%%2F127.0.0.1%%3A%d%%2FMUSIC", smb_port);
  st = post(code, "PC+music", path, "WORKGROUP%5Ctester", "Test-Pass-1");
  t = card_read(PLACES_FILE);
  CHECK(st == 200 && strstr(hx.resp, "Saved") && strstr(hx.resp, "class=ok"), "saved: %.300s",
        strstr(hx.resp, "<h1>") ? strstr(hx.resp, "<h1>") : hx.resp);
  CHECK(t && strstr(t, "[PC music]") && strstr(t, "user = tester") &&
            strstr(t, "domain = WORKGROUP") && strstr(t, "password = Test-Pass-1"),
        "in Network.txt: %s", t ? t : "");
  free(t);
  CHECK(lanpage_saved() == 1 && !strcmp(lanpage_last(), "PC music"), "counted: %d %s",
        lanpage_saved(), lanpage_last());
  CHECK(lists("PC music", first) > 0, "the new place lists at once: %s", netfiles_why());
  netfiles_drop();

  /* A password with characters a form escapes. */
  st = post(code, "Odd", "http%3A%2F%2F127.0.0.1%3A1%2F", "", "p%26ss%3Dw%25rd+%C3%BC%2B");
  t = card_read(PLACES_FILE);
  CHECK(st == 200 && t && strstr(t, "password = p&ss=w%rd \xC3\xBC+"), "decoded: %s", t ? t : "");
  free(t);

  st = http("GET /favicon.ico HTTP/1.1\r\n\r\n", -1);
  CHECK(st == 404, "favicon: %d", st);
  {
    static char big[6000];
    memset(big, 'a', sizeof big);
    memcpy(big, "POST /save HTTP/1.1\r\nContent-Length: 5800\r\n\r\n", 46);
    st = http(big, (int)sizeof big);
    CHECK(st == 413, "too long: %d", st);
  }
  /* A connection that sends nothing is let go, and the next one is served. */
  {
    DWORD t0 = GetTickCount();
    int a0 = net_pc_accepts;
    st = http("", 0);
    CHECK(GetTickCount() - t0 >= 4000 && st == 0 && net_pc_accepts == a0 + 1,
          "an idle connection is closed after a while (%lu ms)", GetTickCount() - t0);
    st = http("GET / HTTP/1.0\r\n\r\n", -1);
    CHECK(st == 200, "served after it: %d", st);
  }
  /* No one comes for a while: it listens again. */
  {
    int l0 = net_pc_listens;
    net_pc_listen_timeout_ms = 200;
    for (int i = 0; i < 100; i++) {
      lanpage_step();
      Sleep(5);
    }
    net_pc_listen_timeout_ms = 15000;
    CHECK(net_pc_listens > l0 && lanpage_on(), "listens again: %d", net_pc_listens - l0);
    st = http("GET / HTTP/1.0\r\n\r\n", -1);
    CHECK(st == 200, "and serves: %d", st);
  }
  /* Five wrong codes: a new one. */
  c0 = lanpage_code();
  for (int i = 0; i < 5; i++)
    post(c0 == 1000 ? "1001" : "1000", "X", "%5C%5Cpc%5Cs", "", "");
  CHECK(lanpage_code() != c0 && strstr(hx.resp, "new one"), "a new code after five wrong ones");
  lanpage_stop();
  CHECK(!lanpage_on() && !net_pc_port_open(LANPAGE_PORT), "stopped: nothing on the port");
}

/* ---- songs sent from the laptop's own files */

/* POST /upload of `n` bytes of `data`; the status code. */
static int upload(const char *code, const char *folder, const char *name, const char *data, u32 n) {
  static char *req;
  char head[1024];
  int h = snprintf(head, sizeof head,
                   "POST /upload?code=%s&folder=%s&name=%s HTTP/1.1\r\nHost: 3ds\r\n"
                   "Content-Type: audio/mpeg\r\nContent-Length: %u\r\n\r\n",
                   code, folder, name, (unsigned)n);
  free(req);
  req = malloc((size_t)h + n + 1);
  memcpy(req, head, (size_t)h);
  memcpy(req + h, data, n);
  return http(req, h + (int)n);
}

/* The card's file `rel` holds exactly `n` bytes of `data`. */
static int card_is(const char *rel, const char *data, u32 n) {
  long got;
  char *d = slurp(mp_sd(rel), &got);
  int ok = d && got == (long)n && !memcmp(d, data, n);
  free(d);
  return ok;
}

static void test_upload(void) {
  enum { BIG = 3u << 20 };
  char code[8], wrongc[8];
  char *song = malloc(BIG), *t;
  u32 x = 12345u;
  int st;
  for (u32 i = 0; i < BIG; i++) { /* noise, so a misplaced byte shows */
    x = x * 1103515245u + 12345u;
    song[i] = (char)(x >> 23);
  }
  fresh_card();
  CHECK(lanpage_start(), "started: %s", lanpage_why());
  snprintf(code, sizeof code, "%u", (unsigned)lanpage_code());
  snprintf(wrongc, sizeof wrongc, "%u", lanpage_code() == 1000 ? 1001u : 1000u);

  st = http("GET / HTTP/1.1\r\n\r\n", -1);
  t = strstr(hx.resp, "\r\n\r\n");
  CHECK(st == 200 && strstr(hx.resp, "Add songs from this device") && strstr(hx.resp, "/check?code=") &&
            strstr(hx.resp, "type=file multiple") && t && strstr(t, "</html>"),
        "the page offers it, whole: %d", st);
  CHECK(t && strlen(t + 4) == (size_t)atoi(strstr(hx.resp, "Content-Length:") + 15),
        "and says its length right");

  /* The page checks the code before it sends anything. */
  st = http("GET /check?code=00 HTTP/1.1\r\n\r\n", -1);
  CHECK(st == 403 && strstr(hx.resp, "not the one"), "a wrong code: %d %s", st, hx.resp);
  snprintf(hx.resp, 64, "GET /check?code=%s HTTP/1.1\r\n\r\n", code);
  st = http(strdup(hx.resp), -1);
  CHECK(st == 204, "the right one: %d", st);

  /* A song of 3 MB, as the page sends it: whole on the card, in its folder. */
  st = upload(code, "From%20PC", "Big%20Song.mp3", song, BIG);
  CHECK(st == 200 && strstr(hx.resp, "on the 3DS, in SD:/Music/From PC"), "sent: %d %s", st,
        strstr(hx.resp, "\r\n\r\n") ? strstr(hx.resp, "\r\n\r\n") + 4 : hx.resp);
  CHECK(card_is("/Music/From PC/Big Song.mp3", song, BIG), "byte for byte on the card");
  CHECK(!card_has("/Music/From PC/Big Song.mp3.part"), "no .part left");
  CHECK(lanpage_songs() == 1, "counted: %d", lanpage_songs());
  CHECK(seen_size == BIG && seen_in > 0, "the 3DS showed it coming in: %u of %u", (unsigned)seen_in,
        (unsigned)seen_size);

  /* The same name again: the new one. And no folder: Uploads. */
  st = upload(code, "From%20PC", "Big%20Song.mp3", song + 7, 300000);
  CHECK(st == 200 && card_is("/Music/From PC/Big Song.mp3", song + 7, 300000), "replaced: %d", st);
  st = upload(code, "", "a.wav", song, 5000);
  CHECK(st == 200 && card_is("/Music/Uploads/a.wav", song, 5000), "no folder: Uploads: %d", st);

  /* Refused, with the reason, and nothing written; a big one is read to its
   * end first, so the browser sees the answer. */
  next_pause = 300 + 50000; /* the headers and some of the song, then a wait */
  st = upload(wrongc, "X", "w.mp3", song, 1u << 20);
  CHECK(st == 403 && strstr(hx.resp, "not the one") && !card_has("/Music/X"),
        "a wrong code: %d %s", st, hx.resp);
  CHECK(!hx.early, "the answer waits for the rest of the song");
  st = upload(code, "X", "cover.jpg", song, 1000);
  CHECK(st == 415 && !card_has("/Music/X"), "not a song: %d", st);
  st = upload(code, "X", "e.mp3", song, 0);
  CHECK(st == 411 && !card_has("/Music/X/e.mp3"), "empty: %d", st);
  {
    char longname[700];
    memset(longname, 'n', sizeof longname - 5);
    memcpy(longname + sizeof longname - 5, ".mp3", 5);
    st = upload(code, "X", longname, song, 1000);
    CHECK(st == 400 && !card_has("/Music/X"), "a query too long: %d", st);
  }

  /* Names that try to leave Music/ stay in it. */
  st = upload(code, "..", "..%2F..%2FAurora%2Fevil.mp3", song, 100);
  CHECK(st == 200 && card_is("/Music/Uploads/.._.._Aurora_evil.mp3", song, 100) &&
            !card_has("/Aurora/evil.mp3") && !card_has("/evil.mp3"),
        "a name with ../: %d %s", st, strstr(hx.resp, "\r\n\r\n") ? strstr(hx.resp, "\r\n\r\n") + 4 : "");
  st = upload(code, "..%5C..%5CAurora", "b%3A%3F.mp3", song, 100);
  CHECK(st == 200 && card_is("/Music/.._.._Aurora/b__.mp3", song, 100) && !card_has("/Aurora/b__.mp3"),
        "a folder with ..\\ and a name with : ?: %d", st);
  st = upload(code, "C%3A", "c.mp3", song, 100);
  CHECK(st == 200 && card_is("/Music/C_/c.mp3", song, 100), "a drive letter as the folder: %d", st);

  /* Cut off half way: nothing left on the card, and the next one is served. */
  {
    char head[256];
    static char *req;
    int h = snprintf(head, sizeof head,
                     "POST /upload?code=%s&folder=Cut&name=cut.mp3 HTTP/1.1\r\nContent-Length: %u\r\n\r\n",
                     code, (unsigned)BIG);
    req = malloc((size_t)h + BIG);
    memcpy(req, head, (size_t)h);
    memcpy(req + h, song, BIG);
    next_cut = h + 600000;
    http(req, h + BIG);
    for (int i = 0; i < 400 && lanpage_receiving(&(const char *){0}, &(u32){0}, &(u32){0}); i++) {
      lanpage_step();
      Sleep(1);
    }
    CHECK(!card_has("/Music/Cut/cut.mp3.part") && !card_has("/Music/Cut/cut.mp3"),
          "a cut-off song leaves nothing");
    free(req);
    st = http("GET / HTTP/1.0\r\n\r\n", -1);
    CHECK(st == 200, "served after it: %d", st);
  }
  CHECK(lanpage_songs() == 6, "six songs counted: %d", lanpage_songs());

  /* Stopped in the middle of one: nothing half there either. */
  {
    char head[256];
    static char *req;
    int h = snprintf(head, sizeof head,
                     "POST /upload?code=%s&folder=Stop&name=s.mp3 HTTP/1.1\r\nContent-Length: %u\r\n\r\n",
                     code, (unsigned)BIG);
    req = malloc((size_t)h + BIG);
    memcpy(req, head, (size_t)h);
    memcpy(req + h, song, BIG);
    {
      HANDLE th;
      memset(&hx, 0, sizeof hx);
      hx.req = req;
      hx.len = h + BIG;
      th = CreateThread(NULL, 0, http_thread, &hx, 0, NULL);
      for (int i = 0; i < 3000 && !card_has("/Music/Stop/s.mp3.part"); i++) {
        lanpage_step();
        Sleep(1);
      }
      lanpage_stop();
      WaitForSingleObject(th, 5000);
      CloseHandle(th);
    }
    CHECK(!card_has("/Music/Stop/s.mp3.part") && !card_has("/Music/Stop/s.mp3"),
          "B in the middle of a song leaves nothing");
    free(req);
  }
  CHECK(!lanpage_on() && !net_pc_port_open(LANPAGE_PORT), "stopped: nothing on the port");
  free(song);
}

/* ---- downloads */

static int same_file(const char *a, const char *b) {
  long na, nb;
  char *x = slurp(a, &na), *y = slurp(b, &nb);
  int ok = x && y && na == nb && !memcmp(x, y, (size_t)na);
  free(x);
  free(y);
  return ok;
}

static int run_download(const char *src, const char *dst, u32 *done, u32 *total) {
  int r, fresh = 1;
  DWORD t0 = GetTickCount();
  do {
    r = download_step(fresh, src, dst, done, total);
    fresh = 0;
  } while (r == DL_RUNNING && GetTickCount() - t0 < 60000);
  return r;
}

static void test_download(void) {
  char net[512], dst[256], src_file[600];
  u32 done = 0, total = 0;
  int r;
  fresh_card();
  snprintf(net, sizeof net,
           "[Share]\naddress = smb://127.0.0.1:%d/MUSIC\nuser = tester\npassword = Test-Pass-1\n"
           "[Web]\naddress = http://127.0.0.1:%d/\n",
           smb_port, http_port);
  card_write(PLACES_FILE, net);

  CHECK(download_dest("net:/Share/Sub/My Song.mp3", dst, sizeof dst) &&
            !strcmp(dst, "/Music/Share/Sub/My Song.mp3"),
        "dest %s", dst);
  CHECK(download_dest("net:/Web/a:b?c*.mp3", dst, sizeof dst) && !strcmp(dst, "/Music/Web/a_b_c_.mp3"),
        "dest %s", dst);
  CHECK(download_dest("net:/Web/../x.mp3", dst, sizeof dst) && !strncmp(dst, "/Music/Web/_./", 14),
        "dest %s", dst);
  CHECK(!download_dest("/Music/x.mp3", dst, sizeof dst) && !download_dest("net:/", dst, sizeof dst),
        "not a place's file");
  CHECK(download_is_song("A.MP3") && download_is_song("b.wav") && download_is_song("c.aaf") &&
            !download_is_song("cover.jpg"),
        "songs");

  /* over SMB, and again: kept */
  r = run_download("net:/Share/Sub/My Song.mp3", "/Music/Share/Sub/My Song.mp3", &done, &total);
  snprintf(src_file, sizeof src_file, "%s/Sub/My Song.mp3", media);
  CHECK(r == DL_DONE && same_file(src_file, mp_sd("/Music/Share/Sub/My Song.mp3")),
        "SMB: %d %s", r, download_why());
  CHECK(done == total && total == 20372u, "sizes %u %u", (unsigned)done, (unsigned)total);
  CHECK(!card_has("/Music/Share/Sub/My Song.mp3.part"), "no .part left");
  r = run_download("net:/Share/Sub/My Song.mp3", "/Music/Share/Sub/My Song.mp3", &done, &total);
  CHECK(r == DL_SKIPPED, "already there: %d", r);

  /* a big one over HTTP */
  r = run_download("net:/Web/long.mp3", "/Music/Web/long.mp3", &done, &total);
  snprintf(src_file, sizeof src_file, "%s/long.mp3", media);
  CHECK(r == DL_DONE && same_file(src_file, mp_sd("/Music/Web/long.mp3")), "HTTP: %d %s", r,
        download_why());

  /* a .part from last time is carried on from; a wrong one starts again */
  {
    long n;
    char *whole;
    FILE *f;
    snprintf(src_file, sizeof src_file, "%s/01-first.mp3", media);
    whole = slurp(src_file, &n);
    mp_mkdirs("/Music/Share/01-first.mp3");
    f = fopen(mp_sd("/Music/Share/01-first.mp3.part"), "wb");
    fwrite(whole, 1, 10000, f);
    fclose(f);
    r = run_download("net:/Share/01-first.mp3", "/Music/Share/01-first.mp3", &done, &total);
    CHECK(r == DL_DONE && same_file(src_file, mp_sd("/Music/Share/01-first.mp3")),
          "carried on: %d %s", r, download_why());
    f = fopen(mp_sd("/Music/Share/02-second.mp3.part"), "wb");
    fwrite(whole, 1, (size_t)n, f); /* longer than the song */
    fclose(f);
    free(whole);
    snprintf(src_file, sizeof src_file, "%s/02-second.mp3", media);
    r = run_download("net:/Share/02-second.mp3", "/Music/Share/02-second.mp3", &done, &total);
    CHECK(r == DL_DONE && same_file(src_file, mp_sd("/Music/Share/02-second.mp3")),
          "started again: %d %s", r, download_why());
  }
  /* not there */
  r = run_download("net:/Share/nope.mp3", "/Music/Share/nope.mp3", &done, &total);
  CHECK(r == DL_FAILED && download_why()[0] && !card_has("/Music/Share/nope.mp3"),
        "missing: %d '%s'", r, download_why());
  netfiles_drop();
}

int main(int argc, char **argv) {
  if (argc < 5) {
    printf("usage: test_mp <work folder> <media folder> <smb port> <http port>\n");
    return 2;
  }
  snprintf(mp_root, sizeof mp_root, "%s/card", argv[1]);
  _mkdir(argv[1]);
  snprintf(media, sizeof media, "%s", argv[2]);
  smb_port = atoi(argv[3]);
  http_port = atoi(argv[4]);
  net_pc_init();
  setvbuf(stdout, NULL, _IONBF, 0);
  printf("addresses and names\n");
  test_address();
  printf("saving and removing places\n");
  test_save();
  printf("the Add over LAN page\n");
  test_page();
  printf("songs from the laptop\n");
  test_upload();
  printf("downloads\n");
  test_download();
  printf("%d checks, %d failed\n", checks, fails);
  return fails != 0;
}
