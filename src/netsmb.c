/* Copied from AuroraOS (src/os/NetSmb.c, GPL-3.0) for Music+, changed where
 * an app differs from the OS: net_connect() is netf_connect(), since the
 * SDK has a net_connect() of its own; the includes. Music+ adds listing a
 * PC's shares: a LIST on share "IPC$" opens the srvsvc pipe and asks
 * NetrShareEnum (DCE/RPC over FSCTL_PIPE_TRANSCEIVE), and answers with the
 * PC's disk shares as folders. */
/* SMB 2.0.2 / 2.1 for network places (docs/plugins.md): an NTLMv2 sign-in in
 * SPNEGO, a tree on one share, then CREATE, QUERY_DIRECTORY, READ and CLOSE,
 * one request at a time over the background TCP connection, a step per frame.
 * The session stays up between requests for the same place. Messages are not
 * signed, so a share that requires signing is refused with a reason. */
#include "osnet.h"
#include "netfiles_int.h"

enum {
  CMD_NEGOTIATE = 0,
  CMD_SESSION_SETUP = 1,
  CMD_TREE_CONNECT = 3,
  CMD_CREATE = 5,
  CMD_CLOSE = 6,
  CMD_READ = 8,
  CMD_IOCTL = 0x0B,
  CMD_QUERY_DIRECTORY = 0x0E,
};

#define ST_OK            0x00000000u
#define ST_PENDING       0x00000103u
#define ST_NO_MORE_FILES 0x80000006u
#define ST_MORE          0xC0000016u
#define ST_END_OF_FILE   0xC0000011u
#define ST_LOGON_FAILURE 0xC000006Du
#define ST_ACCESS_DENIED 0xC0000022u
#define ST_BAD_NET_NAME  0xC00000CCu
#define ST_NO_SUCH_FILE  0xC000000Fu
#define ST_NAME_NOT_FOUND 0xC0000034u
#define ST_PATH_NOT_FOUND 0xC000003Au
#define ST_NOT_A_DIRECTORY 0xC0000103u
#define ST_FILE_IS_A_DIRECTORY 0xC00000BAu
#define ST_BUFFER_OVERFLOW 0x80000005u

#define HDR      64u
#define READ_MAX 65536u
#define MSG_MAX  (READ_MAX + 1024u)

/* NTLM */
#define NTLM_FLAGS (0x00000001u | 0x00000004u | 0x00000200u | 0x00008000u | \
                    0x00080000u | 0x00800000u | 0x20000000u | 0x80000000u)

static u8 tx[2048];
static u8 rx[MSG_MAX + 4];
static u32 rx_have;

/* The session: for which place, and how far it got. */
enum { S_NONE, S_CONNECT, S_NEGOTIATE, S_SETUP1, S_SETUP2, S_TREE, S_READY };
static int sphase;
static char s_host[64], s_share[80], s_user[64];
static u32 s_port, s_secret; /* a sum of the password and domain, not them */
static u64 msg_id, session;
static u32 tree, dialect, max_read;
static int waiting; /* a request is out: wait for its answer */

/* The request. */
enum { R_CREATE, R_QUERY, R_READ, R_BIND, R_ENUM, R_CLOSE, R_DONE };
static int rphase, r_first, r_create_dir, r_pipe;
static u8 file_id[16];
static u32 r_status, r_result;

/* ---- bytes */

static void w16(u8 *p, u32 v) { p[0] = (u8)v; p[1] = (u8)(v >> 8); }
static void w32(u8 *p, u32 v) { w16(p, v); w16(p + 2, v >> 16); }
static void w64(u8 *p, u64 v) { w32(p, (u32)v); w32(p + 4, (u32)(v >> 32)); }
static u32 r16(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8; }
static u32 r32(const u8 *p) { return r16(p) | r16(p + 2) << 16; }
static u64 r64(const u8 *p) { return (u64)r32(p) | (u64)r32(p + 4) << 32; }

static void zero(u8 *p, u32 n) {
  while (n--)
    *p++ = 0;
}

static void copy(u8 *d, const u8 *s, u32 n) {
  while (n--)
    *d++ = *s++;
}

static int same(const char *a, const char *b) {
  while (*a && *a == *b)
    a++, b++;
  return *a == *b;
}

/* FNV-1a over the password and domain: a session is only reused for the same
 * ones, without keeping another copy of them. */
static u32 secret_of(const NetPlace *pl) {
  u32 h = 2166136261u;
  for (const char *s = pl->pass; *s; s++)
    h = (h ^ (u8)*s) * 16777619u;
  h = (h ^ 0xFFu) * 16777619u;
  for (const char *s = pl->domain; *s; s++)
    h = (h ^ (u8)*s) * 16777619u;
  return h;
}

