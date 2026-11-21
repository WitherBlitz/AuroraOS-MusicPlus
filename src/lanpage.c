/* lanpage.c: Add over LAN. While Music+ shows its Add over LAN screen, the
 * console answers on port 5850 (the core's TCP channel 1; channel 0 stays the
 * places' own) with one small page: a form for a network place's name,
 * folder, user and password, and the places there are. A place saved there is
 * in SD:/Aurora/Network.txt at once, for Music+ and the Music Player overlay.
 *
 * The page also sends songs from the laptop's own files: it checks the code
 * (GET /check?code=..), then POSTs each file as it is to
 * /upload?code=..&folder=..&name=.., written to SD:/Music/<folder>/<name>.part
 * as it comes in (32 KB at a time, so a song of any size) and renamed once
 * whole.
 *
 * One connection at a time, HTTP/1.0, closed after each answer. The form asks
 * for the code the 3DS shows, so another device on the network cannot add
 * places or songs unseen; five wrong codes in a row pick a new one. Nothing is
 * hosted outside lanpage_start() .. lanpage_stop(). */
#include "lanpage.h"
#include "download.h"
#include "netfiles_int.h"
#include "osnet.h"
#include "places.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CH        1u     /* TCP channel 1: netfiles.c has channel 0 */
#define REQ_MAX   4096u  /* a request: headers and the form */
#define IDLE_MS   5000u  /* a connection that sends nothing for this long goes */
#define CLOSE_MS  2000u  /* waiting for the far end to take the FIN */
#define WRONG_MAX 5

enum { L_OFF, L_LISTEN, L_READ, L_UPLOAD, L_DRAIN, L_WRITE, L_CLOSING };
static int st = L_OFF;
static uint32_t code, t0;
static int saved, wrong, visits;
static char why[120], last[40];
static char req[REQ_MAX + 1];
static uint32_t req_n;
static char body[10000], resp[10400];

/* A song coming in. */
static FILE *up_f;
static uint32_t up_len, up_got;
static char up_dst[300], up_part[310], up_name[128];
static int songs;
static uint8_t up_buf[32768];
static uint32_t resp_n, resp_at;

/* What the next page says at its top, and the form as last sent. */
static char note[200];
static int note_ok;
static char f_name[64], f_path[220], f_user[80];

static uint32_t ms_since(uint32_t t) { return timer_us_since(t) / 1000u; }

static void wipe(void *p, size_t n) {
  volatile char *v = p;
  while (n--)
    *v++ = 0;
}

static uint32_t new_code(void) { return 1000u + net_random() % 9000u; }

/* ---- the channel */

static int listen_now(void) {
  int ok = appnet_tcp_listen_channel(CH, LANPAGE_PORT);
  wifi_tcp_select(0);
  if (!ok) {
    const char *e = appnet_error();
    snprintf(why, sizeof(why), "%s", e && e[0] ? e : "the console could not wait for a connection");
    st = L_OFF;
    return 0;
  }
  st = L_LISTEN;
  t0 = timer_ticks();
  return 1;
}

/* The connection on the channel, ended now (the channel is selected). */
static void drop(void) {
  uint32_t t = timer_ticks();
  if (wifi_tcp_state() != WIFI_TCP_CLOSED) {
    wifi_tcp_close(WIFI_TCP_ABORT);
    while (wifi_tcp_state() != WIFI_TCP_CLOSED && ms_since(t) < 300u)
      wifi_tcp_alive();
  }
  appnet_tcp_release_channel(CH);
}

static void again(void) {
  drop();
  wipe(req, sizeof(req));
  req_n = 0;
  listen_now();
}

/* ---- building the answer */

static size_t body_n;

static void out(const char *s) {
  size_t n = strlen(s);
  if (body_n + n < sizeof(body)) {
    memcpy(body + body_n, s, n);
    body_n += n;
    body[body_n] = 0;
  }
}

/* Text into HTML. */
static void out_esc(const char *s) {
  for (; *s; s++) {
    char c[2] = {*s, 0};
    out(*s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;"
        : *s == '"' ? "&quot;" : *s == '\'' ? "&#39;" : c);
  }
}

