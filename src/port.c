/* port.c: what the network code needs that differs between the console and
 * the PC tests (tests/port_pc.c there). */
#include <aurora_app.h>
#include <string.h>

#include "osnet.h"

/* The OS's update button draws while its network calls wait; nothing here. */
void (*updater_wait_hook)(u32 ms);

const char *mp_sd(const char *path) { return path; }

/* Every folder on the way to `path`'s last name. */
void mp_mkdirs(const char *path) {
  char dir[300];
  const char *slash = strrchr(path, '/');
  size_t n;
  if (!slash || slash == path)
    return;
  n = (size_t)(slash - path);
  if (n >= sizeof(dir))
    return;
  memcpy(dir, path, n);
  dir[n] = 0;
  fs_mkdir(dir);
}
