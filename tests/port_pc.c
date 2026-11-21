/* port.c for the PC tests: the SD card is a folder (mp_root). */
#include <direct.h>
#include <stdio.h>
#include <string.h>

#include "osnet.h"

void (*updater_wait_hook)(u32 ms);
char mp_root[260];

/* A few at a time: rename() and friends take two paths. */
const char *mp_sd(const char *path) {
  static char buf[4][600];
  static int k;
  char *b = buf[k++ & 3];
  snprintf(b, 600, "%s%s%s", mp_root, path[0] == '/' ? "" : "/", path);
  return b;
}

void mp_mkdirs(const char *path) {
  char p[600];
  snprintf(p, sizeof(p), "%s", mp_sd(path));
  for (char *s = p + strlen(mp_root) + 1; *s; s++)
    if (*s == '/') {
      *s = 0;
      _mkdir(p);
      *s = '/';
    }
}
