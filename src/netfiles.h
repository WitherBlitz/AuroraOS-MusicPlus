/* Copied from AuroraOS (include/netfiles.h, GPL-3.0) for Music+, changed only where
 * an app differs from the OS: the include. */
#ifndef AURORA_NETFILES_H
#define AURORA_NETFILES_H

#include "osnet.h"

/* Network places for plugins' file requests (src/os/NetFiles.c,
 * docs/plugins.md): `net:/Place/dir/file` paths, where Place is a section of
 * SD:/Aurora/Network.txt naming an SMB share or an HTTP folder on the LAN.
 * Served like the SD card's files, a step per Home Menu frame, over one
 * background TCP connection. */

#define NETFILES_CONFIG "/Aurora/Network.txt"

/* `path` is a network path. */
int netfiles_is(const char *path);

/* One step of a request (AURORA_FILE_* op) on a network place: 1 when it is
 * done, with *status (AURORA_FILE_*) and *result set; 0 to be called again,
 * next frame. `fresh` on the first call for a request. The card must not be
 * mounted by anyone else: places are read from it when a request starts. */
int netfiles_step(int fresh, const char *path, u32 op, u32 offset, u8 *dst,
                  u32 max, u32 *progress, u32 *status, u32 *result);

/* Why the last request failed, in a few words. */
const char *netfiles_why(void);
/* Music+: the shares of the Windows PC at `host` (an address or a name),
 * signed in as `user` ("PC\\name", or a Microsoft account's email) with
 * `pass`: as a LIST answers, one folder per disk share. A step a frame, as
 * netfiles_step. */
int netfiles_shares_step(int fresh, const char *host, const char *user, const char *pass,
                         u8 *dst, u32 max, u32 *status, u32 *result);

/* Lets the connection go: before the OS's own network calls, which need the
 * TCP rings, and when the Home Menu is left. */
void netfiles_drop(void);

#endif
