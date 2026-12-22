/* enable-pxe: a boot program for a USB stick that switches one BIOS setting on.
 *
 * It asks the PC's own BIOS for its setup pages (the HII database), finds the line
 * "LAN PXE boot" by name, reads where that line is stored, and sets it to "Enabled".
 * Nothing is hard-coded to a board or a BIOS version, and nothing else is changed.
 *
 * It stops without changing anything when: the line is not found, two different lines
 * have that name, there is no "Enabled" choice, or the stored value is not one of the
 * line's own choices (which would mean the storage place was misread).
 *
 * On the stick it writes: a backup of the settings block before the change,
 * enable-pxe-log.txt, and bios-settings.txt (a list of the BIOS's settings, once).
 *
 * Build: see build.sh. -DSELFTEST builds the test version (made-up settings, for QEMU).
 */
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long long u64;
typedef u16 CH; typedef u64 ST; typedef void *H;
typedef struct { u32 a; u16 b, c; u8 d[8]; } GUID;
#define ERR(s) ((s) >> 63)
#define E(n) (0x8000000000000000ull | (n))
#define NOT_FOUND E(14)
#define NULLP ((void *)0)

/* ---- the few UEFI tables that are used ---- */
typedef struct { ST (*Reset)(void *, u8); ST (*Out)(void *, const CH *); void *r[3]; ST (*Attr)(void *, u64); ST (*Clear)(void *); } CONOUT;
typedef struct { ST (*Reset)(void *, u8); ST (*Read)(void *, u16 *); H Wait; } CONIN;
typedef struct { u16 Year; u8 Month, Day, Hour, Minute, Second, p1; u32 ns; u16 tz; u8 dl, p2; } TIME;
typedef struct { u8 hdr[24]; ST (*GetTime)(TIME *, void *); void *r[5];
  ST (*GetVar)(const CH *, const GUID *, u32 *, u64 *, void *); ST (*NextVar)(u64 *, CH *, GUID *);
  ST (*SetVar)(const CH *, const GUID *, u32, u64, const void *); void *Mono; void (*ResetSystem)(int, ST, u64, void *); } RT;
typedef struct { u8 hdr[24]; void *r0[4]; ST (*MemMap)(u64 *, void *, u64 *, u64 *, u32 *); ST (*Alloc)(int, u64, void **); ST (*Free)(void *); void *r1[2];
  ST (*WaitEvent)(u64, H *, u64 *); void *r2[6]; ST (*HandleProto)(H, const GUID *, void **); void *r3[11];
  ST (*Stall)(u64); ST (*Watchdog)(u64, u64, u64, void *); void *r4[7]; ST (*Locate)(const GUID *, void *, void **); } BS;
typedef struct { u8 hdr[24]; CH *Vendor; u32 Rev, pad; H h1; CONIN *In; H h2; CONOUT *Out; H h3; void *Err; RT *rt; BS *bs; u64 ntab; struct { GUID g; void *p; } *tab; } SYS;
typedef struct HIIDB { ST (*New)(struct HIIDB *, const void *, H, H *); void *r[2];
  ST (*List)(struct HIIDB *, u8, const GUID *, u64 *, H *); ST (*Export)(struct HIIDB *, H, u64 *, void *); } HIIDB;
typedef struct HIISTR { void *New; ST (*Get)(struct HIISTR *, const char *, H, u16, CH *, u64 *, void *); void *Set;
  ST (*Langs)(struct HIISTR *, H, char *, u64 *); } HIISTR;
typedef struct FILE_ { u64 rev; ST (*Open)(struct FILE_ *, struct FILE_ **, const CH *, u64, u64); ST (*Close)(struct FILE_ *); ST (*Del)(struct FILE_ *);
  void *Read; ST (*Write)(struct FILE_ *, u64 *, const void *); void *GetPos; ST (*SetPos)(struct FILE_ *, u64); void *i[2]; ST (*Flush)(struct FILE_ *); } FILE_;
typedef struct VOL { u64 rev; ST (*Open)(struct VOL *, FILE_ **); } VOL;

