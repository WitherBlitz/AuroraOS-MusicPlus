/* SD:/Aurora/Network.txt: the network places Music+ and the Music Player
 * overlay share (places.c). */
#ifndef MUSICPLUS_PLACES_H
#define MUSICPLUS_PLACES_H

#define PLACES_MAX  8   /* as many as netfiles.c reads */
#define PLACES_FILE "/Aurora/Network.txt"

typedef struct {
  char name[40];
  char address[200];
  char user[64], domain[40];
  int has_password;
} Place;

/* The places in the file, at most `max`. */
int places_load(Place *out, int max);

/* Saves a place, replacing one of the same name (any case). 1, or 0 with
 * *why. `password` may be "" (none kept). */
int places_save(const char *name, const char *address, const char *user,
                const char *password, const char **why);

/* Removes the place of that name: 1 when it was there and is gone. */
int places_remove(const char *name);

/* What someone typed as a folder, as Network.txt takes it: "\\PC\Share\Dir"
 * and "//PC/Share/Dir" become "smb://PC/Share/Dir"; "smb://" and "http://"
 * stay. 0 with *why otherwise (a drive letter such as Z: says what to type
 * instead). */
int places_address(const char *in, char *out, int max, const char **why);

/* A name as a place may have it: no brackets, slashes or control characters,
 * trimmed, at most 39 bytes. 0 when nothing is left. */
int places_name(const char *in, char *out, int max);

#endif
