/* The ARM11 core's two TCP channels and the AppNet calls Music+ makes, on
 * real Windows sockets on 127.0.0.1, for the PC tests. Channel 0 connects
 * (netfiles.c to the test SMB and HTTP servers); channel 1 listens (the Add
 * over LAN page), taking one connection per listen as the core does. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;

#define WIFI_TCP_IDLE 0
#define WIFI_TCP_CONNECTING 1
#define WIFI_TCP_OPEN 2
#define WIFI_TCP_CLOSED 3

typedef struct {
  SOCKET s, lsn;
  int state, held, listening;
  DWORD t0;
} Chan;

static Chan ch[2] = {{INVALID_SOCKET, INVALID_SOCKET, 0, 0, 0, 0},
                     {INVALID_SOCKET, INVALID_SOCKET, 0, 0, 0, 0}};
static int sel;
static char err[96];
u32 net_pc_listen_timeout_ms = 15000; /* as APPNET_TIMEOUT_MS */
int net_pc_listens, net_pc_accepts;

u32 timer_ticks(void) { return GetTickCount() * 1000u; }
u32 timer_us_since(u32 t0) { return GetTickCount() * 1000u - t0; }

int appnet_ready(void) { return 1; }
int appnet_online(void) { return 1; }
u32 appnet_ip(void) { return 0x7F000001u; }
const char *appnet_error(void) { return err; }

int appnet_resolve(const char *host, u32 *ip) {
  struct in_addr a;
  if (!strcmp(host, "localhost"))
    host = "127.0.0.1";
  if (inet_pton(AF_INET, host, &a) != 1) {
    snprintf(err, sizeof(err), "no host is called %s", host);
    return 0;
  }
  *ip = ntohl(a.s_addr);
  return 1;
}

static void nonblock(SOCKET s) {
  u_long nb = 1;
  ioctlsocket(s, FIONBIO, &nb);
}

int appnet_tcp_open(u32 ip, u32 port, u32 timeout_ms) {
  struct sockaddr_in sa;
  Chan *c = &ch[0];
  (void)timeout_ms;
  sel = 0;
  if (c->held) {
    strcpy(err, "TCP channel is in use");
    return 0;
  }
  c->s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  nonblock(c->s);
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons((u_short)port);
  sa.sin_addr.s_addr = htonl(ip);
  connect(c->s, (struct sockaddr *)&sa, sizeof sa);
  c->state = WIFI_TCP_CONNECTING;
  c->held = 1;
  c->listening = 0;
  return 1;
}