static void scopy(char *d, const char *s, u32 max) {
  u32 i = 0;
  for (; i + 1 < max && s[i]; i++)
    d[i] = s[i];
  d[i] = 0;
}

/* ---- messages */

/* A request: the header, then `n` bytes of body already at tx + 4 + HDR. */
static int send_cmd(u32 cmd, u32 n) {
  u8 *h = tx + 4;
  u32 len = HDR + n;
  zero(h, HDR);
  h[0] = 0xFE, h[1] = 'S', h[2] = 'M', h[3] = 'B';
  w16(h + 4, HDR);
  w16(h + 6, dialect >= 0x210u && cmd != CMD_NEGOTIATE ? 1u : 0u);
  w16(h + 12, cmd);
  w16(h + 14, 32u);
  w64(h + 24, msg_id);
  w32(h + 32, 0xFEFFu); /* process id */
  w32(h + 36, tree);
  w64(h + 40, session);
  tx[0] = 0;
  tx[1] = (u8)(len >> 16), tx[2] = (u8)(len >> 8), tx[3] = (u8)len;
  if (!net_send(tx, len + 4u))
    return 0;
  msg_id++;
  waiting = 1;
  rx_have = 0;
  return 1;
}

static u8 *body(void) { return tx + 4 + HDR; }

/* The answer: 1 when a whole one is in rx (past interim ones), 0 not yet,
 * -1 when the connection ended. */
static int recv_msg(void) {
  for (;;) {
    u32 len;
    if (rx_have < 4) {
      rx_have += net_recv(rx + rx_have, 4u - rx_have);
      if (rx_have < 4)
        return net_closed() ? -1 : 0;
    }
    len = (u32)rx[1] << 16 | (u32)rx[2] << 8 | rx[3];
    if (len < HDR || len > MSG_MAX) {
      net_why("the server sent something that is not SMB 2", 0);
      return -1;
    }
    if (rx_have < 4 + len) {
      rx_have += net_recv(rx + rx_have, 4u + len - rx_have);
      if (rx_have < 4 + len)
        return net_closed() ? -1 : 0;
    }
    {
      const u8 *h = rx + 4;
      u32 st = r32(h + 8), flags = r32(h + 16);
      if (h[0] != 0xFE || h[1] != 'S' || h[2] != 'M' || h[3] != 'B') {
        net_why("the server sent something that is not SMB 2", 0);
        return -1;
      }
      /* An interim answer, or an oplock break nobody asked for: wait on. */
      if ((st == ST_PENDING && (flags & 2u)) || r64(h + 24) == 0xFFFFFFFFFFFFFFFFull) {
        rx_have = 0;
        continue;
      }
      waiting = 0;
      return 1;
    }
  }
}

static u32 rstatus(void) { return r32(rx + 4 + 8); }
static const u8 *rbody(void) { return rx + 4 + HDR; }
static u32 rlen(void) {
  return ((u32)rx[1] << 16 | (u32)rx[2] << 8 | rx[3]) - HDR;
}

/* ---- the sign-in: NTLMv2 in SPNEGO */

/* DER: a tag and a length, short or long form. */
static u8 *der(u8 *p, u32 tag, u32 len) {
  *p++ = (u8)tag;
  if (len < 0x80) {
    *p++ = (u8)len;
  } else if (len < 0x100) {
    *p++ = 0x81, *p++ = (u8)len;
  } else {
    *p++ = 0x82, *p++ = (u8)(len >> 8), *p++ = (u8)len;
  }
  return p;
}
static u32 der_size(u32 len) { return len < 0x80 ? 2u : len < 0x100 ? 3u : 4u; }

static const u8 oid_spnego[] = {0x2b, 0x06, 0x01, 0x05, 0x05, 0x02};
static const u8 oid_ntlm[] = {0x2b, 0x06, 0x01, 0x04, 0x01,
                              0x82, 0x37, 0x02, 0x02, 0x0a};

/* GSS InitialContextToken { SPNEGO, NegTokenInit { mechTypes { NTLM },
 * mechToken } } around `tok`. Returns its size. */
