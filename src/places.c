/* places.c: SD:/Aurora/Network.txt, read for the list and changed when a
 * place is saved (Add over LAN) or removed. The file is netfiles.c's (and the
 * OS's, for the Music Player overlay): sections of `[Name]` with address,
 * user, domain and password lines. Comments and other sections are kept as
 * they are. A change is written to Network.txt.new and put in place once it
 * is whole. */
#include "places.h"
#include "osnet.h"

#include <stdio.h>
#include <string.h>

#define TEXT_MAX 4095 /* netfiles.c reads no more of the file than this */

static char text[TEXT_MAX + 1], out[TEXT_MAX + 512];
static int removed; /* without() left a section out */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int same_ci(const char *a, const char *b, int n) {
  for (int i = 0; i < n; i++)
    if (lower((unsigned char)a[i]) != lower((unsigned char)b[i]))
      return 0;
  return 1;
}

static int prefix_ci(const char *s, const char *p) { return same_ci(s, p, (int)strlen(p)); }

static void wipe(char *p, size_t n) {
  volatile char *v = p;
  while (n--)
    *v++ = 0;
}

static int load_text(void) {
  FILE *f = fopen(mp_sd(PLACES_FILE), "rb");
  size_t n = 0;
  if (f) {
    n = fread(text, 1, TEXT_MAX, f);
    fclose(f);
  }
  text[n] = 0;
  return (int)n;
}

