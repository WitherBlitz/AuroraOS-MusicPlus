/* disco.c: see disco.h. Two broadcasts go out: a name query for "*" and a
 * node status query for "*"; every PC that answers is noted with its address,
 * and its name from a node status answer. A PC that answered only the name
 * query gets a node status query of its own after a second. */
#include "disco.h"
#include "osnet.h"

#include <stdio.h>
#include <string.h>

#ifndef DISCO_PORT
#define DISCO_PORT 137u /* NetBIOS name service; the PC tests use another */
#endif

enum { D_OFF, D_ASK, D_DONE };
static int state;
static uint32_t t0, sent_ids;
static int asked_names;
static DiscoPc pcs[DISCO_MAX];
static int npcs;
static char why[160];

const char *disco_why(void) { return why; }
int disco_count(void) { return npcs; }
const DiscoPc *disco_pc(int i) { return i >= 0 && i < npcs ? &pcs[i] : 0; }

static uint32_t ms_since(uint32_t t) { return timer_us_since(t) / 1000u; }

/* A query for "*" (the name padded with zeros, in NetBIOS's half-byte
 * letters); `type` 0x20 name, 0x21 node status. */
static uint32_t query(uint8_t *q, uint32_t type, int broadcast) {
  uint32_t n = 0;
  sent_ids++;
  q[n++] = 0x4D, q[n++] = (uint8_t)sent_ids; /* the transaction id */
  q[n++] = broadcast ? 0x01 : 0x00, q[n++] = broadcast ? 0x10 : 0x00; /* flags */
  q[n++] = 0, q[n++] = 1;                                             /* one question */
  for (int i = 0; i < 6; i++)
    q[n++] = 0;
  q[n++] = 32;
  for (int i = 0; i < 16; i++) {
    uint8_t c = i == 0 ? '*' : 0;
    q[n++] = (uint8_t)('A' + (c >> 4));
    q[n++] = (uint8_t)('A' + (c & 15));
  }
  q[n++] = 0;
  q[n++] = 0, q[n++] = (uint8_t)type;
  q[n++] = 0, q[n++] = 1; /* IN */
  return n;
}

static DiscoPc *note(uint32_t ip) {
  for (int i = 0; i < npcs; i++)
    if (pcs[i].ip == ip)
      return &pcs[i];
  if (npcs >= DISCO_MAX)
    return 0;
  pcs[npcs].ip = ip;
  pcs[npcs].name[0] = 0;
  return &pcs[npcs++];
}

/* An answer from `ip`: a node status one names it. */
static void answer(const uint8_t *p, int n, uint32_t ip) {
  DiscoPc *pc;
  int at = 12;
  if (n < 12 || !(p[2] & 0x80) || (p[3] & 0x0F)) /* not an answer, or an error */
    return;
  if (!(pc = note(ip)))
    return;
  /* The name: a length-prefixed one or a pointer, then type, class, TTL. */
  if (at < n && (p[at] & 0xC0) == 0xC0)
    at += 2;
  else {
    while (at < n && p[at])
      at += 1 + p[at];
    at++;
  }
  if (at + 10 > n)
    return;
  if (p[at] == 0 && p[at + 1] == 0x21 && !pc->name[0]) {
    int names, k = at + 10;
    names = k < n ? p[k++] : 0;
    for (int i = 0; i < names && k + 18 <= n; i++, k += 18) {
      uint8_t suffix = p[k + 15];
      int group = (p[k + 16] & 0x80) != 0, len = 15;
      if (group || (suffix != 0x00 && suffix != 0x20))
        continue;
      while (len && p[k + len - 1] == ' ')
        len--;
      memcpy(pc->name, p + k, (size_t)len);
      pc->name[len] = 0;
      break;
    }
  }
}

int disco_start(void) {
  uint8_t q[64];
  uint32_t me = appnet_ip(), n;
  why[0] = 0;
  npcs = 0;
  asked_names = 0;
  if (!me) {
    snprintf(why, sizeof(why), "not on Wi-Fi: join a network in Settings > Wi-Fi");
    state = D_DONE;
    return 0;
  }
  if (!appnet_udp_bind(0)) {
    const char *e = appnet_error();
    snprintf(why, sizeof(why), "%s", e && e[0] ? e : "the console could not open a UDP port");
    state = D_DONE;
    return 0;
  }
#ifdef DISCO_BCAST
  me = DISCO_BCAST; /* the PC tests answer on one address */
#else
  me |= 0xFFu; /* this /24's broadcast: home networks are */
#endif
  n = query(q, 0x20, 1);
  wifi_udp_send(me, DISCO_PORT, q, n);
  n = query(q, 0x21, 1);
  wifi_udp_send(me, DISCO_PORT, q, n);
#ifndef DISCO_BCAST
  wifi_udp_send(0xFFFFFFFFu, DISCO_PORT, q, n);
#endif
  t0 = timer_ticks();
  state = D_ASK;
  return 1;
}

int disco_step(void) {
  uint8_t buf[600];
  uint32_t ip, port;
  int n;
  if (state != D_ASK)
    return 1;
  wifi_udp_alive();
  while ((n = wifi_udp_recv(buf, sizeof(buf), &ip, &port, 1)) >= 0)
    if (port == DISCO_PORT)
      answer(buf, n > (int)sizeof(buf) ? (int)sizeof(buf) : n, ip);
  /* After a second: a node status query to each PC that has no name yet. */
  if (!asked_names && ms_since(t0) >= 1000u) {
    asked_names = 1;
    for (int i = 0; i < npcs; i++)
      if (!pcs[i].name[0]) {
        uint8_t q[64];
        uint32_t qn = query(q, 0x21, 0);
        wifi_udp_send(pcs[i].ip, DISCO_PORT, q, qn);
      }
  }
  if (ms_since(t0) >= DISCO_MS) {
    disco_stop();
    if (!npcs)
      snprintf(why, sizeof(why),
               "No Windows PC answered. Its network may be set to Public, or "
               "NetBIOS turned off: add the share by hand instead.");
    return 1;
  }
  return 0;
}

void disco_stop(void) {
  if (state == D_ASK)
    appnet_udp_unbind();
  state = D_DONE;
}