static u32 spnego_init(u8 *out, const u8 *tok, u32 n) {
  u32 mech = 2 + sizeof(oid_ntlm), mechs = der_size(mech) + mech,
      mechs_t = der_size(mechs) + mechs;
  u32 mt = der_size(n) + n, mt_t = der_size(mt) + mt;
  u32 seq = mechs_t + mt_t, init = der_size(seq) + seq, init_t = der_size(init) + init;
  u32 app = 2 + sizeof(oid_spnego) + init_t;
  u8 *p = der(out, 0x60, app);
  p = der(p, 0x06, sizeof(oid_spnego));
  copy(p, oid_spnego, sizeof(oid_spnego)), p += sizeof(oid_spnego);
  p = der(p, 0xa0, init);
  p = der(p, 0x30, seq);
  p = der(p, 0xa0, mechs);
  p = der(p, 0x30, mech);
  p = der(p, 0x06, sizeof(oid_ntlm));
  copy(p, oid_ntlm, sizeof(oid_ntlm)), p += sizeof(oid_ntlm);
  p = der(p, 0xa2, mt);
  p = der(p, 0x04, n);
  copy(p, tok, n), p += n;
  return (u32)(p - out);
}

/* NegTokenResp { responseToken } around `tok`. */
static u32 spnego_resp(u8 *out, const u8 *tok, u32 n) {
  u32 rt = der_size(n) + n, rt_t = der_size(rt) + rt, seq = rt_t;
  u8 *p = der(out, 0xa1, der_size(seq) + seq);
  p = der(p, 0x30, seq);
  p = der(p, 0xa2, rt);
  p = der(p, 0x04, n);
  copy(p, tok, n), p += n;
  return (u32)(p - out);
}

/* The NTLM message in a security buffer: where "NTLMSSP\0" starts. */
static const u8 *find_ntlm(const u8 *p, u32 n, u32 *left) {
  for (u32 i = 0; i + 8 <= n; i++)
    if (p[i] == 'N' && p[i + 1] == 'T' && p[i + 2] == 'L' && p[i + 3] == 'M' &&
        p[i + 4] == 'S' && p[i + 5] == 'S' && p[i + 6] == 'P' && !p[i + 7]) {
      *left = n - i;
      return p + i;
    }
  return 0;
}

static u8 *ntlm_field(u8 *f, u32 len, u32 off) {
  w16(f, len);
  w16(f + 2, len);
  w32(f + 4, off);
  return f + 8;
}

/* UTF-16 of `s` at `out`, upper-cased in ASCII when `upper`. */
static u32 u16_of(u8 *out, const char *s, int upper) {
  static u16 t[128];
  u32 n = net_utf16(t, 128, s);
  for (u32 i = 0; i < n; i++) {
    u16 c = t[i];
    if (upper && c >= 'a' && c <= 'z')
      c = (u16)(c - 32);
    w16(out + 2 * i, c);
  }
  return 2 * n;
}

static u32 ntlm_negotiate(u8 *out) {
  zero(out, 32);
  copy(out, (const u8 *)"NTLMSSP", 8);
  w32(out + 8, 1);
  w32(out + 12, NTLM_FLAGS);
  return 32;
}

/* The AUTHENTICATE message for `chal` (the server's CHALLENGE). */
static u32 ntlm_auth(u8 *out, u32 max, const u8 *chal, u32 clen, const NetPlace *pl) {
  static u8 pw[256], who[256], blob[700];
  u8 nt[16], v2[16], proof[16], cc[8], stamp[8];
  u32 info_len, info_off, bl, user_n, dom_n, ws_n, at, flags;
  const u8 *info;
  if (clen < 48 || r32(chal + 8) != 2)
    return 0;
  flags = r32(chal + 20) & NTLM_FLAGS;
  info_len = r16(chal + 40);
  info_off = r32(chal + 44);
  if (info_off > clen || info_len > clen - info_off || info_len > 400)
    return 0;
  info = chal + info_off;
  /* The time: the server's, from its target info, else none. */
  zero(stamp, 8);
  for (u32 i = 0; i + 4 <= info_len;) {
    u32 id = r16(info + i), n = r16(info + i + 2);
    if (!id || i + 4 + n > info_len)
      break;
    if (id == 7 && n == 8)
      copy(stamp, info + i + 4, 8);
    i += 4 + n;
  }
  w32(cc, net_random());
  w32(cc + 4, net_random());

  /* NTOWFv2 = HMAC-MD5(MD4(UTF16(password)), UTF16(UPPER(user) + domain)) */
  net_md4(pw, u16_of(pw, pl->pass, 0), nt);
  user_n = u16_of(who, pl->user, 1);
  dom_n = u16_of(who + user_n, pl->domain, 0);
  net_hmac_md5(nt, 16, who, user_n + dom_n, 0, 0, v2);

  /* The blob, and NTProofStr = HMAC-MD5(NTOWFv2, challenge + blob) */
  zero(blob, 28);
  blob[0] = 1, blob[1] = 1;
  copy(blob + 8, stamp, 8);
  copy(blob + 16, cc, 8);
  copy(blob + 28, info, info_len);
  bl = 28 + info_len;
  zero(blob + bl, 4), bl += 4;
  net_hmac_md5(v2, 16, chal + 24, 8, blob, bl, proof);

  /* The message: fields, then the payload. */
  user_n = u16_of(who, pl->user, 0);
  dom_n = u16_of(who + 128, pl->domain, 0);
  ws_n = u16_of(pw, "3DS", 0);
  if (64 + 24 + 16 + bl + dom_n + user_n + ws_n > max)
    return 0;
  zero(out, 64);
  copy(out, (const u8 *)"NTLMSSP", 8);
  w32(out + 8, 3);
  at = 64;
  ntlm_field(out + 12, 24, at), zero(out + at, 24), at += 24; /* LMv2: none */
  ntlm_field(out + 20, 16 + bl, at);
  copy(out + at, proof, 16), at += 16;
  copy(out + at, blob, bl), at += bl;
  ntlm_field(out + 28, dom_n, at), copy(out + at, who + 128, dom_n), at += dom_n;
  ntlm_field(out + 36, user_n, at), copy(out + at, who, user_n), at += user_n;
  ntlm_field(out + 44, ws_n, at), copy(out + at, pw, ws_n), at += ws_n;
  ntlm_field(out + 52, 0, at);
  w32(out + 60, flags);
  zero(pw, sizeof(pw));
  return at;
}

