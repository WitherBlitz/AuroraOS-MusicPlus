/* Add over LAN (lanpage.c): a small web page on this console where a laptop
 * or phone on the same network adds a network place to SD:/Aurora/Network.txt.
 * Hosted only between lanpage_start() and lanpage_stop(). */
#ifndef MUSICPLUS_LANPAGE_H
#define MUSICPLUS_LANPAGE_H

#include <stdint.h>

#ifndef LANPAGE_PORT
#define LANPAGE_PORT 80u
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

#endif