/* The line at `s`: its start trimmed, its length; *next after its '\n'. */
static int line_at(const char *s, const char **start, const char **next) {
  const char *e = s;
  while (*e && *e != '\n')
    e++;
  *next = *e ? e + 1 : e;
  while (s < e && (*s == ' ' || *s == '\t'))
    s++;
  while (e > s && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
    e--;
  *start = s;
  return (int)(e - s);
}

/* A "[Name]" line's name. */
static int section_name(const char *s, int n, const char **name) {
  int k = 1;
  if (n < 2 || s[0] != '[')
    return -1;
  while (k < n && s[k] != ']')
    k++;
  *name = s + 1;
  return k - 1;
}

static void copy_value(char *dst, int max, const char *v, int n) {
  while (n > 0 && (*v == ' ' || *v == '\t'))
    v++, n--;
  if (n > max - 1)
    n = max - 1;
  memcpy(dst, v, (size_t)(n > 0 ? n : 0));
  dst[n > 0 ? n : 0] = 0;
}

int places_load(Place *list, int max) {
  const char *s = text, *l, *next;
  Place *cur = 0;
  int count = 0;
  load_text();
  while (*s) {
    int n = line_at(s, &l, &next), k;
    const char *name;
    if ((k = section_name(l, n, &name)) >= 0) {
      cur = 0;
      if (k > 0 && count < max) {
        cur = &list[count++];
        memset(cur, 0, sizeof(*cur));
        copy_value(cur->name, sizeof(cur->name), name, k);
      }
    } else if (cur && n && l[0] != '#' && l[0] != ';') {
      const char *eq = memchr(l, '=', (size_t)n);
      if (eq) {
        int kn = (int)(eq - l);
        while (kn > 0 && (l[kn - 1] == ' ' || l[kn - 1] == '\t'))
          kn--;
        if ((kn == 7 && same_ci(l, "address", 7)) || (kn == 3 && same_ci(l, "url", 3)))
          copy_value(cur->address, sizeof(cur->address), eq + 1, n - (int)(eq + 1 - l));
        else if (kn == 4 && same_ci(l, "user", 4))
          copy_value(cur->user, sizeof(cur->user), eq + 1, n - (int)(eq + 1 - l));
        else if (kn == 6 && same_ci(l, "domain", 6))
          copy_value(cur->domain, sizeof(cur->domain), eq + 1, n - (int)(eq + 1 - l));
        else if (kn == 8 && same_ci(l, "password", 8))
          cur->has_password = 1;
      }
    }
    s = next;
  }
  wipe(text, sizeof(text));
  /* A section without an address is no place. */
  for (int i = 0; i < count;) {
    if (!list[i].address[0]) {
      memmove(&list[i], &list[i + 1], sizeof(Place) * (size_t)(count - i - 1));
      count--;
    } else {
      i++;
    }
  }
  return count;
}

/* `text` without the section named `name`, into `out`; how many other
 * sections with an address there are, in *others. */
static size_t without(const char *name, int *others) {
  const char *s = text, *l, *next;
  size_t o = 0;
  int skip = 0, in_place = 0, has_addr = 0;
  *others = 0;
  removed = 0;
  while (*s) {
    int n = line_at(s, &l, &next), k;
    const char *nm;
    if ((k = section_name(l, n, &nm)) >= 0) {
      if (in_place && has_addr)
        (*others)++;
      skip = k == (int)strlen(name) && same_ci(nm, name, k);
      removed |= skip;
      in_place = !skip && k > 0;
      has_addr = 0;
    } else if (in_place && (prefix_ci(l, "address") || prefix_ci(l, "url"))) {
      has_addr = 1;
    }
    if (!skip) {
      memcpy(out + o, s, (size_t)(next - s));
      o += (size_t)(next - s);
    }
    s = next;
  }
  if (in_place && has_addr)
    (*others)++;
  /* One blank line at the end at most, then the new section. */
  while (o > 0 && (out[o - 1] == '\n' || out[o - 1] == '\r' || out[o - 1] == ' '))
    o--;
  if (o)
    out[o++] = '\n';
  out[o] = 0;
  return o;
}

static int write_text(size_t n) {
  char tmp[64];
  FILE *f;
  int ok;
  snprintf(tmp, sizeof(tmp), "%s.new", PLACES_FILE);
  mp_mkdirs(PLACES_FILE); /* /Aurora is there on a console; not on a bare card */
  f = fopen(mp_sd(tmp), "wb");
  if (!f)
    return 0;
  ok = fwrite(out, 1, n, f) == n;
  if (fclose(f) != 0)
    ok = 0;
  if (ok) {
    remove(mp_sd(PLACES_FILE));
    ok = rename(mp_sd(tmp), mp_sd(PLACES_FILE)) == 0;
  }
  if (!ok)
    remove(mp_sd(tmp));
  return ok;
}

static size_t put(size_t o, const char *a, const char *b) {
  size_t la = strlen(a), lb = b ? strlen(b) : 0;
  if (o + la + lb + 1 >= sizeof(out))
    return sizeof(out);
  memcpy(out + o, a, la);
  if (lb)
    memcpy(out + o + la, b, lb);
  out[o + la + lb] = 0;
  return o + la + lb;
}

int places_save(const char *name, const char *address, const char *user,
                const char *password, const char **why) {
  int others, ok;
  size_t o;
  char dom[40] = "", usr[64];
  const char *bs = strchr(user, '\\');
  /* "PC\name": a domain (the PC's own name for a local account) and a user. */
  if (bs && bs - user < (int)sizeof(dom)) {
    memcpy(dom, user, (size_t)(bs - user));
    dom[bs - user] = 0;
    snprintf(usr, sizeof(usr), "%s", bs + 1);
  } else {
    snprintf(usr, sizeof(usr), "%s", user);
  }
  load_text();
  o = without(name, &others);
  if (others >= PLACES_MAX) {
    *why = "There are 8 places already: remove one in Music+ first.";
    wipe(text, sizeof(text));
    return 0;
  }
  if (o)
    o = put(o, "\n", 0);
  o = put(o, "[", name);
  o = put(o, "]\naddress = ", address);
  if (usr[0])
    o = put(o, "\nuser = ", usr);
  if (dom[0])
    o = put(o, "\ndomain = ", dom);
  if (password[0])
    o = put(o, "\npassword = ", password);
  o = put(o, "\n", 0);
  if (o > TEXT_MAX) {
    *why = "Network.txt would be too long: remove a place in Music+ first.";
    ok = 0;
  } else {
    ok = write_text(o);
    if (!ok)
      *why = "The SD card could not be written.";
  }
  wipe(text, sizeof(text));
  wipe(out, sizeof(out));
  wipe(usr, sizeof(usr));
  return ok;
}

int places_remove(const char *name) {
  int others, ok;
  size_t o;
  load_text();
  o = without(name, &others);
  ok = removed && write_text(o);
  wipe(text, sizeof(text));
  wipe(out, sizeof(out));
  return ok;
}

int places_name(const char *in, char *o, int max) {
  int n = 0;
  while (*in == ' ')
    in++;
  for (; *in && n < max - 1 && n < 39; in++) {
    unsigned char c = (unsigned char)*in;
    if (c < 0x20 || c == 0x7F)
      continue;
    o[n++] = (char)(c == '[' || c == ']' || c == '/' || c == '\\' || c == ':' ? '-' : c);
  }
  while (n > 0 && o[n - 1] == ' ')
    n--;
  o[n] = 0;
  return n > 0;
}

int places_address(const char *in, char *o, int max, const char **why) {
  char t[200];
  int n = 0, slashes = 0;
  const char *s = in;
  while (*s == ' ' || *s == '"')
    s++;
  for (; *s && n < (int)sizeof(t) - 1; s++)
    t[n++] = *s == '\\' ? '/' : *s;
  while (n > 0 && (t[n - 1] == ' ' || t[n - 1] == '"' || t[n - 1] == '/'))
    n--;
  t[n] = 0;
  if (n >= 2 && ((t[0] | 32) >= 'a' && (t[0] | 32) <= 'z') && t[1] == ':' &&
      (n == 2 || t[2] == '/')) {
    *why = "A drive letter like Z: is only on your PC: give the network "
           "address File Explorer shows for it, like \\\\PC\\Share\\Folder.";
    return 0;
  }
  if (prefix_ci(t, "https://")) {
    *why = "Places use http:// (no https).";
    return 0;
  }
  if (t[0] == '/' && t[1] == '/') {
    if (n + 4 >= max)
      goto too_long;
    snprintf(o, (size_t)max, "smb:%s", t);
  } else if (prefix_ci(t, "smb://") || prefix_ci(t, "http://")) {
    if (n >= max)
      goto too_long;
    snprintf(o, (size_t)max, "%s", t);
  } else {
    *why = "Give the folder as \\\\PC\\Share\\Folder (best with the PC's IP "
           "address), or as an http:// address.";
    return 0;
  }
  /* An SMB address needs a PC and a share: smb://PC/Share. */
  if (prefix_ci(o, "smb://")) {
    for (const char *p = o + 6; *p; p++)
      slashes += *p == '/';
    if (!slashes || o[6] == '/') {
      *why = "Add the shared folder's name after the PC: \\\\PC\\Share.";
      return 0;
    }
  } else if (!o[7] || o[7] == '/') {
    *why = "The http:// address has no server in it.";
    return 0;
  }
  return 1;
too_long:
  *why = "That folder's address is too long.";
  return 0;
}