/* ---- status to words */

static void fail_status(u32 st, const char *what) {
  static char hex[12];
  const char *d = "0123456789ABCDEF";
  r_result = 0;
  if (st == ST_LOGON_FAILURE) {
    net_why("the user name or password was refused", 0);
    r_status = AURORA_FILE_DENIED;
  } else if (st == ST_ACCESS_DENIED) {
    net_why("access to that was refused", 0);
    r_status = AURORA_FILE_DENIED;
  } else if (st == ST_BAD_NET_NAME) {
    net_why("the server has no share named ", s_share);
    r_status = AURORA_FILE_NOT_FOUND;
  } else if (st == ST_NAME_NOT_FOUND || st == ST_PATH_NOT_FOUND ||
             st == ST_NO_SUCH_FILE) {
    net_why("not found on the share", 0);
    r_status = AURORA_FILE_NOT_FOUND;
  } else {
    hex[0] = '0', hex[1] = 'x';
    for (int i = 0; i < 8; i++)
      hex[2 + i] = d[(st >> (28 - 4 * i)) & 15u];
    hex[10] = 0;
    net_why(what, hex);
    r_status = AURORA_FILE_ERROR;
  }
}

void smb_forget(void) {
  sphase = S_NONE;
  waiting = 0;
  rx_have = 0;
  session = 0;
  tree = 0;
  dialect = 0;
}

/* ---- the session */