static const GUID G_HIIDB = {0xef9fc172, 0xa1b2, 0x4693, {0xb3, 0x27, 0x6d, 0x32, 0xfc, 0x41, 0x60, 0x42}};
static const GUID G_HIISTR = {0x0fd96974, 0x23aa, 0x4cdc, {0xb9, 0xcb, 0x98, 0xd1, 0x77, 0x50, 0x32, 0x2a}};
static const GUID G_IMAGE = {0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const GUID G_FS = {0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

static SYS *sys; static BS *bs; static RT *rt; static HIIDB *db; static HIISTR *hs; static FILE_ *root;

void *memset(void *d, int c, u64 n) { volatile u8 *p = d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, u64 n) { volatile u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }
static int same(const void *a, const void *b, u64 n) { const u8 *p = a, *q = b; while (n--) if (*p++ != *q++) return 0; return 1; }
static void *get(u64 n) { void *p = NULLP; if (ERR(bs->Alloc(4, n ? n : 1, &p))) return NULLP; memset(p, 0, n); return p; }
static u16 r16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
static u32 r32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static u64 rn(const u8 *p, int w) { u64 v = 0; while (w--) v = v << 8 | p[w]; return v; }

/* ---- text: everything shown is also kept for the log ---- */
typedef struct { char *p; u64 n, max; } TXT;
static TXT logt, list;
static void add(TXT *t, char c) { if (t->p && t->n + 1 < t->max) t->p[t->n++] = c; }
static void fmt(TXT *t, const char *f, __builtin_va_list v) {
  for (; *f; f++) {
    if (*f != '%') { add(t, *f); continue; }
    switch (*++f) {
      case 's': { const CH *s = __builtin_va_arg(v, const CH *); for (; s && *s; s++) add(t, *s < 127 && *s >= 32 ? (char)*s : '?'); break; }
      case 'a': { const char *s = __builtin_va_arg(v, const char *); for (; s && *s; s++) add(t, *s); break; }
      case 'x': case 'd': { u64 n = __builtin_va_arg(v, u64); char b[24]; int i = 0, base = *f == 'x' ? 16 : 10;
        do b[i++] = "0123456789ABCDEF"[n % base]; while (n /= base); while (i) add(t, b[--i]); break; }
      default: add(t, *f);
    }
  }
}
static void put(TXT *t, const char *f, ...) { __builtin_va_list v; __builtin_va_start(v, f); fmt(t, f, v); __builtin_va_end(v); }
static void say(const char *f, ...) {
  static char buf[1024]; TXT t = {buf, 0, sizeof buf}; __builtin_va_list v; __builtin_va_start(v, f); fmt(&t, f, v); __builtin_va_end(v);
  for (u64 i = 0; i < t.n; i++) { CH c[3] = {(CH)buf[i], 0, 0}; if (buf[i] == '\n') { c[0] = '\r'; c[1] = '\n'; } sys->Out->Out(sys->Out, c); if (buf[i] == '\n') add(&logt, '\r'); add(&logt, buf[i]); }
}

/* ---- files on the stick (a problem here never blocks the work, except the backup) ---- */
static int save(const CH *name, const void *data, u64 n, int append) {
  FILE_ *f; u64 want = n;
  if (!root) return 0;
  if (append == 0 && !ERR(root->Open(root, &f, name, 1, 0))) { f->Close(f); return 2; }     /* already there: keep it */
  if (ERR(root->Open(root, &f, name, 0x8000000000000003ull, 0))) return 0;
  if (append == 2) { f->Del(f); if (ERR(root->Open(root, &f, name, 0x8000000000000003ull, 0))) return 0; }
  if (append == 1) f->SetPos(f, ~0ull);
  ST s = f->Write(f, &n, data); f->Flush(f); f->Close(f);
  return !ERR(s) && n == want;
}

/* ---- BIOS setup pages ---- */
static CH *str(H h, u16 id) {
  static CH out[4][256]; static int k; CH *o = out[k = (k + 1) & 3]; char langs[256]; u64 n = sizeof langs; const char *lang = "en-US";
  for (int t = 0; t < 2; t++) {
    u64 z = 255 * 2; memset(o, 0, 512);
    if (!ERR(hs->Get(hs, lang, h, id, o, &z, NULLP))) return o;
    memset(langs, 0, n); if (t || ERR(hs->Langs(hs, h, langs, &n))) break;
    for (int i = 0; i < 255 && langs[i]; i++) if (langs[i] == ';') langs[i] = 0;
    lang = langs;
  }
  o[0] = 0; return o;
}
/* compare ignoring upper/lower case and extra spaces */
static int named(const CH *a, const char *b) {
  while (*a == ' ') a++;
  for (;; a++, b++) {
    if (*a == ' ' && !*b) { while (*a == ' ') a++; return !*a; }
    CH x = *a, y = (u8)*b; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32;
    if (x != y) return 0;
    if (!x) return 1;
    if (x == ' ') while (a[1] == ' ') a++;
  }
}

static int namedAny(const CH *o, const char *list) {
  char one[64];
  while (*list) { int i = 0; while (*list && *list != '|' && i < 63) one[i++] = *list++; one[i] = 0; if (*list == '|') list++; if (named(o, one)) return 1; }
  return 0;
}

typedef struct { GUID g; char name[64]; u16 off, size; int width; u64 want; int hasWant, nopt; u64 opt[16]; CH opts[16][40]; } FOUND;

static int storeOf(const u8 *p, const u8 *end, u16 id, FOUND *f) {      /* the settings block a line belongs to */
  for (; p + 2 <= end && (p[1] & 127) >= 2 && p + (p[1] & 127) <= end; p += p[1] & 127) {
    int len = p[1] & 127, at = 0;
    if (p[0] == 0x24 && len > 22 && r16(p + 18) == id) { memcpy(&f->g, p + 2, 16); f->size = r16(p + 20); at = 22; }
    if (p[0] == 0x26 && len > 26 && r16(p + 2) == id) { memcpy(&f->g, p + 4, 16); f->size = r16(p + 24); at = 26; }
    if (at) { int i = 0; for (; at + i < len && i < 63 && p[at + i]; i++) f->name[i] = (char)p[at + i]; f->name[i] = 0; return i > 0; }
  }
  return 0;
}

enum { DONE = 1, ALREADY, NO_PAGES, NO_LINE, TWO_LINES, NO_STORE, NO_CHOICE, NO_READ, ODD_VALUE, NO_BACKUP, NO_WRITE, NOT_KEPT };
static u64 nlines;

/* Where the setup pages come from: the live list (some pages only), or the BIOS's own copy in memory. */
typedef struct { H live; CH **tab; u32 ntab; } SRC;
static CH *text(SRC *s, u16 id) { static CH none[1]; if (s->live) return str(s->live, id); return id < s->ntab && s->tab[id] ? s->tab[id] : none; }
static FOUND *hit, *cur; static int hits, storeless; static const char *src;

static void scan(const u8 *b, u64 z, SRC *s, const char *line, const char *choice, int makeList) {
  for (u64 at = 20; at + 4 <= z;) {
    u32 h = r32(b + at), len = h & 0xffffff; u8 type = (u8)(h >> 24);
    if (len < 4 || at + len > z || type == 0xdf) break;
    if (type == 2) {
      const u8 *beg = b + at + 4, *end = b + at + len;
      for (const u8 *p = beg; p + 2 <= end && (p[1] & 127) >= 2 && p + (p[1] & 127) <= end; p += p[1] & 127) {
        int l = p[1] & 127;
        if (makeList && p[0] == 0x01 && l >= 6) put(&list, "\r\n[%s]\r\n", text(s, r16(p + 4)));
        if ((p[0] != 0x05 && p[0] != 0x06 && p[0] != 0x07) || l < 14) continue;
        CH *name = text(s, r16(p + 2)); nlines++;
        int is = named(name, line);
        if (!is && !makeList) continue;
        memset(cur, 0, sizeof *cur); cur->off = r16(p + 10); cur->width = p[0] == 0x06 ? 1 : 1 << (p[13] & 3);
        int st = storeOf(beg, end, r16(p + 8), cur);
        if (makeList) put(&list, "%s = %a:0x%x/%d", name, st ? cur->name : "-", (u64)cur->off, (u64)cur->width);
        if (p[0] == 0x05 && (p[1] & 128)) {                               /* its choices follow inside its scope */
          int depth = 1;
          for (const u8 *q = p + l; depth && q + 2 <= end && (q[1] & 127) >= 2 && q + (q[1] & 127) <= end; q += q[1] & 127) {
            if (q[0] == 0x29) depth--; else if (q[1] & 128) depth++;
            if (q[0] != 0x09 || (q[1] & 127) < 7) continue;
            static const u8 wid[5] = {1, 2, 4, 8, 1}; if (q[5] > 4 || (q[1] & 127) < 6 + wid[q[5]]) continue;
            CH *o = text(s, r16(q + 2)); u64 val = rn(q + 6, wid[q[5]]);
            if (makeList) put(&list, "  %d=%s", val, o);
            if (cur->nopt < 16) { int c = 0; for (; c < 39 && o[c]; c++) cur->opts[cur->nopt][c] = o[c]; cur->opt[cur->nopt++] = val; }
            if (!cur->hasWant && namedAny(o, choice)) { cur->want = val; cur->hasWant = 1; }
          }
        }
        if (makeList) put(&list, "\r\n");
        if (!is) continue;
        if (!st) { storeless++; continue; }
        if (!hits) { memcpy(hit, cur, sizeof *hit); hits = 1; }
        else if (!same(&hit->g, &cur->g, 16) || hit->off != cur->off || hit->width != cur->width || !same(hit->name, cur->name, 64)) hits = 2;
      }
    }
    at += len;
  }
}

/* text table of one package list in the BIOS copy (English if there is English) */
static u32 strings(const u8 *b, u64 z, CH **tab, u32 max) {
  const u8 *pick = NULLP; u32 n = 0;
  for (u64 at = 20; at + 4 <= z;) {
    u32 h = r32(b + at), len = h & 0xffffff; if (len < 4 || at + len > z || (h >> 24) == 0xdf) break;
    if ((h >> 24) == 4 && len > 52) { const u8 *p = b + at; if (!pick || (p[46] == 'e' && p[47] == 'n' && !(pick[46] == 'e' && pick[47] == 'n'))) pick = p; }
    at += len;
  }
  if (!pick) return 0;
  const u8 *p = pick + r32(pick + 8), *end = pick + (r32(pick) & 0xffffff); u32 id = 1;
  memset(tab, 0, sizeof(CH *) * max);
  while (p < end && *p && id < max) {
    u8 t = *p++; u32 cnt = 1;
    switch (t) {
      case 0x15: case 0x11: p++; /* fall through */
      case 0x14: case 0x10:
      one: if (t == 0x14 || t == 0x15 || t == 0x16 || t == 0x17) { tab[id++] = (CH *)p; while (p + 1 < end && (p[0] | p[1])) p += 2; p += 2; }
           else { u64 k = 0; while (p + k < end && p[k]) k++; CH *c = get((k + 1) * 2); if (c) for (u64 i = 0; i < k; i++) c[i] = p[i]; tab[id++] = c; p += k + 1; }
           if (--cnt && id < max) goto one; break;
      case 0x17: case 0x13: p++; /* fall through */
      case 0x16: case 0x12: cnt = r16(p); p += 2; if (cnt) goto one; break;
      case 0x20: { u16 d = r16(p); p += 2; tab[id] = d < max ? tab[d] : NULLP; id++; break; }
      case 0x21: id += r16(p); p += 2; break;
      case 0x22: id += *p++; break;
      case 0x30: p += p[1] - 1; break;
      case 0x31: p += r16(p + 1) - 1; break;
      case 0x32: p += r32(p + 1) - 1; break;
      default: p = end;
    }
    n = id;
  }
  return n;
}

/* is [a, a+n) ordinary memory, not hardware? */
static int memOk(u64 a, u64 n) {
  u64 z = 0, key, dsz; u32 ver; u8 *m;
  bs->MemMap(&z, NULLP, &key, &dsz, &ver); z += 8192;
  if (!(m = get(z)) || ERR(bs->MemMap(&z, m, &key, &dsz, &ver)) || !dsz) return 0;
  int ok = 0;
  for (u64 i = 0; i + dsz <= z; i += dsz) {
    u32 t = r32(m + i); u64 s = rn(m + i + 8, 8), e = s + rn(m + i + 24, 8) * 4096;
    if (a >= s && a + n <= e && (t <= 6 || t == 9 || t == 10)) ok = 1;
  }
  bs->Free(m); return ok;
}

/* the BIOS's own copy: a variable named HiiDB that says where it is and how big it is */
static int copyScan(const char *line, const char *choice, int makeList) {
  CH name[128]; GUID g; u64 n; int used = 0; memset(name, 0, sizeof name);
  CH **tab = get(sizeof(CH *) * 65536); if (!tab) return 0;
  for (;;) {
    n = sizeof name; if (ERR(rt->NextVar(&n, name, &g))) break;
    if (!(name[0] == 'H' && name[1] == 'i' && name[2] == 'i' && name[3] == 'D' && name[4] == 'B' && !name[5])) continue;
    u8 v[32]; u64 z = sizeof v; memset(v, 0, sizeof v);
    if (ERR(rt->GetVar(name, &g, NULLP, &z, v))) continue;
    u64 c[4][2] = {{r32(v + 4), r32(v)}, {r32(v), r32(v + 4)}, {rn(v + 8, 8), rn(v, 8)}, {rn(v, 8), rn(v + 8, 8)}};   /* {address, size} */
    for (int k = 0; k < 4; k++) {
      u64 a = c[k][0], sz = c[k][1];
      if (k >= 2 && z < 16) continue;
      if (a < 0x100000 || sz < 24 || sz > (64 << 20) || !memOk(a, sz)) continue;
      const u8 *b = (const u8 *)a; u64 at = 0; int lists = 0;
      while (at + 24 <= sz) {                                            /* must be real package lists, end to end */
        u32 L = r32(b + at + 16); if (L < 24 || at + L > sz) break;
        u64 p = 20; while (p + 4 <= L && (r32(b + at + p) >> 24) != 0xdf && (r32(b + at + p) & 0xffffff) >= 4) p += r32(b + at + p) & 0xffffff;
        if (p + 4 > L || (r32(b + at + p) >> 24) != 0xdf) break;
        at += L; lists++;
      }
      if (!lists) continue;
      say("Reading the BIOS's copy of its setup pages (%d groups).\n", (u64)lists);
      for (u64 q = 0, i = 0; i < (u64)lists; i++) { u32 L = r32(b + q + 16); SRC s = {NULLP, tab, 0}; s.ntab = strings(b + q, L, tab, 65536); scan(b + q, L, &s, line, choice, makeList); q += L; }
      used = 1; break;
    }
    if (used) break;
  }
  bs->Free(tab); return used;
}


static int work(const char *line, const char *choice, int makeList) {
  u64 n = 0; H *hl = NULLP; hits = storeless = 0; nlines = 0; src = "-";
  if (!hit) { hit = get(sizeof(FOUND)); cur = get(sizeof(FOUND)); }
  db->List(db, 0, NULLP, &n, NULLP);
  if (n && (hl = get(n)) && !ERR(db->List(db, 0, NULLP, &n, hl)))
    for (u64 i = 0; i < n / sizeof(H); i++) {
      u64 z = 0; u8 *b; db->Export(db, hl[i], &z, NULLP);
      if (!z || !(b = get(z))) continue;
      if (!ERR(db->Export(db, hl[i], &z, b))) { SRC s = {hl[i], NULLP, 0}; scan(b, z, &s, line, choice, makeList); }
      bs->Free(b);
    }
  if (hits) src = "live setup pages";
  else if (copyScan(line, choice, makeList) && hits) src = "BIOS copy";
  if (!nlines) return NO_PAGES;
  if (hits > 1) return TWO_LINES;
  if (!hits) return storeless ? NO_STORE : NO_LINE;

  say("Found \"%a\" (in the %a). Choices:", line, src);
  for (int i = 0; i < hit->nopt; i++) say(" [%s]", hit->opts[i]);
  say("\n");
  if (!hit->hasWant) return NO_CHOICE;

  CH name[64] = {0}; for (int i = 0; hit->name[i]; i++) name[i] = (CH)hit->name[i];
  u32 attr = 0; u64 size = 0; rt->GetVar(name, &hit->g, &attr, &size, NULLP);
  u8 *old = get(size), *now = get(size); u64 z = size;
  if (!size || !old || !now || ERR(rt->GetVar(name, &hit->g, &attr, &z, old)) || (u64)hit->off + hit->width > size) return NO_READ;
  u64 val = rn(old + hit->off, hit->width); int known = -1;
  for (int i = 0; i < hit->nopt; i++) if (hit->opt[i] == val) known = i;
  if (known < 0) { say("Stored value %d is not one of the choices.\n", val); return ODD_VALUE; }
  say("Now it is: %s\n", hit->opts[known]);
  if (val == hit->want) return ALREADY;

  TIME t = {0}; rt->GetTime(&t, NULLP);
  CH bak[] = {'b', 'a', 'c', 'k', 'u', 'p', '-', '0', '0', '0', '0', '0', '0', '0', '0', '0', '0', '.', 'b', 'i', 'n', 0};
  u8 parts[5] = {t.Month, t.Day, t.Hour, t.Minute, t.Second};
  for (int i = 0; i < 5; i++) { bak[7 + i * 2] = (CH)('0' + parts[i] / 10 % 10); bak[8 + i * 2] = (CH)('0' + parts[i] % 10); }
  if (!save(bak, old, size, 1)) return NO_BACKUP;
  say("Old settings saved on the stick as %s (%a, %d bytes, position 0x%x)\n", bak, hit->name, size, (u64)hit->off);

  memcpy(now, old, size); for (int i = 0; i < hit->width; i++) now[hit->off + i] = (u8)(hit->want >> 8 * i);
  ST s = rt->SetVar(name, &hit->g, attr, size, now);
  if (ERR(s)) { say("The BIOS refused the change (code %x).\n", s & 0xffff); return NO_WRITE; }
  z = size; memset(old, 0, size);
  if (ERR(rt->GetVar(name, &hit->g, NULLP, &z, old)) || z != size || !same(old, now, size)) return NOT_KEPT;
  return DONE;
}

/* What to switch on, per PC model (the model name is the one the monitor page shows).
   A rule is a list of lines; "also" lines are only changed after the line before them was found. */
typedef struct { const char *line, *choice; int also; } RULE;
static const RULE M600[] = {{"LAN PXE boot", "Enabled", 0}, {0, 0, 0}};                 /* Legacy network boot only (KVM) */
static const RULE J6412[] = {{"Network Stack", "Enabled", 0}, {"Ipv4 PXE Support", "Enabled", 1}, {0, 0, 0}};   /* UEFI network boot */
static const RULE OTHER[] = {{"LAN PXE boot", "Enabled", 0}, {"Launch PXE OpROM policy", "Legacy only|Legacy", 0},
  {"Launch PXE OpROM", "Enabled", 0}, {"LAN PXE OpROM", "Enabled", 0}, {"Onboard LAN Option ROM", "Enabled", 0},
  {"LAN Option ROM", "Enabled", 0}, {"PXE Boot to LAN", "Enabled", 0}, {0, 0, 0}};
enum { NET_LEGACY = 1, NET_UEFI = 2, NET_ANY = 3 };                       /* which boot entry counts as "network" */
static const struct { const char *model; const RULE *rule; int net; } MODELS[] = {{"M600se-M700se", M600, NET_LEGACY}, {"J6412", J6412, NET_UEFI}};
static int modelNo(const char *model) {
  for (u64 i = 0; i < sizeof MODELS / sizeof *MODELS; i++) { const char *p = MODELS[i].model, *q = model; while (*p && *p == *q) p++, q++; if (!*p && !*q) return (int)i; }
  return -1;
}
static const RULE *ruleFor(const char *model) { int i = modelNo(model); return i < 0 ? OTHER : MODELS[i].rule; }
static int netFor(const char *model) { int i = modelNo(model); return i < 0 ? NET_ANY : MODELS[i].net; }

/* the PC's model name from SMBIOS (System Information, product name) */
static char model[64];
static void readModel(void) {
  static const GUID g3 = {0xf2fd1544, 0x9794, 0x4a2c, {0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94}}, g2 = {0xeb9d2d31, 0x2d88, 0x11d3, {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};
  const u8 *t = NULLP; u64 len = 0;
  for (u64 i = 0; i < sys->ntab && !t; i++) {
    const u8 *e = sys->tab[i].p;
    if (same(&sys->tab[i].g, &g3, 16) && same(e, "_SM3_", 5)) { t = (const u8 *)rn(e + 0x10, 8); len = r32(e + 0x0c); }
    else if (same(&sys->tab[i].g, &g2, 16) && same(e, "_SM_", 4)) { t = (const u8 *)(u64)r32(e + 0x18); len = r16(e + 0x16); }
  }
  for (u64 at = 0; t && at + 4 <= len;) {
    const u8 *p = t + at; u64 e = at + p[1];
    if (p[1] < 4 || e > len) break;
    if (p[0] == 1 && p[1] > 5 && p[5]) {                                   /* type 1: product name is string number p[5] */
      const u8 *s = t + e; for (int n = 1; n < p[5] && s < t + len; n++) { while (*s) s++; s++; }
      int i = 0; for (; i < 63 && s[i] && s + i < t + len; i++) model[i] = (char)s[i]; model[i] = 0; return;
    }
    while (e + 1 < len && (t[e] || t[e + 1])) e++;
    at = e + 2;
    if (p[0] == 127) break;
  }
}

static const char *used = "";
static int enable(const RULE *rule, int makeList) {
  int r = NO_PAGES, first = 1;
  for (int i = 0; rule[i].line; i++) {
    if (rule[i].also) continue;
    r = work(rule[i].line, rule[i].choice, makeList && first); first = 0; used = rule[i].line;
    if (r == NO_LINE || r == NO_PAGES) continue;
    if (r != DONE && r != ALREADY) return r;
    for (int k = i + 1; rule[k].line && rule[k].also; k++) {               /* the lines that belong to it */
      int r2 = work(rule[k].line, rule[k].choice, 0);
      if (r2 != DONE && r2 != ALREADY) { used = rule[k].line; return r2; }
      if (r2 == DONE) r = DONE;
    }
    return r;
  }
  return r;
}

static const char *why(int r) {
  switch (r) {
    case NO_PAGES: return "This BIOS does not show its setup pages to programs.";
    case NO_LINE: return "No known network boot setting was found in this BIOS. bios-settings.txt on the stick lists its settings.";
    case TWO_LINES: return "Two different settings have this name.";
    case NO_STORE: return "The BIOS does not say where this setting is stored.";
    case NO_CHOICE: return "This line has no choice called Enabled.";
    case NO_READ: return "The stored settings could not be read.";
    case ODD_VALUE: return "The stored value does not fit this setting.";
    case NO_BACKUP: return "The old settings could not be saved on the stick (is it write-protected or full?).";
    case NO_WRITE: return "This BIOS does not allow programs to change its settings.";
    case NOT_KEPT: return "The BIOS did not keep the change.";
  }
  return "";
}

static void start(H image, SYS *s) {
  void *img = NULLP, *vol = NULLP;
  sys = s; bs = s->bs; rt = s->rt; bs->Watchdog(0, 0, 0, NULLP);
  logt.p = get(logt.max = 1 << 16); list.p = get(list.max = 4 << 20);
  if (!ERR(bs->HandleProto(image, &G_IMAGE, &img)) && !ERR(bs->HandleProto(*(H *)((u8 *)img + 24), &G_FS, &vol))) ((VOL *)vol)->Open(vol, &root);
  void *a = NULLP, *b = NULLP; bs->Locate(&G_HIIDB, NULLP, &a); bs->Locate(&G_HIISTR, NULLP, &b); db = a; hs = b;
}

/* ---- boot order: put the network entry first ---- */
static const GUID G_GLOBAL = {0x8be4df61, 0x93ca, 0x11d2, {0xaa, 0x0d, 0x00, 0xe0, 0x98, 0x03, 0x2b, 0x8c}};
static const CH V_ORDER[] = {'B', 'o', 'o', 't', 'O', 'r', 'd', 'e', 'r', 0}, V_CUR[] = {'B', 'o', 'o', 't', 'C', 'u', 'r', 'r', 'e', 'n', 't', 0},
  V_NEXT[] = {'B', 'o', 'o', 't', 'N', 'e', 'x', 't', 0};
static CH bootDesc[64];
static int has(const CH *s, const char *w) { for (; *s; s++) { int i = 0; while (w[i] && (s[i] | 32) == (w[i] | 32)) i++; if (!w[i]) return 1; } return 0; }
/* 1 = legacy network entry, 2 = UEFI IPv4 network entry, 0 = anything else */
static int netKind(u16 num) {
  CH name[9] = {'B', 'o', 'o', 't', 0, 0, 0, 0, 0}; static u8 b[2048]; u64 z = sizeof b;
  for (int i = 0; i < 4; i++) name[4 + i] = (CH)"0123456789ABCDEF"[num >> (12 - 4 * i) & 15];
  bootDesc[0] = 0;
  if (ERR(rt->GetVar(name, &G_GLOBAL, NULLP, &z, b)) || z < 8) return 0;
  u64 d = 6, k = 0; while (d + 1 < z && (b[d] | b[d + 1])) { if (k < 63) bootDesc[k++] = r16(b + d); d += 2; } bootDesc[k] = 0; d += 2;
  u64 end = d + r16(b + 4); if (end > z) end = z;
  int mac = 0, v4 = 0, other = 0, legacy = 0;
  for (u64 p = d; p + 4 <= end; ) {
    u8 t = b[p], st = b[p + 1]; u16 l = r16(b + p + 2); if (l < 4 || p + l > end || t == 0x7f) break;
    if (t == 5 && st == 1 && l >= 8) { u16 dt = r16(b + p + 4); if (dt == 6 || (dt == 0x80 && (has(bootDesc, "PXE") || has(bootDesc, "Network") || has(bootDesc, "LAN")))) legacy = 1; }
    if (t == 3 && st == 11) mac = 1;
    if (t == 3 && st == 12) v4 = 1;
    if (t == 3 && (st == 13 || st == 24)) other = 1;                      /* IPv6 or HTTP boot: not this */
    p += l;
  }
  return legacy ? 1 : mac && v4 && !other ? 2 : 0;
}
enum { ORD_ALREADY = 1, ORD_DONE, ORD_NONE, ORD_FAIL };
static int orderNet(int want) {
  static u16 o[256], n[256], kind[256]; u64 z = sizeof o; u32 attr = 0;
  if (ERR(rt->GetVar(V_ORDER, &G_GLOBAL, &attr, &z, o)) || z < 2) return ORD_NONE;
  int c = (int)(z / 2), anyLegacy = 0, k = 0;
  put(&logt, "Boot order before:");
  for (int i = 0; i < c; i++) { kind[i] = (u16)netKind(o[i]); anyLegacy |= kind[i] == 1; put(&logt, " %x(%s)", (u64)o[i], bootDesc); }
  put(&logt, "\r\n");
  int type = want == NET_LEGACY ? 1 : want == NET_UEFI ? 2 : anyLegacy ? 1 : 2;
  for (int i = 0; i < c; i++) if (kind[i] == type) n[k++] = o[i];
  if (!k) return ORD_NONE;
  netKind(n[0]); say("Network boot entry: %s\n", bootDesc);
  if (kind[0] == type) return ORD_ALREADY;
  for (int i = 0; i < c; i++) if (kind[i] != type) n[k++] = o[i];
  if (ERR(rt->SetVar(V_ORDER, &G_GLOBAL, attr ? attr : 7, z, n))) return ORD_FAIL;
  static u16 back[256]; u64 z2 = sizeof back;
  if (ERR(rt->GetVar(V_ORDER, &G_GLOBAL, NULLP, &z2, back)) || z2 != z || !same(back, n, z)) return ORD_FAIL;
  put(&logt, "Boot order after:"); for (int i = 0; i < c; i++) put(&logt, " %x", (u64)n[i]); put(&logt, "\r\n");
  return ORD_DONE;
}
/* start this stick once more after the restart, so it can do the boot order too */
static int againNext(void) { u16 cur; u64 z = 2; return !ERR(rt->GetVar(V_CUR, &G_GLOBAL, NULLP, &z, &cur)) && !ERR(rt->SetVar(V_NEXT, &G_GLOBAL, 7, 2, &cur)); }

#ifndef SELFTEST
ST EfiMain(H image, SYS *s) {
  static const CH listName[] = {'b', 'i', 'o', 's', '-', 's', 'e', 't', 't', 'i', 'n', 'g', 's', '.', 't', 'x', 't', 0};
  static const CH logName[] = {'e', 'n', 'a', 'b', 'l', 'e', '-', 'p', 'x', 'e', '-', 'l', 'o', 'g', '.', 't', 'x', 't', 0};
  start(image, s); s->Out->Clear(s->Out); s->Out->Attr(s->Out, 0x0F);
  TIME t = {0}; rt->GetTime(&t, NULLP);
  say("\n  Switch on network boot\n\n");
  put(&logt, "%d-%d-%d %d:%d  BIOS: %s\r\n", (u64)t.Year, (u64)t.Month, (u64)t.Day, (u64)t.Hour, (u64)t.Minute, s->Vendor);
  readModel();
  say("  PC model: %a\n\n", model[0] ? model : "(unknown)");
  int r = db && hs ? enable(ruleFor(model), 1) : NO_PAGES;
  if (list.n) save(listName, list.p, list.n, 2);
  { static const CH varName[] = {'b', 'i', 'o', 's', '-', 'v', 'a', 'r', 'i', 'a', 'b', 'l', 'e', 's', '.', 't', 'x', 't', 0};
    TXT v = {get(1 << 20), 0, 1 << 20}; CH nm[128]; GUID g; u64 n; memset(nm, 0, sizeof nm);
    for (int k = 0; k < 4000; k++) { n = sizeof nm; if (ERR(rt->NextVar(&n, nm, &g))) break; u64 z = 0; rt->GetVar(nm, &g, NULLP, &z, NULLP);
      put(&v, "%s  {%x-%x-%x-%x%x}  %d bytes\r\n", nm, (u64)g.a, (u64)g.b, (u64)g.c, (u64)g.d[0], (u64)g.d[1], z); }
    if (v.n) save(varName, v.p, v.n, 2); }
  int wait = 0;
  if (r == DONE) {
    s->Out->Attr(s->Out, 0x0A); say("\n  Step 1 of 2 DONE. Network boot (%a) is now ENABLED.\n", used);
    say(againNext() ? "  Restarting in 5 seconds. Leave the stick in: it runs once more for step 2.\n\n"
                    : "  Restarting in 5 seconds. Then start from the stick once more for step 2 (boot order).\n\n");
  } else if (r == ALREADY) {
    int o = orderNet(netFor(model));
    if (o == ORD_DONE) { s->Out->Attr(s->Out, 0x0A); say("\n  Step 2 of 2 DONE. Network boot is now FIRST in the boot order.\n  PULL OUT THE STICK. Restarting in 5 seconds.\n\n"); }
    else if (o == ORD_ALREADY) { s->Out->Attr(s->Out, 0x0A); say("\n  All done: network boot is enabled and FIRST in the boot order.\n  PULL OUT THE STICK. Restarting in 5 seconds.\n\n"); }
    else if (o == ORD_NONE) { wait = 1; s->Out->Attr(s->Out, 0x0E); say("\n  Network boot is ENABLED, but its entry is not in the boot list yet.\n  Check the LAN cable, restart once, then start from the stick again.\n  Press any key to restart.\n\n"); }
    else { wait = 1; s->Out->Attr(s->Out, 0x0C); say("\n  Network boot is ENABLED, but the BIOS did not keep the new boot order.\n  Set Boot Option #1 by hand. Take a photo of this screen. Press any key to restart.\n\n"); }
  } else { wait = 1; s->Out->Attr(s->Out, 0x0C); say("\n  STOPPED. Nothing is switched on.\n  %a\n\n  Take a photo of this screen. Press any key to restart.\n\n", why(r)); }
  save(logName, logt.p, logt.n, 1);
  if (!wait) bs->Stall(5000000);
  else { u64 i; H w = s->In->Wait; s->In->Reset(s->In, 0); bs->WaitEvent(1, &w, &i); }
  rt->ResetSystem(0, 0, 0, NULLP);
  return NOT_FOUND;
}
#else
/* ---- test version: registers made-up setup pages, then checks every outcome ---- */
static u8 *w; static u8 strs[8192]; static u64 sn; static u16 sid;
static void b8(u64 v) { *w++ = (u8)v; } static void b16(u64 v) { b8(v); b8(v >> 8); }
static u16 S(const char *t) { strs[sn++] = 0x14; for (;; t++) { strs[sn++] = (u8)*t; strs[sn++] = 0; if (!*t) break; } return ++sid; }
static void var(u16 id, const GUID *g, u16 size, const char *n, int efi) {
  int l = 0; while (n[l]) l++;
  if (efi) { b8(0x26); b8(27 + l); b16(id); memcpy(w, g, 16); w += 16; b16(7); b16(0); b16(size); }
  else { b8(0x24); b8(23 + l); memcpy(w, g, 16); w += 16; b16(id); b16(size); }
  while (*n) b8((u8)*n++); b8(0);
}
static void line(const char *n, u16 store, u16 off, int width, const char *o0, int v0, const char *o1, int v1) {
  b8(0x05); b8(0x80 | 17); b16(S(n)); b16(1); b16(sid); b16(store); b16(off); b8(0); b8(width == 2 ? 1 : 0); b8(0); b8(1); b8(0);
  b8(0x0a); b8(0x82); b8(0x46); b8(2); b8(0x29); b8(2);                      /* a nested condition, as real BIOSes have */
  const char *o[2] = {o0, o1}; int v[2] = {v0, v1};
  for (int i = 0; i < 2; i++) { b8(9); b8(width == 2 ? 8 : 7); b16(S(o[i])); b8(0); b8(width == 2 ? 1 : 0); width == 2 ? b16((u64)v[i]) : b8((u64)v[i]); }
  b8(0x29); b8(2);
}
static ST refuse(const CH *n, const GUID *g, u32 a, u64 z, const void *d) { (void)n; (void)g; (void)a; (void)z; (void)d; return E(8); }
static ST lie(const CH *n, const GUID *g, u32 a, u64 z, const void *d) { (void)n; (void)g; (void)a; (void)z; (void)d; return 0; }

ST EfiMain(H image, SYS *s) {
  static const GUID g = {0xec87d643, 0xeba4, 0x4bb5, {0xa1, 0xe5, 0x3f, 0x3e, 0x36, 0xb2, 0x0d, 0xa9}};
  static const CH setup[] = {'S', 'e', 't', 'u', 'p', 0}; static u8 pk[8192], ref[600], got[600]; H h; int bad = 0;
  start(image, s); static RT copy; memcpy(&copy, rt, sizeof copy); rt = &copy;
  u8 *forms = pk + 20; w = forms + 4; S("English"); S("help");
  b8(0x0e); b8(0x80 | 24); memcpy(w, &g, 16); w += 16; b16(S("Setup")); b16(1); b8(0); b8(0);
  var(1, &g, 600, "Setup", 0); var(2, &g, 600, "Setup", 1);
  b8(1); b8(0x86); b16(1); b16(S("PCH-IO Configuration"));
  line("Onboard LAN1 Controller", 1, 0x100, 1, "Disabled", 0, "Enabled", 1);
  line("  LAN PXE  Boot ", 1, 0x101, 1, "Disabled", 0, "Enabled", 1);
  line("LAN PXE boot", 2, 0x101, 1, "Disabled", 0, "Enabled", 1);            /* same place listed twice: fine */
  line("LAN PXE boot policy", 1, 0x102, 1, "Disabled", 0, "Enabled", 1);     /* similar name: must be left alone */
  line("Twice", 1, 0x110, 1, "Disabled", 0, "Enabled", 1); line("Twice", 1, 0x111, 1, "Disabled", 0, "Enabled", 1);
  line("No such choice", 1, 0x112, 1, "Off", 0, "On", 1);
  line("Odd value", 1, 0x113, 1, "Disabled", 0, "Enabled", 1);
  line("Out of range", 1, 0x400, 1, "Disabled", 0, "Enabled", 1);
  line("No store", 9, 0x114, 1, "Disabled", 0, "Enabled", 1);
  line("Wide", 1, 0x120, 2, "Disabled", 0x10, "Enabled", 0x1234);
  b8(0x29); b8(2); b8(0x29); b8(2);
  u32 fl = (u32)(w - forms); forms[0] = (u8)fl; forms[1] = (u8)(fl >> 8); forms[3] = 2;
  u8 *sp = w; u32 sl = (u32)(52 + sn + 1); b16(sl); b8(0); b8(4); b16(52); b16(0); b16(52); b16(0); w += 32; b16(1);
  memcpy(w, "en-US", 6); w += 6; memcpy(w, strs, sn); w += sn; b8(0); (void)sp;
  b16(4); b8(0); b8(0xdf); memcpy(pk, &g, 16); u32 pl = (u32)(w - pk); pk[16] = (u8)pl; pk[17] = (u8)(pl >> 8);
  say("\nregister test pages: %x\n", db->New(db, pk, NULLP, &h));

  for (int i = 0; i < 600; i++) ref[i] = (u8)(i * 7 + 3);
  ref[0x100] = 1; ref[0x101] = ref[0x102] = ref[0x110] = ref[0x111] = ref[0x112] = ref[0x114] = 0; ref[0x113] = 77; ref[0x120] = 0x10; ref[0x121] = 0;
  s->rt->SetVar(setup, &g, 7, 600, ref);
  struct { const char *n; int want, off, w; u64 v; int mode; } T[] = {
    {"Not there", NO_LINE, 0, 0, 0, 0}, {"Twice", TWO_LINES, 0, 0, 0, 0}, {"No such choice", NO_CHOICE, 0, 0, 0, 0}, {"Odd value", ODD_VALUE, 0, 0, 0, 0},
    {"Out of range", NO_READ, 0, 0, 0, 0}, {"No store", NO_STORE, 0, 0, 0, 0}, {"LAN PXE boot", NO_WRITE, 0, 0, 0, 1}, {"LAN PXE boot", NOT_KEPT, 0, 0, 0, 2},
    {"LAN PXE boot", NO_BACKUP, 0, 0, 0, 3}, {"LAN PXE boot", DONE, 0x101, 1, 1, 0}, {"LAN PXE boot", ALREADY, 0, 0, 0, 0}, {"Wide", DONE, 0x120, 2, 0x1234, 0}};
  for (u64 i = 0; i < sizeof T / sizeof *T; i++) {
    FILE_ *keep = root; rt->SetVar = T[i].mode == 1 ? refuse : T[i].mode == 2 ? lie : s->rt->SetVar; if (T[i].mode == 3) root = NULLP;
    int r = work(T[i].n, "Enabled", 0); root = keep;
    for (int k = 0; k < T[i].w; k++) ref[T[i].off + k] = (u8)(T[i].v >> 8 * k);
    u64 z = 600; u32 at = 0; s->rt->GetVar(setup, &g, &at, &z, got);
    int ok = r == T[i].want && z == 600 && at == 7 && same(ref, got, 600); bad += !ok;
    say("%a  %a -> %d (expected %d), other settings untouched: %a\n", ok ? "PASS" : "FAIL", T[i].n, (u64)r, (u64)T[i].want, same(ref, got, 600) ? "yes" : "NO");
  }
  /* the BIOS's own copy in memory: a page group that is NOT registered, found through a HiiDB variable */
  static u8 pk2[4096]; static const CH hdb[] = {'H', 'i', 'i', 'D', 'B', 0};
  static const GUID gBad = {0x11111111, 1, 1, {1, 1, 1, 1, 1, 1, 1, 1}}, gGood = {0x22222222, 2, 2, {2, 2, 2, 2, 2, 2, 2, 2}};
  sn = 0; sid = 0; forms = pk2 + 20; w = forms + 4; S("English"); S("help");
  b8(0x0e); b8(0x80 | 24); memcpy(w, &g, 16); w += 16; b16(S("Setup")); b16(1); b8(0); b8(0);
  var(5, &g, 600, "Setup", 0);
  b8(1); b8(0x86); b16(1); b16(S("Chipset"));
  line("Copy line", 5, 0x130, 1, "Disabled", 0, "Enabled", 1);
  line("Copy policy", 5, 0x131, 1, "Do not launch", 0, "Legacy", 2);
  line("Copy stack", 5, 0x132, 1, "Disabled", 0, "Enabled", 1);
  line("Copy ipv4", 5, 0x133, 1, "Disabled", 0, "Enabled", 1);
  b8(0x29); b8(2); b8(0x29); b8(2);
  fl = (u32)(w - forms); forms[0] = (u8)fl; forms[1] = (u8)(fl >> 8); forms[3] = 2;
  sl = (u32)(52 + sn + 1); b16(sl); b8(0); b8(4); b16(52); b16(0); b16(52); b16(0); w += 32; b16(1);
  memcpy(w, "en-US", 6); w += 6; memcpy(w, strs, sn); w += sn; b8(0);
  b16(4); b8(0); b8(0xdf); memcpy(pk2, &g, 16); pl = (u32)(w - pk2); pk2[16] = (u8)pl; pk2[17] = (u8)(pl >> 8);
  u32 bad1[2] = {0x10000, 0xFEC00000}, good[2] = {pl, (u32)(u64)pk2};                 /* {size, address} */
  s->rt->SetVar(hdb, &gBad, 7, 8, bad1); s->rt->SetVar(hdb, &gGood, 7, 8, good);
  ref[0x130] = 0; s->rt->SetVar(setup, &g, 7, 600, ref);
  int r = work("Copy line", "Enabled", 0); ref[0x130] = 1;
  { u64 z = 600; s->rt->GetVar(setup, &g, NULLP, &z, got); int ok = r == DONE && same(ref, got, 600) && same(src, "BIOS copy", 10); bad += !ok;
    say("%a  line only in the BIOS copy -> %d via %a, other settings untouched: %a\n", ok ? "PASS" : "FAIL", (u64)r, src, same(ref, got, 600) ? "yes" : "NO"); }
  r = work("LAN PXE boot", "Enabled", 0);
  { int ok = r == ALREADY && same(src, "live setup pages", 17); bad += !ok; say("%a  live pages still used first -> %d via %a\n", ok ? "PASS" : "FAIL", (u64)r, src); }
  { static const RULE k[] = {{"Not on this board", "Enabled", 0}, {"Copy stack", "Enabled", 0}, {"Copy ipv4", "Enabled", 1}, {"Copy policy", "Legacy only|Legacy", 0}, {0, 0, 0}};
    ref[0x131] = 0; ref[0x132] = 0; ref[0x133] = 0; s->rt->SetVar(setup, &g, 7, 600, ref);
    r = enable(k, 0); ref[0x132] = 1; ref[0x133] = 1; u64 z = 600; s->rt->GetVar(setup, &g, NULLP, &z, got);
    int ok = r == DONE && same(ref, got, 600); bad += !ok;
    say("%a  rule with an 'also' line: both set, the later rule left alone -> %d, others untouched: %a\n", ok ? "PASS" : "FAIL", (u64)r, same(ref, got, 600) ? "yes" : "NO");
    static const RULE k2[] = {{"Not on this board", "Enabled", 0}, {"Copy policy", "Legacy only|Legacy", 0}, {0, 0, 0}};
    r = enable(k2, 0); ref[0x131] = 2; z = 600; s->rt->GetVar(setup, &g, NULLP, &z, got);
    ok = r == DONE && same(ref, got, 600) && same(used, "Copy policy", 12); bad += !ok;
    say("%a  second line of a rule, choice 'Legacy' -> %d via %a, others untouched: %a\n", ok ? "PASS" : "FAIL", (u64)r, used, same(ref, got, 600) ? "yes" : "NO");
    ok = ruleFor("M600se-M700se") == M600 && ruleFor("J6412") == J6412 && ruleFor("J6412X") == OTHER && ruleFor("") == OTHER && !M600[1].line; bad += !ok;
    say("%a  model rules: M600se-M700se changes only LAN PXE boot, J6412 its own, others the general list\n", ok ? "PASS" : "FAIL");
    readModel(); say("      model read from this PC: '%a'\n", model); }
  { /* boot order: a legacy PXE entry, a disk, a UEFI IPv4 entry, a UEFI IPv6 entry */
    static u8 e[4][160]; static const CH nm[4][9] = {{'B','o','o','t','1','0','0','0',0}, {'B','o','o','t','1','0','0','1',0}, {'B','o','o','t','1','0','0','2',0}, {'B','o','o','t','1','0','0','3',0}};
    const char *ds[4] = {"Realtek PXE B01 D00", "P1: EVM25/512GB", "UEFI: PXE IPv4 Realtek", "UEFI: PXE IPv6 Realtek"}; u64 sz[4];
    for (int i = 0; i < 4; i++) { u8 *p = e[i]; p[0] = 1; int d = 6; for (const char *c = ds[i]; *c; c++) { p[d] = (u8)*c; d += 2; } d += 2; int s0 = d;
      if (i == 0) { u8 n2[] = {5, 1, 12, 0, 0x80, 0, 0, 0, 'P', 'X', 'E', 0}; memcpy(p + d, n2, 12); d += 12; }
      if (i == 1) { u8 n2[] = {5, 1, 12, 0, 2, 0, 0, 0, 'H', 'D', 'D', 0}; memcpy(p + d, n2, 12); d += 12; }
      if (i >= 2) { u8 m[] = {3, 11, 37, 0}; memcpy(p + d, m, 4); d += 37; u8 ip[] = {3, (u8)(i == 2 ? 12 : 13), (u8)(i == 2 ? 27 : 60), 0}; memcpy(p + d, ip, 4); d += i == 2 ? 27 : 60; }
      p[d] = 0x7f; p[d + 1] = 0xff; p[d + 2] = 4; d += 4; p[4] = (u8)(d - s0); sz[i] = d; s->rt->SetVar(nm[i], &G_GLOBAL, 7, sz[i], p); }
    struct { int want; u16 in[4]; u16 out[4]; int res; } B[] = {
      {NET_LEGACY, {0x1001, 0x1002, 0x1000, 0x1003}, {0x1000, 0x1001, 0x1002, 0x1003}, ORD_DONE},
      {NET_LEGACY, {0x1000, 0x1001, 0x1002, 0x1003}, {0x1000, 0x1001, 0x1002, 0x1003}, ORD_ALREADY},
      {NET_UEFI, {0x1001, 0x1000, 0x1003, 0x1002}, {0x1002, 0x1001, 0x1000, 0x1003}, ORD_DONE},
      {NET_ANY, {0x1001, 0x1002, 0x1003, 0x1000}, {0x1000, 0x1001, 0x1002, 0x1003}, ORD_DONE},
      {NET_LEGACY, {0x1001, 0x1002, 0x1003, 0x1001}, {0x1001, 0x1002, 0x1003, 0x1001}, ORD_NONE}};
    for (u64 i = 0; i < sizeof B / sizeof *B; i++) {
      s->rt->SetVar(V_ORDER, &G_GLOBAL, 7, 8, B[i].in); int o = orderNet(B[i].want); u16 now[4] = {0}; u64 z = 8; s->rt->GetVar(V_ORDER, &G_GLOBAL, NULLP, &z, now);
      int ok = o == B[i].res && same(now, B[i].out, 8); bad += !ok;
      say("%a  boot order case %d -> %d, order now %x %x %x %x\n", ok ? "PASS" : "FAIL", i + 1, (u64)o, (u64)now[0], (u64)now[1], (u64)now[2], (u64)now[3]); }
    u16 cur = 0, nx = 0; u64 z = 2; s->rt->GetVar(V_CUR, &G_GLOBAL, NULLP, &z, &cur); int a = againNext(); z = 2; s->rt->GetVar(V_NEXT, &G_GLOBAL, NULLP, &z, &nx);
    int ok = a && nx == cur; bad += !ok; say("%a  run the stick once more: BootNext %x = BootCurrent %x\n", ok ? "PASS" : "FAIL", (u64)nx, (u64)cur);
    ok = netFor("M600se-M700se") == NET_LEGACY && netFor("J6412") == NET_UEFI && netFor("x") == NET_ANY; bad += !ok;
    say("%a  network entry per model: M600se legacy, J6412 UEFI IPv4, others either\n", ok ? "PASS" : "FAIL"); }
  r = work("Not there", "Enabled", 1); (void)r;
  static const CH ln[] = {'t', 'e', 's', 't', '-', 'l', 'i', 's', 't', '.', 't', 'x', 't', 0};
  int sv = save(ln, list.p, list.n, 2);
  say("lines read from this BIOS: %d, list %d bytes, saved %d\nRESULT: %a\n", nlines, list.n, (u64)sv, bad ? "FAILED" : "ALL PASSED");
  s->rt->ResetSystem(2, 0, 0, NULLP); return 0;
}
#endif