int appnet_tcp_listen_channel(u32 n, u32 port) {
  struct sockaddr_in sa;
  Chan *c = &ch[n];
  BOOL yes = TRUE;
  sel = (int)n;
  if (n > 1 || c->held) {
    strcpy(err, "TCP channel is in use");
    return 0;
  }
  c->lsn = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  setsockopt(c->lsn, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons((u_short)port);
  sa.sin_addr.s_addr = htonl(0x7F000001u);
  if (bind(c->lsn, (struct sockaddr *)&sa, sizeof sa) || listen(c->lsn, 4)) {
    snprintf(err, sizeof(err), "port %u is taken", (unsigned)port);
    closesocket(c->lsn);
    c->lsn = INVALID_SOCKET;
    return 0;
  }
  nonblock(c->lsn);
  c->state = WIFI_TCP_CONNECTING;
  c->held = 1;
  c->listening = 1;
  c->t0 = GetTickCount();
  net_pc_listens++;
  return 1;
}

static void close_listen(Chan *c) {
  if (c->lsn != INVALID_SOCKET)
    closesocket(c->lsn);
  c->lsn = INVALID_SOCKET;
  c->listening = 0;
}

void appnet_tcp_release_channel(u32 n) {
  if (n < 2) {
    ch[n].held = 0;
    close_listen(&ch[n]);
  }
}
void appnet_tcp_release(void) { appnet_tcp_release_channel(0); }

void wifi_tcp_select(uint32_t n) { sel = n ? 1 : 0; }

static void poll_state(Chan *c) {
  if (c->state != WIFI_TCP_CONNECTING)
    return;
  if (c->listening) {
    SOCKET a = accept(c->lsn, NULL, NULL);
    if (a != INVALID_SOCKET) {
      nonblock(a);
      c->s = a;
      c->state = WIFI_TCP_OPEN;
      close_listen(c); /* one connection a listen, as the core */
      net_pc_accepts++;
    } else if (GetTickCount() - c->t0 > net_pc_listen_timeout_ms) {
      c->state = WIFI_TCP_CLOSED;
      close_listen(c);
    }
    return;
  }
  {
    fd_set w, e;
    struct timeval tv = {0, 0};
    FD_ZERO(&w);
    FD_ZERO(&e);
    FD_SET(c->s, &w);
    FD_SET(c->s, &e);
    if (select(0, NULL, &w, &e, &tv) > 0)
      c->state = FD_ISSET(c->s, &w) ? WIFI_TCP_OPEN : WIFI_TCP_CLOSED;
  }
}

uint32_t wifi_tcp_state(void) {
  poll_state(&ch[sel]);
  return (uint32_t)ch[sel].state;
}

uint32_t wifi_tcp_tx_room(void) { return ch[sel].state == WIFI_TCP_OPEN ? 0x4000u : 0u; }

uint32_t wifi_tcp_rx_ready(void) {
  u_long n = 0;
  if (ch[sel].state == WIFI_TCP_OPEN)
    ioctlsocket(ch[sel].s, FIONREAD, &n);
  return (uint32_t)n;
}

uint32_t wifi_tcp_write(const void *p, uint32_t n) {
  Chan *c = &ch[sel];
  uint32_t done = 0;
  while (done < n) {
    int r = send(c->s, (const char *)p + done, (int)(n - done), 0);
    if (r > 0)
      done += (uint32_t)r;
    else if (WSAGetLastError() == WSAEWOULDBLOCK)
      Sleep(1);
    else {
      c->state = WIFI_TCP_CLOSED;
      break;
    }
  }
  return done;
}

uint32_t wifi_tcp_read(void *p, uint32_t n) {
  Chan *c = &ch[sel];
  int r;
  if (c->state != WIFI_TCP_OPEN || !n)
    return 0;
  if (n > 0x8000u)
    n = 0x8000u; /* the core's receive ring */
  r = recv(c->s, (char *)p, (int)n, 0);
  if (r > 0)
    return (uint32_t)r;
  if (r == 0 || WSAGetLastError() != WSAEWOULDBLOCK)
    c->state = WIFI_TCP_CLOSED;
  return 0;
}

void wifi_tcp_close(uint32_t how) {
  Chan *c = &ch[sel];
  if (c->listening) {
    close_listen(c);
  } else if (c->s != INVALID_SOCKET) {
    if (how == 1u) /* FIN: what was sent goes first */
      shutdown(c->s, SD_SEND);
    closesocket(c->s);
  }
  c->s = INVALID_SOCKET;
  c->state = WIFI_TCP_CLOSED;
}

void wifi_tcp_alive(void) {}

void net_pc_init(void) {
  WSADATA w;
  WSAStartup(MAKEWORD(2, 2), &w);
}

/* Is anything listening on 127.0.0.1:port? */
int net_pc_port_open(u32 port) {
  struct sockaddr_in sa;
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  int ok;
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons((u_short)port);
  sa.sin_addr.s_addr = htonl(0x7F000001u);
  ok = connect(s, (struct sockaddr *)&sa, sizeof sa) == 0;
  closesocket(s);
  return ok;
}

/* ---- UDP (disco.c): one socket on 127.0.0.1 */
static SOCKET udp = INVALID_SOCKET;

int appnet_udp_bind(u32 port) {
  struct sockaddr_in sa;
  if (udp != INVALID_SOCKET)
    closesocket(udp);
  udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons((u_short)port);
  sa.sin_addr.s_addr = htonl(0x7F000001u);
  if (bind(udp, (struct sockaddr *)&sa, sizeof sa)) {
    strcpy(err, "the UDP port is taken");
    closesocket(udp);
    udp = INVALID_SOCKET;
    return 0;
  }
  nonblock(udp);
  return 1;
}

void appnet_udp_unbind(void) {
  if (udp != INVALID_SOCKET)
    closesocket(udp);
  udp = INVALID_SOCKET;
}

uint32_t wifi_udp_state(void) { return udp != INVALID_SOCKET ? 2u : 3u; }
void wifi_udp_alive(void) {}

int wifi_udp_send(uint32_t ip, uint32_t port, const void *p, uint32_t n) {
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons((u_short)port);
  sa.sin_addr.s_addr = htonl(ip);
  return udp != INVALID_SOCKET && sendto(udp, (const char *)p, (int)n, 0, (struct sockaddr *)&sa, sizeof sa) == (int)n;
}

int wifi_udp_recv(void *p, uint32_t max, uint32_t *ip, uint32_t *port, int take) {
  struct sockaddr_in sa;
  int sl = sizeof sa, r;
  if (udp == INVALID_SOCKET)
    return -1;
  r = recvfrom(udp, (char *)p, (int)max, take ? 0 : MSG_PEEK, (struct sockaddr *)&sa, &sl);
  if (r < 0)
    return -1;
  *ip = ntohl(sa.sin_addr.s_addr);
  *port = ntohs(sa.sin_port);
  return r;
}