/* Brings the session up a step at a time: 1 ready, 0 not yet, -1 failed. */
static int session_step(const NetPlace *pl) {
  int r;
  u8 *b = body();
  if (sphase != S_NONE &&
      (!same(s_host, pl->host) || s_port != pl->port || !same(s_share, pl->share) ||
       !same(s_user, pl->user) || s_secret != secret_of(pl) ||
       (sphase > S_CONNECT && net_closed()))) {
    net_close(); /* another place, or the connection ended */
    smb_forget();
  }
  for (;;) {
    switch (sphase) {
    case S_READY:
      return 1;
    case S_NONE:
      scopy(s_host, pl->host, sizeof(s_host));
      scopy(s_share, pl->share, sizeof(s_share));
      scopy(s_user, pl->user, sizeof(s_user));
      s_port = pl->port;
      s_secret = secret_of(pl);
      msg_id = 0;
      sphase = S_CONNECT;
      break;
    case S_CONNECT:
      r = netf_connect(pl->host, pl->port);
      if (r <= 0)
        return r;
      zero(b, 38);
      w16(b, 36);
      w16(b + 2, 2);       /* dialects */
      w16(b + 4, 1);       /* signing enabled, not required */
      w32(b + 12, net_random()), w32(b + 16, net_random()); /* client guid */
      w32(b + 20, net_random()), w32(b + 24, net_random());
      w16(b + 36, 0x0202);
      w16(b + 38, 0x0210);
      if (!send_cmd(CMD_NEGOTIATE, 40))
        return 0;
      sphase = S_NEGOTIATE;
      break;
    case S_NEGOTIATE: {
      u8 tok[64], spn[128];
      u32 n;
      r = recv_msg();
      if (r <= 0)
        return r;
      if (rstatus() != ST_OK || rlen() < 64) {
        fail_status(rstatus(), "the server would not talk SMB 2: ");
        return -1;
      }
      dialect = r16(rbody() + 4);
      if (dialect != 0x0202 && dialect != 0x0210) {
        net_why("the server chose an SMB version this does not speak", 0);
        return -1;
      }
      if (r16(rbody() + 2) & 2u) {
        net_why("the share requires SMB signing, which this does not do", 0);
        return -1;
      }
      max_read = r32(rbody() + 32);
      if (!max_read || max_read > READ_MAX)
        max_read = READ_MAX;
      n = spnego_init(spn, tok, ntlm_negotiate(tok));
      zero(b, 24);
      w16(b, 25);
      b[3] = 1; /* signing enabled */
      w16(b + 12, HDR + 24);
      w16(b + 14, n);
      copy(b + 24, spn, n);
      if (!send_cmd(CMD_SESSION_SETUP, 24 + n))
        return 0;
      sphase = S_SETUP1;
      break;
    }
    case S_SETUP1: {
      static u8 auth[900], spn[1000];
      const u8 *chal;
      u32 left, n, off, len;
      r = recv_msg();
      if (r <= 0)
        return r;
      if (rstatus() != ST_MORE) {
        fail_status(rstatus(), "the sign-in was refused: ");
        return -1;
      }
      session = r64(rx + 4 + 40);
      off = r16(rbody() + 4);
      len = r16(rbody() + 6);
      if (off < HDR || off - HDR + len > rlen() ||
          !(chal = find_ntlm(rx + 4 + off, len, &left)) ||
          !(n = ntlm_auth(auth, sizeof(auth), chal, left, pl))) {
        net_why("the server's sign-in challenge could not be read", 0);
        return -1;
      }
      n = spnego_resp(spn, auth, n);
      zero(b, 24);
      w16(b, 25);
      b[3] = 1;
      w16(b + 12, HDR + 24);
      w16(b + 14, n);
      copy(b + 24, spn, n);
      if (!send_cmd(CMD_SESSION_SETUP, 24 + n))
        return 0;
      sphase = S_SETUP2;
      break;
    }
    case S_SETUP2: {
      static u8 path[400];
      static char unc[200];
      u32 n;
      char *p = unc;
      r = recv_msg();
      if (r <= 0)
        return r;
      if (rstatus() != ST_OK) {
        fail_status(rstatus(), "the sign-in was refused: ");
        return -1;
      }
      *p++ = '\\', *p++ = '\\';
      scopy(p, pl->host, 64);
      while (*p)
        p++;
      *p++ = '\\';
      scopy(p, pl->share, 80);
      n = u16_of(path, unc, 0);
      zero(b, 8);
      w16(b, 9);
      w16(b + 4, HDR + 8);
      w16(b + 6, n);
      copy(b + 8, path, n);
      if (!send_cmd(CMD_TREE_CONNECT, 8 + n))
        return 0;
      sphase = S_TREE;
      break;
    }
    case S_TREE:
      r = recv_msg();
      if (r <= 0)
        return r;
      if (rstatus() != ST_OK) {
        fail_status(rstatus(), "the share could not be opened: ");
        return -1;
      }
      tree = r32(rx + 4 + 36);
      sphase = S_READY;
      return 1;
    }
  }
}

/* ---- requests */

/* `rel` ("a/b/c") as the share-relative UTF-16 name, '\' between. */
static u32 smb_name(u8 *out, const NetPlace *pl, const char *rel) {
  static char path[400];
  u32 k = 0, n;
  const char *s = pl->base;
  while (*s == '/')
    s++;
  for (; *s && k < sizeof(path) - 2; s++)
    path[k++] = *s == '/' ? '\\' : *s;
  while (*rel == '/')
    rel++;
  if (*rel && k)
    path[k++] = '\\';
  for (; *rel && k < sizeof(path) - 2; rel++)
    path[k++] = *rel == '/' ? '\\' : *rel;
  while (k && path[k - 1] == '\\')
    k--;
  path[k] = 0;
  n = u16_of(out, path, 0);
  return n;
}

static int send_create(const NetPlace *pl, const char *rel, int dir) {
  static u8 name[800];
  u8 *b = body();
  u32 n = smb_name(name, pl, rel);
  zero(b, 57);
  w16(b, 57);
  w32(b + 4, 2);              /* impersonation */
  w32(b + 24, 0x00100081u);   /* read data or list, read attributes, sync */
  w32(b + 32, 7);             /* share read, write, delete */
  w32(b + 36, 1);             /* open an existing one */
  w32(b + 40, dir == 1 ? 0x1u : dir == 0 ? 0x40u : 0u);
  w16(b + 44, HDR + 56);
  w16(b + 46, n);
  copy(b + 56, name, n);
  return send_cmd(CMD_CREATE, 56 + (n ? n : 1));
}

