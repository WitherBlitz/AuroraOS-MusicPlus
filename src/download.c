/* download.c: a network place's file to the SD card, a step at a time, so
 * the screen keeps moving: its size, then 64 KB at a time read through
 * netfiles.c and appended to <file>.part, which is renamed once whole. */
#include "download.h"
#include "netfiles.h"
#include "osnet.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CHUNK (64u * 1024u)

enum { D_SIZE, D_PREP, D_READ, D_FINISH, D_OVER };
static int ds = D_OVER, sub_fresh;
static uint32_t prog, d_done, d_total;
static char s_src[256], s_dst[256], s_part[264], why[96];
static uint8_t *buf;

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int ends_ci(const char *s, const char *e) {
  size_t n = strlen(s), m = strlen(e);
  if (n < m)
    return 0;
  for (size_t i = 0; i < m; i++)
    if (lower((unsigned char)s[n - m + i]) != e[i])
      return 0;
  return 1;
}

int download_is_song(const char *name) {
  return ends_ci(name, ".mp3") || ends_ci(name, ".wav") || ends_ci(name, ".aaf");
}

static int fail(const char *a) {
  snprintf(why, sizeof(why), "%s", a && a[0] ? a : "the download failed");
  ds = D_OVER;
  return DL_FAILED;
}

static long size_of(const char *path) {
  struct stat st;
  return stat(mp_sd(path), &st) == 0 ? (long)st.st_size : -1;
}

int download_step(int fresh, const char *src, const char *dst, uint32_t *done,
                  uint32_t *total) {
  uint32_t status = AURORA_FILE_OK, result = 0;
  if (fresh) {
    snprintf(s_src, sizeof(s_src), "%s", src);
    snprintf(s_dst, sizeof(s_dst), "%s", dst);
    snprintf(s_part, sizeof(s_part), "%s.part", dst);
    ds = D_SIZE;
    sub_fresh = 1;
    prog = d_done = d_total = 0;
    why[0] = 0;
    if (!buf && !(buf = malloc(CHUNK)))
      return fail("not enough memory");
  }
  *done = d_done;
  *total = d_total;
  switch (ds) {
  case D_SIZE:
    if (!netfiles_step(sub_fresh, s_src, AURORA_FILE_SIZE, 0, buf, 0, &prog,
                       &status, &result)) {
      sub_fresh = 0;
      return DL_RUNNING;
    }
    sub_fresh = 1;
    prog = 0;
    if (status != AURORA_FILE_OK)
      return fail(netfiles_why());
    d_total = result;
    *total = d_total;
    ds = D_PREP;
    return DL_RUNNING;
  case D_PREP: {
    long have = size_of(s_dst), part;
    if (have >= 0 && (uint32_t)have == d_total) {
      ds = D_OVER;
      *done = d_total;
      return DL_SKIPPED;
    }
    mp_mkdirs(s_dst);
    part = size_of(s_part);
    if (part > 0 && (uint32_t)part <= d_total) {
      d_done = (uint32_t)part; /* carried on from last time */
    } else {
      remove(mp_sd(s_part));
      d_done = 0;
    }
    *done = d_done;
    ds = d_done < d_total ? D_READ : D_FINISH;
    return DL_RUNNING;
  }
  case D_READ: {
    uint32_t want = d_total - d_done;
    FILE *f;
    if (want > CHUNK)
      want = CHUNK;
    if (!netfiles_step(sub_fresh, s_src, AURORA_FILE_READ, d_done, buf, want,
                       &prog, &status, &result)) {
      sub_fresh = 0;
      *done = d_done + prog;
      return DL_RUNNING;
    }
    sub_fresh = 1;
    prog = 0;
    if (status != AURORA_FILE_OK)
      return fail(netfiles_why());
    if (!result)
      return fail("the server stopped sending it");
    f = fopen(mp_sd(s_part), "ab");
    if (!f || fwrite(buf, 1, result, f) != result) {
      if (f)
        fclose(f);
      return fail("the SD card is full or could not be written");
    }
    if (fclose(f) != 0)
      return fail("the SD card is full or could not be written");
    d_done += result;
    *done = d_done;
    if (d_done >= d_total)
      ds = D_FINISH;
    return DL_RUNNING;
  }
  case D_FINISH:
    remove(mp_sd(s_dst));
    if (rename(mp_sd(s_part), mp_sd(s_dst)) != 0)
      return fail("the SD card could not be written");
    ds = D_OVER;
    *done = d_total;
    return DL_DONE;
  }
  return fail("nothing to download");
}

void download_stop(void) { ds = D_OVER; }

const char *download_why(void) { return why; }

int download_dest(const char *src, char *out, int max) {
  int n = 0;
  const char *p = src;
  if (strncmp(p, "net:/", 5) || !p[5])
    return 0;
  p += 5;
  n = snprintf(out, (size_t)max, "%s/", DOWNLOAD_DIR);
  if (n <= 0 || n >= max)
    return 0;
  for (; *p; p++) {
    unsigned char c = (unsigned char)*p;
    if (n + 1 >= max)
      return 0;
    if (c == '/' && (n == 0 || out[n - 1] == '/'))
      continue; /* no empty names */
    out[n++] = (char)(c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' ||
                              c == '|' || c == '?' || c == '*' || c == '\\'
                          ? '_'
                          : c);
    /* "." and ".." would leave /Music. */
    if (c == '/' || !p[1]) {
      int end = c == '/' ? n - 1 : n, start = end;
      while (start > 0 && out[start - 1] != '/')
        start--;
      if ((end - start == 1 && out[start] == '.') ||
          (end - start == 2 && out[start] == '.' && out[start + 1] == '.'))
        out[start] = '_';
    }
  }
  out[n] = 0;
  return n > (int)strlen(DOWNLOAD_DIR) + 1 && out[n - 1] != '/';
}
