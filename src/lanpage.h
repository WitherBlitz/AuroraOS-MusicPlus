/* Add over LAN (lanpage.c): a small web page on this console where a laptop
 * or phone on the same network adds a network place to SD:/Aurora/Network.txt,
 * or sends songs from its own files to SD:/Music.
 * Hosted only between lanpage_start() and lanpage_stop(). */
#ifndef MUSICPLUS_LANPAGE_H
#define MUSICPLUS_LANPAGE_H

#include <stdint.h>

/* Not 80: browsers try https:// first for a plain http:// address on the
 * default port, and the console never answers that, so the page would hang a
 * while before loading. A port of its own is opened as typed. */
#ifndef LANPAGE_PORT
#define LANPAGE_PORT 5850u
#endif

/* Starts hosting: 1, or 0 with lanpage_why(). The console must be on Wi-Fi
 * already (net_connect()). */
int lanpage_start(void);
/* Serves the page: call it every frame while hosting. */
void lanpage_step(void);
void lanpage_stop(void);
int lanpage_on(void);
const char *lanpage_why(void);

uint32_t lanpage_code(void);  /* the code the page asks for, 1000-9999 */
int lanpage_saved(void);      /* places saved since it started */
const char *lanpage_last(void); /* the last one's name */
int lanpage_songs(void);      /* songs sent from the page since it started */
int lanpage_visits(void);     /* connections that reached the console */
/* A song coming in now: its name, and how much of it (0 when none). */
int lanpage_receiving(const char **name, uint32_t *done, uint32_t *total);

#endif
