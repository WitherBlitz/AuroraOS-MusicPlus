/* Downloads from a network place to the SD card (download.c). */
#ifndef MUSICPLUS_DOWNLOAD_H
#define MUSICPLUS_DOWNLOAD_H

#include <stdint.h>

enum { DL_RUNNING = 0, DL_DONE, DL_SKIPPED, DL_FAILED };

#define DOWNLOAD_DIR "/Music"

/* One step of downloading `src` ("net:/Place/...") to `dst` on the card:
 * DL_RUNNING until it is over. `fresh` on the first call. It is written as
 * <dst>.part and renamed once whole; a .part already there is carried on
 * from, and a `dst` already there at the right size is left (DL_SKIPPED).
 * *done and *total say how far it is (*total 0 until known). */
int download_step(int fresh, const char *src, const char *dst, uint32_t *done,
                  uint32_t *total);
/* Stops where it is: the .part stays for next time. */
void download_stop(void);
const char *download_why(void);

/* Where a network place's file goes: "net:/Place/a/b.mp3" to
 * "/Music/Place/a/b.mp3", characters FAT cannot hold made '_'. 0 when `src`
 * is not a place's file or `out` is too small. */
int download_dest(const char *src, char *out, int max);

/* A song Music+ and the Music Player play: .mp3, .wav or .aaf. */
int download_is_song(const char *name);

#endif
