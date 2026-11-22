/* disco.c: the Windows PCs on this network, found with NetBIOS name service
 * (UDP 137), as Windows answers it with "NetBIOS over TCP/IP" on, which it is
 * on a private network by default. */
#ifndef MUSICPLUS_DISCO_H
#define MUSICPLUS_DISCO_H

#include <stdint.h>

#define DISCO_MAX 24
#define DISCO_MS  3000u /* how long it listens */

typedef struct {
  uint32_t ip;
  char name[16]; /* the PC's NetBIOS name, "" until it said */
} DiscoPc;

/* Starts asking: 1, or 0 with disco_why(). The console must be on Wi-Fi. */
int disco_start(void);
/* A step a frame: 1 once the answers are in (or it failed: disco_why()). */
int disco_step(void);
void disco_stop(void);
int disco_count(void);
const DiscoPc *disco_pc(int i);
const char *disco_why(void);

#endif
