/* Copied from AuroraOS (src/os/NetFiles.c, GPL-3.0) for Music+, changed only where
 * an app differs from the OS: net_connect() is netf_connect(), since the
 * SDK has a net_connect() of its own; the includes, and Network.txt read with stdio rather than FatFs, which the app runtime keeps mounted. */
/* NetFiles.c: network places for plugins' file requests (docs/plugins.md).
 *
 * SD:/Aurora/Network.txt names the places, a section each:
 *
 *   [PLEXPC Music]
 *   address = smb://192.168.1.20/D/Music
 *   user = me
 *   password = secret
 *
 *   [NAS]
 *   address = http://192.168.1.30:8000/music/
 *
 * and plugins ask for `net:/PLEXPC Music/Albums/song.mp3`. SMB shares go
 * through NetSmb.c; HTTP folders are read here, their listings taken from the
 * links in the folder's page (python -m http.server, nginx, Apache, IIS).
 * Everything goes over one background TCP connection (TCP channel 0), which
 * the core moves while the OS draws: a step per Home Menu frame, nothing that
 * waits on the network but a name lookup. */
#include "osnet.h"
#include "netfiles.h"
#include "netfiles_int.h"
#include <stdio.h>

#define MAX_PLACES 8
#define CONNECT_MS 8000u

static NetPlace places[MAX_PLACES];
static int nplaces;
char net_reason[80];

/* ---- small helpers */

static u32 slen(const char *s) {
  u32 n = 0;
  while (s[n])
    n++;
  return n;
}