static int send_close(void) {
  u8 *b = body();
  zero(b, 24);
  w16(b, 24);
  copy(b + 8, file_id, 16);
  return send_cmd(CMD_CLOSE, 24);
}

static int send_query(void) {
  u8 *b = body();
  zero(b, 34);
  w16(b, 33);
  b[2] = 0x01; /* FileDirectoryInformation */
  b[3] = r_first ? 0x01 : 0x00; /* restart scans */
  copy(b + 8, file_id, 16);
  w16(b + 24, HDR + 32);
  w16(b + 26, 2);
  w32(b + 28, 0xFFFFu);
  w16(b + 32, '*');
  return send_cmd(CMD_QUERY_DIRECTORY, 34);
}

static int send_read(u64 at, u32 n) {
  u8 *b = body();
  zero(b, 49);
  w16(b, 49);
  b[2] = 0x50;
  w32(b + 4, n);
  w64(b + 8, at);
  copy(b + 16, file_id, 16);
  return send_cmd(CMD_READ, 49);
}

/* ---- a PC's shares: srvsvc over the IPC$ pipe */

static int is_ipc(const char *share) {
  return (share[0] | 32) == 'i' && (share[1] | 32) == 'p' && (share[2] | 32) == 'c' &&
         share[3] == '$' && !share[4];
}

static int send_create_pipe(void) {
  static u8 name[16];
  u8 *b = body();
  u32 n = u16_of(name, "srvsvc", 0);
  zero(b, 57);
  w16(b, 57);
  w32(b + 4, 2);              /* impersonation */
  w32(b + 24, 0x0012019Fu);   /* read and write the pipe */
  w32(b + 32, 3);             /* share read, write */
  w32(b + 36, 1);             /* open an existing one */
  w32(b + 40, 0x40u);         /* not a directory */
  w16(b + 44, HDR + 56);
  w16(b + 46, n);
  copy(b + 56, name, n);
  return send_cmd(CMD_CREATE, 56 + n);
}

/* One DCE/RPC message to the pipe, its answer back in the IOCTL's output. */
static int send_transceive(const u8 *in, u32 n) {
  u8 *b = body();
  zero(b, 56);
  w16(b, 57);
  w32(b + 4, 0x0011C017u); /* FSCTL_PIPE_TRANSCEIVE */
  copy(b + 8, file_id, 16);
  w32(b + 24, HDR + 56);   /* input */
  w32(b + 28, n);
  w32(b + 44, 16384);      /* most output */
  w32(b + 48, 1);          /* an FSCTL */
  copy(b + 56, in, n);
  return send_cmd(CMD_IOCTL, 56 + n);
}

/* The bind: srvsvc 3.0 in NDR. */
static int send_bind(void) {
  static const u8 bind[72] = {
      5, 0, 11, 3, 0x10, 0, 0, 0, 72, 0, 0, 0, 1, 0, 0, 0, /* header, call 1 */
      0xB8, 0x10, 0xB8, 0x10, 0, 0, 0, 0,                   /* 4280, 4280, group */
      1, 0, 0, 0, 0, 0, 1, 0,                               /* one context, id 0 */
      0xC8, 0x4F, 0x32, 0x4B, 0x70, 0x16, 0xD3, 0x01, 0x12, 0x78, 0x5A, 0x47,
      0xBF, 0x6E, 0xE1, 0x88, 3, 0, 0, 0,                   /* srvsvc 3.0 */
      0x04, 0x5D, 0x88, 0x8A, 0xEB, 0x1C, 0xC9, 0x11, 0x9F, 0xE8, 0x08, 0x00,
      0x2B, 0x10, 0x48, 0x60, 2, 0, 0, 0};                  /* NDR 2.0 */
  return send_transceive(bind, sizeof(bind));
}

/* NetrShareEnum (opnum 15) at level 1: no server name, an empty container,
 * no length limit, resume handle 0. */
static int send_enum(void) {
  static const u8 req[60] = {
      5, 0, 0, 3, 0x10, 0, 0, 0, 60, 0, 0, 0, 2, 0, 0, 0, /* header, call 2 */
      36, 0, 0, 0, 0, 0, 15, 0,                          /* alloc hint, ctx, opnum */
      0, 0, 0, 0,                                        /* ServerName: null */
      1, 0, 0, 0, 1, 0, 0, 0, 4, 0, 2, 0,                /* level 1, its arm, ref */
      0, 0, 0, 0, 0, 0, 0, 0,                            /* 0 entries, no buffer */
      0xFF, 0xFF, 0xFF, 0xFF,                            /* no limit */
      8, 0, 2, 0, 0, 0, 0, 0};                           /* resume handle 0 */
  return send_transceive(req, sizeof(req));
}

