/* Copied from AuroraOS (src/os/netfiles_int.h, GPL-3.0) for Music+, changed only where
 * an app differs from the OS: net_connect() is netf_connect(), since the
 * SDK has a net_connect() of its own; the include. */
/* What NetFiles.c and NetSmb.c share (include/netfiles.h is the outside). */
#ifndef AURORA_NETFILES_INT_H
#define AURORA_NETFILES_INT_H

#include "osnet.h"

typedef struct {
  char name[40];
  int smb;          /* else HTTP */
  char host[64];
  u32 port;
  char share[80];   /* SMB: the share */
  char base[160];   /* the folder within it, '/' between names, no trailing */
  char user[64], pass[64], domain[40];
} NetPlace;

/* The step's answer: done (with status and result) or not yet. */
enum { NET_LATER = 0, NET_DONE = 1 };

/* ---- the connection (NetFiles.c): one at a time, on TCP channel 0 */

/* 1 when open to host:port, 0 while connecting, -1 when it failed (net_why
 * says why). */
int netf_connect(const char *host, u32 port);
/* Queues all of `n` bytes, or nothing: 1, or 0 when there is no room yet. */
int net_send(const void *p, u32 n);
u32 net_recv(void *p, u32 max);
int net_closed(void);
void net_close(void);
void net_why(const char *a, const char *b);
extern char net_reason[80];

/* ---- SMB (NetSmb.c) */

int smb_step(const NetPlace *pl, int fresh, const char *rel, u32 op, u32 offset,
             u8 *dst, u32 max, u32 *progress, u32 *status, u32 *result);
/* The connection went away: start over next time. */
void smb_forget(void);

/* ---- small helpers (NetFiles.c) */

u32 net_utf16(u16 *out, u32 max, const char *s);     /* UTF-8 to UTF-16 */
u32 net_utf8(char *out, u32 max, const u16 *s, u32 n); /* and back */
void net_md5(const u8 *p, u32 n, u8 out[16]);
void net_md4(const u8 *p, u32 n, u8 out[16]);
void net_hmac_md5(const u8 *key, u32 klen, const u8 *a, u32 an, const u8 *b,
                  u32 bn, u8 out[16]);
u32 net_random(void);

#endif