static void answer(const char *status, const char *type) {
  int h = snprintf(resp, sizeof(resp),
                   "HTTP/1.0 %s\r\nContent-Type: %s\r\nCache-Control: no-store\r\n"
                   "Connection: close\r\nContent-Length: %u\r\n\r\n",
                   status, type, (unsigned)body_n);
  if (h < 0 || (size_t)h + body_n > sizeof(resp)) {
    resp_n = 0;
    return;
  }
  memcpy(resp + h, body, body_n);
  resp_n = (uint32_t)h + (uint32_t)body_n;
  resp_at = 0;
}

static void page(void) {
  static Place list[PLACES_MAX];
  int n = places_load(list, PLACES_MAX);
  body_n = 0;
  out("<!doctype html><html><head><meta charset=utf-8>"
      "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
      "<title>Music+: add a network place</title><style>"
      "body{font:16px/1.45 system-ui,sans-serif;max-width:34em;margin:0 auto;"
      "padding:1em 1.2em 3em;background:#15151b;color:#eee}"
      "h1{font-size:1.45em;margin:.6em 0 .2em}h2{font-size:1.1em;margin-top:2em}"
      "label{display:block;margin-top:1em;font-weight:600}"
      "input{box-sizing:border-box;width:100%;margin-top:.3em;padding:.6em;"
      "font:inherit;border-radius:9px;border:1px solid #4a4a55;background:#22222a;color:#eee}"
      "button{margin-top:1.4em;padding:.65em 1.8em;font:inherit;font-weight:600;"
      "border:0;border-radius:9px;background:#64e8c8;color:#10241f}"
      "small{display:block;color:#a4a4b0;margin-top:.35em}"
      ".ok,.bad{padding:.7em 1em;border-radius:9px;margin:1em 0}"
      ".ok{background:#163d33}.bad{background:#4a1f24}"
      "li{margin:.35em 0}code{color:#cfcfda}</style></head><body>"
      "<h1>Add a network place</h1><p>Music on a shared folder of your PC or "
      "NAS, for <b>Music+</b> and the <b>Music Player</b> on your 3DS. It shows "
      "up there as soon as you save it.</p>");
  if (note[0]) {
    out(note_ok ? "<p class=ok>" : "<p class=bad>");
    out_esc(note);
    out("</p>");
  }
  out("<form method=post action=/save>"
      "<label>Code shown on the 3DS<input name=code inputmode=numeric "
      "autocomplete=off maxlength=4 required></label>"
      "<label>Name<input name=name maxlength=30 placeholder=\"PC music\" required value=\"");
  out_esc(f_name);
  out("\"></label><label>Folder<input name=path required "
      "placeholder=\"\\\\192.168.1.20\\Music\" value=\"");
  out_esc(f_path);
  out("\"><small>A shared folder as <code>\\\\PC\\Share\\Folder</code>, best "
      "with the PC's IP address (<code>ipconfig</code> shows it). A mapped "
      "drive such as Z: is a shared folder: File Explorer shows its address "
      "beside the drive letter. An HTTP folder "
      "(<code>http://192.168.1.20:8000/</code>) works too.</small></label>"
      "<label>User<input name=user autocomplete=off placeholder=\"PC\\name\" value=\"");
  out_esc(f_user);
  out("\"><small>The account that may open the share: <code>PC\\name</code> "
      "for one on that PC, or a Microsoft account's email. Empty for a guest "
      "share or an HTTP folder.</small></label>"
      "<label>Password<input name=pass type=password autocomplete=new-password>"
      "<small>Kept on the 3DS's SD card, in Aurora/Network.txt.</small></label>"
      "<button>Save</button></form>"
      "<h2>Add songs from this device</h2><p>MP3, WAV or AAF files go onto "
      "the 3DS's SD card, in Music/ and the folder below, where the Music "
      "Player plays them.</p>"
      "<label>Code shown on the 3DS<input id=ucode inputmode=numeric "
      "autocomplete=off maxlength=4></label>"
      "<label>Folder on the 3DS<input id=ufolder value=Uploads maxlength=60></label>"
      "<label>Songs<input id=ufiles type=file multiple "
      "accept=\".mp3,.wav,.aaf,audio/mpeg,audio/wav\"></label>"
      "<button type=button id=usend>Send to the 3DS</button><ul id=uout></ul>"
      "<script>"
      "const gone='the 3DS did not answer (is Add over LAN still open?)';"
      "function say(t){const li=document.createElement('li');li.textContent=t;"
      "uout.append(li);return li;}"
      "usend.onclick=async()=>{const fs=[...ufiles.files];if(!fs.length)return;"
      "usend.disabled=true;uout.textContent='';"
      /* The 3DS takes one connection at a time: one that finds it busy
       * tries again a few times. */
      "let r=0;for(let k=0;k<4&&!r;k++){r=await fetch('/check?code='+"
      "encodeURIComponent(ucode.value)).catch(()=>0);if(!r)await new Promise(w=>setTimeout(w,800));}"
      "if(!r||!r.ok){say(r?await r.text():gone);usend.disabled=false;return;}"
      "for(const f of fs){const li=say(f.name+': waiting');"
      "const s=await new Promise(done=>{let k=0;const go=()=>{const x=new XMLHttpRequest();"
      "x.open('POST','/upload?code='+encodeURIComponent(ucode.value)+'&folder='+"
      "encodeURIComponent(ufolder.value)+'&name='+encodeURIComponent(f.name));"
      "x.upload.onprogress=e=>{li.textContent=f.name+': '+"
      "Math.floor(e.loaded*100/(e.total||1))+'%';};"
      "x.onload=()=>{li.textContent=f.name+': '+x.responseText;done(x.status);};"
      "x.onerror=()=>{if(++k<4){li.textContent=f.name+': trying again';setTimeout(go,800);}"
      "else{li.textContent=f.name+': '+gone;done(0);}};x.send(f);};go();});"
      "if(s==403)break;}"
      "usend.disabled=false;};</script>"
      "<h2>On the 3DS</h2>");
  if (!n) {
    out("<p>No places yet.</p>");
  } else {
    out("<ul>");
    for (int i = 0; i < n; i++) {
      out("<li><b>");
      out_esc(list[i].name);
      out("</b> <code>");
      out_esc(list[i].address);
      out("</code></li>");
    }
    out("</ul>");
  }
  out("<p><small>The page is there while the 3DS shows Add over LAN; B on "
      "the 3DS stops it. Remove a place in Music+.</small></p></body></html>");
  answer("200 OK", "text/html; charset=utf-8");
}