/* The IOCTL's output: its bytes and length; 0 when there is none. */
static const u8 *ioctl_out(u32 *n) {
  u32 off = r32(rbody() + 32), len = r32(rbody() + 36);
  if ((rstatus() != ST_OK && rstatus() != ST_BUFFER_OVERFLOW) || off < HDR ||
      off - HDR + len > rlen() || len < 16)
    return 0;
  *n = len;
  return rx + 4 + off;
}

/* An NDR string at p (max count, offset, actual count, UTF-16): its UTF-8
 * into out; the bytes it took, 4-aligned, or 0. */
static u32 ndr_string(const u8 *p, u32 left, char *out, u32 max) {
  u32 count, bytes;
  if (left < 12)
    return 0;
  count = r32(p + 8);
  bytes = count * 2u;
  if (count > 1024u || 12u + bytes > left)
    return 0;
  net_utf8(out, max, (const u16 *)(p + 12), count && !r16(p + 12 + bytes - 2) ? count - 1 : count);
  return (12u + bytes + 3u) & ~3u;
}

/* SHARE_INFO_1 entries into dst as folders: disk shares, not the hidden
 * administrative ones (C$, ADMIN$). */
static void take_shares(const u8 *d, u32 n, u8 *dst, u32 max, u32 *used) {
  static char name[200], remark[200];
  static u32 types[64], refs[64][2];
  const u8 *p = d + 24, *end = d + n;
  u32 count, i;
  if (n < 24 + 24 || d[2] != 2) /* a response */
    return;
  if (r32(p + 8) == 0 || r32(p + 16) == 0) /* no container, or no array */
    return;
  count = r32(p + 12);
  p += 20;
  if (p + 4 > end || r32(p) < count)
    return;
  p += 4;
  if (count > 64u || p + count * 12u > end)
    return;
  for (i = 0; i < count; i++) {
    refs[i][0] = r32(p);
    types[i] = r32(p + 4);
    refs[i][1] = r32(p + 8);
    p += 12;
  }
  for (i = 0; i < count; i++) {
    u32 took, l;
    name[0] = remark[0] = 0;
    if (refs[i][0]) {
      if (!(took = ndr_string(p, (u32)(end - p), name, sizeof(name))))
        return;
      p += took;
    }
    if (refs[i][1]) {
      if (!(took = ndr_string(p, (u32)(end - p), remark, sizeof(remark))))
        return;
      p += took;
    }
    l = 0;
    while (name[l])
      l++;
    /* Disk shares only, and not hidden ones: special (C$, ADMIN$) or a name
     * ending in $, which Windows keeps out of lists. */
    if ((types[i] & 0x0FFFFFFFu) != 0 || (types[i] & 0x80000000u) || !l || name[l - 1] == '$')
      continue;
    if (*used + l + 2 <= max) {
      dst[(*used)++] = AURORA_FILE_DIR;
      copy(dst + *used, (const u8 *)name, l + 1);
      *used += l + 1;
      r_result++;
    }
  }
}

/* Directory entries into dst: a flags byte, the UTF-8 name, a NUL. */
static void take_entries(const u8 *p, u32 n, u8 *dst, u32 max, u32 *used) {
  static char name[600];
  u32 at = 0;
  for (;;) {
    u32 next, attr, nlen, l;
    if (at + 64 > n)
      break;
    next = r32(p + at);
    attr = r32(p + at + 56);
    nlen = r32(p + at + 60);
    if (at + 64 + nlen > n)
      break;
    l = net_utf8(name, sizeof(name), (const u16 *)(p + at + 64), nlen / 2);
    if (!(attr & 0x6u) && l && !(name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2])))) {
      if (*used + l + 2 <= max) {
        dst[(*used)++] = (attr & 0x10u) ? AURORA_FILE_DIR : 0;
        copy(dst + *used, (const u8 *)name, l + 1);
        *used += l + 1;
        r_result++;
      }
    }
    if (!next)
      break;
    at += next;
  }
}