static void scopy(char *d, const char *s, u32 max) {
  u32 i = 0;
  for (; i + 1 < max && s[i]; i++)
    d[i] = s[i];
  d[i] = 0;
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int prefix_ci(const char *s, const char *p) {
  while (*p)
    if (lower((unsigned char)*s++) != lower((unsigned char)*p++))
      return 0;
  return 1;
}

static void copy(u8 *d, const u8 *s, u32 n) {
  while (n--)
    *d++ = *s++;
}

void net_why(const char *a, const char *b) {
  u32 k = 0;
  for (; a && *a && k < sizeof(net_reason) - 1; a++)
    net_reason[k++] = *a;
  for (; b && *b && k < sizeof(net_reason) - 1; b++)
    net_reason[k++] = *b;
  net_reason[k] = 0;
}

const char *netfiles_why(void) { return net_reason; }

int netfiles_is(const char *path) { return prefix_ci(path, "net:"); }

u32 net_random(void) {
  static u32 s = 0x9E3779B9u;
  s ^= timer_ticks();
  s = s * 1664525u + 1013904223u;
  return s ^ (s >> 15);
}

/* UTF-8 to UTF-16 (surrogate pairs past the BMP). */
u32 net_utf16(u16 *out, u32 max, const char *s) {
  u32 n = 0;
  const u8 *p = (const u8 *)s;
  while (*p && n < max) {
    u32 c = *p++;
    if (c >= 0xF0 && p[0] && p[1] && p[2]) {
      c = (c & 7u) << 18 | (p[0] & 0x3Fu) << 12 | (p[1] & 0x3Fu) << 6 | (p[2] & 0x3Fu);
      p += 3;
    } else if (c >= 0xE0 && p[0] && p[1]) {
      c = (c & 15u) << 12 | (p[0] & 0x3Fu) << 6 | (p[1] & 0x3Fu);
      p += 2;
    } else if (c >= 0xC0 && p[0]) {
      c = (c & 31u) << 6 | (p[0] & 0x3Fu);
      p += 1;
    }
    if (c >= 0x10000 && n + 1 < max) {
      c -= 0x10000;
      out[n++] = (u16)(0xD800 | (c >> 10));
      out[n++] = (u16)(0xDC00 | (c & 0x3FF));
    } else if (c < 0x10000) {
      out[n++] = (u16)c;
    }
  }
  return n;
}

/* UTF-16 (`n` units, read bytewise: it may be unaligned) to UTF-8. */
u32 net_utf8(char *out, u32 max, const u16 *s, u32 n) {
  const u8 *b = (const u8 *)s;
  u32 o = 0;
  for (u32 i = 0; i < n; i++) {
    u32 c = (u32)b[2 * i] | (u32)b[2 * i + 1] << 8;
    if (c >= 0xD800 && c < 0xDC00 && i + 1 < n) {
      u32 d = (u32)b[2 * i + 2] | (u32)b[2 * i + 3] << 8;
      c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
      i++;
    }
    if (c < 0x80 && o + 1 < max) {
      out[o++] = (char)c;
    } else if (c < 0x800 && o + 2 < max) {
      out[o++] = (char)(0xC0 | c >> 6);
      out[o++] = (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000 && o + 3 < max) {
      out[o++] = (char)(0xE0 | c >> 12);
      out[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
      out[o++] = (char)(0x80 | (c & 0x3F));
    } else if (o + 4 < max) {
      out[o++] = (char)(0xF0 | c >> 18);
      out[o++] = (char)(0x80 | ((c >> 12) & 0x3F));
      out[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
      out[o++] = (char)(0x80 | (c & 0x3F));
    }
  }
  out[o] = 0;
  return o;
}

/* ---- MD4, MD5 and HMAC-MD5, for the NTLM sign-in (RFC 1320, 1321, 2104) */

static u32 rol(u32 x, int n) { return x << n | x >> (32 - n); }

static void md_pad(const u8 *p, u32 n, u8 *last, u32 *blocks) {
  /* The tail of the message, padded, in one or two blocks at `last`. */
  u32 rem = n % 64u, i;
  u64 bits = (u64)n * 8u;
  for (i = 0; i < 128; i++)
    last[i] = 0;
  copy(last, p + n - rem, rem);
  last[rem] = 0x80;
  *blocks = rem < 56 ? 1u : 2u;
  for (i = 0; i < 8; i++)
    last[*blocks * 64 - 8 + i] = (u8)(bits >> (8 * i));
}

static void md4_block(u32 *h, const u8 *b) {
  static const int s1[4] = {3, 7, 11, 19}, s2[4] = {3, 5, 9, 13},
                   s3[4] = {3, 9, 11, 15};
  static const u8 o3[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
  u32 x[16], a = h[0], bb = h[1], c = h[2], d = h[3], t;
  for (int i = 0; i < 16; i++)
    x[i] = (u32)b[4 * i] | (u32)b[4 * i + 1] << 8 | (u32)b[4 * i + 2] << 16 |
           (u32)b[4 * i + 3] << 24;
  for (int i = 0; i < 16; i++) {
    t = rol(a + ((bb & c) | (~bb & d)) + x[i], s1[i % 4]);
    a = d, d = c, c = bb, bb = t;
  }
  for (int i = 0; i < 16; i++) {
    int k = (i % 4) * 4 + i / 4;
    t = rol(a + ((bb & c) | (bb & d) | (c & d)) + x[k] + 0x5A827999u, s2[i % 4]);
    a = d, d = c, c = bb, bb = t;
  }
  for (int i = 0; i < 16; i++) {
    t = rol(a + (bb ^ c ^ d) + x[o3[i]] + 0x6ED9EBA1u, s3[i % 4]);
    a = d, d = c, c = bb, bb = t;
  }
  h[0] += a, h[1] += bb, h[2] += c, h[3] += d;
}

static void md5_block(u32 *h, const u8 *b) {
  static const u32 k[64] = {
      0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a,
      0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
      0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340,
      0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
      0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8,
      0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
      0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa,
      0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
      0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92,
      0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
      0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
  static const int r[16] = {7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21};
  u32 x[16], a = h[0], bb = h[1], c = h[2], d = h[3];
  for (int i = 0; i < 16; i++)
    x[i] = (u32)b[4 * i] | (u32)b[4 * i + 1] << 8 | (u32)b[4 * i + 2] << 16 |
           (u32)b[4 * i + 3] << 24;
  for (int i = 0; i < 64; i++) {
    u32 f;
    int g;
    if (i < 16)
      f = (bb & c) | (~bb & d), g = i;
    else if (i < 32)
      f = (d & bb) | (~d & c), g = (5 * i + 1) % 16;
    else if (i < 48)
      f = bb ^ c ^ d, g = (3 * i + 5) % 16;
    else
      f = c ^ (bb | ~d), g = (7 * i) % 16;
    f = f + a + k[i] + x[g];
    a = d, d = c, c = bb;
    bb = bb + rol(f, r[(i / 16) * 4 + i % 4]);
  }
  h[0] += a, h[1] += bb, h[2] += c, h[3] += d;
}

static void md_run(void (*block)(u32 *, const u8 *), const u8 *p, u32 n,
                   u8 out[16]) {
  u32 h[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u}, blocks;
  u8 last[128];
  for (u32 i = 0; i + 64 <= n; i += 64)
    block(h, p + i);
  md_pad(p, n, last, &blocks);
  for (u32 i = 0; i < blocks; i++)
    block(h, last + 64 * i);
  for (int i = 0; i < 16; i++)
    out[i] = (u8)(h[i / 4] >> (8 * (i % 4)));
}

void net_md4(const u8 *p, u32 n, u8 out[16]) { md_run(md4_block, p, n, out); }
void net_md5(const u8 *p, u32 n, u8 out[16]) { md_run(md5_block, p, n, out); }

/* HMAC-MD5 over `a` then `b`, with a key of at most 64 bytes. */
void net_hmac_md5(const u8 *key, u32 klen, const u8 *a, u32 an, const u8 *b,
                  u32 bn, u8 out[16]) {
  static u8 buf[64 + 1024];
  u8 k[64], inner[16];
  if (klen > 64 || an + bn > 1024)
    return;
  for (int i = 0; i < 64; i++)
    k[i] = (u8)(i < (int)klen ? key[i] : 0);
  for (int i = 0; i < 64; i++)
    buf[i] = k[i] ^ 0x36;
  copy(buf + 64, a, an);
  copy(buf + 64 + an, b, bn);
  net_md5(buf, 64 + an + bn, inner);
  for (int i = 0; i < 64; i++)
    buf[i] = k[i] ^ 0x5c;
  copy(buf + 64, inner, 16);
  net_md5(buf, 80, out);
}

/* ---- the places */

static void trim(char *s) {
  u32 n = slen(s), a = 0;
  while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r'))
    s[--n] = 0;
  while (s[a] == ' ' || s[a] == '\t')
    a++;
  if (a) {
    u32 i = 0;
    while ((s[i] = s[i + a]) != 0)
      i++;
  }
}

/* `address`: smb://host[:port]/share[/folder...] or http://host[:port]/path */
static int parse_address(NetPlace *p, const char *a) {
  const char *h;
  u32 k = 0;
  if (prefix_ci(a, "smb://"))
    p->smb = 1, h = a + 6, p->port = 445;
  else if (prefix_ci(a, "http://"))
    p->smb = 0, h = a + 7, p->port = 80;
  else
    return 0;
  while (*h && *h != '/' && *h != ':' && k < sizeof(p->host) - 1)
    p->host[k++] = *h++;
  p->host[k] = 0;
  if (*h == ':') {
    u32 port = 0;
    for (h++; *h >= '0' && *h <= '9'; h++)
      port = port * 10u + (u32)(*h - '0');
    if (port && port < 65536u)
      p->port = port;
  }
  while (*h == '/')
    h++;
  if (p->smb) {
    k = 0;
    while (*h && *h != '/' && k < sizeof(p->share) - 1)
      p->share[k++] = *h++;
    p->share[k] = 0;
    if (!p->share[0])
      return 0;
  }
  k = 0;
  p->base[k++] = '/';
  while (*h && k < sizeof(p->base) - 1)
    p->base[k++] = *h++;
  while (k > 1 && p->base[k - 1] == '/')
    k--;
  p->base[k] = 0;
  return p->host[0] != 0;
}

/* Network.txt, read again for each request: it is a few lines. */
static void load_places(void) {
  static char text[4096];
  u32 n = 0;
  NetPlace *cur = 0;
  FILE *f = fopen(mp_sd(NETFILES_CONFIG), "rb");
  nplaces = 0;
  if (f) {
    n = (u32)fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
  }
  text[n] = 0;
  for (char *s = text; *s;) {
    char *e = s, *v;
    while (*e && *e != '\n')
      e++;
    if (*e)
      *e++ = 0;
    trim(s);
    if (s[0] == '[') {
      char *end = s + 1;
      while (*end && *end != ']')
        end++;
      *end = 0;
      cur = 0;
      if (nplaces < MAX_PLACES && s[1]) {
        cur = &places[nplaces++];
        for (u32 i = 0; i < sizeof(*cur); i++)
          ((u8 *)cur)[i] = 0;
        scopy(cur->name, s + 1, sizeof(cur->name));
      }
    } else if (cur && s[0] != '#' && s[0] != ';') {
      v = s;
      while (*v && *v != '=')
        v++;
      if (*v) {
        *v++ = 0;
        trim(s);
        trim(v);
        if (prefix_ci(s, "address") || prefix_ci(s, "url")) {
          if (!parse_address(cur, v))
            cur->host[0] = 0; /* unusable: dropped below */
        } else if (prefix_ci(s, "user")) {
          scopy(cur->user, v, sizeof(cur->user));
        } else if (prefix_ci(s, "password")) {
          scopy(cur->pass, v, sizeof(cur->pass));
        } else if (prefix_ci(s, "domain")) {
          scopy(cur->domain, v, sizeof(cur->domain));
        }
      }
    }
    s = e;
  }
  /* Sections without a usable address are left out. */
  for (int i = 0; i < nplaces;) {
    if (!places[i].host[0]) {
      for (int j = i; j + 1 < nplaces; j++)
        places[j] = places[j + 1];
      nplaces--;
    } else {
      i++;
    }
  }
  for (u32 i = 0; i < sizeof(text); i++)
    text[i] = 0; /* passwords do not stay in memory longer than needed */
}

/* net:/Place/rest: the place, and `rest` without its leading '/'. */
static const NetPlace *resolve(const char *path, const char **rest) {
  const char *p = path + 4;
  while (*p == '/')
    p++;
  for (int i = 0; i < nplaces; i++) {
    u32 n = slen(places[i].name);
    if (prefix_ci(p, places[i].name) && (p[n] == '/' || !p[n])) {
      p += n;
      while (*p == '/')
        p++;
      *rest = p;
      return &places[i];
    }
  }
  return 0;
}

/* ---- the connection */

enum { C_DOWN, C_CONNECTING, C_OPEN };
static int c_state;
static char c_host[64];
static u32 c_port, c_t0;

static void quiet(u32 ms) { (void)ms; }

static u32 ms_since(u32 t0) { return timer_us_since(t0) / 1000u; }

int net_closed(void) {
  return c_state != C_OPEN || wifi_tcp_state() == WIFI_TCP_CLOSED;
}

void net_close(void) {
  if (c_state != C_DOWN) {
    u32 t0 = timer_ticks();
    wifi_tcp_close(WIFI_TCP_ABORT);
    while (wifi_tcp_state() != WIFI_TCP_CLOSED && ms_since(t0) < 300u)
      wifi_tcp_alive();
    appnet_tcp_release();
  }
  c_state = C_DOWN;
}

int netf_connect(const char *host, u32 port) {
  u32 ip = 0;
  int ok;
  if (c_state != C_DOWN && (c_port != port || slen(c_host) != slen(host) ||
                             !prefix_ci(c_host, host)))
    net_close(); /* another server */
  if (c_state == C_OPEN) {
    if (wifi_tcp_state() == WIFI_TCP_OPEN) {
      wifi_tcp_alive();
      return 1;
    }
    net_close();
  }
  if (c_state == C_CONNECTING) {
    u32 st = wifi_tcp_state();
    wifi_tcp_alive();
    if (st == WIFI_TCP_OPEN) {
      c_state = C_OPEN;
      return 1;
    }
    if (st == WIFI_TCP_CLOSED || ms_since(c_t0) > CONNECT_MS) {
      net_close();
      net_why("could not connect to ", host);
      return -1;
    }
    return 0;
  }
  /* A fresh connection: on the network, the name, then the core opens it. */
  updater_wait_hook = quiet; /* the waits below are short; draw nothing */
  ok = appnet_ready() && appnet_online();
  if (!ok) {
    updater_wait_hook = 0;
    net_why("not on Wi-Fi: join a network in Settings > Wi-Fi", 0);
    return -1;
  }
  ok = appnet_resolve(host, &ip);
  if (ok)
    ok = appnet_tcp_open(ip, port, CONNECT_MS);
  updater_wait_hook = 0;
  if (!ok) {
    net_why("could not reach ", host);
    return -1;
  }
  scopy(c_host, host, sizeof(c_host));
  c_port = port;
  c_t0 = timer_ticks();
  c_state = C_CONNECTING;
  return 0;
}

int net_send(const void *p, u32 n) {
  if (c_state != C_OPEN || wifi_tcp_tx_room() < n)
    return 0;
  wifi_tcp_write(p, n);
  wifi_tcp_alive();
  return 1;
}

u32 net_recv(void *p, u32 max) {
  if (c_state != C_OPEN || !max)
    return 0;
  wifi_tcp_alive();
  return wifi_tcp_read(p, max);
}

void netfiles_drop(void) {
  if (c_state != C_DOWN)
    net_close();
  smb_forget();
}

/* ---- HTTP: HTTP/1.0 requests, so no reply comes chunked */

enum { H_CONNECT, H_SEND, H_HEAD, H_BODY };
static struct {
  int phase, keep, linkst;
  u32 code, got, skip, used, count;
  int64_t length; /* -1: until the connection ends */
  char head[2048];
  u32 head_n;
  char link[512];
  u32 link_n;
  char dir[400]; /* the listed folder's path, for absolute links */
} h;

static const char *b64 =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static char *put(char *p, const char *s, const char *end) {
  while (*s && p < end)
    *p++ = *s++;
  return p;
}

/* `s` percent-encoded but for '/' and what needs none. */
static char *put_path(char *p, const char *s, const char *end) {
  static const char *hex = "0123456789ABCDEF";
  for (; *s && p + 3 < end; s++) {
    u8 c = (u8)*s;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
      *p++ = (char)c;
    } else {
      *p++ = '%', *p++ = hex[c >> 4], *p++ = hex[c & 15];
    }
  }
  return p;
}

static char *put_num(char *p, u32 v, const char *end) {
  char t[12];
  int n = 0;
  do {
    t[n++] = (char)('0' + v % 10u);
    v /= 10u;
  } while (v);
  while (n && p < end)
    *p++ = t[--n];
  return p;
}

static u32 http_request(const NetPlace *pl, const char *rel, u32 op, u32 offset,
                        u32 max) {
  static char req[1400];
  const char *end = req + sizeof(req) - 4;
  char *p = req, *d;
  p = put(p, op == AURORA_FILE_SIZE ? "HEAD " : "GET ", end);
  d = p;
  p = put_path(p, pl->base, end);
  if (*rel) {
    if (p[-1] != '/')
      *p++ = '/';
    p = put_path(p, rel, end);
  }
  if (op == AURORA_FILE_LIST && p[-1] != '/')
    *p++ = '/';
  {
    u32 n = (u32)(p - d);
    if (n >= sizeof(h.dir))
      n = sizeof(h.dir) - 1;
    for (u32 i = 0; i < n; i++)
      h.dir[i] = d[i];
    h.dir[n] = 0;
  }
  p = put(p, " HTTP/1.0\r\nHost: ", end);
  p = put(p, pl->host, end);
  if (pl->port != 80) {
    *p++ = ':';
    p = put_num(p, pl->port, end);
  }
  p = put(p, "\r\nUser-Agent: AuroraOS\r\nConnection: keep-alive\r\n", end);
  if (op == AURORA_FILE_READ && (offset || max)) {
    p = put(p, "Range: bytes=", end);
    p = put_num(p, offset, end);
    *p++ = '-';
    p = put_num(p, offset + (max ? max - 1u : 0u), end);
    p = put(p, "\r\n", end);
  }
  if (pl->user[0]) { /* HTTP Basic */
    static char up[160];
    char *q = up;
    u32 n, i;
    q = put(q, pl->user, up + sizeof(up) - 1);
    *q++ = ':';
    q = put(q, pl->pass, up + sizeof(up) - 1);
    n = (u32)(q - up);
    p = put(p, "Authorization: Basic ", end);
    for (i = 0; i < n && p + 4 < end; i += 3) {
      u32 v = (u32)(u8)up[i] << 16 | (i + 1 < n ? (u32)(u8)up[i + 1] << 8 : 0) |
              (i + 2 < n ? (u8)up[i + 2] : 0);
      *p++ = b64[v >> 18 & 63];
      *p++ = b64[v >> 12 & 63];
      *p++ = i + 1 < n ? b64[v >> 6 & 63] : '=';
      *p++ = i + 2 < n ? b64[v & 63] : '=';
    }
    for (i = 0; i < sizeof(up); i++)
      up[i] = 0;
    p = put(p, "\r\n", end);
  }
  p = put(p, "\r\n", end);
  return net_send(req, (u32)(p - req)) ? 1u : 0u;
}

static int hexv(int c) {
  return c >= '0' && c <= '9' ? c - '0'
         : c >= 'a' && c <= 'f' ? c - 'a' + 10
         : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* A link from the folder's page: an entry when it is one of its own. */
static void take_link(u8 *dst, u32 max) {
  char *s = h.link, name[512];
  u32 k = 0, n, d = slen(h.dir);
  int dir;
  h.link[h.link_n] = 0;
  if (!s[0] || s[0] == '?' || s[0] == '#')
    return;
  for (char *q = s; *q; q++)
    if (q[0] == ':' && q[1] == '/' && q[2] == '/')
      return; /* another site */
  if (s[0] == '/') { /* absolute: only within this folder */
    if (slen(s) <= d || !prefix_ci(s, h.dir))
      return;
    s += d;
  }
  if (s[0] == '.' && s[1] == '/')
    s += 2;
  n = slen(s);
  for (char *q = s; *q; q++)
    if (*q == '?' || *q == '#') {
      *q = 0;
      n = (u32)(q - s);
      break;
    }
  dir = n && s[n - 1] == '/';
  if (dir)
    s[--n] = 0;
  for (u32 i = 0; i < n; i++)
    if (s[i] == '/')
      return; /* deeper, or a parent */
  for (u32 i = 0; i < n && k < sizeof(name) - 1; i++) {
    if (s[i] == '%' && i + 2 < n && hexv(s[i + 1]) >= 0 && hexv(s[i + 2]) >= 0) {
      name[k++] = (char)(hexv(s[i + 1]) << 4 | hexv(s[i + 2]));
      i += 2;
    } else if (s[i] == '&' && prefix_ci(s + i, "&amp;")) {
      name[k++] = '&';
      i += 4;
    } else {
      name[k++] = s[i];
    }
  }
  name[k] = 0;
  if (!k || (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]))))
    return;
  /* The same link twice (an icon and a name) is one entry. */
  for (u32 at = 0; at < h.used;) {
    u32 l = slen((const char *)dst + at + 1);
    if (slen(name) == l && prefix_ci((const char *)dst + at + 1, name) &&
        (dst[at] & AURORA_FILE_DIR) == (u8)(dir ? AURORA_FILE_DIR : 0))
      return;
    at += l + 2;
  }
  if (h.used + k + 2 > max)
    return;
  dst[h.used++] = dir ? AURORA_FILE_DIR : 0;
  copy(dst + h.used, (const u8 *)name, k + 1);
  h.used += k + 1;
  h.count++;
}

/* The page's bytes through a small href="..." finder. */
static void scan_links(const char *p, u32 n, u8 *dst, u32 max) {
  static const char *key = "href=";
  for (u32 i = 0; i < n; i++) {
    char c = p[i];
    if (h.linkst < 5) {
      h.linkst = lower((unsigned char)c) == key[h.linkst] ? h.linkst + 1
                 : lower((unsigned char)c) == 'h'          ? 1
                                                          : 0;
    } else if (h.linkst == 5) {
      if (c == '"' || c == '\'') {
        h.linkst = c == '"' ? 6 : 7;
        h.link_n = 0;
      } else if (c != ' ') {
        h.linkst = 0;
      }
    } else if ((h.linkst == 6 && c == '"') || (h.linkst == 7 && c == '\'')) {
      take_link(dst, max);
      h.linkst = 0;
    } else if (h.link_n < sizeof(h.link) - 1) {
      h.link[h.link_n++] = c;
    }
  }
}

/* The header: status, length, whether the connection stays. */
static int parse_head(void) {
  char *s = h.head;
  if (!prefix_ci(s, "HTTP/1."))
    return 0;
  h.code = 0;
  for (s += 8; *s == ' '; s++)
    ;
  while (*s >= '0' && *s <= '9')
    h.code = h.code * 10u + (u32)(*s++ - '0');
  h.length = -1;
  h.keep = 0;
  for (s = h.head; *s; s++) {
    if (s[0] != '\n')
      continue;
    if (prefix_ci(s + 1, "content-length:")) {
      u32 v = 0;
      char *q = s + 16;
      while (*q == ' ')
        q++;
      while (*q >= '0' && *q <= '9')
        v = v * 10u + (u32)(*q++ - '0');
      h.length = v;
    } else if (prefix_ci(s + 1, "connection:")) {
      char *q = s + 12;
      while (*q == ' ')
        q++;
      h.keep = prefix_ci(q, "keep-alive");
    }
  }
  return 1;
}

/* Bytes of a reply's body: through the link finder, or into dst. */
static void body_bytes(const u8 *p, u32 n, u32 op, u8 *dst, u32 max,
                       u32 *progress) {
  h.got += n;
  if (op == AURORA_FILE_LIST) {
    scan_links((const char *)p, n, dst, max);
    return;
  }
  if (h.skip) { /* a server that sent the whole file for a range */
    u32 s = n < h.skip ? n : h.skip;
    p += s, n -= s, h.skip -= s;
  }
  if (n > max - *progress)
    n = max - *progress;
  copy(dst + *progress, p, n);
  *progress += n;
}

static int http_fail(u32 *status, u32 *result) {
  net_close();
  h.keep = 0;
  *status = AURORA_FILE_ERROR;
  *result = 0;
  return NET_DONE;
}

static int http_step(const NetPlace *pl, int fresh, const char *rel, u32 op,
                     u32 offset, u8 *dst, u32 max, u32 *progress, u32 *status,
                     u32 *result) {
  static u8 buf[8192];
  int r;
  if (fresh) {
    h.phase = H_CONNECT;
    h.head_n = h.used = h.count = h.got = h.skip = 0;
    h.linkst = 0;
    if (!h.keep)
      net_close(); /* the last reply said the server closes */
    h.keep = 0;
  }
  if (h.phase == H_CONNECT) {
    r = netf_connect(pl->host, pl->port);
    if (r < 0)
      return http_fail(status, result);
    if (!r)
      return NET_LATER;
    h.phase = H_SEND;
  }
  if (h.phase == H_SEND) {
    if (net_closed()) {
      net_why("the server closed the connection", 0);
      return http_fail(status, result);
    }
    if (!http_request(pl, rel, op, offset, max))
      return NET_LATER;
    h.phase = H_HEAD;
  }
  if (h.phase == H_HEAD) {
    u32 rest;
    char *e = 0;
    h.head_n += net_recv(h.head + h.head_n, sizeof(h.head) - 1 - h.head_n);
    h.head[h.head_n] = 0;
    for (u32 i = 0; i + 3 < h.head_n; i++)
      if (h.head[i] == '\r' && h.head[i + 1] == '\n' && h.head[i + 2] == '\r' &&
          h.head[i + 3] == '\n') {
        e = h.head + i + 4;
        break;
      }
    if (!e) {
      if (h.head_n >= sizeof(h.head) - 1) {
        net_why("the server's reply header is too long", 0);
        return http_fail(status, result);
      }
      if (net_closed()) {
        net_why("the server closed the connection", 0);
        return http_fail(status, result);
      }
      return NET_LATER;
    }
    rest = h.head_n - (u32)(e - h.head);
    copy(buf, (const u8 *)e, rest);
    e[-1] = 0;
    if (!parse_head()) {
      net_why("the server's reply is not HTTP", 0);
      return http_fail(status, result);
    }
    if (h.code < 200 || h.code > 299) {
      static char code[8];
      char *q = put_num(code, h.code, code + 7);
      *q = 0;
      net_close(); /* the rest of an error reply is of no use */
      h.keep = 0;
      *result = 0;
      if (h.code == 404) {
        net_why("not found on the server", 0);
        *status = AURORA_FILE_NOT_FOUND;
      } else if (h.code == 401 || h.code == 403) {
        net_why("the server refused: check the user and password", 0);
        *status = AURORA_FILE_DENIED;
      } else {
        net_why("the server answered HTTP ", code);
        *status = AURORA_FILE_ERROR;
      }
      return NET_DONE;
    }
    if (op == AURORA_FILE_SIZE) {
      if (h.length < 0)
        h.keep = 0;
      *status = AURORA_FILE_OK;
      *result = h.length > 0 ? (u32)h.length : 0u;
      return NET_DONE;
    }
    h.skip = op == AURORA_FILE_READ && h.code == 200 ? offset : 0u;
    h.phase = H_BODY;
    if (rest)
      body_bytes(buf, rest, op, dst, max, progress);
  }
  /* H_BODY: as much as has come. */
  for (;;) {
    u32 n;
    int full = op == AURORA_FILE_READ && *progress >= max && !h.skip;
    if ((h.length >= 0 && h.got >= (u64)h.length) || full) {
      if (full && (h.length < 0 || h.got < (u64)h.length))
        h.keep = 0; /* more is coming than was asked for */
      break;
    }
    n = net_recv(buf, sizeof(buf));
    if (!n) {
      if (!net_closed())
        return NET_LATER;
      h.keep = 0;
      if (h.length >= 0 && h.got < (u64)h.length) {
        net_why("the server stopped in the middle", 0);
        return http_fail(status, result);
      }
      break; /* the end of a reply with no length */
    }
    body_bytes(buf, n, op, dst, max, progress);
  }
  if (!h.keep)
    net_close();
  *status = AURORA_FILE_OK;
  *result = op == AURORA_FILE_LIST ? h.count : *progress;
  return NET_DONE;
}

/* ---- requests */

/* net: or net:/ (only slashes after it): the list of places. */
static int is_root(const char *path) {
  const char *p = path + 4;
  while (*p == '/')
    p++;
  return !*p;
}

int netfiles_step(int fresh, const char *path, u32 op, u32 offset, u8 *dst,
                  u32 max, u32 *progress, u32 *status, u32 *result) {
  static char p[256];
  static const NetPlace *pl;
  static const char *rest;
  if (fresh) {
    net_reason[0] = 0;
    scopy(p, path, sizeof(p));
    load_places();
    pl = 0;
    rest = "";
    if (is_root(p)) {
      u32 at = 0, count = 0;
      if (op != AURORA_FILE_LIST) {
        *status = AURORA_FILE_NOT_FOUND;
        *result = 0;
        return NET_DONE;
      }
      for (int i = 0; i < nplaces; i++) {
        u32 l = slen(places[i].name);
        if (at + l + 2 > max)
          break;
        dst[at++] = AURORA_FILE_DIR;
        copy(dst + at, (const u8 *)places[i].name, l + 1);
        at += l + 1;
        count++;
      }
      *status = AURORA_FILE_OK;
      *result = count;
      return NET_DONE;
    }
    pl = resolve(p, &rest);
    if (!pl) {
      net_why("no such place in ", NETFILES_CONFIG);
      *status = AURORA_FILE_NOT_FOUND;
      *result = 0;
      return NET_DONE;
    }
    if (op == AURORA_FILE_WRITE) {
      net_why("network places are read-only", 0);
      *status = AURORA_FILE_DENIED;
      *result = 0;
      return NET_DONE;
    }
  }
  if (!pl) {
    *status = AURORA_FILE_ERROR;
    *result = 0;
    return NET_DONE;
  }
  return pl->smb ? smb_step(pl, fresh, rest, op, offset, dst, max, progress,
                            status, result)
                 : http_step(pl, fresh, rest, op, offset, dst, max, progress,
                             status, result);
}

/* Music+: a PC's shares (netsmb.c lists them for a LIST on "IPC$"). */
int netfiles_shares_step(int fresh, const char *host, const char *user, const char *pass,
                         u8 *dst, u32 max, u32 *status, u32 *result) {
  static NetPlace pl;
  static u32 progress;
  if (fresh) {
    const char *slash = user;
    net_reason[0] = 0;
    while (*slash && *slash != '\\')
      slash++;
    pl.smb = 1;
#ifndef SHARES_PORT
#define SHARES_PORT 445u /* the PC tests' SMB server is elsewhere */
#endif
    pl.port = SHARES_PORT;
    scopy(pl.name, "PC", sizeof(pl.name));
    scopy(pl.host, host, sizeof(pl.host));
    scopy(pl.share, "IPC$", sizeof(pl.share));
    pl.base[0] = 0;
    if (*slash) { /* PC\name: the domain, then the user */
      u32 n = (u32)(slash - user) < sizeof(pl.domain) - 1u ? (u32)(slash - user) : sizeof(pl.domain) - 1u;
      copy((u8 *)pl.domain, (const u8 *)user, n);
      pl.domain[n] = 0;
      scopy(pl.user, slash + 1, sizeof(pl.user));
    } else {
      pl.domain[0] = 0;
      scopy(pl.user, user, sizeof(pl.user));
    }
    scopy(pl.pass, pass, sizeof(pl.pass));
    progress = 0;
  }
  return smb_step(&pl, fresh, "", AURORA_FILE_LIST, 0, dst, max, &progress, status, result);
}