/* ---- the request */

static int hexv(int c) {
  return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

/* The form field `key` of an x-www-form-urlencoded body, decoded. */
static void field(const char *b, const char *key, char *o, size_t max) {
  size_t kl = strlen(key), n = 0;
  o[0] = 0;
  while (*b) {
    const char *amp = strchr(b, '&'), *end = amp ? amp : b + strlen(b);
    if ((size_t)(end - b) > kl && !strncmp(b, key, kl) && b[kl] == '=') {
      for (const char *p = b + kl + 1; p < end && n + 1 < max; p++) {
        if (*p == '+') {
          o[n++] = ' ';
        } else if (*p == '%' && end - p > 2 && hexv(p[1]) >= 0 && hexv(p[2]) >= 0) {
          o[n++] = (char)(hexv(p[1]) << 4 | hexv(p[2]));
          p += 2;
        } else {
          o[n++] = *p;
        }
      }
      o[n] = 0;
      return;
    }
    if (!amp)
      break;
    b = amp + 1;
  }
}

/* The code typed on the page: right, or one more wrong one (`e` says so; five
 * in a row pick a new code). */
static int code_right(const char *c, const char **e) {
  if ((uint32_t)atoi(c) == code && strlen(c) == 4) {
    wrong = 0;
    return 1;
  }
  if (++wrong >= WRONG_MAX) {
    code = new_code();
    wrong = 0;
    *e = "That code is not the one on the 3DS, five times now: the 3DS shows a new one.";
  } else {
    *e = "That code is not the one on the 3DS.";
  }
  return 0;
}

/* The request's query (after "?", up to the space before HTTP/1.x). */
static int query(char *q, size_t max) {
  const char *a = strchr(req, '?'), *e = a ? strchr(a, ' ') : 0;
  size_t n;
  if (!a || !e || (n = (size_t)(e - a - 1)) >= max)
    return 0;
  memcpy(q, a + 1, n);
  q[n] = 0;
  return 1;
}

static void save(const char *b) {
  char c[8], name[64], path[220], user[80], pass[80], nm[40], addr[200];
  const char *e = 0;
  field(b, "code", c, sizeof(c));
  field(b, "name", name, sizeof(name));
  field(b, "path", path, sizeof(path));
  field(b, "user", user, sizeof(user));
  field(b, "pass", pass, sizeof(pass));
  snprintf(f_name, sizeof(f_name), "%s", name);
  snprintf(f_path, sizeof(f_path), "%s", path);
  snprintf(f_user, sizeof(f_user), "%s", user);
  note_ok = 0;
  if (!code_right(c, &e)) {
    snprintf(note, sizeof(note), "%s", e);
  } else if (!places_name(name, nm, sizeof(nm))) {
    snprintf(note, sizeof(note), "The place needs a name.");
  } else if (!places_address(path, addr, sizeof(addr), &e)) {
    snprintf(note, sizeof(note), "%s", e);
  } else if (!places_save(nm, addr, user, pass, &e)) {
    snprintf(note, sizeof(note), "%s", e);
  } else {
    note_ok = 1;
    saved++;
    snprintf(last, sizeof(last), "%s", nm);
    snprintf(note, sizeof(note), "Saved \"%s\". It is on your 3DS now.", nm);
    f_name[0] = f_path[0] = f_user[0] = 0;
  }
  wipe(pass, sizeof(pass));
}

static int head_is(const char *p, const char *name) {
  for (; *name; p++, name++)
    if ((*p | 32) != (*name | 32))
      return 0;
  return 1;
}

/* The request's Content-Length (0 without one); `e` is where its headers end. */
static uint32_t content_length(const char *e) {
  uint32_t len = 0;
  for (char *p = req; p < e; p++)
    if ((p == req || p[-1] == '\n') && head_is(p, "content-length:"))
      len = (uint32_t)strtoul(p + 15, 0, 10);
  return len;
}

/* A name the card may hold: no folders, nothing FAT refuses, no dots or spaces
 * at its end (so not "." or ".."). 0 when nothing is left. */
static int clean_name(const char *in, char *o, size_t max) {
  size_t n = 0;
  while (*in == ' ')
    in++;
  for (; *in && n + 1 < max; in++) {
    unsigned char c = (unsigned char)*in;
    o[n++] = (char)(c < 0x20 || strchr("<>:\"/\\|?*", c) ? '_' : c);
  }
  while (n && (o[n - 1] == ' ' || o[n - 1] == '.'))
    n--;
  o[n] = 0;
  return n > 0;
}

/* The answer to an upload. One that comes before the whole song (a wrong code,
 * a full card) waits until the rest of it is read and let go: a browser still
 * sending may not see an answer from a connection that stops reading. */
static void upload_answer(const char *status, const char *text) {
  body_n = 0;
  out(text);
  answer(status, "text/plain; charset=utf-8");
  st = up_got < up_len ? L_DRAIN : L_WRITE;
  t0 = timer_ticks();
}

static void upload_drop(void) {
  if (up_f) {
    fclose(up_f);
    up_f = 0;
    remove(mp_sd(up_part));
  }
}

/* POST /upload?code=..&folder=..&name=..: its headers are in, `head` bytes of
 * them; the song follows. */
static void upload_start(uint32_t head, uint32_t len) {
  char q[600], c[8], folder[80], name[300], f[80], n[200];
  const char *e = 0;
  uint32_t have = req_n - head;
  up_len = len;
  up_got = have < len ? have : len; /* the song's first bytes came with the headers */
  if (!query(q, sizeof(q))) {
    upload_answer("400 Bad Request", "That request is not one the page sends.");
    return;
  }
  field(q, "code", c, sizeof(c));
  field(q, "folder", folder, sizeof(folder));
  field(q, "name", name, sizeof(name));
  if (!code_right(c, &e)) {
    upload_answer("403 Forbidden", e);
    return;
  }
  if (!clean_name(name, n, sizeof(n)) || !download_is_song(n)) {
    upload_answer("415 Unsupported Media Type", "Only MP3, WAV and AAF songs.");
    return;
  }
  if (!clean_name(folder, f, sizeof(f)))
    snprintf(f, sizeof(f), "Uploads");
  if (!len) {
    upload_answer("411 Length Required", "That file is empty.");
    return;
  }
  snprintf(up_dst, sizeof(up_dst), "%s/%s/%s", DOWNLOAD_DIR, f, n);
  snprintf(up_part, sizeof(up_part), "%s.part", up_dst);
  snprintf(up_name, sizeof(up_name), "%s", n);
  mp_mkdirs(up_dst);
  up_f = fopen(mp_sd(up_part), "wb");
  if (!up_f) {
    upload_answer("507 Insufficient Storage", "The SD card could not be written.");
    return;
  }
  if (up_got && fwrite(req + head, 1, up_got, up_f) != up_got) {
    upload_drop();
    upload_answer("507 Insufficient Storage", "The SD card is full or could not be written.");
    return;
  }
  st = L_UPLOAD;
  t0 = timer_ticks();
}

/* Up to 32 KB more of the song (the app's loop calls again while its frame
 * has time); its end puts it in place. */
static void upload_step(uint32_t s) {
  uint32_t want = up_len - up_got,
           n = want ? wifi_tcp_read(up_buf, want < sizeof(up_buf) ? want : (uint32_t)sizeof(up_buf)) : 0u;
  if (n) {
    if (fwrite(up_buf, 1, n, up_f) != n) {
      up_got += n;
      upload_drop();
      upload_answer("507 Insufficient Storage", "The SD card is full or could not be written.");
      return;
    }
    up_got += n;
    t0 = timer_ticks();
  }
  if (up_got >= up_len) {
    int ok = fclose(up_f) == 0;
    char text[320];
    up_f = 0;
    if (ok) {
      remove(mp_sd(up_dst));
      ok = rename(mp_sd(up_part), mp_sd(up_dst)) == 0;
    }
    if (!ok) {
      remove(mp_sd(up_part));
      upload_answer("507 Insufficient Storage", "The SD card could not be written.");
      return;
    }
    songs++;
    snprintf(text, sizeof(text), "on the 3DS, in SD:%s", up_dst);
    *strrchr(text, '/') = 0;
    upload_answer("200 OK", text);
  } else if (!n && (s == WIFI_TCP_CLOSED || ms_since(t0) > IDLE_MS)) {
    upload_drop(); /* cut off: nothing half there */
    again();
  }
}

/* The rest of a song refused, read and let go before the answer. */
static void drain_step(uint32_t s) {
  uint32_t want = up_len - up_got,
           n = want ? wifi_tcp_read(up_buf, want < sizeof(up_buf) ? want : (uint32_t)sizeof(up_buf)) : 0u;
  up_got += n;
  if (n)
    t0 = timer_ticks();
  if (up_got >= up_len) {
    st = L_WRITE;
    t0 = timer_ticks();
  } else if (!n && (s == WIFI_TCP_CLOSED || ms_since(t0) > IDLE_MS)) {
    again();
  }
}

/* The request is whole: its headers, and as much body as Content-Length says. */
static int whole(uint32_t *head) {
  char *e = strstr(req, "\r\n\r\n");
  uint32_t len = 0;
  if (!e)
    return 0;
  *head = (uint32_t)(e + 4 - req);
  for (char *p = req; p < e; p++)
    if ((p == req || p[-1] == '\n') && head_is(p, "content-length:"))
      len = (uint32_t)strtoul(p + 15, 0, 10);
  return req_n >= *head + len;
}

static void handle(uint32_t head) {
  int post = !strncmp(req, "POST ", 5), get = !strncmp(req, "GET ", 4);
  const char *path = req + (post ? 5 : 4);
  if (get && (!strncmp(path, "/ ", 2) || !strncmp(path, "/?", 2) ||
              !strncmp(path, "/index.html ", 12))) {
    page();
    note[0] = 0;
  } else if (post && !strncmp(path, "/save ", 6)) {
    save(req + head);
    page();
    note[0] = 0;
  } else if (get && !strncmp(path, "/check?", 7)) { /* the code, before songs go */
    char q[64], c[8];
    const char *e = 0;
    c[0] = 0;
    if (query(q, sizeof(q)))
      field(q, "code", c, sizeof(c));
    body_n = 0;
    if (code_right(c, &e)) {
      answer("204 No Content", "text/plain");
    } else {
      out(e);
      answer("403 Forbidden", "text/plain; charset=utf-8");
    }
  } else {
    body_n = 0;
    out("Not here.\n");
    answer(get || post ? "404 Not Found" : "405 Method Not Allowed", "text/plain");
  }
}

/* ---- the outside */

int lanpage_start(void) {
  if (st != L_OFF)
    return 1;
  why[0] = last[0] = note[0] = 0;
  f_name[0] = f_path[0] = f_user[0] = 0;
  saved = wrong = songs = visits = 0;
  req_n = 0;
  if (!appnet_ready() || !appnet_online()) {
    snprintf(why, sizeof(why), "not on Wi-Fi: join a network in Settings > Wi-Fi");
    return 0;
  }
  code = new_code();
  return listen_now();
}

void lanpage_step(void) {
  uint32_t s, head;
  if (st == L_OFF)
    return;
  wifi_tcp_select(CH);
  wifi_tcp_alive();
  s = wifi_tcp_state();
  switch (st) {
  case L_LISTEN:
    if (s == WIFI_TCP_OPEN) {
      st = L_READ;
      visits++; /* a browser reached the console */
      req_n = 0;
      req[0] = 0;
      t0 = timer_ticks();
    } else if (s == WIFI_TCP_CLOSED) {
      again(); /* no one came in time: wait again */
    }
    break;
  case L_READ: {
    uint32_t n = wifi_tcp_read(req + req_n, REQ_MAX - req_n);
    char *e;
    req_n += n;
    req[req_n] = 0;
    if (n)
      t0 = timer_ticks();
    if (!strncmp(req, "POST /upload?", 13) && (e = strstr(req, "\r\n\r\n"))) {
      head = (uint32_t)(e + 4 - req); /* a song: written as it comes */
      upload_start(head, content_length(e));
      wipe(req, sizeof(req));
    } else if (whole(&head)) {
      handle(head);
      wipe(req, sizeof(req)); /* a password may be in it */
      st = resp_n ? L_WRITE : L_CLOSING;
      t0 = timer_ticks();
    } else if (req_n >= REQ_MAX) {
      body_n = 0;
      out("Too long.\n");
      answer("413 Payload Too Large", "text/plain");
      wipe(req, sizeof(req));
      st = L_WRITE;
    } else if (s == WIFI_TCP_CLOSED || ms_since(t0) > IDLE_MS) {
      again();
    }
    break;
  }
  case L_UPLOAD:
    upload_step(s);
    break;
  case L_DRAIN:
    drain_step(s);
    break;
  case L_WRITE:
    if (s == WIFI_TCP_CLOSED) {
      again();
      break;
    }
    if (resp_at < resp_n) {
      uint32_t n = resp_n - resp_at, room = wifi_tcp_tx_room();
      if (n > room)
        n = room;
      if (n)
        resp_at += wifi_tcp_write(resp + resp_at, n);
    }
    if (resp_at >= resp_n) {
      wifi_tcp_close(WIFI_TCP_FIN);
      st = L_CLOSING;
      t0 = timer_ticks();
    }
    break;
  case L_CLOSING:
    if (s == WIFI_TCP_CLOSED || ms_since(t0) > CLOSE_MS)
      again();
    break;
  }
  wifi_tcp_select(0);
}

void lanpage_stop(void) {
  if (st == L_OFF)
    return;
  upload_drop();
  wifi_tcp_select(CH);
  drop();
  wifi_tcp_select(0);
  st = L_OFF;
  wipe(req, sizeof(req));
  wipe(resp, sizeof(resp));
  wipe(body, sizeof(body));
}

int lanpage_on(void) { return st != L_OFF; }
const char *lanpage_why(void) { return why; }
uint32_t lanpage_code(void) { return code; }
int lanpage_saved(void) { return saved; }
int lanpage_songs(void) { return songs; }
int lanpage_visits(void) { return visits; }

int lanpage_receiving(const char **name, uint32_t *done, uint32_t *total) {
  if (st != L_UPLOAD)
    return 0;
  *name = up_name;
  *done = up_got;
  *total = up_len;
  return 1;
}
const char *lanpage_last(void) { return last; }