int smb_step(const NetPlace *pl, int fresh, const char *rel, u32 op, u32 offset,
             u8 *dst, u32 max, u32 *progress, u32 *status, u32 *result) {
  static u32 used;
  int r;
  if (fresh) {
    rphase = R_CREATE;
    r_first = 1;
    r_status = AURORA_FILE_OK;
    r_result = 0;
    used = 0;
    r_create_dir = op == AURORA_FILE_LIST ? 1 : op == AURORA_FILE_READ ? 0 : 2;
    r_pipe = op == AURORA_FILE_LIST && is_ipc(pl->share);
    if (waiting && sphase == S_READY) {
      /* A request was cut off: its answer is still to come; start over. */
      net_close();
      smb_forget();
    }
  }
  r = session_step(pl);
  if (r < 0)
    goto failed;
  if (!r)
    return NET_LATER;

  for (;;) {
    if (waiting) {
      r = recv_msg();
      if (r < 0)
        goto failed;
      if (!r)
        return NET_LATER;
      switch (rphase) {
      case R_CREATE:
        if (rstatus() != ST_OK) {
          fail_status(rstatus(), "the share would not open that: ");
          goto done;
        }
        copy(file_id, rbody() + 64, 16);
        if (r_pipe) {
          rphase = R_BIND;
        } else if (op == AURORA_FILE_SIZE) {
          u64 size = r64(rbody() + 48);
          r_result = size > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)size;
          rphase = R_CLOSE;
        } else {
          rphase = op == AURORA_FILE_LIST ? R_QUERY : R_READ;
        }
        break;
      case R_QUERY:
        if (rstatus() == ST_NO_MORE_FILES) {
          rphase = R_CLOSE;
          break;
        }
        if (rstatus() != ST_OK) {
          fail_status(rstatus(), "the folder could not be listed: ");
          rphase = R_CLOSE;
          break;
        }
        {
          u32 off = r16(rbody() + 2), len = r32(rbody() + 4);
          if (off >= HDR && off - HDR + len <= rlen())
            take_entries(rx + 4 + off, len, dst, max, &used);
        }
        r_first = 0;
        break;
      case R_READ: {
        u32 got = 0;
        if (rstatus() == ST_END_OF_FILE) {
          r_result = *progress;
          rphase = R_CLOSE;
          break;
        }
        if (rstatus() != ST_OK) {
          fail_status(rstatus(), "the file could not be read: ");
          rphase = R_CLOSE;
          break;
        }
        {
          u32 off = rbody()[2], len = r32(rbody() + 4);
          if (off >= HDR && off - HDR + len <= rlen() && len <= max - *progress) {
            copy(dst + *progress, rx + 4 + off, len);
            got = len;
          }
        }
        *progress += got;
        r_result = *progress;
        if (!got || *progress >= max)
          rphase = R_CLOSE;
        break;
      }
      case R_BIND: {
        u32 n = 0;
        const u8 *o = ioctl_out(&n);
        if (!o || o[2] != 12) { /* bind_ack */
          if (rstatus() != ST_OK)
            fail_status(rstatus(), "the PC would not list its shares: ");
          else
            net_why("the PC would not list its shares", 0);
          rphase = R_CLOSE;
          break;
        }
        rphase = R_ENUM;
        break;
      }
      case R_ENUM: {
        u32 n = 0;
        const u8 *o = ioctl_out(&n);
        if (!o || o[2] != 2) {
          if (rstatus() != ST_OK)
            fail_status(rstatus(), "the PC would not list its shares: ");
          else
            net_why("the PC would not list its shares", 0);
        } else {
          take_shares(o, n, dst, max, &used);
        }
        rphase = R_CLOSE;
        break;
      }
      case R_CLOSE:
        rphase = R_DONE;
        goto done;
      }
      continue;
    }
    switch (rphase) {
    case R_CREATE:
      if (!(r_pipe ? send_create_pipe() : send_create(pl, rel, r_create_dir)))
        return NET_LATER;
      break;
    case R_BIND:
      if (!send_bind())
        return NET_LATER;
      break;
    case R_ENUM:
      if (!send_enum())
        return NET_LATER;
      break;
    case R_QUERY:
      if (!send_query())
        return NET_LATER;
      break;
    case R_READ: {
      u32 want = max - *progress;
      if (want > max_read)
        want = max_read;
      if (!want) {
        rphase = R_CLOSE;
        break;
      }
      if (!send_read((u64)offset + *progress, want))
        return NET_LATER;
      return NET_LATER; /* the answer comes over frames */
    }
    case R_CLOSE:
      if (!send_close())
        return NET_LATER;
      break;
    case R_DONE:
      goto done;
    }
  }

failed:
  net_close();
  smb_forget();
  *status = r_status == AURORA_FILE_OK ? AURORA_FILE_ERROR : r_status;
  *result = 0;
  return NET_DONE;
done:
  *status = r_status;
  *result = op == AURORA_FILE_LIST ? r_result : r_result;
  if (op == AURORA_FILE_READ && r_status == AURORA_FILE_OK)
    *result = *progress;
  return NET_DONE;
}
