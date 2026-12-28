/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 The Chamesle Project */
/* mag: the package manager, one C file on c.h. it installs prebuilt packages from apk repos, and builds
 * CRUX ports: the repos are listed in /etc/mag/repos, their keys are in /etc/mag/keys. it does its own gzip,
 * tar, rsa and ed25519, so all it needs from the system is a download command, and bash for ports */
#if defined(MAG_EFI) || defined(MAG_BIOS) || defined(MAG_BOOTTEST)
#define MAG_BOOT    /* only mag-boot, at the end, and the zstd it shares */
#endif
#ifdef MAG_BOOT
#ifdef MAG_EFI
#include "efi.h"
#endif
#ifdef MAG_BOOTTEST
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#else
typedef unsigned char uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int uint32_t;
typedef unsigned long long uint64_t;
typedef __SIZE_TYPE__ size_t;
#define NULL ((void *)0)
/* clang calls these for struct copies and clears */
void *memset(void *d, int c, size_t n) { void *r = d; __asm__ volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory"); return r; }
void *memcpy(void *d, const void *s, size_t n) { void *r = d; __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) :: "memory"); return r; }
int memcmp(const void *a, const void *b, size_t n) { const unsigned char *p = a, *q = b; for (; n--; p++, q++) if (*p != *q) return *p - *q; return 0; }
#endif
#endif
#ifndef MAG_BOOT
#if (defined(__x86_64__) || defined(__i386__)) && !defined(LIBC)
#include "c.h"
#else
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netdb.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#endif

#define VERSION "0.9.1"

static const char *prog = "mag";
static const char *root = "";                   /* MAG_ROOT without the trailing slash, "" is / */
#ifdef __FreeBSD__
#endif
static const char *arch;
static int dry, force, yes;

static void say(const char *fmt, ...)
{
    va_list ap;
    fflush(stdout);
    fprintf(stderr, "%s: ", prog);
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
}
static __attribute__((noreturn)) void die(const char *fmt, ...)
{
    va_list ap;
    fflush(stdout);
    fprintf(stderr, "%s: ", prog);
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

static void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) die("out of memory"); return p; }
static void *xrealloc(void *p, size_t n) { p = realloc(p, n ? n : 1); if (!p) die("out of memory"); return p; }
static char *xstrdup(const char *s) { return strcpy(xmalloc(strlen(s) + 1), s); }
static char *xstrndup(const char *s, size_t n) { char *d = strndup(s, n); if (!d) die("out of memory"); return d; }

static char *fmt(const char *f, ...)
{
    char buf[8192];
    va_list ap;
    va_start(ap, f); vsnprintf(buf, sizeof buf, f, ap); va_end(ap);
    return xstrdup(buf);
}

struct list { char **v; int n, cap; };

static void push(struct list *l, char *s)
{
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 16; l->v = xrealloc(l->v, l->cap * sizeof *l->v); }
    l->v[l->n++] = s;
}
static int has(const struct list *l, const char *s)
{
    int i;
    for (i = 0; i < l->n; i++) if (!strcmp(l->v[i], s)) return 1;
    return 0;
}
static void list_free(struct list *l)
{
    int i;
    for (i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    memset(l, 0, sizeof *l);
}
static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
/* the same strings in order, for has_sorted; only .v is its own */
static struct list sorted_of(const struct list *l)
{
    struct list s = *l;
    s.v = NULL;
    if (l->n) { s.v = xmalloc(l->n * sizeof *s.v); memcpy(s.v, l->v, l->n * sizeof *s.v); qsort(s.v, s.n, sizeof *s.v, cmp_str); }
    return s;
}
static int has_sorted(const struct list *l, const char *s) { return l->n && bsearch(&s, l->v, l->n, sizeof *l->v, cmp_str); }

/* the words of s, split on spaces */
static struct list words(const char *s)
{
    struct list l = { 0 };
    while (s && *s) {
        size_t n;
        while (*s == ' ' || *s == '\t' || *s == '\n') s++;
        n = strcspn(s, " \t\n");
        if (n) push(&l, xstrndup(s, n));
        s += n;
    }
    return l;
}

static char *slurp(const char *path, size_t *len)
{
    int fd = open(path, O_RDONLY);
    size_t n = 0, cap = 4096;
    char *b;
    ssize_t r;
    if (fd < 0) return NULL;
    b = xmalloc(cap);
    while ((r = read(fd, b + n, cap - n - 1)) > 0) {
        n += r;
        if (n + 1 >= cap) { cap *= 2; b = xrealloc(b, cap); }
    }
    close(fd);
    b[n] = 0;
    if (len) *len = n;
    return b;
}

static int mkpath(const char *path, mode_t mode)
{
    char *p = xstrdup(path), *s;
    for (s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        mkdir(p, mode);
        *s = '/';
    }
    if (mkdir(p, mode) < 0 && errno != EEXIST) { free(p); return -1; }
    free(p);
    return 0;
}

static void mkparent(const char *path)
{
    char *d = xstrdup(path), *s = strrchr(d, '/');
    struct stat st;
    if (s && s != d) { *s = 0; if (stat(d, &st) < 0 || !S_ISDIR(st.st_mode)) mkpath(d, 0755); }
    free(d);
}

static int exists(const char *p) { struct stat st; return lstat(p, &st) == 0; }

static int wait_for(pid_t pid)
{
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return (st & 0x7f) ? 128 + (st & 0x7f) : (st >> 8) & 255;
}

static int run(char *const argv[])
{
    pid_t pid;
    fflush(stdout);
    pid = fork();
    if (pid < 0) die("cannot fork");
    if (!pid) {
        execvp(argv[0], argv);
        fprintf(stderr, "%s: %s: %s\n", prog, argv[0], strerror(errno));
        _exit(127);
    }
    return wait_for(pid);
}

static void rmtree(const char *path)
{
    char *av[] = { "rm", "-rf", (char *)path, NULL };
    run(av);
}

/* ---- sha1 and sha256 ---- */

static const unsigned k256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
    0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
    0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
    0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
    0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(unsigned *h, const unsigned char *p)
{
    unsigned w[64], v[8];
    int i;
    for (i = 0; i < 16; i++) w[i] = (unsigned)p[i * 4] << 24 | p[i * 4 + 1] << 16 | p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (i = 16; i < 64; i++) {
        unsigned s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    memcpy(v, h, sizeof v);
    for (i = 0; i < 64; i++) {
        unsigned t1 = v[7] + (ROR(v[4], 6) ^ ROR(v[4], 11) ^ ROR(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k256[i] + w[i];
        unsigned t2 = (ROR(v[0], 2) ^ ROR(v[0], 13) ^ ROR(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        v[7] = v[6]; v[6] = v[5]; v[5] = v[4]; v[4] = v[3] + t1; v[3] = v[2]; v[2] = v[1]; v[1] = v[0]; v[0] = t1 + t2;
    }
    for (i = 0; i < 8; i++) h[i] += v[i];
}

static void sha1_block(unsigned *h, const unsigned char *p)
{
    unsigned w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], t;
    int i;
    for (i = 0; i < 16; i++) w[i] = (unsigned)p[i * 4] << 24 | p[i * 4 + 1] << 16 | p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (; i < 80; i++) { t = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]; w[i] = t << 1 | t >> 31; }
    for (i = 0; i < 80; i++) {
        unsigned f, k;
        if (i < 20) f = (b & c) | (~b & d), k = 0x5a827999;
        else if (i < 40) f = b ^ c ^ d, k = 0x6ed9eba1;
        else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8f1bbcdc;
        else f = b ^ c ^ d, k = 0xca62c1d6;
        t = (a << 5 | a >> 27) + f + e + k + w[i];
        e = d; d = c; c = b << 30 | b >> 2; b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

static const uint64_t k512[80] = {
    0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull, 0x3956c25bf348b538ull, 0x59f111f1b605d019ull,
    0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull, 0xd807aa98a3030242ull, 0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
    0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull, 0xc19bf174cf692694ull, 0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull,
    0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull, 0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
    0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull, 0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull,
    0x06ca6351e003826full, 0x142929670a0e6e70ull, 0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
    0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull, 0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull,
    0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull, 0xd192e819d6ef5218ull, 0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
    0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull, 0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull,
    0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull, 0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
    0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull, 0xca273eceea26619cull, 0xd186b8c721c0c207ull,
    0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull, 0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
    0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull, 0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull,
    0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull };

#define ROR64(x, n) ((x) >> (n) | (x) << (64 - (n)))

static void sha512_block(uint64_t *h, const unsigned char *p)
{
    uint64_t w[80], v[8];
    int i, j;
    for (j = 0; j < 16; j++) for (w[j] = 0, i = 0; i < 8; i++) w[j] = w[j] << 8 | p[j * 8 + i];
    for (j = 16; j < 80; j++)
        w[j] = w[j - 16] + (ROR64(w[j - 15], 1) ^ ROR64(w[j - 15], 8) ^ w[j - 15] >> 7) + w[j - 7] + (ROR64(w[j - 2], 19) ^ ROR64(w[j - 2], 61) ^ w[j - 2] >> 6);
    memcpy(v, h, sizeof v);
    for (j = 0; j < 80; j++) {
        uint64_t t1 = v[7] + (ROR64(v[4], 14) ^ ROR64(v[4], 18) ^ ROR64(v[4], 41)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + k512[j] + w[j];
        uint64_t t2 = (ROR64(v[0], 28) ^ ROR64(v[0], 34) ^ ROR64(v[0], 39)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof *v);
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (j = 0; j < 8; j++) h[j] += v[j];
}

/* sha1 is 1 for sha1, 0 for sha256, 2 for sha512 */
struct hash { unsigned h[8]; uint64_t h64[8]; unsigned char b[128]; uint64_t len; int sha1; };

static void hash_init(struct hash *s, int sha1)
{
    static const unsigned i1[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
    static const unsigned i2[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    static const uint64_t i5[8] = { 0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
        0x510e527fade682d1ull, 0x9b05688c2b3e6c1full, 0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull };
    memset(s, 0, sizeof *s);
    s->sha1 = sha1;
    if (sha1 == 2) memcpy(s->h64, i5, sizeof i5);
    else memcpy(s->h, sha1 ? i1 : i2, sha1 ? sizeof i1 : sizeof i2);
}

static void hash_block(struct hash *s, const unsigned char *p)
{
    if (s->sha1 == 2) sha512_block(s->h64, p); else if (s->sha1) sha1_block(s->h, p); else sha256_block(s->h, p);
}

static void hash_add(struct hash *s, const void *data, size_t n)
{
    const unsigned char *p = data;
    size_t bs = s->sha1 == 2 ? 128 : 64, used = s->len % bs;
    s->len += n;
    if (used) {
        size_t k = bs - used < n ? bs - used : n;
        memcpy(s->b + used, p, k);
        p += k; n -= k;
        if (used + k < bs) return;
        hash_block(s, s->b);
    }
    for (; n >= bs; p += bs, n -= bs) hash_block(s, p);
    memcpy(s->b, p, n);
}

/* the digest into out, returns its length */
static int hash_end(struct hash *s, unsigned char *out)
{
    uint64_t bits = s->len * 8;
    unsigned char c = 0x80;
    int i, big = s->sha1 == 2, w = s->sha1 == 1 ? 5 : 8;
    hash_add(s, &c, 1);
    c = 0;
    while (s->len % (big ? 128 : 64) != (big ? 112u : 56u)) hash_add(s, &c, 1);
    for (i = big ? 15 : 7; i >= 0; i--) { c = i > 7 ? 0 : bits >> (i * 8); hash_add(s, &c, 1); }
    if (big) { for (i = 0; i < 64; i++) out[i] = s->h64[i / 8] >> (56 - 8 * (i % 8)); return 64; }
    for (i = 0; i < w * 4; i++) out[i] = s->h[i / 4] >> (24 - 8 * (i % 4));
    return w * 4;
}

static char *hex(const unsigned char *d, int n)
{
    char *s = xmalloc(n * 2 + 1);
    int i;
    for (i = 0; i < n; i++) sprintf(s + i * 2, "%02x", d[i]);
    return s;
}

/* bytes from..to of a file through a hash, to = -1 for the end */
static int hash_range(int fd, off_t from, off_t to, int sha1, unsigned char *out)
{
    struct hash h;
    static unsigned char buf[65536];
    ssize_t n;
    hash_init(&h, sha1);
    lseek(fd, from, SEEK_SET);
    while (to < 0 || from < to) {
        size_t want = sizeof buf;
        if (to >= 0 && (off_t)want > to - from) want = to - from;
        if ((n = read(fd, buf, want)) <= 0) break;
        hash_add(&h, buf, n);
        from += n;
    }
    return hash_end(&h, out);
}

static char *sha256_file(const char *path)
{
    unsigned char d[32];
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    hash_range(fd, 0, -1, 0, d);
    close(fd);
    return hex(d, 32);
}

static size_t unbase64(const char *s, unsigned char *out)
{
    static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = 0;
    unsigned v = 0;
    int bits = 0;
    for (; *s && *s != '='; s++) {
        const char *p = strchr(a, *s);
        if (!p) continue;
        v = v << 6 | (p - a);
        bits += 6;
        if (bits >= 8) { bits -= 8; out[n++] = v >> bits; }
    }
    return n;
}

/* ---- gzip ---- */

struct in { int fd; unsigned char buf[65536]; size_t pos, len; off_t off, end; };

/* end: ar members stop short of eof */
static void in_open(struct in *r, int fd, off_t at) { r->fd = fd; r->pos = r->len = 0; r->off = at; r->end = 0; lseek(fd, at, SEEK_SET); }
static off_t in_tell(const struct in *r) { return r->off + r->pos; }
static int in_byte(struct in *r)
{
    if (r->pos == r->len) {
        ssize_t n;
        r->off += r->len;
        r->pos = 0;
        n = sizeof r->buf;
        if (r->end && r->end - r->off < n) n = r->end - r->off > 0 ? r->end - r->off : 0;
        n = n ? read(r->fd, r->buf, n) : 0;
        r->len = n > 0 ? n : 0;
        if (!r->len) return -1;
    }
    return r->buf[r->pos++];
}
static int in_eof(struct in *r) { if (in_byte(r) < 0) return 1; r->pos--; return 0; }

typedef void outfn(void *, const unsigned char *, size_t);

struct huff { unsigned short count[16], sym[320]; };

struct inf {
    struct in *in;
    unsigned bitbuf;
    int bitcnt, bad;
    unsigned char win[32768];
    unsigned wpos;
    outfn *out;
    void *ctx;
};

static unsigned getbits(struct inf *s, int n)
{
    unsigned v;
    while (s->bitcnt < n) {
        int c = in_byte(s->in);
        if (c < 0) { s->bad = 1; c = 0; }
        s->bitbuf |= (unsigned)c << s->bitcnt;
        s->bitcnt += 8;
    }
    v = s->bitbuf & ((1u << n) - 1);
    s->bitbuf >>= n;
    s->bitcnt -= n;
    return v;
}

static void put(struct inf *s, unsigned char c)
{
    s->win[s->wpos++] = c;
    if (s->wpos == sizeof s->win) { s->out(s->ctx, s->win, s->wpos); s->wpos = 0; }
}

static void huff_build(struct huff *h, const unsigned char *len, int n)
{
    unsigned short offs[16];
    int i, sum = 0;
    memset(h->count, 0, sizeof h->count);
    for (i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    for (i = 0; i < 16; i++) { offs[i] = sum; sum += h->count[i]; }
    for (i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = i;
}

static int huff_dec(struct inf *s, const struct huff *h)
{
    int code = 0, first = 0, index = 0, l;
    for (l = 1; l < 16; l++) {
        int c = h->count[l];
        code |= getbits(s, 1);
        if (code - c < first) return h->sym[index + code - first];
        index += c;
        first = (first + c) << 1;
        code <<= 1;
    }
    s->bad = 1;
    return 256;
}

static const unsigned short lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const unsigned char lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const unsigned short dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
    4097, 6145, 8193, 12289, 16385, 24577 };
static const unsigned char dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static void codes(struct inf *s, const struct huff *lh, const struct huff *dh)
{
    while (!s->bad) {
        int sym = huff_dec(s, lh), d;
        unsigned len, dist;
        if (sym < 256) { put(s, sym); continue; }
        if (sym == 256) return;
        sym -= 257;
        if (sym >= 29) { s->bad = 1; return; }
        len = lbase[sym] + getbits(s, lext[sym]);
        d = huff_dec(s, dh);
        if (d >= 30) { s->bad = 1; return; }
        dist = dbase[d] + getbits(s, dext[d]);
        while (len--) put(s, s->win[(s->wpos - dist) & 32767]);
    }
}

static void dynamic(struct inf *s)
{
    static const unsigned char ord[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    unsigned char len[320];
    struct huff lh, dh;
    int nl = getbits(s, 5) + 257, nd = getbits(s, 5) + 1, nc = getbits(s, 4) + 4, i;
    memset(len, 0, sizeof len);
    for (i = 0; i < nc; i++) len[ord[i]] = getbits(s, 3);
    huff_build(&lh, len, 19);
    for (i = 0; i < nl + nd && !s->bad; ) {
        int sym = huff_dec(s, &lh), rep, v = 0;
        if (sym < 16) { len[i++] = sym; continue; }
        if (sym == 16) { if (!i) { s->bad = 1; return; } v = len[i - 1]; rep = 3 + getbits(s, 2); }
        else if (sym == 17) rep = 3 + getbits(s, 3);
        else rep = 11 + getbits(s, 7);
        if (i + rep > nl + nd) { s->bad = 1; return; }
        while (rep--) len[i++] = v;
    }
    huff_build(&lh, len, nl);
    huff_build(&dh, len + nl, nd);
    codes(s, &lh, &dh);
}

/* one gzip member from r, its bytes go to out. the crc is not checked: what gets unpacked was hashed first */
static int gunzip(struct in *r, outfn *out, void *ctx)
{
    static struct huff fixl, fixd;
    static int ready;
    struct inf *s;
    int fl, last, i, bad;
    if (!ready) {
        unsigned char l[288];
        for (i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
        huff_build(&fixl, l, 288);
        for (i = 0; i < 30; i++) l[i] = 5;
        huff_build(&fixd, l, 30);
        ready = 1;
    }
    if (in_byte(r) != 0x1f || in_byte(r) != 0x8b || in_byte(r) != 8) return -1;
    fl = in_byte(r);
    for (i = 0; i < 6; i++) in_byte(r);
    if (fl & 4) { int n = in_byte(r); n |= in_byte(r) << 8; while (n-- > 0) in_byte(r); }
    if (fl & 8) while (in_byte(r) > 0) {}
    if (fl & 16) while (in_byte(r) > 0) {}
    if (fl & 2) { in_byte(r); in_byte(r); }
    s = xmalloc(sizeof *s);
    s->in = r; s->bitbuf = 0; s->bitcnt = 0; s->bad = 0; s->wpos = 0; s->out = out; s->ctx = ctx;
    do {
        int type;
        last = getbits(s, 1);
        type = getbits(s, 2);
        if (type == 0) {
            unsigned n;
            s->bitbuf = 0; s->bitcnt = 0;
            n = in_byte(r); n |= in_byte(r) << 8;
            in_byte(r); in_byte(r);
            while (n--) { int c = in_byte(r); if (c < 0) { s->bad = 1; break; } put(s, c); }
        } else if (type == 1) codes(s, &fixl, &fixd);
        else if (type == 2) dynamic(s);
        else s->bad = 1;
    } while (!last && !s->bad);
    if (s->wpos) out(ctx, s->win, s->wpos);
    for (i = 0; i < 8; i++) in_byte(r);
    bad = s->bad;
    free(s);
    return bad ? -1 : 0;
}

#endif /* !MAG_BOOT */
/* ---- zstd ---- */

struct rb { const unsigned char *s; size_t n; long bit; };

static int rb_init(struct rb *b, const unsigned char *s, size_t n)
{
    int h;
    if (!n || !s[n - 1]) return -1;
    for (h = 7; !(s[n - 1] >> h & 1); h--) {}
    b->s = s; b->n = n; b->bit = (long)(n - 1) * 8 + h;
    return 0;
}

static uint64_t rb_peek(const struct rb *b, int k)
{
    long lo = b->bit - k;
    uint64_t w = 0;
    size_t at;
    int i, sh;
    if (!k) return 0;
    if (lo < 0) {
        uint64_t v = 0;
        long j;
        for (j = b->bit - 1; j >= lo; j--) v = v << 1 | (j >= 0 ? b->s[j >> 3] >> (j & 7) & 1 : 0);
        return v;
    }
    at = lo >> 3; sh = lo & 7;
    for (i = 0; i < 8 && at + i < b->n; i++) w |= (uint64_t)b->s[at + i] << (8 * i);
    return w >> sh & (((uint64_t)1 << k) - 1);
}

static uint64_t rb_get(struct rb *b, int k) { uint64_t v = rb_peek(b, k); b->bit -= k; return v; }

struct fse { unsigned char sym, nb; unsigned short base; };
struct ftab { struct fse t[512]; int al; };

static int highbit(unsigned v) { int h = -1; while (v) { v >>= 1; h++; } return h; }

static void fse_build(struct ftab *f, const short *norm, int nsym, int al)
{
    int size = 1 << al, high = size - 1, pos = 0, step = (size >> 1) + (size >> 3) + 3, s, i;
    unsigned short next[64];
    f->al = al;
    for (s = 0; s < nsym; s++) if (norm[s] == -1) f->t[high--].sym = s;
    for (s = 0; s < nsym; s++)
        for (i = 0; i < norm[s]; i++) {
            f->t[pos].sym = s;
            do pos = (pos + step) & (size - 1); while (pos > high);
        }
    for (s = 0; s < nsym; s++) next[s] = norm[s] == -1 ? 1 : norm[s];
    for (i = 0; i < size; i++) {
        unsigned n = next[f->t[i].sym]++;
        f->t[i].nb = al - highbit(n);
        f->t[i].base = (n << f->t[i].nb) - size;
    }
}

static void fse_rle(struct ftab *f, int sym) { f->al = 0; f->t[0].sym = sym; f->t[0].nb = 0; f->t[0].base = 0; }

/* a table description, read forward; the bytes it took, or -1 */
static long fse_read(struct ftab *f, const unsigned char *p, size_t n, int maxsym, int maxal)
{
    short norm[64];
    long pos = 0;
    int al, remaining, threshold, nb, sym = 0, prev0 = 0;
#define FGET(k) ((size_t)((pos + (k) + 7) >> 3) > n ? -1 : (int)((((uint32_t)p[pos >> 3] | (pos / 8 + 1 < (long)n ? (uint32_t)p[pos / 8 + 1] << 8 : 0) | (pos / 8 + 2 < (long)n ? (uint32_t)p[pos / 8 + 2] << 16 : 0)) >> (pos & 7)) & ((1u << (k)) - 1)))
    if (!n) return -1;
    al = (p[0] & 15) + 5;
    pos = 4;
    if (al > maxal) return -1;
    remaining = (1 << al) + 1; threshold = 1 << al; nb = al + 1;
    while (remaining > 1 && sym <= maxsym) {
        int max, count, v;
        if (prev0) {
            int n0 = sym;
            while ((v = FGET(2)) == 3) { n0 += 3; pos += 2; }
            if (v < 0) return -1;
            n0 += v; pos += 2;
            if (n0 > maxsym + 1) return -1;
            while (sym < n0) norm[sym++] = 0;
            if (sym > maxsym) break;
        }
        max = (2 * threshold - 1) - remaining;
        if ((v = FGET(nb)) < 0 && (v = FGET(nb - 1)) < 0) return -1;
        if ((v & (threshold - 1)) < max) { count = v & (threshold - 1); pos += nb - 1; }
        else { count = v & (2 * threshold - 1); if (count >= threshold) count -= max; pos += nb; }
        count--;
        remaining -= count < 0 ? -count : count;
        norm[sym++] = count;
        prev0 = !count;
        while (remaining < threshold) { nb--; threshold >>= 1; }
    }
#undef FGET
    if (remaining != 1 || (pos + 7) >> 3 > (long)n) return -1;
    while (sym <= maxsym) norm[sym++] = 0;
    fse_build(f, norm, maxsym + 1, al);
    return (pos + 7) >> 3;
}

struct htab { unsigned short e[2048]; int bits; };   /* sym << 8 | length */

/* a Huffman tree description: the bytes it took, or -1 */
static long huf_read(struct htab *h, const unsigned char *p, size_t n)
{
    unsigned char w[256];
    int nw = 0, i, maxbits, rank[13];
    unsigned total = 0, rest;
    long used;
    if (!n) return -1;
    if (p[0] >= 128) {
        nw = p[0] - 127;
        used = 1 + (nw + 1) / 2;
        if ((size_t)used > n) return -1;
        for (i = 0; i < nw; i++) w[i] = i & 1 ? p[1 + i / 2] & 15 : p[1 + i / 2] >> 4;
    } else {
        struct ftab f;
        struct rb b;
        long k;
        int s1, s2;
        used = 1 + p[0];
        if ((size_t)used > n || (k = fse_read(&f, p + 1, p[0], 12, 6)) < 0 || rb_init(&b, p + 1 + k, p[0] - k)) return -1;
        s1 = rb_get(&b, f.al); s2 = rb_get(&b, f.al);
        for (;;) {
            if (nw > 254) return -1;
            w[nw++] = f.t[s1].sym;
            s1 = f.t[s1].base + rb_get(&b, f.t[s1].nb);
            if (b.bit < 0) { w[nw++] = f.t[s2].sym; break; }
            if (nw > 254) return -1;
            w[nw++] = f.t[s2].sym;
            s2 = f.t[s2].base + rb_get(&b, f.t[s2].nb);
            if (b.bit < 0) { w[nw++] = f.t[s1].sym; break; }
        }
    }
    for (i = 0; i < nw; i++) { if (w[i] > 12) return -1; if (w[i]) total += 1u << (w[i] - 1); }
    if (!total || nw > 255) return -1;
    maxbits = highbit(total) + 1;
    rest = (1u << maxbits) - total;
    if (rest & (rest - 1) || maxbits > 11) return -1;
    w[nw++] = highbit(rest) + 1;
    h->bits = maxbits;
    memset(rank, 0, sizeof rank);
    for (i = 0; i < nw; i++) rank[w[i]]++;
    {
        int start = 0, c, r;
        for (r = 1; r <= maxbits; r++) { c = start; start += rank[r] << (r - 1); rank[r] = c; }
    }
    for (i = 0; i < nw; i++) {
        int len, u;
        if (!w[i]) continue;
        len = 1 << (w[i] - 1);
        for (u = rank[w[i]]; u < rank[w[i]] + len; u++) h->e[u] = i << 8 | (maxbits + 1 - w[i]);
        rank[w[i]] += len;
    }
    return used;
}

static int huf_stream(const struct htab *h, const unsigned char *p, size_t n, unsigned char *out, size_t count)
{
    struct rb b;
    size_t i;
    if (rb_init(&b, p, n)) return -1;
    for (i = 0; i < count; i++) {
        unsigned e = h->e[rb_peek(&b, h->bits)];
        out[i] = e >> 8;
        b.bit -= e & 255;
    }
    return b.bit ? -1 : 0;
}

static const short ll_def[36] = { 4, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 1, 1, 1, 1, 1, -1, -1, -1, -1 };
static const short ml_def[53] = { 1, 4, 3, 2, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1, -1, -1 };
static const short of_def[29] = { 1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, -1, -1, -1, -1, -1 };
static const unsigned ll_base[36] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 20, 22, 24, 28, 32, 40, 48, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536 };
static const unsigned char ll_bits[36] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
static const unsigned ml_base[53] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34,
    35, 37, 39, 41, 43, 47, 51, 59, 67, 83, 99, 131, 259, 515, 1027, 2051, 4099, 8195, 16387, 32771, 65539 };
static const unsigned char ml_bits[53] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };

struct zst {
    unsigned char *w, lit[131072 + 8], blk[131072 + 8];
    size_t wn, cap, win, lim;
    struct htab huf;
    struct ftab ll, of, ml;
    int hufok, llok, ofok, mlok;
    uint64_t rep[3];
};

static int z_table(struct ftab *f, int *ok, int mode, const unsigned char **p, const unsigned char *end, const short *def, int ndef, int defal, int maxsym, int maxal)
{
    long k;
    if (mode == 0) fse_build(f, def, ndef, defal);
    else if (mode == 1) { if (*p >= end || **p > maxsym) return -1; fse_rle(f, *(*p)++); }
    else if (mode == 2) { if ((k = fse_read(f, *p, end - *p, maxsym, maxal)) < 0) return -1; *p += k; }
    else if (!*ok) return -1;
    *ok = 1;
    return 0;
}

static int z_block(struct zst *z, const unsigned char *p, size_t n)
{
    const unsigned char *end = p + n;
    size_t nlit, csize = 0, i, li = 0;
    int type, sf, nseq, modes;
    if (!n) return -1;
    type = p[0] & 3; sf = p[0] >> 2 & 3;
    if (type < 2) {
        if (sf == 1) { if (n < 2) return -1; nlit = (p[0] >> 4) + (p[1] << 4); p += 2; }
        else if (sf == 3) { if (n < 3) return -1; nlit = (p[0] >> 4) + (p[1] << 4) + (p[2] << 12); p += 3; }
        else { nlit = p[0] >> 3; p++; }
        if (nlit > 131072 || (size_t)(end - p) < (type ? 1 : nlit)) return -1;
        if (type) { memset(z->lit, *p, nlit); p++; } else { memcpy(z->lit, p, nlit); p += nlit; }
    } else {
        int streams = sf ? 4 : 1;
        uint32_t h;
        if (sf < 2) { if (n < 3) return -1; h = p[0] | p[1] << 8 | p[2] << 16; nlit = h >> 4 & 0x3ff; csize = h >> 14 & 0x3ff; p += 3; }
        else if (sf == 2) { if (n < 4) return -1; h = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; nlit = h >> 4 & 0x3fff; csize = h >> 18; p += 4; }
        else { if (n < 5) return -1; h = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; nlit = h >> 4 & 0x3ffff; csize = (h >> 22) | p[4] << 10; p += 5; }
        if (nlit > 131072 || (size_t)(end - p) < csize) return -1;
        {
            const unsigned char *q = p, *qe = p + csize;
            p += csize;
            if (type == 2) { long k = huf_read(&z->huf, q, csize); if (k < 0) return -1; q += k; z->hufok = 1; }
            else if (!z->hufok) return -1;
            if (streams == 1) { if (huf_stream(&z->huf, q, qe - q, z->lit, nlit)) return -1; }
            else {
                size_t s[4], each = (nlit + 3) / 4, at = 0;
                int j;
                if (qe - q < 6) return -1;
                s[0] = q[0] | q[1] << 8; s[1] = q[2] | q[3] << 8; s[2] = q[4] | q[5] << 8;
                q += 6;
                if (s[0] + s[1] + s[2] > (size_t)(qe - q)) return -1;
                s[3] = (qe - q) - s[0] - s[1] - s[2];
                for (j = 0; j < 4; j++) {
                    size_t c = j < 3 ? each : nlit - 3 * each;
                    if (j == 3 && 3 * each > nlit) return -1;
                    if (huf_stream(&z->huf, q, s[j], z->lit + at, c)) return -1;
                    q += s[j]; at += c;
                }
            }
        }
    }
    if (p >= end) return -1;
    nseq = *p++;
    if (nseq >= 128) {
        if (p >= end) return -1;
        if (nseq < 255) nseq = ((nseq - 128) << 8) + *p++;
        else { if (end - p < 2) return -1; nseq = p[0] + (p[1] << 8) + 0x7f00; p += 2; }
    }
    if (nseq) {
        struct rb b;
        int sl, so, sm;
        if (p >= end) return -1;
        modes = *p++;
        if (z_table(&z->ll, &z->llok, modes >> 6, &p, end, ll_def, 36, 6, 35, 9) ||
            z_table(&z->of, &z->ofok, modes >> 4 & 3, &p, end, of_def, 29, 5, 31, 8) ||
            z_table(&z->ml, &z->mlok, modes >> 2 & 3, &p, end, ml_def, 53, 6, 52, 9) ||
            rb_init(&b, p, end - p)) return -1;
        sl = rb_get(&b, z->ll.al); so = rb_get(&b, z->of.al); sm = rb_get(&b, z->ml.al);
        while (nseq--) {
            int oc = z->of.t[so].sym, mc = z->ml.t[sm].sym, lc = z->ll.t[sl].sym;
            uint64_t off, ml, ll;
            if (oc > 31 || mc > 52 || lc > 35) return -1;
            off = ((uint64_t)1 << oc) + rb_get(&b, oc);
            ml = ml_base[mc] + rb_get(&b, ml_bits[mc]);
            ll = ll_base[lc] + rb_get(&b, ll_bits[lc]);
            if (off > 3) { z->rep[2] = z->rep[1]; z->rep[1] = z->rep[0]; z->rep[0] = off -= 3; }
            else {
                int k = off - 1 + !ll;
                if (k) {
                    off = k == 3 ? z->rep[0] - 1 : z->rep[k];
                    if (k > 1) z->rep[2] = z->rep[1];
                    z->rep[1] = z->rep[0]; z->rep[0] = off;
                } else off = z->rep[0];
            }
            if (nseq) {
                sl = z->ll.t[sl].base + rb_get(&b, z->ll.t[sl].nb);
                sm = z->ml.t[sm].base + rb_get(&b, z->ml.t[sm].nb);
                so = z->of.t[so].base + rb_get(&b, z->of.t[so].nb);
            }
            if (li + ll > nlit || z->wn + ll + ml > z->lim) return -1;
            memcpy(z->w + z->wn, z->lit + li, ll);
            z->wn += ll; li += ll;
            if (off > z->wn) return -1;
            for (i = 0; i < ml; i++, z->wn++) z->w[z->wn] = z->w[z->wn - off];
        }
        if (b.bit) return -1;
    } else if (p != end) return -1;
    if (z->wn + nlit - li > z->lim) return -1;
    memcpy(z->w + z->wn, z->lit + li, nlit - li);
    z->wn += nlit - li;
    return 0;
}

#ifndef MAG_BOOT
static int unzstd(struct in *r, outfn *out, void *ctx)
{
    struct zst *z = xmalloc(sizeof *z);
    int c, bad = -1, frames = 0;
    memset(z, 0, sizeof *z);
    for (;;) {
        uint32_t magic = 0;
        uint64_t fcs = 0;
        int i, fhd, single, sum, did, fb, last;
        if (frames && in_eof(r)) { bad = 0; break; }
        for (i = 0; i < 4; i++) { if ((c = in_byte(r)) < 0) goto out; magic |= (uint32_t)c << (8 * i); }
        frames++;
        if ((magic & 0xfffffff0) == 0x184d2a50) {
            uint32_t len = 0;
            for (i = 0; i < 4; i++) { if ((c = in_byte(r)) < 0) goto out; len |= (uint32_t)c << (8 * i); }
            while (len--) if (in_byte(r) < 0) goto out;
            continue;
        }
        if (magic != 0xfd2fb528 || (fhd = in_byte(r)) < 0 || fhd & 8) goto out;
        single = fhd >> 5 & 1; sum = fhd >> 2 & 1;
        if (!single) {
            int wd = in_byte(r), e;
            if (wd < 0 || (e = 10 + (wd >> 3)) > 31) goto out;
            z->win = ((size_t)1 << e) + (((size_t)1 << e) >> 3) * (wd & 7);
        }
        did = (int[]){ 0, 1, 2, 4 }[fhd & 3];
        while (did--) if (in_byte(r) < 0) goto out;
        fb = (int[]){ single, 2, 4, 8 }[fhd >> 6];
        for (i = 0; i < fb; i++) { if ((c = in_byte(r)) < 0) goto out; fcs |= (uint64_t)c << (8 * i); }
        if (fb == 2) fcs += 256;
        if (single) z->win = fcs;
        if (z->win > (size_t)1 << 31) goto out;
        if (z->cap < 2 * z->win + 3 * 131072) { free(z->w); z->cap = 2 * z->win + 3 * 131072; z->w = xmalloc(z->cap); }
        z->wn = 0; z->rep[0] = 1; z->rep[1] = 4; z->rep[2] = 8;
        z->hufok = z->llok = z->ofok = z->mlok = 0;
        do {
            uint32_t h = 0, size;
            int type;
            size_t done = z->wn;
            for (i = 0; i < 3; i++) { if ((c = in_byte(r)) < 0) goto out; h |= (uint32_t)c << (8 * i); }
            last = h & 1; type = h >> 1 & 3; size = h >> 3;
            if (type == 3 || size > 131072) goto out;
            if (z->wn + 131072 > z->cap) {
                size_t keep = z->win < z->wn ? z->win : z->wn;
                memmove(z->w, z->w + z->wn - keep, keep);
                z->wn = done = keep;
            }
            z->lim = z->wn + 131072;
            if (type == 1) {
                if ((c = in_byte(r)) < 0) goto out;
                memset(z->w + z->wn, c, size);
                z->wn += size;
            } else {
                for (i = 0; (uint32_t)i < size; i++) { if ((c = in_byte(r)) < 0) goto out; z->blk[i] = c; }
                if (type == 0) { memcpy(z->w + z->wn, z->blk, size); z->wn += size; }
                else if (z_block(z, z->blk, size)) goto out;
            }
            if (z->wn > done) out(ctx, z->w + done, z->wn - done);
        } while (!last);
        if (sum) for (i = 0; i < 4; i++) if (in_byte(r) < 0) goto out;
    }
out:
    free(z->w);
    free(z);
    return bad;
}

/* ---- xz: LZMA2 in the .xz container, for Debian's and Fedora's packages and Gentoo's snapshot ---- */

struct lzlen { uint16_t choice, choice2, low[16][8], mid[16][8], high[256]; };
struct lzp {
    uint16_t is_match[12][16], is_rep[12], is_rep0[12], is_rep1[12], is_rep2[12], is_rep0_long[12][16];
    uint16_t slot[4][64], special[114], align[16];
    struct lzlen mlen, rlen;
    uint16_t lit[0x300 << 4];
};
struct lz {
    struct in *in;
    uint32_t range, code, rep[4], pending;
    int lc, lp, pb, state, bad;
    unsigned char *dict;
    size_t dsize, dpos, flushed;
    uint64_t total;
    outfn *out;
    void *ctx;
    struct lzp p;
};

static void lz_norm(struct lz *z)
{
    if (z->range < 1u << 24) {
        int c = in_byte(z->in);
        if (c < 0) { z->bad = 1; c = 0; }
        z->range <<= 8;
        z->code = z->code << 8 | c;
    }
}

static int lz_bit(struct lz *z, uint16_t *p)
{
    uint32_t bound;
    lz_norm(z);
    bound = (z->range >> 11) * *p;
    if (z->code < bound) { z->range = bound; *p += (2048 - *p) >> 5; return 0; }
    z->range -= bound; z->code -= bound; *p -= *p >> 5;
    return 1;
}

static uint32_t lz_direct(struct lz *z, int n)
{
    uint32_t v = 0;
    while (n-- > 0) {
        lz_norm(z);
        z->range >>= 1;
        v <<= 1;
        if (z->code >= z->range) { z->code -= z->range; v |= 1; }
    }
    return v;
}

static uint32_t lz_tree(struct lz *z, uint16_t *p, int n)
{
    uint32_t m = 1;
    int i;
    for (i = 0; i < n; i++) m = m << 1 | lz_bit(z, &p[m]);
    return m - (1u << n);
}

static uint32_t lz_rtree(struct lz *z, uint16_t *p, int n)
{
    uint32_t m = 1, v = 0;
    int i;
    for (i = 0; i < n; i++) { uint32_t b = lz_bit(z, &p[m]); m = m << 1 | b; v |= b << i; }
    return v;
}

static void lz_flush(struct lz *z)
{
    if (z->dpos > z->flushed) z->out(z->ctx, z->dict + z->flushed, z->dpos - z->flushed);
    z->flushed = z->dpos;
}

static void lz_put(struct lz *z, unsigned char c)
{
    z->dict[z->dpos++] = c;
    z->total++;
    if (z->dpos == z->dsize) { lz_flush(z); z->dpos = z->flushed = 0; }
}

/* the byte dist+1 back */
static unsigned char lz_get(const struct lz *z, uint32_t dist)
{
    return z->dict[z->dpos > dist ? z->dpos - dist - 1 : z->dpos + z->dsize - dist - 1];
}

static void lz_reset(struct lz *z)
{
    uint16_t *q = (uint16_t *)&z->p;
    size_t i;
    for (i = 0; i < sizeof z->p / sizeof *q; i++) q[i] = 1024;
    z->state = 0; z->rep[0] = z->rep[1] = z->rep[2] = z->rep[3] = 0; z->pending = 0;
}

static uint32_t lz_len(struct lz *z, struct lzlen *l, uint32_t ps)
{
    if (!lz_bit(z, &l->choice)) return 2 + lz_tree(z, l->low[ps], 3);
    if (!lz_bit(z, &l->choice2)) return 10 + lz_tree(z, l->mid[ps], 3);
    return 18 + lz_tree(z, l->high, 8);
}

static void lz_copy(struct lz *z, uint32_t len, uint64_t *left)
{
    while (len && *left) { lz_put(z, lz_get(z, z->rep[0])); len--; (*left)--; }
    z->pending = len;
}

/* one LZMA chunk of LZMA2: its range coder starts afresh, the state goes on unless the chunk reset it */
static int lz_chunk(struct lz *z, uint64_t unpacked)
{
    uint64_t left = unpacked;
    int i;
    if (in_byte(z->in) != 0) return -1;
    z->code = 0; z->range = 0xffffffff;
    for (i = 0; i < 4; i++) { int c = in_byte(z->in); if (c < 0) return -1; z->code = z->code << 8 | c; }
    if (z->pending) lz_copy(z, z->pending, &left);
    while (left && !z->bad) {
        uint32_t ps = z->total & ((1u << z->pb) - 1), len;
        if (!lz_bit(z, &z->p.is_match[z->state][ps])) {
            unsigned prev = z->total ? lz_get(z, 0) : 0;
            uint16_t *pr = z->p.lit + 0x300 * (((z->total & ((1u << z->lp) - 1)) << z->lc) + (prev >> (8 - z->lc)));
            uint32_t s = 1;
            if (z->state >= 7) {
                uint32_t mb = z->rep[0] < z->total ? lz_get(z, z->rep[0]) : 0;
                do {
                    uint32_t m = mb >> 7 & 1, b;
                    mb <<= 1;
                    b = lz_bit(z, &pr[0x100 + (m << 8) + s]);
                    s = s << 1 | b;
                    if (m != b) break;
                } while (s < 0x100);
            }
            while (s < 0x100) s = s << 1 | lz_bit(z, &pr[s]);
            lz_put(z, s & 0xff);
            left--;
            z->state = z->state < 4 ? 0 : z->state < 10 ? z->state - 3 : z->state - 6;
            continue;
        }
        if (!lz_bit(z, &z->p.is_rep[z->state])) {
            uint32_t lps, slot, d;
            z->rep[3] = z->rep[2]; z->rep[2] = z->rep[1]; z->rep[1] = z->rep[0];
            len = lz_len(z, &z->p.mlen, ps);
            z->state = z->state < 7 ? 7 : 10;
            lps = len - 2 < 3 ? len - 2 : 3;
            slot = lz_tree(z, z->p.slot[lps], 6);
            if (slot < 4) d = slot;
            else {
                int nb = (slot >> 1) - 1;
                d = (2 | (slot & 1)) << nb;
                if (slot < 14) d += lz_rtree(z, z->p.special + d - slot - 1, nb);
                else { d += lz_direct(z, nb - 4) << 4; d += lz_rtree(z, z->p.align, 4); }
            }
            z->rep[0] = d;
        } else {
            if (!lz_bit(z, &z->p.is_rep0[z->state])) {
                if (!lz_bit(z, &z->p.is_rep0_long[z->state][ps])) {
                    z->state = z->state < 7 ? 9 : 11;
                    if (!z->total) return -1;
                    lz_put(z, lz_get(z, z->rep[0]));
                    left--;
                    continue;
                }
            } else {
                uint32_t d;
                if (!lz_bit(z, &z->p.is_rep1[z->state])) d = z->rep[1];
                else {
                    if (!lz_bit(z, &z->p.is_rep2[z->state])) d = z->rep[2];
                    else { d = z->rep[3]; z->rep[3] = z->rep[2]; }
                    z->rep[2] = z->rep[1];
                }
                z->rep[1] = z->rep[0]; z->rep[0] = d;
            }
            len = lz_len(z, &z->p.rlen, ps);
            z->state = z->state < 7 ? 8 : 11;
        }
        if (z->rep[0] >= z->total || z->rep[0] >= z->dsize) return -1;
        lz_copy(z, len, &left);
    }
    return z->bad ? -1 : 0;
}

static int xz_varint(struct in *r, uint64_t *v)
{
    int i, c;
    *v = 0;
    for (i = 0; i < 9; i++) {
        if ((c = in_byte(r)) < 0) return -1;
        *v |= (uint64_t)(c & 0x7f) << (7 * i);
        if (!(c & 0x80)) return 0;
    }
    return -1;
}

static int unxz(struct in *r, outfn *out, void *ctx)
{
    static const unsigned char magic[6] = { 0xfd, '7', 'z', 'X', 'Z', 0 };
    struct lz *z;
    int i, c, check, bad = -1;
    for (i = 0; i < 6; i++) if (in_byte(r) != magic[i]) return -1;
    in_byte(r);
    check = in_byte(r) & 15;
    for (i = 0; i < 4; i++) in_byte(r);
    z = xmalloc(sizeof *z);
    memset(z, 0, sizeof *z);
    z->in = r; z->out = out; z->ctx = ctx;
    for (;;) {
        off_t start = in_tell(r), data;
        int hs = in_byte(r), flags, nf, props = -1;
        uint64_t v, dsize;
        if (hs < 0) goto done;
        if (hs == 0) {                            /* the index, and the stream's footer after it */
            uint64_t n, a, b;
            if (xz_varint(r, &n)) goto done;
            while (n--) if (xz_varint(r, &a) || xz_varint(r, &b)) goto done;
            while ((in_tell(r) - start) % 4) in_byte(r);
            for (i = 0; i < 4 + 12; i++) if (in_byte(r) < 0) goto done;
            bad = 0;
            break;
        }
        hs = (hs + 1) * 4;
        flags = in_byte(r);
        nf = (flags & 3) + 1;
        if ((flags & 0x40) && xz_varint(r, &v)) goto done;
        if ((flags & 0x80) && xz_varint(r, &v)) goto done;
        for (i = 0; i < nf; i++) {
            uint64_t id, psz;
            if (xz_varint(r, &id) || xz_varint(r, &psz)) goto done;
            if (id == 0x21 && psz == 1) props = in_byte(r);
            else { say("xz: a filter mag does not have (%llu)", (unsigned long long)id); goto done; }
        }
        while (in_tell(r) < start + hs) if (in_byte(r) < 0) goto done;
        if (props < 0 || props > 40) goto done;
        dsize = props == 40 ? 0xffffffffu : (uint64_t)(2 | (props & 1)) << (props / 2 + 11);
        if (dsize > (uint64_t)1 << 30) { say("xz: a dictionary of %llu MiB is too big", (unsigned long long)(dsize >> 20)); goto done; }
        if (dsize < 4096) dsize = 4096;
        if (dsize > z->dsize) { free(z->dict); z->dict = xmalloc(dsize); z->dsize = dsize; }
        z->dpos = z->flushed = 0; z->total = 0;
        data = in_tell(r);
        while ((c = in_byte(r)) != 0) {
            if (c < 0) goto done;
            if (c == 1 || c == 2) {               /* stored */
                int h = in_byte(r), l = in_byte(r);
                uint32_t n;
                if (h < 0 || l < 0) goto done;
                if (c == 1) { lz_flush(z); z->dpos = z->flushed = 0; z->total = 0; }
                for (n = (h << 8 | l) + 1; n; n--) { int b = in_byte(r); if (b < 0) goto done; lz_put(z, b); }
            } else if (c >= 0x80) {
                int u1 = in_byte(r), u2 = in_byte(r), p1 = in_byte(r), p2 = in_byte(r), reset = c >> 5 & 3;
                uint64_t unpacked = ((uint64_t)(c & 0x1f) << 16) + (u1 << 8) + u2 + 1;
                off_t at;
                uint32_t packed = (p1 << 8 | p2) + 1;
                if (u2 < 0 || p2 < 0) goto done;
                if (reset == 3) { lz_flush(z); z->dpos = z->flushed = 0; z->total = 0; }
                if (reset >= 2) {
                    int pr = in_byte(r);
                    if (pr < 0 || pr >= 9 * 5 * 5) goto done;
                    z->lc = pr % 9; pr /= 9; z->lp = pr % 5; z->pb = pr / 5;
                    if (z->lc + z->lp > 4) goto done;
                }
                if (reset >= 1) lz_reset(z);
                at = in_tell(r);
                if (lz_chunk(z, unpacked)) goto done;
                if (in_tell(r) > at + (off_t)packed) goto done;
                while (in_tell(r) < at + (off_t)packed) if (in_byte(r) < 0) goto done;
            } else goto done;
        }
        lz_flush(z);
        while ((in_tell(r) - data) % 4) in_byte(r);
        for (i = 0; i < (check ? 4 << ((check - 1) / 3) : 0); i++) if (in_byte(r) < 0) goto done;
    }
done:
    free(z->dict);
    free(z);
    return bad;
}

struct buf { unsigned char *p; size_t n, cap; };

static void buf_add(struct buf *b, const void *d, size_t n)
{
    if (b->n + n + 1 > b->cap) { b->cap = (b->n + n + 1) * 2; b->p = xrealloc(b->p, b->cap); }
    memcpy(b->p + b->n, d, n);
    b->n += n;
    b->p[b->n] = 0;
}

/* ---- tar, fed a piece at a time ---- */

struct ent { char *name; struct buf data; };

struct tar {
    unsigned char hdr[512];
    size_t hn;
    uint64_t left, pad;
    int what;                   /* where the bytes of this entry go: 0 nowhere, 1 a file, 2 meta, 3 an ent */
    int type, fd, bad;
    struct buf meta;
    char *path, *link;
    unsigned mode, uid, gid;
    char uname[33], gname[33];
    const char *dir;            /* unpack here; NULL keeps the files in ents instead */
    const char *keep;           /* with no dir: only the files with this in their name */
    struct ent *ents;
    int nents;
};

static uint64_t octal(const unsigned char *p, int n)
{
    uint64_t v = 0;
    if (*p & 0x80) { v = *p++ & 0x7f; while (--n) v = v << 8 | *p++; return v; }
    while (n && *p == ' ') p++, n--;
    for (; n && *p >= '0' && *p <= '7'; p++, n--) v = v * 8 + (*p - '0');
    return v;
}

/* a path from an archive that stays inside the directory: no .. and no leading / */
static char *clean(const char *name)
{
    struct list parts = { 0 };
    char *out;
    size_t len = 0;
    int i;
    while (*name) {
        size_t n = strcspn(name, "/");
        if (n && !(n == 1 && *name == '.')) {
            if (n == 2 && name[0] == '.' && name[1] == '.') { list_free(&parts); return NULL; }
            push(&parts, xstrndup(name, n));
            len += n + 1;
        }
        name += n;
        if (*name) name++;
    }
    if (!parts.n) return NULL;
    out = xmalloc(len + 1);
    *out = 0;
    for (i = 0; i < parts.n; i++) { if (i) strcat(out, "/"); strcat(out, parts.v[i]); }
    list_free(&parts);
    return out;
}

static void tar_done(struct tar *t)
{
    if (t->what == 2) {
        char *p = (char *)t->meta.p, *end = p + t->meta.n;
        if (t->type == 'L') { free(t->path); t->path = xstrdup(p); }
        else if (t->type == 'K') { free(t->link); t->link = xstrdup(p); }
        else while (p < end) {
            char *sp = strchr(p, ' '), *eq, *rec = p;
            long n = strtol(p, NULL, 10);
            if (!sp || n <= 0 || rec + n > end) break;
            eq = strchr(sp, '=');
            if (eq && eq < rec + n) {
                char *val = xstrndup(eq + 1, rec + n - eq - 2);
                if (eq - sp - 1 == 4 && !strncmp(sp + 1, "path", 4)) { free(t->path); t->path = val; }
                else if (eq - sp - 1 == 8 && !strncmp(sp + 1, "linkpath", 8)) { free(t->link); t->link = val; }
                else free(val);
            }
            p = rec + n;
        }
        t->meta.n = 0;
        t->what = 0;
        return;
    }
    if (t->what == 1) {
        if (!geteuid()) fchown(t->fd, t->uid, t->gid);
        fchmod(t->fd, t->mode & 07777);
        if (close(t->fd) < 0) t->bad = 1;
    }
    t->what = 0;
    free(t->path); t->path = NULL;
    free(t->link); t->link = NULL;
}

/* owners by name, "path\tuser\tgroup": the ids are the build machine's, the names are what the package means */
static struct list named;
static int named_sorted;

static void tar_entry(struct tar *t, const char *name, const char *ln)
{
    char *rel = clean(name), *full;
    int type = t->type, file = type == '0' || type == 0 || type == '7';
    t->what = 0;
    if (!rel) return;
    if (!t->dir) {
        if (file && (!t->keep || strstr(rel, t->keep))) {
            t->ents = xrealloc(t->ents, (t->nents + 1) * sizeof *t->ents);
            t->ents[t->nents].name = rel;
            memset(&t->ents[t->nents].data, 0, sizeof t->ents[t->nents].data);
            buf_add(&t->ents[t->nents].data, "", 0);
            t->nents++;
            t->what = 3;
        } else free(rel);
        return;
    }
    if ((*t->uname && strcmp(t->uname, "root")) || (*t->gname && strcmp(t->gname, "root")))
        push(&named, fmt("%s\t%s\t%s", rel, *t->uname ? t->uname : "root", *t->gname ? t->gname : "root"));
    full = fmt("%s/%s", t->dir, rel);
    mkparent(full);
    if (type == '5') {
        mkpath(full, 0755);
        chmod(full, t->mode & 07777);
        if (!geteuid()) lchown(full, t->uid, t->gid);
    } else if (type == '2') {
        unlink(full);
        if (symlink(ln, full) < 0) t->bad = 1;
        else if (!geteuid()) lchown(full, t->uid, t->gid);
    } else if (type == '1') {
        char *l = clean(ln), *from = l ? fmt("%s/%s", t->dir, l) : NULL;
        unlink(full);
        if (!from || link(from, full) < 0) t->bad = 1;
        free(l); free(from);
    } else if (file) {
        unlink(full);
        t->fd = open(full, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (t->fd < 0) t->bad = 1; else t->what = 1;
    }
    free(full);
    free(rel);
}

static void tar_header(struct tar *t)
{
    unsigned char *h = t->hdr;
    char name[300], ln[101];
    uint64_t size;
    if (!h[0]) return;
    size = octal(h + 124, 12);
    t->type = h[156];
    t->mode = octal(h + 100, 8);
    t->uid = octal(h + 108, 8);
    t->gid = octal(h + 116, 8);
    memcpy(t->uname, h + 265, 32); t->uname[32] = 0;
    memcpy(t->gname, h + 297, 32); t->gname[32] = 0;
    name[0] = 0;
    if (!memcmp(h + 257, "ustar", 5) && h[345]) { memcpy(name, h + 345, 155); name[155] = 0; strcat(name, "/"); }
    { size_t l = strlen(name), k = 0; while (k < 100 && h[k]) { name[l + k] = h[k]; k++; } name[l + k] = 0; }
    memcpy(ln, h + 157, 100); ln[100] = 0;
    t->left = size;
    t->pad = (512 - size % 512) % 512;
    if (t->type == 'x' || t->type == 'L' || t->type == 'K') { t->what = 2; t->meta.n = 0; buf_add(&t->meta, "", 0); }
    else if (t->type == 'g') t->what = 0;
    else tar_entry(t, t->path ? t->path : name, t->link ? t->link : ln);
    if (!size) tar_done(t);
}

static void tar_out(void *ctx, const unsigned char *d, size_t n)
{
    struct tar *t = ctx;
    while (n) {
        size_t k;
        if (t->left) {
            k = t->left < n ? t->left : n;
            if (t->what == 1 && write(t->fd, d, k) != (ssize_t)k) t->bad = 1;
            else if (t->what == 2) buf_add(&t->meta, d, k);
            else if (t->what == 3) buf_add(&t->ents[t->nents - 1].data, d, k);
            t->left -= k; d += k; n -= k;
            if (!t->left) tar_done(t);
        } else if (t->pad) {
            k = t->pad < n ? t->pad : n;
            t->pad -= k; d += k; n -= k;
        } else {
            k = 512 - t->hn < n ? 512 - t->hn : n;
            memcpy(t->hdr + t->hn, d, k);
            t->hn += k; d += k; n -= k;
            if (t->hn == 512) { t->hn = 0; tar_header(t); }
        }
    }
}

static struct ent *tar_find(struct tar *t, const char *name)
{
    int i;
    for (i = 0; i < t->nents; i++) if (!strcmp(t->ents[i].name, name)) return &t->ents[i];
    return NULL;
}

static struct ent *tar_prefix(struct tar *t, const char *prefix)
{
    int i;
    for (i = 0; i < t->nents; i++) if (!strncmp(t->ents[i].name, prefix, strlen(prefix))) return &t->ents[i];
    return NULL;
}

static void tar_free(struct tar *t)
{
    int i;
    for (i = 0; i < t->nents; i++) { free(t->ents[i].name); free(t->ents[i].data.p); }
    free(t->ents); free(t->meta.p); free(t->path); free(t->link);
    memset(t, 0, sizeof *t);
}

/* ---- rsa, for the signatures ---- */

#define LIMBS 130               /* 4160 bits, room for a 4096 bit key */

static int big_less(const unsigned *a, const unsigned *b)
{
    int i;
    for (i = LIMBS; i >= 0; i--) if (a[i] != b[i]) return a[i] < b[i];
    return 0;
}

static void big_sub(unsigned *a, const unsigned *b)
{
    uint64_t borrow = 0;
    int i;
    for (i = 0; i <= LIMBS; i++) {
        uint64_t d = (uint64_t)a[i] - b[i] - borrow;
        a[i] = d;
        borrow = d >> 63;
    }
}

/* r = a * b mod n, all LIMBS + 1 long */
static void big_mulmod(unsigned *r, const unsigned *a, const unsigned *b, const unsigned *n)
{
    unsigned p[2 * LIMBS], m[LIMBS + 1];
    int i, j, top;
    memset(p, 0, sizeof p);
    for (i = 0; i < LIMBS; i++) {
        uint64_t c = 0;
        for (j = 0; j < LIMBS; j++) { c += (uint64_t)a[i] * b[j] + p[i + j]; p[i + j] = c; c >>= 32; }
        p[i + LIMBS] = c;
    }
    memset(m, 0, sizeof m);
    for (top = 2 * LIMBS * 32 - 1; top >= 0 && !(p[top / 32] >> (top % 32) & 1); top--) {}
    for (i = top; i >= 0; i--) {
        for (j = LIMBS; j > 0; j--) m[j] = m[j] << 1 | m[j - 1] >> 31;
        m[0] = m[0] << 1 | (p[i / 32] >> (i % 32) & 1);
        if (!big_less(m, n)) big_sub(m, n);
    }
    memcpy(r, m, sizeof m);
}

static int big_from(unsigned *v, const unsigned char *p, size_t n)
{
    size_t i;
    memset(v, 0, (LIMBS + 1) * 4);
    while (n && !*p) p++, n--;
    if (n > LIMBS * 4) return -1;
    for (i = 0; i < n; i++) v[i / 4] |= (unsigned)p[n - 1 - i] << (8 * (i % 4));
    return 0;
}

static int der(const unsigned char **p, const unsigned char *end, int tag, size_t *len)
{
    const unsigned char *q = *p;
    size_t n;
    if (q + 2 > end || *q++ != tag) return -1;
    n = *q++;
    if (n & 0x80) {
        int k = n & 0x7f;
        if (k > 4 || q + k > end) return -1;
        for (n = 0; k--; ) n = n << 8 | *q++;
    }
    if (q + n > end) return -1;
    *p = q;
    *len = n;
    return 0;
}

/* a pkcs#1 v1.5 signature over digest with the key n, e; kind 1 sha1, 0 sha256, 2 sha512 */
static int rsa_check(const unsigned char *nb, size_t nlen, const unsigned char *eb, size_t elen, const unsigned char *sig, size_t siglen, const unsigned char *digest, int kind)
{
    static const unsigned char info1[] = { 0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14 };
    static const unsigned char info256[] = { 0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20 };
    static const unsigned char info512[] = { 0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03, 0x05, 0x00, 0x04, 0x40 };
    const unsigned char *info = kind == 1 ? info1 : kind == 2 ? info512 : info256;
    size_t ilen = kind == 1 ? sizeof info1 : kind == 2 ? sizeof info512 : sizeof info256, dlen = kind == 1 ? 20 : kind == 2 ? 64 : 32, k, i;
    unsigned n[LIMBS + 1], s[LIMBS + 1], r[LIMBS + 1], ev = 0;
    unsigned char em[LIMBS * 4];
    int top, bit;
    while (nlen && !*nb) nb++, nlen--;
    while (siglen > nlen && !*sig) sig++, siglen--;
    k = nlen;
    if (elen > 4 || siglen > k || big_from(n, nb, nlen) || big_from(s, sig, siglen) || !big_less(s, n)) return -1;
    for (i = 0; i < elen; i++) ev = ev << 8 | eb[i];
    if (!ev) return -1;
    for (top = 31; top > 0 && !(ev >> top & 1); top--) {}
    memcpy(r, s, sizeof r);
    for (bit = top - 1; bit >= 0; bit--) {
        big_mulmod(r, r, r, n);
        if (ev >> bit & 1) big_mulmod(r, r, s, n);
    }
    for (i = 0; i < k; i++) em[k - 1 - i] = r[i / 4] >> (8 * (i % 4));
    if (k < ilen + dlen + 11 || em[0] != 0 || em[1] != 1) return -1;
    for (i = 2; i < k - ilen - dlen - 1; i++) if (em[i] != 0xff) return -1;
    if (em[i++] != 0 || memcmp(em + i, info, ilen) || memcmp(em + i + ilen, digest, dlen)) return -1;
    return 0;
}

/* a pkcs#1 v1.5 signature over digest, checked with the public key in keyfile (pem) */
static int rsa_verify(const char *keyfile, const unsigned char *sig, size_t siglen, const unsigned char *digest, int sha1)
{
    unsigned char derbuf[4096];
    const unsigned char *p = derbuf, *end, *nb;
    size_t len, nlen, elen;
    char *pem = slurp(keyfile, NULL), *b, *e;
    if (!pem || !(b = strstr(pem, "KEY-----")) || !(e = strstr(b, "-----END")) || (size_t)(e - b) * 3 / 4 > sizeof derbuf) { free(pem); return -1; }
    *e = 0;
    end = derbuf + unbase64(b + 8, derbuf);
    free(pem);
    if (der(&p, end, 0x30, &len) || der(&p, end, 0x30, &len)) return -1;
    p += len;
    if (der(&p, end, 0x03, &len) || ++p > end || der(&p, end, 0x30, &len)) return -1;
    if (der(&p, end, 0x02, &nlen)) return -1;
    nb = p; p += nlen;
    if (der(&p, end, 0x02, &elen)) return -1;
    {
        size_t k = nlen;
        const unsigned char *q = nb;
        while (k && !*q) q++, k--;
        if (siglen != k) return -1;
    }
    return rsa_check(nb, nlen, p, elen, sig, siglen, digest, sha1);
}

/* ---- OpenPGP, for pacman repos: rsa keys from keyrings, v4 signatures over a whole file ---- */

struct pgpkey { unsigned char fp[20]; const unsigned char *n, *e; size_t nl, el; int algo; };
static struct pgpkey *pgpkeys;
static int npgpkeys, pgploaded;

/* one packet: its tag and body, or -1 */
static int pgp_packet(const unsigned char **p, const unsigned char *end, const unsigned char **body, size_t *len)
{
    const unsigned char *q = *p;
    int c, tag;
    size_t n = 0;
    if (q >= end || !(*q & 0x80)) return -1;
    c = *q++;
    if (c & 0x40) {
        tag = c & 63;
        if (q >= end) return -1;
        if (*q < 192) n = *q++;
        else if (*q < 224) { if (end - q < 2) return -1; n = ((q[0] - 192) << 8) + q[1] + 192; q += 2; }
        else if (*q == 255) { if (end - q < 5) return -1; n = (size_t)q[1] << 24 | q[2] << 16 | q[3] << 8 | q[4]; q += 5; }
        else return -1;
    } else {
        int lt = c & 3, i;
        tag = c >> 2 & 15;
        if (lt == 3) n = end - q;
        else {
            if (end - q < (1 << lt)) return -1;
            for (i = 0; i < 1 << lt; i++) n = n << 8 | *q++;
        }
    }
    if ((size_t)(end - q) < n) return -1;
    *body = q; *len = n; *p = q + n;
    return tag;
}

static int mpi(const unsigned char **p, const unsigned char *end, const unsigned char **v, size_t *n)
{
    size_t bits;
    if (end - *p < 2) return -1;
    bits = (*p)[0] << 8 | (*p)[1];
    *n = (bits + 7) / 8;
    if ((size_t)(end - *p - 2) < *n) return -1;
    *v = *p + 2;
    *p += 2 + *n;
    return 0;
}

/* the binary packets of an armored keyring, every block of it */
static unsigned char *dearmor(char *t, size_t *n)
{
    unsigned char *out = xmalloc(strlen(t) + 1);
    char *s = t, *e;
    size_t o = 0;
    while ((s = strstr(s, "-----BEGIN PGP"))) {
        if (!(s = strstr(s, "\n\n")) && !(s = strstr(s, "\n\r\n"))) break;
        s += 2;
        for (; *s && *s != '=' && *s != '-'; s = e) {
            char c;
            e = s + strcspn(s, "\n");
            c = *e; *e = 0;
            o += unbase64(s, out + o);
            *e = c;
            if (*e) e++;
        }
    }
    *n = o;
    return out;
}

static void pgp_keyring(const char *file, const struct list *revoked)
{
    size_t n;
    unsigned char *t = (unsigned char *)slurp(file, &n);
    if (t && n > 10 && !memcmp(t, "-----", 5)) { unsigned char *b = dearmor((char *)t, &n); free(t); t = b; }
    const unsigned char *p = t, *end = t + (t ? n : 0), *b;
    size_t len;
    int tag;
    while (t && (tag = pgp_packet(&p, end, &b, &len)) >= 0) {
        struct pgpkey k;
        struct hash h;
        unsigned char hd[3] = { 0x99, len >> 8, len };
        const unsigned char *q = b + 6;
        char *fp;
        if ((tag != 6 && tag != 14) || len < 8 || b[0] != 4) continue;
        if (b[5] >= 1 && b[5] <= 3) {
            if (mpi(&q, b + len, &k.n, &k.nl) || mpi(&q, b + len, &k.e, &k.el)) continue;
            k.algo = 1;
        } else if (b[5] == 22) {
            /* ed25519: its oid, then the point as 0x40 and 32 bytes */
            if (q >= b + len || q + 1 + *q > b + len || *q != 9 || memcmp(q + 1, "\x2b\x06\x01\x04\x01\xda\x47\x0f\x01", 9)) continue;
            q += 1 + *q;
            if (mpi(&q, b + len, &k.n, &k.nl) || k.nl != 33 || k.n[0] != 0x40) continue;
            k.n++; k.nl = 32; k.e = NULL; k.el = 0;
            k.algo = 22;
        } else continue;
        hash_init(&h, 1);
        hash_add(&h, hd, 3);
        hash_add(&h, b, len);
        hash_end(&h, k.fp);
        fp = hex(k.fp, 20);
        for (tag = 0; tag < revoked->n && strcasecmp(revoked->v[tag], fp); tag++) {}
        free(fp);
        if (tag < revoked->n) continue;
        if (npgpkeys % 64 == 0) pgpkeys = xrealloc(pgpkeys, (npgpkeys + 64) * sizeof *pgpkeys);
        pgpkeys[npgpkeys++] = k;
    }
}

static char *confdir(void);
static int ed25519_ok(const unsigned char *sig, const unsigned char *pk, const char *m, size_t n);

/* the .gpg keyrings in mag's keys and the ones packages put in /usr/share/pacman/keyrings, without the revoked keys */
static void pgp_load(void)
{
    char *dirs[3], *rev = fmt("%s/usr/share/pacman/keyrings", root), *c = confdir();
    struct list revoked = { 0 };
    int i;
    DIR *d;
    struct dirent *e;
    if (pgploaded++) return;
    dirs[0] = fmt("%s/keys", c); dirs[1] = rev; dirs[2] = fmt("%s/usr/share/keyrings", root);   /* Debian's and Ubuntu's keyring packages put theirs there */
    free(c);
    if ((d = opendir(rev))) {
        while ((e = readdir(d))) {
            size_t l = strlen(e->d_name);
            char *f, *t, *line, *next;
            if (l < 8 || strcmp(e->d_name + l - 8, "-revoked")) continue;
            f = fmt("%s/%s", rev, e->d_name);
            for (line = t = slurp(f, NULL); line && *line; line = next) {
                next = strchr(line, '\n');
                if (next) *next++ = 0;
                if (*line) push(&revoked, xstrdup(line));
            }
            free(t); free(f);
        }
        closedir(d);
    }
    for (i = 0; i < 3; i++) {
        if (!(d = opendir(dirs[i]))) continue;
        while ((e = readdir(d))) {
            size_t l = strlen(e->d_name);
            /* a keyring of removed keys (Debian ships one next to the others) is the opposite of trust */
            if (l > 4 && !strcmp(e->d_name + l - 4, ".gpg") && !strstr(e->d_name, "removed")) { char *f = fmt("%s/%s", dirs[i], e->d_name); pgp_keyring(f, &revoked); free(f); }
        }
        closedir(d);
    }
    list_free(&revoked);
    free(dirs[0]); free(dirs[1]); free(dirs[2]);
}

/* sig is a binary OpenPGP signature of the file: 0 good, -1 bad, 1 no key for it */
static int pgp_verify(const char *file, const unsigned char *sig, size_t siglen)
{
    const unsigned char *p = sig, *b, *q, *issuer = NULL, *v;
    size_t len, hl, ul, vl;
    unsigned char dig[64], tr[6];
    struct hash h;
    int tag, kind, i, area, fd;
    off_t n;
    static unsigned char buf[65536];
    ssize_t r;
    if ((tag = pgp_packet(&p, sig + siglen, &b, &len)) != 2 || len < 12 || b[0] != 4 || b[1] != 0 || (b[2] != 1 && b[2] != 22)) return -1;
    kind = b[3] == 8 ? 0 : b[3] == 10 ? 2 : -1;
    if (kind < 0) return -1;
    hl = b[4] << 8 | b[5];
    if (6 + hl + 2 > len) return -1;
    ul = b[6 + hl] << 8 | b[7 + hl];
    if (8 + hl + ul + 2 > len) return -1;
    for (area = 0; area < 2 && !issuer; area++) {
        const unsigned char *s = area ? b + 8 + hl : b + 6, *se = s + (area ? ul : hl);
        while (s < se && !issuer) {
            size_t sl;
            if (*s < 192) sl = *s++;
            else if (*s < 255) { if (se - s < 2) break; sl = ((s[0] - 192) << 8) + s[1] + 192; s += 2; }
            else { if (se - s < 5) break; sl = (size_t)s[1] << 24 | s[2] << 16 | s[3] << 8 | s[4]; s += 5; }
            if (!sl || (size_t)(se - s) < sl) break;
            if ((s[0] & 127) == 33 && sl == 22 && s[1] == 4) issuer = s + 2;
            s += sl;
        }
    }
    q = b + 8 + hl + ul + 2;
    if (mpi(&q, b + len, &v, &vl)) return -1;
    pgp_load();
    for (i = 0; i < npgpkeys && (!issuer || memcmp(pgpkeys[i].fp, issuer, 20) || pgpkeys[i].algo != (b[2] == 22 ? 22 : 1)); i++) {}
    if (i == npgpkeys) {
        /* no fingerprint subpacket: the 8 byte key id instead */
        const unsigned char *s = b + 8 + hl, *se = s + ul;
        const unsigned char *id = NULL;
        while (s + 2 <= se && !id) { size_t sl = *s++; if (sl >= 192 || (size_t)(se - s) < sl) break; if ((s[0] & 127) == 16 && sl == 9) id = s + 1; s += sl; }
        for (i = 0; id && i < npgpkeys && memcmp(pgpkeys[i].fp + 12, id, 8); i++) {}
        if (!id || i == npgpkeys) return 1;
    }
    if ((fd = open(file, O_RDONLY)) < 0) return -1;
    hash_init(&h, kind);
    while ((r = read(fd, buf, sizeof buf)) > 0) hash_add(&h, buf, r);
    close(fd);
    hash_add(&h, b, 6 + hl);
    n = 6 + hl;
    tr[0] = 4; tr[1] = 0xff; tr[2] = n >> 24; tr[3] = n >> 16; tr[4] = n >> 8; tr[5] = n;
    hash_add(&h, tr, 6);
    hash_end(&h, dig);
    if (dig[0] != b[6 + hl + 2 + ul] || dig[1] != b[6 + hl + 3 + ul]) return -1;
    if (pgpkeys[i].algo == 22) {
        unsigned char rs[64];
        const unsigned char *w;
        size_t wl;
        if (vl > 32 || mpi(&q, b + len, &w, &wl) || wl > 32) return -1;
        memset(rs, 0, 64);
        memcpy(rs + 32 - vl, v, vl);
        memcpy(rs + 64 - wl, w, wl);
        return ed25519_ok(rs, pgpkeys[i].n, (const char *)dig, kind == 2 ? 64 : 32) ? 0 : -1;
    }
    return rsa_check(pgpkeys[i].n, pgpkeys[i].nl, pgpkeys[i].e, pgpkeys[i].el, v, vl, dig, kind) ? -1 : 0;
}

/* ---- ed25519, for the signify signatures of port trees ---- */

static void sha512(const unsigned char *m, size_t n, unsigned char *out)
{
    struct hash h;
    hash_init(&h, 2);
    hash_add(&h, m, n);
    hash_end(&h, out);
}

/* the field and curve of ed25519 the way tweetnacl does them: 16 limbs of 16 bits */
typedef int64_t gf[16];

static const gf gf0, gf1 = { 1 },
    ed_d = { 0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141, 0x0a4d, 0x0070, 0xe898, 0x7779, 0x4079, 0x8cc7, 0xfe73, 0x2b6f, 0x6cee, 0x5203 },
    ed_d2 = { 0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283, 0x149a, 0x00e0, 0xd130, 0xeef3, 0x80f2, 0x198e, 0xfce7, 0x56df, 0xd9dc, 0x2406 },
    ed_x = { 0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525, 0xc760, 0x692c, 0xdc5c, 0xfdd6, 0xe231, 0xc0a4, 0x53fe, 0xcd6e, 0x36d3, 0x2169 },
    ed_y = { 0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666 },
    ed_i = { 0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f, 0x1806, 0x2f43, 0xd7a7, 0x3dfb, 0x0099, 0x2b4d, 0xdf0b, 0x4fc1, 0x2480, 0x2b83 };

static void fe_copy(gf o, const gf a) { memcpy(o, a, sizeof(gf)); }

static void fe_carry(gf o)
{
    int i;
    for (i = 0; i < 16; i++) {
        int64_t c;
        o[i] += 1LL << 16;
        c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

static void fe_sel(gf p, gf q, int b)
{
    int64_t t, c = ~(b - 1);
    int i;
    for (i = 0; i < 16; i++) { t = c & (p[i] ^ q[i]); p[i] ^= t; q[i] ^= t; }
}

static void fe_pack(unsigned char *o, const gf n)
{
    gf m, t;
    int i, j, b;
    fe_copy(t, n);
    fe_carry(t); fe_carry(t); fe_carry(t);
    for (j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (i = 1; i < 15; i++) { m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1); m[i - 1] &= 0xffff; }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        b = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        fe_sel(t, m, 1 - b);
    }
    for (i = 0; i < 16; i++) { o[2 * i] = t[i] & 0xff; o[2 * i + 1] = t[i] >> 8; }
}

static int fe_neq(const gf a, const gf b)
{
    unsigned char c[32], d[32];
    fe_pack(c, a); fe_pack(d, b);
    return memcmp(c, d, 32) != 0;
}

static int fe_par(const gf a) { unsigned char d[32]; fe_pack(d, a); return d[0] & 1; }

static void fe_unpack(gf o, const unsigned char *n)
{
    int i;
    for (i = 0; i < 16; i++) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static void fe_add(gf o, const gf a, const gf b) { int i; for (i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static void fe_sub(gf o, const gf a, const gf b) { int i; for (i = 0; i < 16; i++) o[i] = a[i] - b[i]; }

static void fe_mul(gf o, const gf a, const gf b)
{
    int64_t t[31];
    int i, j;
    memset(t, 0, sizeof t);
    for (i = 0; i < 16; i++) for (j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
    for (i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    for (i = 0; i < 16; i++) o[i] = t[i];
    fe_carry(o); fe_carry(o);
}

static void fe_inv(gf o, const gf in)
{
    gf c;
    int a;
    fe_copy(c, in);
    for (a = 253; a >= 0; a--) { fe_mul(c, c, c); if (a != 2 && a != 4) fe_mul(c, c, in); }
    fe_copy(o, c);
}

static void fe_pow2523(gf o, const gf in)
{
    gf c;
    int a;
    fe_copy(c, in);
    for (a = 250; a >= 0; a--) { fe_mul(c, c, c); if (a != 1) fe_mul(c, c, in); }
    fe_copy(o, c);
}

static void pt_add(gf p[4], gf q[4])
{
    gf a, b, c, d, t, e, f, g, h;
    fe_sub(a, p[1], p[0]); fe_sub(t, q[1], q[0]); fe_mul(a, a, t);
    fe_add(b, p[0], p[1]); fe_add(t, q[0], q[1]); fe_mul(b, b, t);
    fe_mul(c, p[3], q[3]); fe_mul(c, c, ed_d2);
    fe_mul(d, p[2], q[2]); fe_add(d, d, d);
    fe_sub(e, b, a); fe_sub(f, d, c); fe_add(g, d, c); fe_add(h, b, a);
    fe_mul(p[0], e, f); fe_mul(p[1], h, g); fe_mul(p[2], g, f); fe_mul(p[3], e, h);
}

static void pt_mul(gf p[4], gf q[4], const unsigned char *s)
{
    int i, j;
    fe_copy(p[0], gf0); fe_copy(p[1], gf1); fe_copy(p[2], gf1); fe_copy(p[3], gf0);
    for (i = 255; i >= 0; i--) {
        int b = (s[i / 8] >> (i & 7)) & 1;
        for (j = 0; j < 4; j++) fe_sel(p[j], q[j], b);
        pt_add(q, p);
        pt_add(p, p);
        for (j = 0; j < 4; j++) fe_sel(p[j], q[j], b);
    }
}

static void pt_pack(unsigned char *r, gf p[4])
{
    gf tx, ty, zi;
    fe_inv(zi, p[2]);
    fe_mul(tx, p[0], zi);
    fe_mul(ty, p[1], zi);
    fe_pack(r, ty);
    r[31] ^= fe_par(tx) << 7;
}

static int pt_unpackneg(gf r[4], const unsigned char *p)
{
    gf t, chk, num, den, den2, den4, den6;
    fe_copy(r[2], gf1);
    fe_unpack(r[1], p);
    fe_mul(num, r[1], r[1]);
    fe_mul(den, num, ed_d);
    fe_sub(num, num, r[2]);
    fe_add(den, r[2], den);
    fe_mul(den2, den, den); fe_mul(den4, den2, den2); fe_mul(den6, den4, den2);
    fe_mul(t, den6, num); fe_mul(t, t, den);
    fe_pow2523(t, t);
    fe_mul(t, t, num); fe_mul(t, t, den); fe_mul(t, t, den); fe_mul(r[0], t, den);
    fe_mul(chk, r[0], r[0]); fe_mul(chk, chk, den);
    if (fe_neq(chk, num)) fe_mul(r[0], r[0], ed_i);
    fe_mul(chk, r[0], r[0]); fe_mul(chk, chk, den);
    if (fe_neq(chk, num)) return -1;
    if (fe_par(r[0]) == (p[31] >> 7)) fe_sub(r[0], gf0, r[0]);
    fe_mul(r[3], r[0], r[1]);
    return 0;
}

/* a 64 byte number mod the order of the curve */
static void mod_l(unsigned char *r)
{
    static const int64_t l[32] = { 0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10 };
    int64_t x[64], carry;
    int i, j;
    for (i = 0; i < 64; i++) x[i] = r[i];
    for (i = 63; i >= 32; i--) {
        carry = 0;
        for (j = i - 32; j < i - 12; j++) { x[j] += carry - 16 * x[i] * l[j - (i - 32)]; carry = (x[j] + 128) >> 8; x[j] -= carry * 256; }
        x[j] += carry;
        x[i] = 0;
    }
    carry = 0;
    for (j = 0; j < 32; j++) { x[j] += carry - (x[31] >> 4) * l[j]; carry = x[j] >> 8; x[j] &= 255; }
    for (j = 0; j < 32; j++) x[j] -= carry * l[j];
    for (i = 0; i < 32; i++) { x[i + 1] += x[i] >> 8; r[i] = x[i] & 255; }
}

static int ed25519_ok(const unsigned char *sig, const unsigned char *pk, const char *m, size_t n)
{
    gf p[4], q[4];
    unsigned char t[32], h[64], *b;
    if (pt_unpackneg(q, pk)) return 0;
    b = xmalloc(n + 64);
    memcpy(b, sig, 32);
    memcpy(b + 32, pk, 32);
    memcpy(b + 64, m, n);
    sha512(b, n + 64, h);
    free(b);
    mod_l(h);
    pt_mul(p, q, h);
    fe_copy(q[0], ed_x); fe_copy(q[1], ed_y); fe_copy(q[2], gf1); fe_mul(q[3], ed_x, ed_y);
    {
        gf r[4];
        pt_mul(r, q, sig + 32);
        pt_add(p, r);
    }
    pt_pack(t, p);
    return !memcmp(t, sig, 32);
}

/* ---- the repos ---- */

struct pkg { char *name, *ver, *desc, *csum, *deps, *prov, *repl, *size, *isize, *iif, *file, *sig, *mdeps, *base, *recipe, *urls; int prio, repo; };
struct prov { char *key, *ver; struct pkg *p; };

static struct pkg *pkgs;
static int npkgs;
static struct prov *provs;
static int nprovs;
static struct list repo_urls;
static int *kinds;
enum { APK, CRUX, VOID, EXHERBO, PACMAN, AUR, DEB, RPM, GENTOO, PKGSRC, FREEBSD, DFLY, OPENBSD, NKINDS };
static const char *const kind_name[] = { "", "crux", "void", "exherbo", "pacman", "aur", "deb", "rpm", "gentoo", "pkgsrc", "freebsd", "dragonfly", "openbsd" };
#define BUILT(k) ((k) == CRUX || (k) == VOID || (k) == EXHERBO || (k) == AUR)
/* deb, rpm: alone, by name only. freebsd is a real repo */
#define OTHER(k) ((k) >= DEB && (k) != FREEBSD && (k) != own)
#define LISTED(k) ((k) >= GENTOO && (k) != FREEBSD && (k) != own)
/* Gentoo and the other BSDs have a root each in /compat, and there their packages are the system's own; -1 elsewhere */
static int own = -1;
/* pacman's version order once a repo is a pacman one: a machine is one or the other */
static int alpm_order;

static char *confdir(void)
{
    char *d = fmt("%s/etc/mag", root);
    if (*root && !exists(d)) { free(d); d = xstrdup("/etc/mag"); }
    return d;
}

static const char *machine(void)
{
    static const char *map[][2] = { { "i386", "x86" }, { "i486", "x86" }, { "i586", "x86" }, { "i686", "x86" }, { "armv7l", "armv7" },
        { "armv6l", "armhf" }, { NULL, NULL } };
    static struct utsname u;
    const char *e = getenv("MAG_ARCH");
    int i;
    char *d, *f, *t;
    if (e && *e) return e;
    d = confdir(); f = fmt("%s/arch", d); t = slurp(f, NULL);
    free(d); free(f);
    if (t && *t) { t[strcspn(t, " \n")] = 0; return t; }
    free(t);
    if (uname(&u) < 0) die("uname: %s", strerror(errno));
    for (i = 0; map[i][0]; i++) if (!strcmp(u.machine, map[i][0])) return map[i][1];
    return u.machine;
}

static void load_repos(void)
{
    char *d = confdir(), *f = fmt("%s/repos", d), *t = slurp(f, NULL), *line, *next;
    if (!t) die("%s is missing: it lists the repos, one url a line", f);
    for (line = t; line && *line; line = next) {
        char *s;
        int k;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        while (*line == ' ' || *line == '\t') line++;
        for (s = line + strlen(line); s > line && (s[-1] == ' ' || s[-1] == '\t' || s[-1] == '\r' || s[-1] == '/'); ) *--s = 0;
        if (!*line || *line == '#') continue;
        kinds = xrealloc(kinds, (repo_urls.n + 1) * sizeof *kinds);
        kinds[repo_urls.n] = APK;
        for (k = CRUX; k < NKINDS; k++) {
            size_t n = strlen(kind_name[k]);
            if (!strncmp(line, kind_name[k], n) && (line[n] == ' ' || line[n] == '\t')) {
                for (kinds[repo_urls.n] = k, line += n; *line == ' ' || *line == '\t'; line++) {}
                break;
            }
        }
        if (kinds[repo_urls.n] == PACMAN || kinds[repo_urls.n] == AUR) alpm_order = 1;
        k = kinds[repo_urls.n];
        if (*root && (k == PKGSRC || k == DFLY || k == OPENBSD || (k == GENTOO && strstr(line, "/binpackages/")))) own = k;
        push(&repo_urls, xstrdup(line));
    }
    free(t); free(f); free(d);
}

static char *repo_base(int i) { return fmt("%s/%s", repo_urls.v[i], arch); }

/* Arch32 keeps the arch in the url (.../i686/core) and the db and packages right there; mainline Arch ends in /os
 * and the arch goes after it. a pacman url that does not end in /os is the flat Arch32 kind */
static int pac_flat(int i)
{
    const char *u = repo_urls.v[i];
    size_t l = strlen(u);
    return kinds[i] == PACMAN && !(l >= 3 && !strcmp(u + l - 3, "/os"));
}
static char *pac_base(int i) { return pac_flat(i) ? xstrdup(repo_urls.v[i]) : repo_base(i); }

static char *flat(int i)
{
    char *u = xstrdup(repo_urls.v[i]), *s;
    for (s = u; *s; s++) if (*s == '/' || *s == ':' || *s == '\'') *s = '_';
    return u;
}

static char *index_file(int i)
{
    char *u = flat(i), *f = fmt("%s/var/cache/mag/index/%s_%s.tar.gz", root, u, arch);
    free(u);
    return f;
}

static char *tree_dir(int i)
{
    char *u = flat(i), *f = fmt("%s/var/cache/mag/ports/%s", root, u);
    free(u);
    return f;
}

static const char *downloader(void)
{
    static const char *cmds[][2] = { { "curl", "curl -fsSL --connect-timeout 30 --speed-limit 1 --speed-time 60 --retry 3 --retry-all-errors -o" }, { "wget", "wget -q -O" }, { "ftp", "ftp -o" } };
    const char *env = getenv("MAG_FETCH"), *pa = getenv("PATH");
    int i;
    if (env) return env;
    if (!access("/etc/ssl/cert.pem", R_OK)) cmds[0][1] = "curl -fsSL --connect-timeout 30 --speed-limit 1 --speed-time 60 --retry 3 --retry-all-errors --cacert /etc/ssl/cert.pem --capath /etc/ssl -o";
    for (i = 0; i < 3; i++) {
        char *p = xstrdup(pa ? pa : "/usr/bin:/bin"), *d = p, *e;
        for (; d; d = e) {
            char *f;
            int ok;
            e = strchr(d, ':');
            if (e) *e++ = 0;
            f = fmt("%s/%s", d, cmds[i][0]);
            ok = !access(f, X_OK);
            free(f);
            if (ok) { free(p); return cmds[i][1]; }
        }
        free(p);
    }
    return "curl -fsSL --connect-timeout 30 --speed-limit 1 --speed-time 60 --retry 3 --retry-all-errors -o";
}

static int fetch_ext(const char *url, const char *file)
{
    char *av[] = { "/bin/sh", "-c", "set -f; $0 \"$1\" \"$2\"", (char *)downloader(), (char *)file, (char *)url, NULL };
    return run(av);
}

/* is the server there and says it has no such file? not asked again and again, and nothing is printed */
static int not_there(const char *url)
{
    char *av[] = { "/bin/sh", "-c", "set -f; [ \"$(${0%% *} -sIL -o /dev/null -w '%{http_code}' ${1:+--cacert $1} \"$2\" 2>/dev/null)\" = 404 ]",
        (char *)downloader(), access("/etc/ssl/cert.pem", R_OK) ? "" : "/etc/ssl/cert.pem", (char *)url, NULL };
    return !strncmp(av[3], "curl ", 5) && !run(av);
}

/* plain http is fetched here, no curl needed. https goes to the downloader */
static const char *hsize(double b);

struct hconn { int fd, p, n; const char *name; long long total, got; char b[16384]; };

/* one line that rewrites itself: the name, how far, and the size when the server gave one */
static void progress(struct hconn *c)
{
    if (!isatty(2)) return;
    if (c->total > 0) fprintf(stderr, "\r  %-30s %3d%%  %s", c->name, (int)(c->got * 100 / c->total), hsize(c->got));
    else fprintf(stderr, "\r  %-30s %s", c->name, hsize(c->got));
}

static void progress_done(struct hconn *c)
{
    if (isatty(2) && c->got) fprintf(stderr, "\r%*s\r", (int)strlen(c->name) + 24, "");
}

static int h_fill(struct hconn *c)
{
    ssize_t r;
    if (c->p < c->n) return 1;
    do r = read(c->fd, c->b, sizeof c->b); while (r < 0 && errno == EINTR);
    if (r <= 0) return 0;
    c->p = 0;
    c->n = r;
    return 1;
}

static int h_line(struct hconn *c, char *s, int max)
{
    int k = 0;
    while (h_fill(c)) {
        char ch = c->b[c->p++];
        if (ch == '\n') { if (k && s[k - 1] == '\r') k--; s[k] = 0; return 1; }
        if (k < max - 1) s[k++] = ch;
    }
    return 0;
}

/* n bytes to out, or everything up to the end when n < 0 */
static int h_copy(struct hconn *c, int out, long long n)
{
    while (n && h_fill(c)) {
        int k = c->n - c->p, o;
        ssize_t w;
        if (n > 0 && k > n) k = n;
        for (o = 0; o < k; o += w)
            if ((w = write(out, c->b + c->p + o, k - o)) <= 0) return -1;
        c->p += k;
        if (n > 0) n -= k;
        c->got += k;
        progress(c);
    }
    return n > 0 ? -1 : 0;
}

static int http_get(const char *url, const char *file, const char *name, int hops)
{
    struct hconn *c = xmalloc(sizeof *c);
    struct addrinfo hints, *ai, *a;
    struct timeval tv = { 30, 0 };
    const char *h = url + 7, *path = strchr(h, '/');
    char host[256], port[8] = "80", line[4096], *loc = NULL, *req, *col;
    size_t hn = path ? (size_t)(path - h) : strlen(h);
    int out, rc = 1, code = 0, chunked = 0;
    long long len = -1;
    c->fd = -1;
    c->p = c->n = 0;
    c->name = name;
    c->total = -1;
    c->got = 0;
    if (!path) path = "/";
    if (hn >= sizeof host) goto done;
    memcpy(host, h, hn);
    host[hn] = 0;
    if ((col = strchr(host, ':'))) { *col++ = 0; snprintf(port, sizeof port, "%s", col); }
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &ai)) { say("cannot find %s", host); goto done; }
    for (a = ai; a; a = a->ai_next) {
        if ((c->fd = socket(a->ai_family, SOCK_STREAM, 0)) < 0) continue;
        setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        if (!connect(c->fd, a->ai_addr, a->ai_addrlen)) break;
        close(c->fd);
        c->fd = -1;
    }
    freeaddrinfo(ai);
    if (c->fd < 0) { say("cannot connect to %s", host); goto done; }
    req = fmt("GET %s HTTP/1.1\r\nHost: %.*s\r\nUser-Agent: mag\r\nConnection: close\r\n\r\n", path, (int)hn, h);
    if (write(c->fd, req, strlen(req)) != (ssize_t)strlen(req)) { free(req); goto done; }
    free(req);
    if (!h_line(c, line, sizeof line) || sscanf(line, "HTTP/%*s %d", &code) != 1) goto done;
    while (h_line(c, line, sizeof line) && *line) {
        char *v = strchr(line, ':');
        if (!v) continue;
        for (*v++ = 0; *v == ' ' || *v == '\t'; v++) {}
        if (!strcasecmp(line, "content-length")) len = strtoll(v, NULL, 10);
        else if (!strcasecmp(line, "transfer-encoding") && strstr(v, "chunked")) chunked = 1;
        else if (!strcasecmp(line, "location")) { free(loc); loc = xstrdup(v); }
    }
    if (code / 100 == 3 && loc && hops < 5) {
        char *to = *loc == '/' ? fmt("http://%.*s%s", (int)hn, h, loc) : xstrdup(loc);
        close(c->fd);
        c->fd = -1;
        rc = strncmp(to, "http://", 7) ? fetch_ext(to, file) : http_get(to, file, name, hops + 1);
        free(to);
        goto done;
    }
    if (code != 200) { say("%s: http %d", url, code); goto done; }
    if ((out = open(file, O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0) goto done;
    c->total = chunked ? -1 : len;
    if (!chunked) rc = h_copy(c, out, len) ? 1 : 0;
    else for (;;) {
        long long k;
        if (!h_line(c, line, sizeof line)) break;
        if (!(k = strtoll(line, NULL, 16))) { rc = 0; break; }
        if (h_copy(c, out, k) || !h_line(c, line, sizeof line)) break;
    }
    progress_done(c);
    if (close(out) < 0) rc = 1;
done:
    if (c->fd >= 0) close(c->fd);
    free(loc);
    free(c);
    return rc;
}

static int download(const char *url, const char *file)
{
    char *part = fmt("%s.part", file), *name;
    const char *s = strrchr(url, '/');
    int rc;
    mkparent(file);
    name = xstrdup(s && s[1] ? s + 1 : url);       /* the last bit of the url reads better than the temp file */
    name[strcspn(name, "?")] = 0;
    rc = !strncmp(url, "http://", 7) && !getenv("MAG_FETCH") ? http_get(url, part, name, 0) : fetch_ext(url, part);
    free(name);
    if (!rc && rename(part, file) < 0) rc = 1;
    if (rc) unlink(part);
    free(part);
    return rc;
}

static void db_put_file(const char *f, const char *text);

/* many at once when it is curl; what did not come is fetched again one by one where it is used. not with --parallel:
 * some curl versions cross the outputs of parallel transfers in a -K config, so a package lands under another's name and
 * fails its checksum. FETCHERS of them instead, each with every so manieth url and a connection it keeps */
#define FETCHERS 6
static void fetch_all(const struct list *urls, const struct list *files, const char *dir)
{
    const char *dl = downloader();
    int k, w, nw = urls->n < FETCHERS ? urls->n : FETCHERS;
    if (urls->n && !strncmp(dl, "curl ", 5) && !getenv("MAG_FETCH")) {
        char *cmd = xstrndup(dl, strlen(dl) - 3), *cfg[FETCHERS];
        pid_t pid[FETCHERS];
        mkpath(dir, 0755);
        fflush(NULL);
        for (w = 0; w < nw; w++) {
            struct buf c = { 0 };
            char *av[] = { "/bin/sh", "-c", "set -f; exec $0 --create-dirs -K \"$1\"", cmd, NULL, NULL };
            av[4] = cfg[w] = fmt("%s/fetch.%d", dir, w);
            buf_add(&c, "", 0);
            for (k = w; k < urls->n; k += nw) {
                char *s = fmt("url = \"%s\"\noutput = \"%s\"\n", urls->v[k], files->v[k]);
                buf_add(&c, s, strlen(s));
                free(s);
            }
            db_put_file(cfg[w], (char *)c.p);
            free(c.p);
            if (!(pid[w] = fork())) { execv(av[0], av); _exit(127); }
        }
        for (w = 0; w < nw; w++) {
            int st;
            while (pid[w] > 0 && waitpid(pid[w], &st, 0) < 0 && errno == EINTR) {}
            unlink(cfg[w]);
            free(cfg[w]);
        }
        free(cmd);
    } else for (k = 0; k < urls->n; k++) download(urls->v[k], files->v[k]);
}

/* a signed file starts with a gzip member holding .SIGN.RSA.key or .SIGN.RSA256.key, over the rest of the file */
static int check_signed(const char *file)
{
    struct in *r = xmalloc(sizeof *r);
    struct tar t;
    struct ent *e;
    char *d, *key;
    unsigned char dig[32];
    int sha1, bad = -1, fd = open(file, O_RDONLY);
    off_t at;
    memset(&t, 0, sizeof t);
    if (fd < 0) goto out;
    in_open(r, fd, 0);
    if (gunzip(r, tar_out, &t)) goto out;
    at = in_tell(r);
    if ((e = tar_prefix(&t, ".SIGN.RSA256."))) { sha1 = 0; key = e->name + 13; }
    else if ((e = tar_prefix(&t, ".SIGN.RSA."))) { sha1 = 1; key = e->name + 10; }
    else { say("%s has no signature", file); goto out; }
    d = confdir();
    key = fmt("%s/keys/%s", d, key);
    free(d);
    if (!exists(key)) say("it is signed with %s, which is not there", key);
    else {
        hash_range(fd, at, -1, sha1, dig);
        if (!(bad = rsa_verify(key, e->data.p, e->data.n, dig, sha1) ? -1 : 0)) {}
        else say("the signature does not match %s", key);
    }
    free(key);
out:
    tar_free(&t);
    free(r);
    if (fd >= 0) close(fd);
    return bad;
}

static void add_prov(const char *tok, struct pkg *p)
{
    const char *eq = strchr(tok, '=');
    if (nprovs % 1024 == 0) provs = xrealloc(provs, (nprovs + 1024) * sizeof *provs);
    provs[nprovs].key = eq ? xstrndup(tok, eq - tok) : xstrdup(tok);
    provs[nprovs].ver = eq ? xstrdup(eq + 1) : NULL;
    provs[nprovs].p = p;
    nprovs++;
}

static int cmp_prov(const void *a, const void *b) { return strcmp(((const struct prov *)a)->key, ((const struct prov *)b)->key); }

static void parse_index(char *t, int repo)
{
    struct pkg p;
    char *line, *next;
    memset(&p, 0, sizeof p);
    for (line = t; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (!*line || !next) {
            if (p.name && p.ver) {
                if (npkgs % 1024 == 0) pkgs = xrealloc(pkgs, (npkgs + 1024) * sizeof *pkgs);
                p.repo = repo;
                pkgs[npkgs++] = p;
            }
            memset(&p, 0, sizeof p);
            continue;
        }
        if (line[1] != ':') continue;
        switch (line[0]) {
        case 'P': p.name = line + 2; break;
        case 'V': p.ver = line + 2; break;
        case 'T': p.desc = line + 2; break;
        case 'C': p.csum = line + 2; break;
        case 'D': p.deps = line + 2; break;
        case 'p': p.prov = line + 2; break;
        case 'r': p.repl = line + 2; break;
        case 'S': p.size = line + 2; break;
        case 'I': p.isize = line + 2; break;
        case 'i': p.iif = line + 2; break;
        case 'k': p.prio = atoi(line + 2); break;
        case 'F': p.file = line + 2; break;
        case 'G': p.sig = line + 2; break;
        case 'M': p.mdeps = line + 2; break;
        case 'B': p.base = line + 2; break;
        case 'R': p.recipe = line + 2; break;
        case 'U': p.urls = line + 2; break;
        }
    }
}

static void load_index(void)
{
    static int loaded;
    int i, j;
    if (loaded++) return;
    for (i = 0; i < repo_urls.n; i++) {
        char *f = index_file(i);
        int fd;
        if (kinds[i] != APK) {
            char *d = tree_dir(i), *x = fmt("%s/INDEX", d), *t = slurp(x, NULL);
            if (t) parse_index(t, i); else say("%s has no index yet, mag update gets it", repo_urls.v[i]);
            free(d); free(x); free(f);
            continue;
        }
        fd = open(f, O_RDONLY);
        struct in *r;
        struct tar t;
        struct ent *e;
        if (fd < 0) { char *none = fmt("%s.none", f); if (!exists(none)) say("%s has no index yet, mag update gets it", repo_urls.v[i]); free(none); free(f); continue; }
        r = xmalloc(sizeof *r);
        memset(&t, 0, sizeof t);
        in_open(r, fd, 0);
        if (gunzip(r, tar_out, &t)) die("%s is broken, mag update gets it again", f);
        tar_free(&t);
        if (gunzip(r, tar_out, &t) || !(e = tar_find(&t, "APKINDEX"))) die("%s is broken, mag update gets it again", f);
        parse_index((char *)e->data.p, i);
        e->data.p = NULL;
        tar_free(&t);
        free(r);
        close(fd);
        free(f);
    }
    for (i = 0; i < npkgs; i++) {
        struct list w = words(pkgs[i].prov);
        add_prov(pkgs[i].name, &pkgs[i]);
        provs[nprovs - 1].ver = pkgs[i].ver;
        for (j = 0; j < w.n; j++) add_prov(w.v[j], &pkgs[i]);
        list_free(&w);
    }
    if (nprovs) qsort(provs, nprovs, sizeof *provs, cmp_prov);
}

/* ---- versions and dependencies ---- */

static int sufrank(const char *s)
{
    static const char *w[] = { "alpha", "beta", "pre", "rc", "", "cvs", "svn", "git", "hg", "p" };
    int i;
    for (i = 0; i < 10; i++) {
        size_t n = strlen(w[i]);
        if (n && !strncmp(s, w[i], n) && !isalpha(s[n])) return i - 4;
    }
    return 0;
}

static int vclass(const char *s)
{
    if (!*s) return 0;
    if (*s == '_') return sufrank(s + 1) < 0 ? -1 : 2;
    if (*s == '-') return 1;
    if (*s == '.') return 4;
    if (isdigit(*s)) return 5;
    return 3;
}

/* rpm's order, the way pacman has it: alphanumeric runs compared, numbers as numbers, letters below numbers */
static int rpmcmp(const char *a, const char *b, const char *ae, const char *be)
{
    while (a < ae && b < be) {
        const char *x, *y;
        int num, c;
        size_t sa = 0, sb = 0;
        while (a < ae && !isalnum(*a)) a++, sa++;
        while (b < be && !isalnum(*b)) b++, sb++;
        if (a == ae || b == be) break;
        if (sa != sb) return sa < sb ? -1 : 1;
        x = a; y = b;
        if ((num = isdigit(*a))) { while (a < ae && isdigit(*a)) a++; while (b < be && isdigit(*b)) b++; }
        else { while (a < ae && isalpha(*a)) a++; while (b < be && isalpha(*b)) b++; }
        if (y == b) return num ? 1 : -1;
        if (num) {
            while (*x == '0' && x + 1 < a) x++;
            while (*y == '0' && y + 1 < b) y++;
            if (a - x != b - y) return a - x < b - y ? -1 : 1;
        }
        {
            size_t la = a - x, lb = b - y;
            c = strncmp(x, y, la < lb ? la : lb);
            if (!c && la != lb) c = la < lb ? -1 : 1;
        }
        if (c) return c < 0 ? -1 : 1;
    }
    if (a == ae && b == be) return 0;
    return (a == ae && !isalpha(*b)) || (a < ae && isalpha(*a)) ? -1 : 1;
}

/* pacman's: epoch:version-release, the release only when both have one */
static int alpm_vercmp(const char *a, const char *b)
{
    const char *ca = strchr(a, ':'), *cb = strchr(b, ':'), *ra, *rb, *ea = a + strlen(a), *eb = b + strlen(b);
    long xa = 0, xb = 0;
    int c;
    if (!strcmp(a, b)) return 0;
    if (ca) { for (const char *s = a; s < ca; s++) if (!isdigit(*s)) { ca = NULL; break; } }
    if (cb) { for (const char *s = b; s < cb; s++) if (!isdigit(*s)) { cb = NULL; break; } }
    if (ca) { xa = strtol(a, NULL, 10); a = ca + 1; }
    if (cb) { xb = strtol(b, NULL, 10); b = cb + 1; }
    if (xa != xb) return xa < xb ? -1 : 1;
    ra = strrchr(a, '-'); rb = strrchr(b, '-');
    if ((c = rpmcmp(a, b, ra ? ra : ea, rb ? rb : eb))) return c;
    return ra && rb ? rpmcmp(ra + 1, rb + 1, ea, eb) : 0;
}

static int apk_vercmp(const char *a, const char *b);
static int vercmp(const char *a, const char *b) { return alpm_order ? alpm_vercmp(a, b) : apk_vercmp(a, b); }

/* apk's order: 1.2_rc1 < 1.2 < 1.2-r1 < 1.2_p1 < 1.2a < 1.2.1 */
static int apk_vercmp(const char *a, const char *b)
{
    for (;;) {
        if (isdigit(*a) && isdigit(*b)) {
            const char *x, *y;
            int c;
            while (*a == '0' && isdigit(a[1])) a++;
            while (*b == '0' && isdigit(b[1])) b++;
            for (x = a; isdigit(*a); a++) {}
            for (y = b; isdigit(*b); b++) {}
            if (a - x != b - y) return a - x < b - y ? -1 : 1;
            c = strncmp(x, y, a - x);
            if (c) return c < 0 ? -1 : 1;
            continue;
        }
        if (*a == '_' && *b == '_') {
            int ra = sufrank(a + 1), rb = sufrank(b + 1);
            if (ra != rb) return ra < rb ? -1 : 1;
            for (a++; isalpha(*a); a++) {}
            for (b++; isalpha(*b); b++) {}
            continue;
        }
        if (*a == *b) { if (!*a) return 0; a++; b++; continue; }
        {
            int ca = vclass(a), cb = vclass(b);
            if (ca != cb) return ca < cb ? -1 : 1;
            return *a < *b ? -1 : 1;
        }
    }
}

struct dep { char key[256], ver[128]; int op, neg; };

enum { LESS = 1, EQUAL = 2, MORE = 4, FUZZY = 8 };

static void dep_parse(const char *tok, struct dep *d)
{
    size_t n;
    memset(d, 0, sizeof *d);
    if (*tok == '!') { d->neg = 1; tok++; }
    n = strcspn(tok, "<>=~");
    if (n >= sizeof d->key) n = sizeof d->key - 1;
    memcpy(d->key, tok, n);
    for (tok += n; *tok && strchr("<>=~", *tok); tok++)
        d->op |= *tok == '<' ? LESS : *tok == '>' ? MORE : *tok == '=' ? EQUAL : FUZZY;
    snprintf(d->ver, sizeof d->ver, "%s", tok);
}

static int dep_ok(const struct dep *d, const char *ver)
{
    int c;
    if (!d->op) return 1;
    if (!ver) return 0;
    if (d->op & FUZZY) return !strncmp(ver, d->ver, strlen(d->ver));
    c = vercmp(ver, d->ver);
    return (c < 0 && d->op & LESS) || (!c && d->op & EQUAL) || (c > 0 && d->op & MORE);
}

/* does name-ver, which also provides prov, meet d */
static int meets(const struct dep *d, const char *name, const char *ver, const char *prov)
{
    struct list w;
    int i, ok = 0;
    if (!strcmp(name, d->key)) return dep_ok(d, ver);
    w = words(prov);
    for (i = 0; i < w.n && !ok; i++) {
        char *eq = strchr(w.v[i], '=');
        if (eq) *eq++ = 0;
        ok = !strcmp(w.v[i], d->key) && dep_ok(d, eq);
    }
    list_free(&w);
    return ok;
}

static struct pkg *newest(const char *name);
static int installed(const char *name);

/* providers the packages asked for name themselves, like polkit-elogind-libs for polkit-elogind: these win over priority */
static struct list prefer;

static void prefer_deps(const char *name)
{
    struct pkg *p = newest(name);
    struct list w;
    int i;
    if (!p || has(&prefer, name)) return;
    push(&prefer, xstrdup(name));
    if (!p->deps) return;
    w = words(p->deps);
    for (i = 0; i < w.n; i++) {
        struct dep d;
        dep_parse(w.v[i], &d);
        if (!d.neg && newest(d.key)) prefer_deps(d.key);
    }
    list_free(&w);
}

/* other systems' packages only count when asked for by name, never for a dependency */
static int allow_foreign;
static struct pkg **forced;
static int nforced;

static int no_aur;
static struct pkg *pick(const struct dep *d)
{
    struct pkg *best = NULL;
    int lo = 0, hi = nprovs, i;
    while (lo < hi) { int mid = (lo + hi) / 2; if (strcmp(provs[mid].key, d->key) < 0) lo = mid + 1; else hi = mid; }
    for (hi = lo; hi < nprovs && !strcmp(provs[hi].key, d->key); hi++) {}
    for (i = lo; i < hi; i++) {
        struct pkg *p = provs[i].p;
        int named, bnamed;
        if (no_aur && kinds[p->repo] == AUR) continue;
        if (!dep_ok(d, provs[i].ver) || (OTHER(kinds[p->repo]) && !allow_foreign)) continue;
        if (!best) { best = p; continue; }
        named = !strcmp(p->name, d->key); bnamed = !strcmp(best->name, d->key);
        if (named != bnamed) { if (named) best = p; continue; }
        named = has(&prefer, p->name) || installed(p->name); bnamed = has(&prefer, best->name) || installed(best->name);
        if (named != bnamed) { if (named) best = p; continue; }
        if (LISTED(kinds[p->repo]) != LISTED(kinds[best->repo])) { if (!LISTED(kinds[p->repo])) best = p; continue; }
        if (p->prio != best->prio) { if (p->prio > best->prio) best = p; continue; }
        /* the same name in two repos: apk takes the newest, pacman the first repo that has it */
        if (!strcmp(p->name, best->name) && !alpm_order ? vercmp(p->ver, best->ver) > 0 : p->repo < best->repo) best = p;
    }
    return best;
}

/* packages to build from a port tree even when a repo has them built */
static struct list from_ports;

static struct pkg *port_of(const char *name)
{
    struct pkg *best = NULL;
    int i;
    for (i = 0; i < npkgs; i++)
        if (BUILT(kinds[pkgs[i].repo]) && !strcmp(pkgs[i].name, name) && (!best || vercmp(pkgs[i].ver, best->ver) > 0)) best = &pkgs[i];
    return best;
}

static struct pkg *newest(const char *name)
{
    struct dep d;
    struct pkg *p;
    int i;
    dep_parse(name, &d);
    for (i = 0; i < nforced; i++) if (!strcmp(forced[i]->name, d.key)) return forced[i];
    if (has(&from_ports, d.key) && (p = port_of(d.key))) return p;
    p = pick(&d);
    return p && !strcmp(p->name, d.key) ? p : NULL;
}

/* ---- what is installed ---- */

/* settings: a changed one is kept, the new one goes beside it */
static int in_etc(const char *f) { return !strncmp(f, "etc/", 4) || !strncmp(f, "usr/local/etc/", 14); }

static char *dbdir(const char *name) { return fmt("%s/var/lib/mag/%s", root, name); }

static char *db_get(const char *name, const char *what)
{
    char *d = dbdir(name), *f = fmt("%s/%s", d, what), *v = slurp(f, NULL), *s;
    free(d); free(f);
    if (v) for (s = v + strlen(v); s > v && (s[-1] == '\n' || s[-1] == ' '); ) *--s = 0;
    return v;
}

static int installed(const char *name) { char *v = db_get(name, "version"); free(v); return v != NULL; }

static struct list db_read(const char *name, const char *what)
{
    struct list l = { 0 };
    char *t = db_get(name, what), *line, *next;
    if (!t) return l;
    for (line = t; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (*line) push(&l, xstrdup(line));
    }
    free(t);
    return l;
}

/* the base's packages: a rename can reach the disk before the file it names, and half an init starts nothing */
static int durable;

static void db_put(const char *name, const char *what, const char *data, size_t n, mode_t mode)
{
    char *d = dbdir(name), *f = fmt("%s/%s", d, what), *tmp = fmt("%s.new", f);
    int fd;
    mkpath(d, 0755);
    unlink(tmp);
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0 || write(fd, data, n) != (ssize_t)n || (durable && fsync(fd) < 0) || close(fd) < 0 || rename(tmp, f) < 0) die("cannot write %s: %s", f, strerror(errno));
    free(d); free(f); free(tmp);
}

static void db_put_file(const char *f, const char *text)
{
    int fd = open(f, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t n = strlen(text);
    if (fd < 0 || write(fd, text, n) != (ssize_t)n || write(fd, "\n", 1) != 1 || close(fd) < 0) die("cannot write %s: %s", f, strerror(errno));
}

static void db_write(const char *name, const char *what, const struct list *l)
{
    struct buf b = { 0 };
    int i;
    buf_add(&b, "", 0);
    for (i = 0; i < l->n; i++) { buf_add(&b, l->v[i], strlen(l->v[i])); buf_add(&b, "\n", 1); }
    db_put(name, what, (char *)b.p, b.n, 0644);
    free(b.p);
}

static struct list db_all(void)
{
    struct list l = { 0 };
    char *base = fmt("%s/var/lib/mag", root);
    DIR *d = opendir(base);
    struct dirent *e;
    if (d) {
        while ((e = readdir(d))) if (e->d_name[0] != '.') push(&l, xstrdup(e->d_name));
        closedir(d);
    }
    free(base);
    if (l.n) qsort(l.v, l.n, sizeof *l.v, cmp_str);
    return l;
}

struct inst { char *name, *ver, *prov; };
static struct inst *insts;
static int ninsts;

static void load_insts(void)
{
    static int done;
    struct list all;
    int i;
    if (done++) return;
    all = db_all();
    insts = xmalloc((all.n + 1) * sizeof *insts);
    for (i = 0; i < all.n; i++) {
        insts[i].name = all.v[i];
        insts[i].ver = db_get(all.v[i], "version");
        insts[i].prov = db_get(all.v[i], "provides");
    }
    ninsts = all.n;
}

/* the installed package that meets d, NULL if none */
static const char *installed_for(const struct dep *d)
{
    int i;
    load_insts();
    for (i = 0; i < ninsts; i++) if (insts[i].ver && meets(d, insts[i].name, insts[i].ver, insts[i].prov)) return insts[i].name;
    return NULL;
}

static struct list rdeps(const char *name)
{
    struct list all = db_all(), out = { 0 };
    int i;
    for (i = 0; i < all.n; i++) {
        struct list d = db_read(all.v[i], "deps");
        if (strcmp(all.v[i], name) && has(&d, name)) push(&out, all.v[i]);
        list_free(&d);
    }
    return out;
}

/* ---- putting files in place ---- */

static void walk(const char *base, const char *rel, struct list *files, struct list *dirs)
{
    char *dir = *rel ? fmt("%s/%s", base, rel) : xstrdup(base);
    DIR *d = opendir(dir);
    struct dirent *e;
    struct list names = { 0 };
    int i;
    if (!d) die("cannot read %s: %s", dir, strerror(errno));
    while ((e = readdir(d))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) push(&names, xstrdup(e->d_name));
    closedir(d);
    if (names.n) qsort(names.v, names.n, sizeof *names.v, cmp_str);
    for (i = 0; i < names.n; i++) {
        char *relp = *rel ? fmt("%s/%s", rel, names.v[i]) : xstrdup(names.v[i]), *full = fmt("%s/%s", base, relp);
        struct stat st;
        if (lstat(full, &st) < 0) die("cannot stat %s", full);
        if (S_ISDIR(st.st_mode)) { push(dirs, relp); walk(base, relp, files, dirs); }
        else push(files, relp);
        free(full);
    }
    list_free(&names);
    free(dir);
}

static int copy_into(const char *from, const char *to, const struct stat *st)
{
    int in = open(from, O_RDONLY), out;
    char buf[65536], *tmp = fmt("%s.mag-new", to);
    ssize_t n;
    if (in < 0) { free(tmp); return -1; }
    unlink(tmp);
    out = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (out < 0) { close(in); free(tmp); return -1; }
    while ((n = read(in, buf, sizeof buf)) > 0) {
        char *p = buf;
        while (n) { ssize_t w = write(out, p, n); if (w < 0) { close(in); close(out); unlink(tmp); free(tmp); return -1; } p += w; n -= w; }
    }
    close(in);
    if (!geteuid()) fchown(out, st->st_uid, st->st_gid);
    fchmod(out, st->st_mode & 07777);
    if ((durable && fsync(out) < 0) || close(out) < 0 || n < 0 || rename(tmp, to) < 0) { unlink(tmp); free(tmp); return -1; }
    free(tmp);
    return 0;
}

static int same_link(const char *l, const char *tgt)
{
    char b[PATH_MAX];
    ssize_t n = readlink(l, b, sizeof b - 1);
    if (n < 0) return 0;
    b[n] = 0;
    return !strcmp(b, tgt);
}

/* from the stage to its place: moved, or copied when that is another filesystem */
static int move_into(const char *from, const char *to, const struct stat *st)
{
    if (!geteuid() && lchown(from, st->st_uid, st->st_gid) < 0) return -1;
    if (chmod(from, st->st_mode & 07777) < 0) return -1;
    return rename(from, to) < 0 ? copy_into(from, to, st) : 0;
}

struct owner { char *path; char *pkg; };
static struct owner *owners;
static int nowners, capowners;

static int cmp_owner(const void *a, const void *b) { return strcmp(((const struct owner *)a)->path, ((const struct owner *)b)->path); }

static void load_owners(void)
{
    static struct list all;
    int i, j;
    while (nowners) free(owners[--nowners].path);
    list_free(&all);
    all = db_all();
    for (i = 0; i < all.n; i++) {
        struct list f = db_read(all.v[i], "files");
        for (j = 0; j < f.n; j++) {
            if (nowners == capowners) { capowners = capowners ? capowners * 2 : 1024; owners = xrealloc(owners, capowners * sizeof *owners); }
            owners[nowners].path = f.v[j]; owners[nowners].pkg = all.v[i]; nowners++;
        }
        free(f.v);
    }
    if (nowners) qsort(owners, nowners, sizeof *owners, cmp_owner);
}

/* owned by a package besides NAME too: the owner table is sorted, so look at the run of entries for PATH */
static int shared_with_other(const char *path, const char *name)
{
    int lo = 0, hi = nowners - 1, i;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = strcmp(path, owners[mid].path);
        if (!c) {
            for (i = mid; i >= 0 && !strcmp(owners[i].path, path); i--) if (strcmp(owners[i].pkg, name)) return 1;
            for (i = mid + 1; i < nowners && !strcmp(owners[i].path, path); i++) if (strcmp(owners[i].pkg, name)) return 1;
            return 0;
        }
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return 0;
}

/* PATH is NAME's and also a package's that replaces NAME (apk's r:, winchester-init's of Artix's base): that one's */
static int taken_from(const char *path, const char *name)
{
    int lo = 0, hi = nowners - 1, i, hit = 0;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = strcmp(path, owners[mid].path);
        if (c) { if (c < 0) hi = mid - 1; else lo = mid + 1; continue; }
        while (mid > 0 && !strcmp(owners[mid - 1].path, path)) mid--;
        for (i = mid; !hit && i < nowners && !strcmp(owners[i].path, path); i++) {
            char *r;
            struct list w;
            if (!strcmp(owners[i].pkg, name) || !(r = db_get(owners[i].pkg, "replaces"))) continue;
            w = words(r);
            hit = has(&w, name);
            list_free(&w); free(r);
        }
        break;
    }
    return hit;
}

static const char *owner_of(const char *path)
{
    int lo = 0, hi = nowners - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = strcmp(path, owners[mid].path);
        if (!c) return owners[mid].pkg;
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return NULL;
}

static int owned_by_other(const char *path, const char *name)
{
    int i;
    for (i = 0; i < nowners; i++) if (!strcmp(owners[i].path, path) && strcmp(owners[i].pkg, name)) return 1;
    return 0;
}

static void remove_empty_parents(const char *rel)
{
    char *p = xstrdup(rel), *s;
    while ((s = strrchr(p, '/'))) {
        char *full;
        *s = 0;
        if (!strchr(p, '/')) break;
        full = fmt("%s/%s", root, p);
        if (rmdir(full) < 0) { free(full); break; }
        free(full);
    }
    free(p);
}

static void delete_files(const struct list *files)
{
    int i;
    for (i = files->n - 1; i >= 0; i--) {
        char *full = fmt("%s/%s", root, files->v[i]);
        unlink(full);
        free(full);
        remove_empty_parents(files->v[i]);
    }
}

static int same_file(const char *a, const char *b)
{
    struct stat sa, sb;
    char *ha, *hb;
    int same;
    if (lstat(a, &sa) < 0 || lstat(b, &sb) < 0) return 0;
    if (S_ISLNK(sa.st_mode) || S_ISLNK(sb.st_mode)) {
        char ta[PATH_MAX], tb[PATH_MAX];
        ssize_t na, nb;
        if (!S_ISLNK(sa.st_mode) || !S_ISLNK(sb.st_mode)) return 0;
        na = readlink(a, ta, sizeof ta - 1); nb = readlink(b, tb, sizeof tb - 1);
        return na >= 0 && na == nb && !memcmp(ta, tb, na);
    }
    if (!S_ISREG(sa.st_mode) || !S_ISREG(sb.st_mode) || sa.st_size != sb.st_size) return 0;
    ha = sha256_file(a); hb = sha256_file(b);
    same = ha && hb && !strcmp(ha, hb);
    free(ha); free(hb);
    return same;
}

/* ---- scripts ---- */

struct later { char *pkg, *script; struct list args; };
static struct later *waiting;
static int nwaiting;

/* runs one of a package's scripts inside the root. 1 if it can't yet: what its #! wants is not there */
static int script(const char *pkg, const char *name, const struct list *args)
{
    char *d = dbdir(pkg), *src = fmt("%s/%s", d, name), *text = slurp(src, NULL), *interp, *inside, *full, **av;
    pid_t pid;
    int i, rc;
    free(d); free(src);
    if (!text) return 0;
    if (strncmp(text, "#!", 2)) interp = xstrdup("/bin/sh");
    else { char *s = text + 2; while (*s == ' ') s++; interp = xstrndup(s, strcspn(s, " \t\n")); }
    free(text);
    full = fmt("%s%s", root, interp);
    rc = exists(full);
    free(full); free(interp);
    if (!rc) return 1;
    inside = fmt("/var/lib/mag/%s/%s", pkg, name);
    av = xmalloc((args->n + 2) * sizeof *av);
    av[0] = inside;
    for (i = 0; i < args->n; i++) av[i + 1] = args->v[i];
    av[args->n + 1] = NULL;
    printf("==> %s %s\n", pkg, name);
    fflush(stdout);
    pid = fork();
    if (pid < 0) die("cannot fork");
    if (*root) {
        char *dev = fmt("%s/dev", root), *null = fmt("%s/dev/null", root);
        mkpath(dev, 0755);
        if (!exists(null)) mknod(null, S_IFCHR | 0666, makedev(1, 3));
        free(dev); free(null);
    }
    if (!pid) {
        if (*root && (chroot(root) < 0 || chdir("/") < 0)) { fprintf(stderr, "%s: chroot %s: %s\n", prog, root, strerror(errno)); _exit(126); }
        setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
        execvp(av[0], av);
        fprintf(stderr, "%s: %s: %s\n", prog, av[0], strerror(errno));
        _exit(127);
    }
    rc = wait_for(pid);
    if (rc) say("%s: %s exited with %d", pkg, name, rc);
    free(inside); free(av);
    return 0;
}

static void script_or_later(const char *pkg, const char *name, const char *a1, const char *a2)
{
    struct list args = { 0 };
    if (a1) push(&args, xstrdup(a1));
    if (a2) push(&args, xstrdup(a2));
    if (!script(pkg, name, &args)) { list_free(&args); return; }
    waiting = xrealloc(waiting, (nwaiting + 1) * sizeof *waiting);
    waiting[nwaiting].pkg = xstrdup(pkg);
    waiting[nwaiting].script = xstrdup(name);
    waiting[nwaiting].args = args;
    nwaiting++;
}

/* scripts that waited for their interpreter, run once it is installed */
static void run_waiting(void)
{
    int i, left = nwaiting, progress = 1;
    while (left && progress) {
        progress = 0;
        for (i = 0; i < nwaiting; i++) {
            if (!waiting[i].pkg || script(waiting[i].pkg, waiting[i].script, &waiting[i].args)) continue;
            waiting[i].pkg = NULL;
            left--;
            progress = 1;
        }
    }
    for (i = 0; i < nwaiting; i++) if (waiting[i].pkg) say("%s: %s did not run, nothing in the root can run it", waiting[i].pkg, waiting[i].script);
    nwaiting = 0;
}

static int glob_match(const char *p, const char *s)
{
    if (!*p) return !*s;
    if (*p == '*') return glob_match(p + 1, s) || (*s && *s != '/' && glob_match(p, s + 1));
    return *s && ((*p == '?' && *s != '/') || *p == *s) && glob_match(p + 1, s + 1);
}

/* a package with a trigger runs it with the directories that changed and that it watches */
static void triggers(const struct list *changed)
{
    struct list all = db_all();
    int i, j, k;
    for (i = 0; i < all.n; i++) {
        struct list globs, args = { 0 };
        char *t = db_get(all.v[i], "triggers");
        if (!t) continue;
        globs = words(t);
        for (j = 0; j < changed->n; j++)
            for (k = 0; k < globs.n; k++)
                if (glob_match(globs.v[k], changed->v[j]) && !has(&args, changed->v[j])) push(&args, changed->v[j]);
        if (args.n) script(all.v[i], "trigger", &args);
        list_free(&globs);
        free(args.v);
        free(t);
    }
}

/* ---- alpm hooks: what pacman runs around a transaction, from /usr/share/libalpm/hooks and /etc/pacman.d/hooks ---- */

/* what a run did, for the hooks: "I path", "U path", "R path", and the same for packages */
static struct list did_files, did_pkgs;

static int alpm_match(const char *p, const char *s)
{
    if (!*p) return !*s;
    if (*p == '*') return alpm_match(p + 1, s) || (*s && alpm_match(p, s + 1));
    if (*p == '[') {
        const char *q = p + 1;
        int neg = *q == '!' || *q == '^', ok = 0;
        for (q += neg; *q && (*q != ']' || q == p + 1 + neg); q++) {
            if (q[1] == '-' && q[2] && q[2] != ']') { if (*s >= *q && *s <= q[2]) ok = 1; q += 2; }
            else if (*q == *s) ok = 1;
        }
        return *q && *s && ok != neg && alpm_match(q + 1, s + 1);
    }
    return *s && (*p == '?' || *p == *s) && alpm_match(p + 1, s + 1);
}

struct trig { int ops, pkg; struct list targets; };
struct hook { char *desc, *exec; int post, needs, ntrig; struct trig trig[8]; };

static char *htrim(char *s)
{
    char *e;
    while (*s == ' ' || *s == '\t') s++;
    for (e = s + strlen(s); e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'); ) *--e = 0;
    return s;
}

static int hook_read(const char *file, struct hook *h)
{
    char *t = slurp(file, NULL), *line, *next;
    int sec = 0;
    memset(h, 0, sizeof *h);
    if (!t) return -1;
    for (line = t; line; line = next) {
        char *key, *val, *eq;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        key = htrim(line);
        if (!*key || *key == '#') continue;
        if (!strcmp(key, "[Trigger]")) { sec = h->ntrig < 8 ? (h->ntrig++, 1) : 0; continue; }
        if (!strcmp(key, "[Action]")) { sec = 2; continue; }
        val = "";
        if ((eq = strchr(key, '='))) { *eq = 0; val = htrim(eq + 1); key = htrim(key); }
        if (sec == 1) {
            struct trig *g = &h->trig[h->ntrig - 1];
            if (!strcmp(key, "Operation")) g->ops |= !strcmp(val, "Install") ? 1 : !strcmp(val, "Upgrade") ? 2 : !strcmp(val, "Remove") ? 4 : 0;
            else if (!strcmp(key, "Type")) g->pkg = !strcmp(val, "Package");
            else if (!strcmp(key, "Target")) push(&g->targets, xstrdup(val));
        } else if (sec == 2) {
            if (!strcmp(key, "When")) h->post = !strcmp(val, "PostTransaction");
            else if (!strcmp(key, "Exec")) { free(h->exec); h->exec = xstrdup(val); }
            else if (!strcmp(key, "Description")) { free(h->desc); h->desc = xstrdup(val); }
            else if (!strcmp(key, "NeedsTargets")) h->needs = 1;
        }
    }
    free(t);
    return h->exec && h->ntrig ? 0 : -1;
}

static void hook_free(struct hook *h)
{
    int i;
    for (i = 0; i < h->ntrig; i++) list_free(&h->trig[i].targets);
    free(h->desc); free(h->exec);
}

/* the first pattern that matches decides, a ! one against */
static int hook_targets(const struct list *pats, const char *s)
{
    int i;
    for (i = 0; i < pats->n; i++) {
        const char *p = pats->v[i];
        int neg = *p == '!';
        if (alpm_match(p + neg, s)) return !neg;
    }
    return 0;
}

/* Exec split into words the way alpm does it: spaces, quotes and backslashes */
static char **hook_argv(const char *s)
{
    char **av = xmalloc((strlen(s) / 2 + 2) * sizeof *av);
    int n = 0;
    while (*s) {
        char *w = xmalloc(strlen(s) + 1), *o = w, q = 0;
        while (*s == ' ' || *s == '\t') s++;
        if (!*s) { free(w); break; }
        for (; *s && (q || (*s != ' ' && *s != '\t')); s++) {
            if (*s == '\\' && s[1] && q != '\'') { *o++ = *++s; continue; }
            if (!q && (*s == '"' || *s == '\'')) { q = *s; continue; }
            if (q && *s == q) { q = 0; continue; }
            *o++ = *s;
        }
        *o = 0;
        av[n++] = w;
    }
    av[n] = NULL;
    return av;
}

static long run_uid = -1, run_gid = -1;     /* who run_in_root is, when not root */

/* runs av inside the root, the lines of in on its standard input */
static int run_in_root(char **av, const struct list *in)
{
    int fd[2] = { -1, -1 }, i;
    pid_t pid;
    if (in && pipe(fd) < 0) die("cannot make a pipe");
    fflush(stdout);
    if ((pid = fork()) < 0) die("cannot fork");
    if (!pid) {
        if (in) { dup2(fd[0], 0); close(fd[0]); close(fd[1]); }
        /* in the root's / like pacman: glibc's hook is ldconfig -r . */
        if ((*root && chroot(root) < 0) || chdir("/") < 0) { fprintf(stderr, "%s: chroot %s: %s\n", prog, root, strerror(errno)); _exit(126); }
        if (run_uid >= 0) {
            gid_t g = run_gid;
            if (setgroups(1, &g) < 0 || setresgid(g, g, g) < 0 || setresuid(run_uid, run_uid, run_uid) < 0) { fprintf(stderr, "%s: cannot stop being root: %s\n", prog, strerror(errno)); _exit(126); }
        }
        setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
        execvp(av[0], av);
        fprintf(stderr, "%s: %s: %s\n", prog, av[0], strerror(errno));
        _exit(127);
    }
    if (in) {
        close(fd[0]);
        for (i = 0; i < in->n; i++) if (write(fd[1], in->v[i], strlen(in->v[i])) < 0 || write(fd[1], "\n", 1) < 0) break;
        close(fd[1]);
    }
    return wait_for(pid);
}

static int cmp_strp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void run_hooks(int post)
{
    static const char *const where[] = { "/usr/share/libalpm/hooks", "/etc/pacman.d/hooks" };
    struct list names = { 0 }, files = { 0 };
    int i, j, k;
    if (!did_files.n && !did_pkgs.n) return;
    for (i = 0; i < 2; i++) {
        char *d = fmt("%s%s", root, where[i]);
        DIR *dir = opendir(d);
        struct dirent *e;
        while (dir && (e = readdir(dir))) {
            size_t l = strlen(e->d_name);
            char *f;
            if (l < 6 || strcmp(e->d_name + l - 5, ".hook")) continue;
            f = fmt("%s/%s", d, e->d_name);
            for (j = 0; j < names.n && strcmp(names.v[j], e->d_name); j++) {}
            if (j < names.n) { free(files.v[j]); files.v[j] = f; }
            else { push(&names, xstrdup(e->d_name)); push(&files, f); }
        }
        if (dir) closedir(dir);
        free(d);
    }
    for (i = 0; i < names.n; i++) {
        for (j = i + 1; j < names.n; j++)
            if (strcmp(names.v[j], names.v[i]) < 0) { char *t = names.v[i]; names.v[i] = names.v[j]; names.v[j] = t; t = files.v[i]; files.v[i] = files.v[j]; files.v[j] = t; }
    }
    for (i = 0; i < names.n; i++) {
        struct hook h;
        struct list hit = { 0 };
        char lnk[16];
        ssize_t ln = readlink(files.v[i], lnk, sizeof lnk - 1);
        if (ln == 9 && !strncmp(lnk, "/dev/null", 9)) continue;
        if (hook_read(files.v[i], &h)) { hook_free(&h); continue; }
        if (h.post == post)
            for (j = 0; j < h.ntrig; j++) {
                const struct list *did = h.trig[j].pkg ? &did_pkgs : &did_files;
                for (k = 0; k < did->n; k++) {
                    const char *e = did->v[k];
                    int op = *e == 'I' ? 1 : *e == 'U' ? 2 : 4;
                    if (h.trig[j].ops & op && hook_targets(&h.trig[j].targets, e + 2) && !has(&hit, e + 2)) push(&hit, xstrdup(e + 2));
                }
            }
        if (hit.n) {
            char **av = hook_argv(h.exec);
            int rc;
            if (hit.n > 1) qsort(hit.v, hit.n, sizeof *hit.v, cmp_strp);
            printf("==> %s\n", h.desc ? h.desc : names.v[i]);
            if (av[0] && (rc = run_in_root(av, h.needs ? &hit : NULL))) say("%s exited with %d", names.v[i], rc);
            for (k = 0; av[k]; k++) free(av[k]);
            free(av);
        }
        list_free(&hit);
        hook_free(&h);
    }
    list_free(&names); list_free(&files);
}

/* after a run on a pacman machine, its hooks */
static void after_run(void)
{
    if (!alpm_order) return;
    run_hooks(1);
    list_free(&did_files); list_free(&did_pkgs);
}

/* ---- port trees: CRUX ports, built here from their Pkgfile ---- */

/* the text a signify file signs, if its signature checks out with the key its first line names */
static char *signify(const char *file)
{
    char *t = slurp(file, NULL), *l2, *msg, *kname, *d, *kf = NULL, *kt = NULL, *kl, *ok = NULL;
    unsigned char sig[96], pk[64];
    if (!t || strncmp(t, "untrusted comment: ", 19) || !(l2 = strchr(t, '\n')) || !(msg = strchr(l2 + 1, '\n'))) { say("%s is not signed", file); goto out; }
    *l2++ = 0;
    *msg++ = 0;
    kname = strrchr(t, '/') ? strrchr(t, '/') + 1 : strrchr(t, ' ') + 1;
    d = confdir();
    kf = fmt("%s/keys/%s", d, kname);
    free(d);
    if (!(kt = slurp(kf, NULL)) || !(kl = strchr(kt, '\n'))) say("%s is signed with %s, which is not there", file, kf);
    else if (unbase64(kl + 1, pk) != 42 || unbase64(l2, sig) != 74 || memcmp(pk, "Ed", 2) || memcmp(sig, "Ed", 2) || memcmp(pk + 2, sig + 2, 8))
        say("%s is not signed with %s", file, kf);
    else if (!ed25519_ok(sig + 10, pk + 10, msg, strlen(msg))) say("the signature of %s does not match %s", file, kf);
    else ok = xstrdup(msg);
out:
    free(t); free(kt); free(kf);
    return ok;
}

static char *signed_sum(const char *msg, const char *file)
{
    char *want = fmt("SHA256 (%s) = ", file), *s, *v = NULL;
    for (s = strstr(msg, want); s && !v; s = strstr(s + 1, want))
        if (s == msg || s[-1] == '\n') v = xstrndup(s + strlen(want), strcspn(s + strlen(want), "\n"));
    free(want);
    return v;
}

static int has_line(const char *text, const char *line)
{
    size_t n = strlen(line);
    const char *s;
    for (s = text ? strstr(text, line) : NULL; s; s = strstr(s + 1, line))
        if ((s == text || s[-1] == '\n') && (s[n] == '\n' || !s[n])) return 1;
    return 0;
}

static char *trim(char *s)
{
    char *e;
    while (*s == ' ' || *s == '\t' || *s == '"' || *s == '\'') s++;
    for (e = s + strlen(s); e > s && strchr(" \t\"'", e[-1]); ) *--e = 0;
    return s;
}

/* what the index needs of a Pkgfile: the comments on top and name, version and release */
static void port_entry(struct buf *b, const char *dir, const char *port)
{
    char *f = fmt("%s/%s/Pkgfile", dir, port), *t = slurp(f, NULL), *line, *next, *ver = NULL, *rel = "1", *desc = "", *deps = "", *s, *e;
    free(f);
    if (!t) return;
    for (line = t; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (!strncmp(line, "# Description:", 14)) desc = trim(line + 14);
        else if (!strncmp(line, "# Depends on:", 13)) deps = trim(line + 13);
        else if (!strncmp(line, "version=", 8)) ver = trim(line + 8);
        else if (!strncmp(line, "release=", 8)) rel = trim(line + 8);
        else if (!strncmp(line, "build", 5)) break;
    }
    for (s = deps; *s; s++) if (*s == ',') *s = ' ';
    if (ver && (e = strstr(ver, "${name}"))) { *e = 0; ver = fmt("%s%s%s", ver, port, e + 7); }
    if (ver && !strchr(ver, '$')) {
        s = fmt("P:%s\nV:%s-r%s\nT:%s\nD:%s\nk:-1\n\n", port, ver, rel, desc, deps);
        buf_add(b, s, strlen(s));
        free(s);
    }
    free(t);
}

/* gets the files of the tree REPO lists that changed since the last time, as httpup does, and indexes them. a file
 * that does not come is left out of the REPO kept here, so the next update tries it again */
static int sync_tree(int i)
{
    char *dir = tree_dir(i), *repo = fmt("%s/REPO", dir), *tmp = fmt("%s/REPO.new", dir), *url = fmt("%s/REPO", repo_urls.v[i]), *idx = fmt("%s/INDEX", dir);
    char *old = NULL, *t = NULL, *line, *next;
    struct list urls = { 0 }, files = { 0 }, keep = { 0 }, have = { 0 }, dirs = { 0 };
    struct buf b = { 0 }, r = { 0 };
    int bad = 0, k, lost = 0;
    printf("==> %s\n", url);
    mkpath(dir, 0755);
    if (download(url, tmp)) { say("could not fetch %s", url); bad = 1; goto out; }
    old = slurp(repo, NULL);
    t = slurp(tmp, NULL);
    for (line = t; line && *line; line = next) {
        char *path, *c, *full, *base;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (strncmp(line, "f:", 2) || !(path = strchr(line + 2, ':'))) continue;
        path++;
        if (!(base = strchr(path, '/'))) continue;
        if (*++base == '.' && strcmp(base, ".signature") && strcmp(base, ".footprint")) continue;
        c = clean(path);
        if (!c || strcmp(c, path) || strpbrk(path, "\"\\'")) { say("%s has a bad path in it, %s", url, path); free(c); continue; }
        push(&keep, c);
        full = fmt("%s/%s", dir, path);
        if (!exists(full) || !has_line(old, line)) { unlink(full); push(&urls, fmt("%s/%s", repo_urls.v[i], path)); push(&files, full); }
        else free(full);
    }
    if (urls.n) printf("==> %d files\n", urls.n);
    fetch_all(&urls, &files, dir);
    for (k = 0; k < files.n; k++) lost += !exists(files.v[k]);
    if (lost) { say("%d files of %s did not come, mag update tries again", lost, repo_urls.v[i]); bad = 1; }
    free(t);
    t = slurp(tmp, NULL);
    buf_add(&r, "", 0);
    for (line = t; line && *line; line = next) {
        char *path, *full;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (!strncmp(line, "f:", 2) && (path = strchr(line + 2, ':'))) {
            full = fmt("%s/%s", dir, path + 1);
            k = exists(full);
            free(full);
            if (!k) continue;
        }
        buf_add(&r, line, strlen(line));
        buf_add(&r, "\n", 1);
    }
    k = open(repo, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (k < 0 || write(k, r.p, r.n) != (ssize_t)r.n || close(k) < 0) die("cannot write %s: %s", repo, strerror(errno));
    unlink(tmp);
    walk(dir, "", &have, &dirs);
    for (k = 0; k < have.n; k++)
        if (!has(&keep, have.v[k]) && strcmp(have.v[k], "REPO") && strcmp(have.v[k], "REPO.new") && strcmp(have.v[k], "INDEX")) {
            char *f = fmt("%s/%s", dir, have.v[k]);
            unlink(f);
            free(f);
        }
    buf_add(&b, "", 0);
    free(t);
    t = slurp(repo, NULL);
    for (line = t; line && *line; line = next) {
        char *pf;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (strncmp(line, "d:", 2) || strchr(line + 2, '/')) continue;
        pf = fmt("%s/Pkgfile", line + 2);
        if (has(&keep, pf)) port_entry(&b, dir, line + 2);
        free(pf);
    }
    db_put_file(idx, (char *)b.p);
out:
    list_free(&urls); list_free(&files); list_free(&keep); list_free(&have); list_free(&dirs);
    free(b.p); free(r.p); free(old); free(t); free(dir); free(repo); free(tmp); free(url); free(idx);
    return bad;
}

/* runs a shell script inside the root, with bash if it is there: Pkgfiles are written for it */
static int shell(const char *text)
{
    static const char *const shs[] = { "/bin/bash", "/usr/bin/bash", "/bin/mksh", "/usr/bin/mksh" };
    const char *sh = NULL;
    pid_t pid;
    int i;
    for (i = 0; i < 4 && !sh; i++) { char *f = fmt("%s%s", root, shs[i]); if (exists(f)) sh = shs[i]; free(f); }
    if (!sh) die("building a port needs bash, mag install bash");
    fflush(stdout);
    if ((pid = fork()) < 0) die("cannot fork");
    if (!pid) {
        if (*root && (chroot(root) < 0 || chdir("/") < 0)) { fprintf(stderr, "%s: chroot %s: %s\n", prog, root, strerror(errno)); _exit(126); }
        setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
        execl(sh, sh, "-c", text, (char *)NULL);
        _exit(127);
    }
    return wait_for(pid);
}

static const char *in_root(const char *path) { return path + strlen(root); }

static int is_archive(const char *f)
{
    static const char *const ext[] = { ".tar", ".tar.gz", ".tgz", ".tar.bz2", ".tbz2", ".tar.xz", ".txz", ".tar.lz", ".tar.lzma", ".tar.zst", ".zip" };
    size_t n = strlen(f);
    int i;
    for (i = 0; i < 11; i++) if (n > strlen(ext[i]) && !strcmp(f + n - strlen(ext[i]), ext[i])) return 1 + (i == 10);
    return 0;
}

/* what pkgmk does: the sources, checked against the signed sums, unpacked into $SRC, then build() puts the package in $PKG */
static void build_port(const struct pkg *p, const char *stage)
{
    char *tree = tree_dir(p->repo), *dir = fmt("%s/%s", tree, p->name), *sigf = fmt("%s/.signature", dir), *msg, *sum, *have;
    char *work = fmt("%s/var/tmp/mag/build/%s", root, p->name), *src = fmt("%s/src", work), *list = fmt("%s/sources", work), *cache = fmt("%s/var/cache/mag/src", root);
    char *s, *t, *line, *next;
    struct list files = { 0 }, dirs = { 0 };
    printf("==> building %s %s\n", p->name, p->ver);
    if (!(msg = signify(sigf))) die("not building %s", p->name);
    s = fmt("%s/Pkgfile", dir);
    sum = signed_sum(msg, "Pkgfile");
    have = sha256_file(s);
    if (!sum || !have || strcmp(sum, have)) die("%s: the Pkgfile does not match its .signature", p->name);
    free(s); free(sum); free(have);
    rmtree(work);
    rmtree(stage);
    mkpath(src, 0755);
    mkpath(stage, 0755);
    mkpath(cache, 0755);
    s = fmt("cd '%s' && . ./Pkgfile && for s in \"${source[@]}\"; do printf '%%s\\n' \"$s\"; done > '%s'", in_root(dir), in_root(list));
    if (shell(s)) die("%s: cannot read the Pkgfile", p->name);
    free(s);
    t = slurp(list, NULL);
    for (line = t; line && *line; line = next) {
        char *base, *file, *cmd;
        int remote = strstr(line, "://") != NULL, kind;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        base = strrchr(line, '/') ? strrchr(line, '/') + 1 : line;
        if (!*base || strpbrk(base, "'\\") || !strcmp(base, "..")) die("%s: a source with a bad name, %s", p->name, line);
        file = remote ? fmt("%s/%s", cache, base) : fmt("%s/%s", dir, line);
        if (!(sum = signed_sum(msg, base))) die("%s: %s is not in its .signature", p->name, base);
        have = exists(file) ? sha256_file(file) : NULL;
        if (remote && (!have || strcmp(have, sum))) {
            printf("==> fetching %s\n", line);
            free(have);
            if (download(line, file)) die("could not fetch %s", line);
            have = sha256_file(file);
        }
        if (!have || strcmp(have, sum)) die("%s: %s does not match its .signature", p->name, base);
        kind = is_archive(base);
        if (kind == 2) cmd = fmt("unzip -qo '%s' -d '%s'", in_root(file), in_root(src));
        else if (kind) cmd = fmt("tar -C '%s' -xf '%s'", in_root(src), in_root(file));
        else cmd = fmt("cp '%s' '%s/'", in_root(file), in_root(src));
        if (shell(cmd)) die("%s: cannot unpack %s", p->name, base);
        free(cmd); free(file); free(sum); free(have);
    }
    free(t);
    s = fmt("set -e\n"
            "[ -f /etc/mag/build.conf ] && . /etc/mag/build.conf\n"
            "export CFLAGS=\"${CFLAGS:--O2 -pipe}\" CXXFLAGS=\"${CXXFLAGS:-${CFLAGS:--O2 -pipe}}\" MAKEFLAGS=\"${MAKEFLAGS:--j$(nproc)}\"\n"
            "export PKG='%s' SRC='%s' PKGMK_ROOT='%s'\n"
            "cd \"$PKGMK_ROOT\"\n"
            ". ./Pkgfile\n"
            "cd \"$SRC\"\n"
            "(set -e -x; build)\n"
            "cd \"$PKG\"\n"
            "rm -f usr/share/info/dir\n"
            "if command -v strip >/dev/null; then\n"
            "  find . -type f \\( -perm -100 -o -name '*.so' -o -name '*.so.*' \\) -exec strip --strip-unneeded {} + 2>/dev/null || :\n"
            "fi\n", in_root(stage), in_root(src), in_root(dir));
    if (shell(s)) die("%s did not build, what it left is in %s", p->name, work);
    free(s);
    walk(stage, "", &files, &dirs);
    if (!files.n) die("%s built nothing", p->name);
    list_free(&files); list_free(&dirs);
    rmtree(work);
    free(tree); free(dir); free(sigf); free(msg); free(work); free(src); free(list); free(cache);
}

/* ---- Void's srcpkgs and Exherbo's exheres: a git tree, fetched whole, built with the tree's own helpers ---- */

static int match(const char *p, const char *s)
{
    if (*p == '*') return match(p + 1, s) || (*s && match(p, s + 1));
    if (!*p) return !*s;
    return *s && (*p == '?' || *p == *s) && match(p + 1, s + 1);
}

struct var { char *k, *v; };

static const char *var_get(const struct var *vs, int n, const char *k)
{
    while (n--) if (!strcmp(vs[n].k, k)) return vs[n].v;
    return NULL;
}

/* $x and ${x} of the variables set above it; anything harder stays as it is */
static char *expand(const char *v, const struct var *vs, int n)
{
    struct buf b = { 0 };
    buf_add(&b, "", 0);
    while (*v) {
        if (*v == '$') {
            const char *s = v + 1 + (v[1] == '{'), *e, *val;
            char *k;
            for (e = s; isalnum((unsigned char)*e) || *e == '_'; e++) {}
            if (e > s && (v[1] != '{' || *e == '}')) {
                k = xstrndup(s, e - s);
                val = var_get(vs, n, k);
                free(k);
                if (val) { buf_add(&b, val, strlen(val)); v = e + (v[1] == '{'); continue; }
            }
        }
        buf_add(&b, v++, 1);
    }
    return (char *)b.p;
}

/* the variables a recipe sets at the top level, outside its functions, ifs and cases */
static int top_vars(char *t, struct var **out)
{
    struct var *vs = NULL;
    int n = 0, infn = 0, j;
    char *line, *next, *s;
    for (s = t; (s = strstr(s, "\\\n")); ) s[0] = s[1] = ' ';
    for (line = t; line && *line; line = next) {
        char *k, *v, *val;
        int add;
        size_t l;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        l = strlen(line);
        if (infn) { infn = *line != '}'; continue; }
        if (!isspace((unsigned char)*line) && strstr(line, "()") && l && line[l - 1] == '{') { infn = 1; continue; }
        if (!strncmp(line, "require ", 8)) { vs = xrealloc(vs, (n + 1) * sizeof *vs); vs[n].k = xstrdup("require"); vs[n++].v = xstrdup(line + 8); continue; }
        for (k = line; isalnum((unsigned char)*k) || *k == '_'; k++) {}
        if (k == line || (*k != '=' && (k[0] != '+' || k[1] != '='))) continue;
        add = *k == '+';
        *k = 0;
        v = k + 1 + add;
        if (*v == '"' || *v == '\'') {
            char q = *v++, *e;
            for (;;) {
                for (e = v; *e && (*e != q || (q == '"' && e > v && e[-1] == '\\')); e++) {}
                if (*e || !next) { *e = 0; break; }
                next[-1] = '\n';
                e = strchr(next, '\n');
                next = e ? (*e = 0, e + 1) : NULL;
            }
        } else v[strcspn(v, " \t#;")] = 0;
        val = expand(v, vs, n);
        for (j = n - 1; j >= 0 && strcmp(vs[j].k, line); j--) {}
        if (j >= 0 && add) { char *s = fmt("%s%s", vs[j].v, val); free(vs[j].v); free(val); vs[j].v = s; }
        else if (j >= 0) { free(vs[j].v); vs[j].v = val; }
        else { vs = xrealloc(vs, (n + 1) * sizeof *vs); vs[n].k = xstrdup(line); vs[n++].v = val; }
    }
    *out = vs;
    return n;
}

static void vars_free(struct var *vs, int n)
{
    while (n--) { free(vs[n].k); free(vs[n].v); }
    free(vs);
}

static void entry(struct buf *b, const char *name, const char *ver, const char *desc, const char *deps, const char *prov, const char *path)
{
    char *s = fmt("P:%s\nV:%s\nT:%s\nD:%s\np:%s\nC:%s\nk:-1\n\n", name, ver, desc ? desc : "", deps, prov ? prov : "", path ? path : "");
    char *c;
    for (c = s; *c; c++) if (*c == '\t') *c = ' ';
    buf_add(b, s, strlen(s));
    free(s);
}

static void void_deps(struct buf *d, const char *s)
{
    struct list w = words(s);
    int i;
    for (i = 0; i < w.n; i++) {
        char *n = w.v[i], *dash;
        if (!strncmp(n, "virtual?", 8)) n += 8;
        n[strcspn(n, "<>=")] = 0;
        if ((dash = strrchr(n, '-')) && strchr(dash, '_') && isdigit((unsigned char)dash[1])) *dash = 0;
        if (*n && !strchr(n, '$')) { buf_add(d, " ", 1); buf_add(d, n, strlen(n)); }
        if (!strcmp(n, "automake") || !strcmp(n, "libtool")) buf_add(d, " autoconf", 9);
    }
    list_free(&w);
}

static int void_arch_ok(const char *archs)
{
    const char *m = !strcmp(arch, "x86") ? "i686-musl" : !strcmp(arch, "x86_64") ? "x86_64-musl" : arch;
    struct list w = words(archs);
    int i, pos = 0, in = 0, out = 0;
    for (i = 0; i < w.n; i++) {
        if (*w.v[i] == '~') out |= match(w.v[i] + 1, m);
        else { pos = 1; in |= match(w.v[i], m); }
    }
    list_free(&w);
    return !out && (!pos || in);
}

static void void_entry(struct buf *b, const char *dir, const char *name, const char *prov)
{
    static const char *const tools[][2] = { { "cmake", "cmake" }, { "meson", "meson" }, { "perl-module", "perl" }, { "cargo", "cargo" }, { "go", "go" },
                                            { "python3-module", "python3 py3-setuptools" }, { "python3-pep517", "python3 py3-build py3-installer" } };
    char *f = fmt("%s/srcpkgs/%s/template", dir, name), *t = slurp(f, NULL), *ver;
    const char *v, *r, *a, *bs;
    struct var *vs;
    struct buf d = { 0 };
    int n, i;
    free(f);
    if (!t) return;
    n = top_vars(t, &vs);
    v = var_get(vs, n, "version");
    r = var_get(vs, n, "revision");
    a = var_get(vs, n, "archs");
    if (v && !strchr(v, '$') && !var_get(vs, n, "broken") && !(a && strcmp(a, "noarch") && !void_arch_ok(a))) {
        buf_add(&d, "", 0);
        void_deps(&d, var_get(vs, n, "hostmakedepends") ? var_get(vs, n, "hostmakedepends") : "");
        void_deps(&d, var_get(vs, n, "makedepends") ? var_get(vs, n, "makedepends") : "");
        void_deps(&d, var_get(vs, n, "depends") ? var_get(vs, n, "depends") : "");
        if ((bs = var_get(vs, n, "build_style")))
            for (i = 0; i < 7; i++) if (!strcmp(bs, tools[i][0])) { buf_add(&d, " ", 1); buf_add(&d, tools[i][1], strlen(tools[i][1])); }
        ver = fmt("%s-r%s", v, r ? r : "1");
        entry(b, name, ver, var_get(vs, n, "short_desc"), (char *)d.p + (d.n > 0), prov, NULL);
        free(ver);
        free(d.p);
    }
    vars_free(vs, n);
    free(t);
}

static void void_index(struct buf *b, const char *dir)
{
    char *sp = fmt("%s/srcpkgs", dir);
    struct list names = { 0 }, subs = { 0 }, mains = { 0 };
    DIR *d = opendir(sp);
    struct dirent *e;
    int i, j;
    while (d && (e = readdir(d))) if (e->d_name[0] != '.') push(&names, xstrdup(e->d_name));
    if (d) closedir(d);
    if (names.n) qsort(names.v, names.n, sizeof *names.v, cmp_str);
    for (i = 0; i < names.n; i++) {
        char *f = fmt("%s/%s", sp, names.v[i]), to[256];
        ssize_t k = readlink(f, to, sizeof to - 1);
        if (k > 0) { to[k] = 0; push(&subs, xstrdup(names.v[i])); push(&mains, xstrdup(to)); }
        free(f);
    }
    for (i = 0; i < names.n; i++) {
        struct buf p = { 0 };
        if (has(&subs, names.v[i])) continue;
        buf_add(&p, "", 0);
        for (j = 0; j < subs.n; j++) if (!strcmp(mains.v[j], names.v[i])) { if (p.n) buf_add(&p, " ", 1); buf_add(&p, subs.v[j], strlen(subs.v[j])); }
        void_entry(b, dir, names.v[i], (char *)p.p);
        free(p.p);
    }
    list_free(&names); list_free(&subs); list_free(&mains);
    free(sp);
}

/* the build and run dependencies of an exheres, without what an option turns on: those are off here */
static void exherbo_deps(struct buf *d, const char *s)
{
    struct list w = words(s);
    int i, ann = 0, use = 1, off = 0, depth = 0, offat = 0;
    for (i = 0; i < w.n; i++) {
        char *t = w.v[i], *n;
        size_t l = strlen(t);
        if (!strncmp(t, "[[", 2)) { ann++; continue; }
        if (ann) { if (!strcmp(t, "]]")) ann--; continue; }
        if (!strcmp(t, "(")) { depth++; continue; }
        if (!strcmp(t, ")")) { if (off && depth == offat) off = 0; depth--; continue; }
        if (l > 1 && t[l - 1] == '?') { if (!off) { off = 1; offat = depth + 1; } continue; }
        if (l > 1 && t[l - 1] == ':' && !strchr(t, '/')) { t[l - 1] = 0; use = !strcmp(t, "build") || !strcmp(t, "run") || !strcmp(t, "build+run"); continue; }
        if (!use || off || *t == '!' || !(n = strrchr(t, '/'))) continue;
        n++;
        n[strcspn(n, "[:")] = 0;
        if (*n && !strchr(n, '$')) { buf_add(d, " ", 1); buf_add(d, n, strlen(n)); }
    }
    list_free(&w);
}

static void exherbo_entry(struct buf *b, const char *dir, const char *rel, const char *pn, const char *file)
{
    char *f = fmt("%s/%s", dir, rel), *t = slurp(f, NULL), *ver = xstrndup(file + strlen(pn) + 1, strlen(file) - strlen(pn) - 1 - 10);
    const char *pl, *rq, *plat = !strcmp(arch, "x86") ? "x86" : "amd64";
    struct var *vs;
    struct buf d = { 0 };
    int n, ok = 1;
    free(f);
    if (!t || strstr(ver, "scm")) { free(t); free(ver); return; }
    n = top_vars(t, &vs);
    if ((pl = var_get(vs, n, "PLATFORMS"))) {
        struct list w = words(pl);
        int i;
        for (i = 0, ok = 0; i < w.n; i++) ok |= !strcmp(w.v[i] + (*w.v[i] == '~'), plat);
        list_free(&w);
    }
    if (ok) {
        buf_add(&d, "", 0);
        exherbo_deps(&d, var_get(vs, n, "DEPENDENCIES") ? var_get(vs, n, "DEPENDENCIES") : "");
        if ((rq = var_get(vs, n, "require"))) {
            if (strstr(rq, "autotools")) buf_add(&d, " autoconf automake libtool", 26);
            if (strstr(rq, "cmake")) buf_add(&d, " cmake", 6);
            if (strstr(rq, "meson")) buf_add(&d, " meson", 6);
        }
        entry(b, pn, ver, var_get(vs, n, "SUMMARY"), (char *)d.p + (d.n > 0), NULL, rel);
        free(d.p);
    }
    vars_free(vs, n);
    free(t);
    free(ver);
}

static void exherbo_index(struct buf *b, const char *dir)
{
    char *pd = fmt("%s/packages", dir);
    struct list cats = { 0 };
    DIR *d = opendir(pd), *d2, *d3;
    struct dirent *e;
    int i;
    while (d && (e = readdir(d))) if (e->d_name[0] != '.') push(&cats, xstrdup(e->d_name));
    if (d) closedir(d);
    for (i = 0; i < cats.n; i++) {
        char *cd = fmt("%s/%s", pd, cats.v[i]);
        if ((d2 = opendir(cd))) {
            while ((e = readdir(d2))) {
                char *pn = xstrdup(e->d_name), *dd = fmt("%s/%s", cd, pn);
                struct dirent *e3;
                if (*pn != '.' && (d3 = opendir(dd))) {
                    while ((e3 = readdir(d3))) {
                        size_t l = strlen(e3->d_name);
                        if (l > strlen(pn) + 11 && !strncmp(e3->d_name, pn, strlen(pn)) && e3->d_name[strlen(pn)] == '-' && !strcmp(e3->d_name + l - 10, ".exheres-0")) {
                            char *rel = fmt("packages/%s/%s/%s", cats.v[i], pn, e3->d_name);
                            exherbo_entry(b, dir, rel, pn, e3->d_name);
                            free(rel);
                        }
                    }
                    closedir(d3);
                }
                free(pn); free(dd);
            }
            closedir(d2);
        }
        free(cd);
    }
    list_free(&cats);
    free(pd);
}

/* github and gitlab give a tarball of a branch; a line can also be the tarball itself */
static char *archive_url(const char *u)
{
    size_t n = strlen(u);
    const char *b = strrchr(u, '/');
    if ((n > 7 && !strcmp(u + n - 7, ".tar.gz")) || (n > 4 && !strcmp(u + n - 4, ".tgz"))) return xstrdup(u);
    if (strstr(u, "://github.com/")) return fmt("%s/archive/refs/heads/master.tar.gz", u);
    return fmt("%s/-/archive/master/%s-master.tar.gz", u, b ? b + 1 : u);
}

static int sync_archive(int i)
{
    char *dir = tree_dir(i), *url = archive_url(repo_urls.v[i]), *tgz = fmt("%s/tree.tar.gz", dir), *tmp = fmt("%s/new", dir), *tree = fmt("%s/tree", dir), *idx = fmt("%s/INDEX", dir), *top = NULL;
    struct in *r = xmalloc(sizeof *r);
    struct tar t;
    struct buf b = { 0 };
    DIR *d;
    struct dirent *e;
    int fd, bad = 0;
    printf("==> %s\n", url);
    mkpath(dir, 0755);
    if (download(url, tgz)) { say("could not fetch %s", url); bad = 1; goto out; }
    rmtree(tmp);
    mkpath(tmp, 0755);
    memset(&t, 0, sizeof t);
    t.dir = tmp;
    if ((fd = open(tgz, O_RDONLY)) < 0) die("cannot read %s", tgz);
    in_open(r, fd, 0);
    do {
        if (gunzip(r, tar_out, &t) || t.bad) { bad = 1; break; }
    } while (!in_eof(r));
    tar_free(&t);
    close(fd);
    unlink(tgz);
    if (!bad && (d = opendir(tmp))) {
        while ((e = readdir(d))) if (e->d_name[0] != '.') { if (top) bad = 1; else top = fmt("%s/%s", tmp, e->d_name); }
        closedir(d);
    }
    if (bad || !top) { say("%s did not unpack into one directory", url); bad = 1; goto out; }
    rmtree(tree);
    if (rename(top, tree) < 0) die("cannot rename %s: %s", top, strerror(errno));
    buf_add(&b, "", 0);
    if (kinds[i] == VOID) void_index(&b, tree); else exherbo_index(&b, tree);
    db_put_file(idx, (char *)b.p);
out:
    rmtree(tmp);
    free(r); free(b.p); free(dir); free(url); free(tgz); free(tmp); free(tree); free(idx); free(top);
    return bad;
}

static const char void_sh[] =
    "export XBPS_COMMONDIR=$MAG_TREE/common XBPS_SRCPKGDIR=$MAG_TREE/srcpkgs XBPS_BUILDSTYLEDIR=$MAG_TREE/common/build-style\n"
    "case $MAG_ARCH in x86) XBPS_MACHINE=i686-musl XBPS_WORDSIZE=32 ;; *) XBPS_MACHINE=$MAG_ARCH-musl XBPS_WORDSIZE=64 ;; esac\n"
    "export XBPS_MACHINE XBPS_TARGET_MACHINE=$XBPS_MACHINE XBPS_TARGET_LIBC=musl XBPS_WORDSIZE XBPS_TARGET_WORDSIZE=\n"
    "export XBPS_BUILDDIR=$MAG_WORK XBPS_SRCDISTDIR=$MAG_SRC XBPS_STATEDIR=$MAG_WORK/.xbps XBPS_MAKEJOBS=$(nproc)\n"
    ". $XBPS_COMMONDIR/build-profiles/$XBPS_MACHINE.sh\n"
    "export XBPS_TRIPLET XBPS_CROSS_TRIPLET= CROSS_BUILD=\n"
    "msg_normal() { printf '==> %b' \"$*\"; }\n"
    "msg_warn() { printf 'warning: %b' \"$*\" >&2; }\n"
    "msg_red() { msg_warn \"$@\"; }\n"
    "msg_verbose() { :; }\n"
    "msg_error() { printf '%b' \"$*\" >&2; exit 1; }\n"
    "for f in archive install misc options python replace-interpreter vsed; do . $XBPS_COMMONDIR/environment/setup/$f.sh; done\n"
    ". $XBPS_SRCPKGDIR/$MAG_PORT/template\n"
    "for f in $build_options_default; do eval \"build_option_$f=1\"; done\n"
    "if [ -n \"$build_style\" ]; then\n"
    "    [ ! -r $XBPS_COMMONDIR/environment/build-style/$build_style.sh ] || . $XBPS_COMMONDIR/environment/build-style/$build_style.sh\n"
    "    . $XBPS_BUILDSTYLEDIR/$build_style.sh\n"
    "fi\n"
    ". $XBPS_SRCPKGDIR/$MAG_PORT/template\n"
    "sourcepkg=$pkgname pkgver=$pkgname-${version}_$revision\n"
    "wrksrc=$XBPS_BUILDDIR/$pkgname-$version\n"
    "FILESDIR=$XBPS_SRCPKGDIR/$pkgname/files PATCHESDIR=$XBPS_SRCPKGDIR/$pkgname/patches\n"
    "export XBPS_WRAPPERDIR=$XBPS_STATEDIR/wrappers XBPS_BUILDHELPERDIR=$XBPS_COMMONDIR/build-helper\n"
    "if [ \"$MAG_STEP\" = list ]; then\n"
    "    exec > \"$MAG_OUT\"\n"
    "    set -- $checksum\n"
    "    for f in $distfiles; do\n"
    "        c=${f#*>} c=${c##*/}\n"
    "        printf '%s\\t%s/%s\\t%s\\n' \"${f%>*}\" \"$pkgname-$version\" \"$c\" \"$1\"\n"
    "        shift\n"
    "    done\n"
    "    exit 0\n"
    "fi\n"
    "[ -z \"$broken\" ] || msg_error \"$pkgver is broken in Void: $broken\\n\"\n"
    "[ -f /etc/mag/build.conf ] && . /etc/mag/build.conf\n"
    "export CFLAGS=\"${CFLAGS:--O2 -pipe}\" CXXFLAGS=\"${CXXFLAGS:-${CFLAGS:--O2 -pipe}}\" LDFLAGS\n"
    "export CC=cc CXX=c++ CPP=cpp LD=ld AR=ar AS=as RANLIB=ranlib STRIP=strip NM=nm OBJDUMP=objdump OBJCOPY=objcopy READELF=readelf PKG_CONFIG=pkg-config\n"
    "[ -z \"$disable_parallel_build\" ] || XBPS_MAKEJOBS=1\n"
    "makejobs=-j$XBPS_MAKEJOBS DESTDIR=$MAG_DEST PKGDESTDIR=$MAG_DEST\n"
    "mkdir -p \"$XBPS_STATEDIR\" \"$XBPS_WRAPPERDIR\" \"$DESTDIR\" || exit 1\n"
    "for f in $build_helper; do . $XBPS_BUILDHELPERDIR/$f.sh || exit 1; done\n"
    "cd_wrksrc() { if [ -d \"$wrksrc/$build_wrksrc\" ]; then cd \"$wrksrc/$build_wrksrc\"; elif [ -d \"$wrksrc\" ]; then cd \"$wrksrc\"; fi; }\n"
    "run() { (set -E -x; trap 'exit 1' ERR; \"$@\") || msg_error \"$pkgver: $1 failed\\n\"; }\n"
    "hooks() { local f; for f in \"$@\"; do [ -r $XBPS_COMMONDIR/hooks/$f.sh ] || continue; unset -f hook; . $XBPS_COMMONDIR/hooks/$f.sh; cd_wrksrc; run hook; done; }\n"
    "step() {\n"
    "    local s=$1\n"
    "    shift\n"
    "    cd_wrksrc\n"
    "    hooks $(for h in \"$@\"; do echo pre-$s/$h; done)\n"
    "    if declare -f pre_$s >/dev/null; then cd_wrksrc; run pre_$s; fi\n"
    "    cd_wrksrc\n"
    "    if declare -f do_$s >/dev/null; then run do_$s\n"
    "    else hooks do-$s/00-distfiles do-$s/00-patches\n"
    "    fi\n"
    "    if declare -f post_$s >/dev/null; then cd_wrksrc; run post_$s; fi\n"
    "}\n"
    "mkdir -p \"$wrksrc\"\n"
    "step extract\n"
    "step patch\n"
    ". $XBPS_COMMONDIR/environment/configure/gnu-configure-args.sh\n"
    "step configure 01-override-config\n"
    "step build\n"
    "step install\n"
    "cd \"$DESTDIR\" || exit 1\n"
    "if [ -d usr/lib64 ] && [ ! -L usr/lib64 ]; then mkdir -p usr/lib; cp -a usr/lib64/. usr/lib/; rm -rf usr/lib64; fi\n"
    "find . -name '*.la' -delete\n"
    "rm -f usr/share/info/dir\n"
    "if command -v strip >/dev/null; then\n"
    "    find . -type f \\( -perm -100 -o -name '*.so' -o -name '*.so.*' \\) -exec strip --strip-unneeded {} + 2>/dev/null || :\n"
    "fi\n"
    "find . -depth -type d -empty -delete\n";


static const char exherbo_sh[] =
    "shopt -s extglob\n"
    "die() { echo \"${PNV:-mag}: $*\" >&2; exit 1; }\n"
    "nonfatal() { \"$@\"; }\n"
    "edo() { echo \"$*\" >&2; \"$@\" || die \"$* failed\"; }\n"
    "einfo() { echo \" * $*\"; }\n"
    "elog() { einfo \"$@\"; }\n"
    "ewarn() { echo \" * $*\" >&2; }\n"
    "eerror() { ewarn \"$@\"; }\n"
    "ebegin() { einfo \"$@\"; }\n"
    "eend() { return ${1:-0}; }\n"
    "has() { local x=$1 i; shift; for i in \"$@\"; do [[ $i == \"$x\" ]] && return 0; done; return 1; }\n"
    "hasq() { has \"$@\"; }\n"
    "illegal_in_global_scope() { :; }\n"
    "esandbox() { :; }\n"
    "expecting_tests() { false; }\n"
    "CHOST=$(cc -dumpmachine)\n"
    "exhost() {\n"
    "    case $1 in\n"
    "    --target|--host|--build) echo \"$CHOST\" ;;\n"
    "    --tool-prefix) echo ;;\n"
    "    --is-native) return 0 ;;\n"
    "    *) echo \"$CHOST\" ;;\n"
    "    esac\n"
    "}\n"
    "has_version() { local p=${1##*/}; p=${p%%[:\\[]*}; [[ -d /var/lib/mag/$p ]]; }\n"
    "best_version() { local p=${1##*/}; p=${p%%[:\\[]*}; [[ -f /var/lib/mag/$p/version ]] && echo \"$1-$(cat /var/lib/mag/$p/version)\"; }\n"
    "\n"
    "vcmp() {\n"
    "    local IFS=._- a b i x y\n"
    "    a=($1) b=($2)\n"
    "    for ((i = 0; i < ${#a[@]} || i < ${#b[@]}; i++)); do\n"
    "        x=${a[i]:-0} y=${b[i]:-0}\n"
    "        [[ $x == \"$y\" ]] && continue\n"
    "        if [[ $x =~ ^[0-9]+$ && $y =~ ^[0-9]+$ ]]; then (( 10#$x > 10#$y )); return; fi\n"
    "        [[ $x > $y ]]; return\n"
    "    done\n"
    "    return 1\n"
    "}\n"
    "ever() {\n"
    "    local c=$1 v\n"
    "    shift\n"
    "    case $c in\n"
    "    is_scm) v=${1:-$PV}; [[ $v == scm || $v == *-scm ]] ;;\n"
    "    major) v=${1:-$PV}; echo \"${v%%[._-]*}\" ;;\n"
    "    range)\n"
    "        local a=${1%-*} b=${1#*-} i=1 out= p\n"
    "        [[ $1 == *-* ]] || b=$a\n"
    "        [[ -z $b ]] && b=99\n"
    "        v=${2:-$PV}\n"
    "        for p in ${v//[._-]/ }; do\n"
    "            if (( i >= a && i <= b )); then out+=${out:+.}$p; fi\n"
    "            ((i++))\n"
    "        done\n"
    "        echo \"$out\" ;;\n"
    "    at_least) v=${2:-$PV}; [[ $v == \"$1\" ]] || vcmp \"$v\" \"$1\" ;;\n"
    "    replace) v=${3:-$PV}; local n=$1 r=$2 i=0 out= ch; for ((k=0; k<${#v}; k++)); do ch=${v:k:1}; if [[ $ch == [._-] ]]; then ((++i)); [[ $i == \"$n\" ]] && ch=$r; fi; out+=$ch; done; echo \"$out\" ;;\n"
    "    replace_all) v=${2:-$PV}; echo \"${v//[._-]/$1}\" ;;\n"
    "    delete) ever replace \"$1\" '' \"${2:-$PV}\" ;;\n"
    "    delete_all) v=${1:-$PV}; echo \"${v//[._-]/}\" ;;\n"
    "    split) v=${1:-$PV}; echo \"${v//[._-]/ }\" ;;\n"
    "    split_all) v=${1:-$PV}; echo \"${v//[._-]/ }\" ;;\n"
    "    remainder) v=${1:-$PV}; echo \"${v#*[._-]}\" ;;\n"
    "    *) die \"ever $c is not known here\" ;;\n"
    "    esac\n"
    "}\n"
    "\n"
    "declare -A EXP\n"
    "exlib_of() { local f=${BASH_SOURCE[2]##*/}; echo \"${f%.exlib}\"; }\n"
    "myexparam() {\n"
    "    local b= x=$(exlib_of) k v\n"
    "    [[ $1 == -b ]] && shift\n"
    "    k=${1%%=*} v=${1#*=}\n"
    "    [[ $1 == *=* ]] || v=\n"
    "    if [[ $v == '[' ]]; then\n"
    "        shift; v=\n"
    "        while [[ $# -gt 0 && $1 != ']' ]]; do v+=${v:+ }$1; shift; done\n"
    "    fi\n"
    "    k=${k%\\[\\]}\n"
    "    [[ -v EXP[$x:$k] ]] || EXP[$x:$k]=$v\n"
    "}\n"
    "exparam() {\n"
    "    local b= var= x=$(exlib_of) k\n"
    "    [[ $1 == -b ]] && { b=1; shift; }\n"
    "    [[ $1 == -v ]] && { var=$2; shift 2; }\n"
    "    k=${1%\\[@\\]}\n"
    "    if [[ -n $b ]]; then [[ ${EXP[$x:$k]} == true ]]; return; fi\n"
    "    if [[ -n $var ]]; then\n"
    "        if [[ $1 == *'[@]' ]]; then eval \"$var=(${EXP[$x:$k]})\"; else printf -v \"$var\" '%s' \"${EXP[$x:$k]}\"; fi\n"
    "    else echo \"${EXP[$x:$k]}\"\n"
    "    fi\n"
    "}\n"
    "declare -A LOADED\n"
    "require() {\n"
    "    local name f d k v\n"
    "    while [[ $# -gt 0 ]]; do\n"
    "        name=$1; shift\n"
    "        if [[ $1 == '[' ]]; then\n"
    "            shift\n"
    "            while [[ $# -gt 0 && $1 != ']' ]]; do\n"
    "                k=${1%%=*} v=${1#*=}\n"
    "                shift\n"
    "                if [[ $v == '[' ]]; then\n"
    "                    v=\n"
    "                    while [[ $1 != ']' ]]; do v+=${v:+ }$1; shift; done\n"
    "                    shift\n"
    "                fi\n"
    "                EXP[$name:$k]=$v\n"
    "            done\n"
    "            shift\n"
    "        fi\n"
    "        [[ -n ${LOADED[$name]} ]] && continue\n"
    "        LOADED[$name]=1\n"
    "        f=\n"
    "        for d in \"$PKGDIR\" \"$MAG_TREE/packages/$CATEGORY\" \"$MAG_TREE/exlibs\"; do\n"
    "            [[ -f $d/$name.exlib ]] && { f=$d/$name.exlib; break; }\n"
    "        done\n"
    "        [[ -n $f ]] || die \"no exlib $name\"\n"
    "        source \"$f\"\n"
    "    done\n"
    "}\n"
    "export_exlib_phases() {\n"
    "    local x=$(exlib_of) p\n"
    "    for p in \"$@\"; do eval \"$p() { ${x}_$p \\\"\\$@\\\"; }\"; done\n"
    "}\n"
    "\n"
    "declare -A OPT\n"
    "for o in ncurses truetype crypt openssl ssl bash-completion vim-syntax parts:binaries parts:configuration parts:data parts:development parts:documentation parts:libraries libc:musl providers:eudev providers:openssl providers:libressl providers:elfutils providers:ijg-jpeg providers:jpeg-turbo providers:gtk3 providers:qt5 providers:pkgconf; do OPT[$o]=1; done\n"
    "case $MAG_ARCH in x86) OPT[platform:x86]=1 ;; *) OPT[platform:amd64]=1 ;; esac\n"
    "option() { local o=$1; [[ $o == '!'* ]] && { ! option \"${o#!}\"; return; }; [[ -n ${OPT[$o]} ]]; }\n"
    "optionq() { option \"$@\"; }\n"
    "optionv() { option \"$1\" && echo \"${1##*:}\"; }\n"
    "option_enable() {\n"
    "    set -- $*\n"
    "    local o=$1 f=${2:-${1##*:}} v=$3\n"
    "    if option \"$o\"; then echo \"--enable-$f${v:+=$v}\"; else echo \"--disable-$f\"; fi\n"
    "}\n"
    "option_with() {\n"
    "    set -- $*\n"
    "    local o=$1 f=${2:-${1##*:}} v=$3\n"
    "    if option \"$o\"; then echo \"--with-$f${v:+=$v}\"; else echo \"--without-$f\"; fi\n"
    "}\n"
    "\n"
    "into() { DESTTREE=$1; }\n"
    "insinto() { INSDESTTREE=$1; }\n"
    "exeinto() { EXEDESTTREE=$1; }\n"
    "docinto() { DOCDESTTREE=$1; }\n"
    "insopts() { :; }\n"
    "exeopts() { :; }\n"
    "dodir() { local d; for d; do mkdir -p \"$IMAGE/$d\"; done; }\n"
    "keepdir() { dodir \"$@\"; local d; for d; do touch \"$IMAGE/$d/.keep\"; done; }\n"
    "doins() {\n"
    "    local r= f\n"
    "    [[ $1 == -r ]] && { r=-r; shift; }\n"
    "    mkdir -p \"$IMAGE/$INSDESTTREE\"\n"
    "    for f; do cp -pP $r \"$f\" \"$IMAGE/$INSDESTTREE/\" || die \"doins $f\"; done\n"
    "}\n"
    "newins() { mkdir -p \"$IMAGE/$INSDESTTREE\"; cp -p \"$1\" \"$IMAGE/$INSDESTTREE/$2\" || die \"newins $1\"; }\n"
    "doexe() { local f; mkdir -p \"$IMAGE/$EXEDESTTREE\"; for f; do install -m755 \"$f\" \"$IMAGE/$EXEDESTTREE/\" || die \"doexe $f\"; done; }\n"
    "newexe() { mkdir -p \"$IMAGE/$EXEDESTTREE\"; install -m755 \"$1\" \"$IMAGE/$EXEDESTTREE/$2\" || die \"newexe $1\"; }\n"
    "dobin() { local f; mkdir -p \"$IMAGE/usr/$CHOST/bin\"; for f; do install -m755 \"$f\" \"$IMAGE/usr/$CHOST/bin/\" || die \"dobin $f\"; done; }\n"
    "newbin() { mkdir -p \"$IMAGE/usr/$CHOST/bin\"; install -m755 \"$1\" \"$IMAGE/usr/$CHOST/bin/$2\" || die \"newbin $1\"; }\n"
    "dosbin() { dobin \"$@\"; }\n"
    "newsbin() { newbin \"$@\"; }\n"
    "dolib() { local f; mkdir -p \"$IMAGE/usr/$CHOST/lib\"; for f; do cp -pP \"$f\" \"$IMAGE/usr/$CHOST/lib/\" || die \"dolib $f\"; done; }\n"
    "dolib.so() { dolib \"$@\"; }\n"
    "dolib.a() { dolib \"$@\"; }\n"
    "doheader() { local f; mkdir -p \"$IMAGE/usr/$CHOST/include\"; for f; do cp -p \"$f\" \"$IMAGE/usr/$CHOST/include/\" || die \"doheader $f\"; done; }\n"
    "dodoc() {\n"
    "    local r= f\n"
    "    [[ $1 == -r ]] && { r=-r; shift; }\n"
    "    mkdir -p \"$IMAGE/usr/share/doc/$PNVR/$DOCDESTTREE\"\n"
    "    for f; do [[ -e $f ]] && cp -p $r \"$f\" \"$IMAGE/usr/share/doc/$PNVR/$DOCDESTTREE/\"; done\n"
    "    return 0\n"
    "}\n"
    "newdoc() { mkdir -p \"$IMAGE/usr/share/doc/$PNVR\"; cp -p \"$1\" \"$IMAGE/usr/share/doc/$PNVR/$2\"; }\n"
    "doman() {\n"
    "    local f s\n"
    "    for f; do\n"
    "        s=${f##*.}\n"
    "        [[ $s == [0-9n]* ]] || continue\n"
    "        mkdir -p \"$IMAGE/usr/share/man/man${s:0:1}\"\n"
    "        cp -p \"$f\" \"$IMAGE/usr/share/man/man${s:0:1}/\" || die \"doman $f\"\n"
    "    done\n"
    "}\n"
    "newman() { local s=${2##*.}; mkdir -p \"$IMAGE/usr/share/man/man${s:0:1}\"; cp -p \"$1\" \"$IMAGE/usr/share/man/man${s:0:1}/$2\"; }\n"
    "dosym() { mkdir -p \"$IMAGE/$(dirname \"$2\")\"; ln -sfn \"$1\" \"$IMAGE/$2\"; }\n"
    "emagicdocs() {\n"
    "    local f\n"
    "    for f in README* AUTHORS ChangeLog NEWS THANKS TODO BUGS FAQ CHANGES* \"${DEFAULT_SRC_INSTALL_EXTRA_DOCS[@]}\"; do\n"
    "        [[ -f $f && -s $f ]] && dodoc \"$f\"\n"
    "    done\n"
    "    return 0\n"
    "}\n"
    "alternatives_for() { :; }\n"
    "expart() { :; }\n"
    "here_to() { mkdir -p \"$IMAGE/$1\"; cat > \"$IMAGE/$1/$2\"; chmod \"$3\" \"$IMAGE/$1/$2\"; }\n"
    "hereins() { here_to \"$INSDESTTREE\" \"$1\" 644; }\n"
    "hereexe() { here_to \"$EXEDESTTREE\" \"$1\" 755; }\n"
    "herebin() { here_to \"usr/$CHOST/bin\" \"$1\" 755; }\n"
    "hereenvd() { here_to etc/env.d \"$1\" 644; }\n"
    "hereconfd() { here_to etc/conf.d \"$1\" 644; }\n"
    "hereinitd() { here_to etc/init.d \"$1\" 755; }\n"
    "heredoc() { here_to \"usr/share/doc/$PNVR\" \"$1\" 644; }\n"
    "\n"
    "expatch() {\n"
    "    local p f o=\n"
    "    [[ $1 == -p* ]] && { o=$1; shift; }\n"
    "    for p; do\n"
    "        if [[ -d $p ]]; then for f in \"$p\"/*; do expatch $o \"$f\"; done; continue; fi\n"
    "        [[ -f $p ]] || continue\n"
    "        echo \"patching with ${p##*/}\"\n"
    "        if [[ -n $o ]]; then patch $o -s -N < \"$p\" || die \"patch ${p##*/}\"\n"
    "        else patch -p1 -s -N < \"$p\" || patch -p0 -s -N < \"$p\" || die \"patch ${p##*/}\"; fi\n"
    "    done\n"
    "}\n"
    "emake() { edo make ${MAKEFLAGS:+-j$JOBS} \"$@\"; }\n"
    "econf() {\n"
    "    local src=${ECONF_SOURCE:-.}\n"
    "    edo \"$src/configure\" --prefix=/usr/$CHOST --bindir=/usr/$CHOST/bin --sbindir=/usr/$CHOST/bin --libdir=/usr/$CHOST/lib \\\n"
    "        --libexecdir=/usr/$CHOST/libexec --includedir=/usr/$CHOST/include --datarootdir=/usr/share --datadir=/usr/share \\\n"
    "        --mandir=/usr/share/man --infodir=/usr/share/info --docdir=/usr/share/doc/$PNVR --sysconfdir=/etc --localstatedir=/var \\\n"
    "        --build=$CHOST --host=$CHOST --disable-dependency-tracking \"$@\"\n"
    "}\n"
    "unpack() {\n"
    "    local f\n"
    "    for f; do\n"
    "        [[ $f == */* ]] || f=$FETCHEDDIR/$f\n"
    "        case $f in\n"
    "        *.tar|*.tar.*|*.tgz|*.tbz2|*.txz) edo tar -xf \"$f\" ;;\n"
    "        *.zip) edo unzip -qo \"$f\" ;;\n"
    "        *.gz) gunzip -c \"$f\" > \"$(basename \"${f%.gz}\")\" ;;\n"
    "        *.xz) xz -dc \"$f\" > \"$(basename \"${f%.xz}\")\" ;;\n"
    "        *.bz2) bzip2 -dc \"$f\" > \"$(basename \"${f%.bz2}\")\" ;;\n"
    "        *) cp \"$f\" . ;;\n"
    "        esac\n"
    "    done\n"
    "}\n"
    "\n"
    "default_pkg_setup() { :; }\n"
    "default_src_unpack() { cd \"$WORKBASE\"; [[ -z $A ]] || unpack $A; }\n"
    "default_src_prepare() { expatch \"${DEFAULT_SRC_PREPARE_PATCHES[@]}\"; }\n"
    "default_src_configure() {\n"
    "    local a=() s\n"
    "    [[ -x ${ECONF_SOURCE:-.}/configure ]] || return 0\n"
    "    for s in \"${DEFAULT_SRC_CONFIGURE_OPTION_ENABLES[@]}\"; do a+=($(option_enable \"$s\")); done\n"
    "    for s in \"${DEFAULT_SRC_CONFIGURE_OPTION_WITHS[@]}\"; do a+=($(option_with \"$s\")); done\n"
    "    for s in \"${DEFAULT_SRC_CONFIGURE_OPTIONS[@]}\"; do set -- $s; option \"$1\" && shift && a+=(\"$@\"); done\n"
    "    for s in \"${DEFAULT_SRC_CONFIGURE_TESTS[@]}\"; do set -- $s; [[ -n $2 ]] && a+=(\"$2\"); done\n"
    "    econf \"${DEFAULT_SRC_CONFIGURE_PARAMS[@]}\" \"${a[@]}\"\n"
    "}\n"
    "default_src_compile() { [[ -f Makefile || -f GNUmakefile || -f makefile ]] && emake \"${DEFAULT_SRC_COMPILE_PARAMS[@]}\"; return 0; }\n"
    "default_src_install() {\n"
    "    if [[ -f Makefile || -f GNUmakefile || -f makefile ]]; then emake -j1 DESTDIR=\"$IMAGE\" \"${DEFAULT_SRC_INSTALL_PARAMS[@]}\" install; fi\n"
    "    emagicdocs\n"
    "}\n"
    "for p in pkg_setup src_unpack src_prepare src_configure src_compile src_install; do eval \"$p() { default_$p \\\"\\$@\\\"; }\"; done\n"
    "default() { default_$PHASE \"$@\"; }\n"
    "\n"
    "PKGDIR=$(dirname \"$MAG_FILE\")\n"
    "CATEGORY=$(basename \"$(dirname \"$PKGDIR\")\")\n"
    "PN=$(basename \"$PKGDIR\")\n"
    "f=$(basename \"$MAG_FILE\" .exheres-0)\n"
    "PVR=${f#$PN-} PV=${PVR%-r+([0-9])} PR=r0\n"
    "[[ $PVR == *-r+([0-9]) ]] && PR=${PVR##*-}\n"
    "PNV=$PN-$PV PNVR=$PN-$PVR\n"
    "FILES=$PKGDIR/files WORKBASE=$MAG_WORK/work WORK=$WORKBASE/$PNV IMAGE=$MAG_DEST TEMP=$MAG_WORK/temp FETCHEDDIR=$MAG_SRC/$PN ROOT=/\n"
    "export PN PV PR PVR PNV PNVR CATEGORY FILES WORKBASE IMAGE TEMP FETCHEDDIR ROOT CHOST\n"
    "mkdir -p \"$WORKBASE\" \"$TEMP\" \"$IMAGE\"\n"
    "mkdir -p \"$TEMP/bin\"\n"
    "for t in cc c++ cpp gcc g++ ar as ld nm strip objcopy objdump readelf ranlib pkg-config; do\n"
    "    command -v $t >/dev/null && ln -sf \"$(command -v $t)\" \"$TEMP/bin/$CHOST-$t\"\n"
    "done\n"
    "PATH=$TEMP/bin:$PATH\n"
    "source \"$MAG_FILE\"\n"
    "\n"
    "ex_downloads() {\n"
    "    local skip=0 w out=() d=() mirrors\n"
    "    set -- $DOWNLOADS\n"
    "    while [[ $# -gt 0 ]]; do\n"
    "        w=$1; shift\n"
    "        case $w in\n"
    "        *'?') if option \"${w%\\?}\"; then d+=(0); else d+=(1); fi; shift ;;\n"
    "        '(') d+=(0) ;;\n"
    "        ')') unset 'd[${#d[@]}-1]' ;;\n"
    "        '->') [[ \" ${d[*]} \" == *' 1 '* ]] || out[${#out[@]}-1]=\"${out[${#out[@]}-1]} $1\"; shift ;;\n"
    "        *) [[ \" ${d[*]} \" == *' 1 '* ]] || out+=(\"$w\") ;;\n"
    "        esac\n"
    "    done\n"
    "    for w in \"${out[@]}\"; do\n"
    "        set -- $w\n"
    "        local u=$1 n=${2:-${1##*/}}\n"
    "        if [[ $u == mirror://* ]]; then\n"
    "            local m=${u#mirror://} rest\n"
    "            rest=${m#*/} m=${m%%/*}\n"
    "            u=$(awk -v m=\"$m\" '$1 == m { print $2; exit }' \"$MAG_TREE/metadata/mirrors.conf\")${rest}\n"
    "        fi\n"
    "        printf '%s\\t%s/%s\\t\\n' \"$u\" \"$PN\" \"$n\"\n"
    "    done\n"
    "}\n"
    "if [[ $MAG_STEP == list ]]; then ex_downloads > \"$MAG_OUT\"; exit 0; fi\n"
    "A=$(ex_downloads | cut -f2 | sed 's|.*/||' | tr '\\n' ' ')\n"
    "[ -f /etc/mag/build.conf ] && . /etc/mag/build.conf\n"
    "export CFLAGS=\"${CFLAGS:--O2 -pipe}\" CXXFLAGS=\"${CXXFLAGS:-${CFLAGS:--O2 -pipe}}\" LDFLAGS JOBS=${MAKEFLAGS#-j}\n"
    "JOBS=${JOBS:-$(nproc)}\n"
    "export CC=cc CXX=c++ CPP=cpp LD=ld AR=ar AS=as RANLIB=ranlib STRIP=strip NM=nm PKG_CONFIG=pkg-config\n"
    "for PHASE in pkg_setup src_unpack src_prepare src_configure src_compile src_install; do\n"
    "    if [[ $PHASE == src_unpack ]]; then cd \"$WORKBASE\"; else cd \"$WORK\" 2>/dev/null || cd \"$WORKBASE\"; fi\n"
    "    echo \"==> $PHASE\"\n"
    "    $PHASE\n"
    "done\n"
    "cd \"$IMAGE\" || exit 1\n"
    "if [[ -d usr/$CHOST ]]; then\n"
    "    cp -a \"usr/$CHOST/.\" usr/\n"
    "    rm -rf \"usr/$CHOST\"\n"
    "    grep -rlI \"/$CHOST\" usr/lib usr/share 2>/dev/null | while read -r f; do sed -i -e \"s|/usr/$CHOST|/usr|g\" -e \"s|}/$CHOST|}|g\" \"$f\"; done\n"
    "fi\n"
    "find . -name '*.la' -delete\n"
    "rm -f usr/share/info/dir\n"
    "if command -v strip >/dev/null; then\n"
    "    find . -type f \\( -perm -100 -o -name '*.so' -o -name '*.so.*' \\) -exec strip --strip-unneeded {} + 2>/dev/null || :\n"
    "fi\n"
    "find . -depth -type d -empty -delete\n";


/* what xbps-src or paludis would do: the sources, checked against the checksums Void has (Exherbo has none), then the
 * phases, with the helpers of the tree */
static void build_tree(const struct pkg *p, const char *stage)
{
    int k = kinds[p->repo], told = 0;
    char *dir = tree_dir(p->repo), *tree = fmt("%s/tree", dir), *work = fmt("%s/var/tmp/mag/build/%s", root, p->name);
    char *cache = fmt("%s/var/cache/mag/src", root), *list = fmt("%s/sources", work), *file = fmt("%s/%s", tree, p->csum ? p->csum : "");
    const char *sh = k == VOID ? void_sh : exherbo_sh;
    const char *vars[] = { "MAG_TREE", "MAG_PORT", "MAG_FILE", "MAG_ARCH", "MAG_WORK", "MAG_DEST", "MAG_SRC", "MAG_OUT", "MAG_STEP" };
    char *t, *line, *next;
    struct list files = { 0 }, dirs = { 0 };
    int i;
    printf("==> building %s %s\n", p->name, p->ver);
    rmtree(work);
    rmtree(stage);
    mkpath(work, 0755);
    mkpath(stage, 0755);
    mkpath(cache, 0755);
    setenv("MAG_TREE", in_root(tree), 1);
    setenv("MAG_PORT", p->name, 1);
    setenv("MAG_FILE", in_root(file), 1);
    setenv("MAG_ARCH", arch, 1);
    setenv("MAG_WORK", in_root(work), 1);
    setenv("MAG_DEST", in_root(stage), 1);
    setenv("MAG_SRC", in_root(cache), 1);
    setenv("MAG_OUT", in_root(list), 1);
    setenv("MAG_STEP", "list", 1);
    if (shell(sh)) die("%s: cannot read what it is built from", p->name);
    unsetenv("MAG_STEP");
    t = slurp(list, NULL);
    for (line = t; line && *line; line = next) {
        char *rel, *sum, *c, *f, *have, *base;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (!(rel = strchr(line, '\t'))) continue;
        *rel++ = 0;
        if ((sum = strchr(rel, '\t'))) *sum++ = 0; else sum = "";
        c = clean(rel);
        if (!c || strcmp(c, rel) || strpbrk(rel, "'\\")) die("%s: a source with a bad name, %s", p->name, rel);
        free(c);
        base = strrchr(rel, '/') ? strrchr(rel, '/') + 1 : rel;
        if (*sum == '@') die("%s: the checksum of %s is of what is in it, which mag cannot check", p->name, base);
        f = fmt("%s/%s", cache, rel);
        have = exists(f) ? sha256_file(f) : NULL;
        if (!have || (*sum && strcmp(have, sum))) {
            printf("==> fetching %s\n", line);
            free(have);
            mkparent(f);
            if (download(line, f)) die("could not fetch %s", line);
            have = sha256_file(f);
        }
        if (*sum && (!have || strcmp(have, sum))) { unlink(f); die("%s: %s does not match the checksum in its template", p->name, base); }
        if (!*sum && !told++) printf("==> Exherbo has no checksums: the sources of %s are as good as the connection they came over\n", p->name);
        free(f); free(have);
    }
    free(t);
    if (shell(sh)) die("%s did not build, what it left is in %s", p->name, work);
    for (i = 0; i < 9; i++) unsetenv(vars[i]);
    walk(stage, "", &files, &dirs);
    if (!files.n) die("%s built nothing", p->name);
    list_free(&files); list_free(&dirs);
    rmtree(work);
    free(dir); free(tree); free(work); free(cache); free(list); free(file);
}

/* ---- pacman repos (Artix, Arch): the database read into mag's index, packages checked against it and their signature ---- */

static int unpack_any(struct in *r, outfn *out, void *ctx)
{
    int c = in_byte(r);
    if (c < 0) return -1;
    r->pos--;
    return c == 0x1f ? gunzip(r, out, ctx) : c == 0x28 ? unzstd(r, out, ctx) : c == 0xfd ? unxz(r, out, ctx) : -1;
}

/* the database's name: .../system/os is system.db */
static char *pac_name(int i)
{
    char *u = xstrdup(repo_urls.v[i]), *s = strrchr(u, '/'), *n;
    if (s && !strcmp(s + 1, "os")) { *s = 0; s = strrchr(u, '/'); }
    n = xstrdup(s ? s + 1 : u);
    free(u);
    return n;
}

static void field(struct buf *b, int k, const char *v)
{
    char h[2] = { k, ':' };
    if (!v || !*v) return;
    buf_add(b, h, 2); buf_add(b, v, strlen(v)); buf_add(b, "\n", 1);
}

static void pac_entry(struct buf *b, char *t)
{
    static const char *const keys[] = { "%NAME%", "%VERSION%", "%DESC%", "%FILENAME%", "%SHA256SUM%", "%PGPSIG%", "%CSIZE%", "%BASE%", "%ISIZE%" };
    char *line, *next, *key = "", *v[9] = { 0 };
    struct buf deps = { 0 }, prov = { 0 };
    int k;
    for (line = t; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (*line == '%') { key = line; continue; }
        if (!*line) continue;
        for (k = 0; k < 9 && strcmp(key, keys[k]); k++) {}
        if (k < 9) { if (!v[k]) v[k] = line; }
        else if (!strcmp(key, "%DEPENDS%")) { buf_add(&deps, " ", 1); buf_add(&deps, line, strlen(line)); }
        else if (!strcmp(key, "%CONFLICTS%")) { buf_add(&deps, " !", 2); buf_add(&deps, line, strlen(line)); }
        else if (!strcmp(key, "%PROVIDES%")) { buf_add(&prov, " ", 1); buf_add(&prov, line, strlen(line)); }
    }
    if (v[0] && v[1] && v[3] && v[4]) {
        field(b, 'P', v[0]); field(b, 'V', v[1]); field(b, 'T', v[2]); field(b, 'F', v[3]); field(b, 'C', v[4]);
        field(b, 'G', v[5]); field(b, 'S', v[6]); field(b, 'B', v[7]); field(b, 'I', v[8]);
        if (deps.n) field(b, 'D', (char *)deps.p + 1);
        if (prov.n) field(b, 'p', (char *)prov.p + 1);
        buf_add(b, "\n", 1);
    }
    free(deps.p); free(prov.p);
}

static int sync_pacman(int i)
{
    char *name = pac_name(i), *base = pac_base(i), *url = fmt("%s/%s.db", base, name), *d = tree_dir(i), *db = fmt("%s/%s.db", d, name), *ix = fmt("%s/INDEX", d), *tmp = fmt("%s.new", ix);
    struct in *r = xmalloc(sizeof *r);
    struct tar t;
    struct buf b = { 0 };
    int fd = -1, bad = 1, j;
    memset(&t, 0, sizeof t);
    printf("==> %s\n", url);
    mkpath(d, 0755);
    if (download(url, db)) say("could not fetch %s", url);
    else if ((fd = open(db, O_RDONLY)) >= 0) {
        in_open(r, fd, 0);
        if (unpack_any(r, tar_out, &t) || t.bad) say("%s is broken", url);
        else {
            for (j = 0; j < t.nents; j++) {
                size_t l = strlen(t.ents[j].name);
                if (l > 5 && !strcmp(t.ents[j].name + l - 5, "/desc") && t.ents[j].data.p) pac_entry(&b, (char *)t.ents[j].data.p);
            }
            db_put_file(tmp, b.n ? (char *)b.p : "");
            bad = rename(tmp, ix) < 0;
        }
        close(fd);
    }
    tar_free(&t);
    free(r); free(b.p); free(name); free(base); free(url); free(d); free(db); free(ix); free(tmp);
    return bad;
}

static void ent_add(struct tar *t, char *name, char *data)
{
    t->ents = xrealloc(t->ents, (t->nents + 1) * sizeof *t->ents);
    t->ents[t->nents].name = name;
    memset(&t->ents[t->nents].data, 0, sizeof t->ents[t->nents].data);
    buf_add(&t->ents[t->nents].data, data, strlen(data));
    t->nents++;
    free(data);
}

/* checked against the index and its signature, unpacked into stage; .INSTALL's functions become mag's scripts */
static int pac_extract(const char *name, const char *file, const char *stage, struct tar *ctl);

static int pac_unpack(const struct pkg *p, const char *file, const char *stage, struct tar *ctl)
{
    unsigned char *sig;
    char *sum = sha256_file(file);
    size_t n;
    int v;
    if (!sum || !p->csum || strcmp(sum, p->csum)) { say("%s: the package does not match the index", p->name); free(sum); return -1; }
    free(sum);
    if (p->sig) {
        sig = xmalloc(strlen(p->sig) + 4);
        n = unbase64(p->sig, sig);
    } else {
        /* the database left it out: the .sig next to the package */
        char *base = pac_base(p->repo), *url = fmt("%s/%s.sig", base, p->file), *sf = fmt("%s.sig", file);
        if (!exists(sf) && download(url, sf)) { say("%s is not signed", p->name); free(base); free(url); free(sf); return -1; }
        sig = (unsigned char *)slurp(sf, &n);
        free(base); free(url); free(sf);
        if (!sig) return -1;
    }
    v = pgp_verify(file, sig, n);
    free(sig);
    if (v > 0) { say("%s is signed by a key mag does not have", p->name); return -1; }
    if (v) { say("%s: the signature does not match", p->name); return -1; }
    return pac_extract(p->name, file, stage, ctl);
}

static int pac_extract(const char *name, const char *file, const char *stage, struct tar *ctl)
{
    static const char *const fn[][2] = { { "pre-install", "pre_install" }, { "post-install", "post_install" }, { "pre-upgrade", "pre_upgrade" },
        { "post-upgrade", "post_upgrade" }, { "pre-deinstall", "pre_remove" }, { "post-deinstall", "post_remove" } };
    static const char *const meta[] = { ".PKGINFO", ".MTREE", ".BUILDINFO", ".INSTALL", ".CHANGELOG" };
    struct in *r;
    struct tar t;
    char *f, *inst;
    int fd, ok = -1, i;
    memset(ctl, 0, sizeof *ctl);
    if ((fd = open(file, O_RDONLY)) < 0) return -1;
    r = xmalloc(sizeof *r);
    memset(&t, 0, sizeof t);
    rmtree(stage);
    mkpath(stage, 0755);
    t.dir = stage;
    in_open(r, fd, 0);
    do if (unpack_any(r, tar_out, &t) || t.bad) { say("%s: cannot unpack it", name); goto out; } while (!in_eof(r));
    f = fmt("%s/.INSTALL", stage);
    if ((inst = slurp(f, NULL)))
        for (i = 0; i < 6; i++) ent_add(ctl, fmt(".%s", fn[i][0]), fmt("#!/bin/bash\n%s\ndeclare -F %s >/dev/null || exit 0\n%s \"$@\"\n", inst, fn[i][1], fn[i][1]));
    free(inst); free(f);
    for (i = 0; i < 5; i++) { f = fmt("%s/%s", stage, meta[i]); unlink(f); free(f); }
    ok = 0;
out:
    tar_free(&t);
    free(r);
    close(fd);
    return ok;
}

/* blake2b-512, rfc 7693 */
struct b2b { uint64_t h[8], t; unsigned char b[128]; size_t n; };

static const uint64_t b2b_iv[8] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
};

static uint64_t b2b_ror(uint64_t x, int s) { return x >> s | x << (64 - s); }

static void b2b_blk(struct b2b *c, int last)
{
    static const unsigned char sg[12][16] = {
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 }, { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
        { 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 }, { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
        { 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 }, { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
        { 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 }, { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
        { 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 }, { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
        { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 }, { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
    };
    uint64_t v[16], m[16];
    int i, j, r;
    for (i = 0; i < 16; i++) for (m[i] = 0, j = 7; j >= 0; j--) m[i] = m[i] << 8 | c->b[8 * i + j];
    for (i = 0; i < 8; i++) { v[i] = c->h[i]; v[i + 8] = b2b_iv[i]; }
    v[12] ^= c->t;
    if (last) v[14] = ~v[14];
    for (r = 0; r < 12; r++) {
        static const unsigned char g[8][4] = { { 0, 4, 8, 12 }, { 1, 5, 9, 13 }, { 2, 6, 10, 14 }, { 3, 7, 11, 15 },
            { 0, 5, 10, 15 }, { 1, 6, 11, 12 }, { 2, 7, 8, 13 }, { 3, 4, 9, 14 } };
        for (i = 0; i < 8; i++) {
            int a = g[i][0], b = g[i][1], cc = g[i][2], d = g[i][3];
            v[a] += v[b] + m[sg[r][2 * i]]; v[d] = b2b_ror(v[d] ^ v[a], 32);
            v[cc] += v[d]; v[b] = b2b_ror(v[b] ^ v[cc], 24);
            v[a] += v[b] + m[sg[r][2 * i + 1]]; v[d] = b2b_ror(v[d] ^ v[a], 16);
            v[cc] += v[d]; v[b] = b2b_ror(v[b] ^ v[cc], 63);
        }
    }
    for (i = 0; i < 8; i++) c->h[i] ^= v[i] ^ v[i + 8];
}

static void b2b_init(struct b2b *c)
{
    memcpy(c->h, b2b_iv, sizeof b2b_iv);
    c->h[0] ^= 0x01010000 ^ 64;
    c->t = 0; c->n = 0;
}

static void b2b_add(struct b2b *c, const unsigned char *p, size_t n)
{
    while (n--) {
        if (c->n == 128) { c->t += 128; b2b_blk(c, 0); c->n = 0; }
        c->b[c->n++] = *p++;
    }
}

static void b2b_end(struct b2b *c, unsigned char out[64])
{
    int i;
    c->t += c->n;
    memset(c->b + c->n, 0, 128 - c->n);
    b2b_blk(c, 1);
    for (i = 0; i < 64; i++) out[i] = c->h[i / 8] >> (8 * (i % 8));
}

/* pkg's base32, low bits first */
static char *pkg_b32(const unsigned char *in, int n)
{
    static const char b32[] = "ybndrfg8ejkmcpqxot1uwisza345h769";
    char *o = xmalloc(n * 8 / 5 + 2), *s = o;
    int i, rem = -1, x;
    for (i = 0; i < n; i++)
        switch (i % 5) {
        case 0: x = in[i]; rem = in[i] >> 5; *s++ = b32[x & 31]; break;
        case 1: x = rem | in[i] << 3; *s++ = b32[x & 31]; *s++ = b32[x >> 5 & 31]; rem = x >> 10; break;
        case 2: x = rem | in[i] << 1; *s++ = b32[x & 31]; rem = x >> 5; break;
        case 3: x = rem | in[i] << 4; *s++ = b32[x & 31]; *s++ = b32[x >> 5 & 31]; rem = x >> 10 & 3; break;
        case 4: x = rem | in[i] << 2; *s++ = b32[x & 31]; *s++ = b32[x >> 5 & 31]; rem = -1; break;
        }
    if (rem >= 0) *s++ = b32[rem];
    *s = 0;
    return o;
}

/* "2$" b32 blake2b, "1$" or bare hex sha256 */
static int bsd_sum_ok(const char *file, const char *want)
{
    unsigned char buf[65536], d[64];
    struct b2b c;
    char *got;
    ssize_t n;
    int fd, ok;
    if (!want) return 0;
    if (strncmp(want, "2$", 2)) {
        char *sum = sha256_file(file);
        ok = sum && !strcmp(sum, want + (strncmp(want, "1$", 2) ? 0 : 2));
        free(sum);
        return ok;
    }
    if ((fd = open(file, O_RDONLY)) < 0) return 0;
    b2b_init(&c);
    while ((n = read(fd, buf, sizeof buf)) > 0) b2b_add(&c, buf, n);
    close(fd);
    if (n < 0) return 0;
    b2b_end(&c, d);
    got = pkg_b32(d, 64);
    ok = !strcmp(got, want + 2);
    free(got);
    return ok;
}

/* a JSON string at s (on its quote) into o, without newlines unless raw; returns what follows it */
static const char *js_text(const char *s, struct buf *o, int raw)
{
    o->n = 0;
    buf_add(o, "", 0);
    for (s++; *s && *s != '"'; s++) {
        char c = *s;
        if (c == '\\' && s[1]) {
            c = *++s;
            if (c == 'u' && isxdigit(s[1]) && isxdigit(s[2]) && isxdigit(s[3]) && isxdigit(s[4])) {
                char h[5] = { s[1], s[2], s[3], s[4], 0 }, u[3];
                unsigned v = strtoul(h, NULL, 16);
                s += 4;
                if (v < 0x80) { c = v < 0x20 ? ' ' : v; buf_add(o, &c, 1); }
                else if (v < 0x800) { u[0] = 0xc0 | v >> 6; u[1] = 0x80 | (v & 63); buf_add(o, u, 2); }
                else if (v < 0xd800 || v > 0xdfff) { u[0] = 0xe0 | v >> 12; u[1] = 0x80 | (v >> 6 & 63); u[2] = 0x80 | (v & 63); buf_add(o, u, 3); }
                continue;
            }
            if (raw && (c == 'n' || c == 't')) c = c == 'n' ? '\n' : '\t';
            else if (c == 'n' || c == 't' || c == 'r' || c == 'b' || c == 'f') c = ' ';
        }
        if (!raw && (c == '\n' || c == '\r')) c = ' ';
        buf_add(o, &c, 1);
    }
    return *s ? s + 1 : s;
}

static const char *js_str(const char *s, struct buf *o) { return js_text(s, o, 0); }

static const char *js_ws(const char *s) { while (*s == ' ' || *s == '\n' || *s == '\r' || *s == '\t' || *s == ',') s++; return s; }

static const char *js_skip(const char *s)
{
    int depth = 0;
    if (*s == '"') { for (s++; *s && *s != '"'; s++) if (*s == '\\' && s[1]) s++; return *s ? s + 1 : s; }
    if (*s == '{' || *s == '[') {
        for (; *s; s++) {
            if (*s == '"') { s = js_skip(s) - 1; continue; }
            if (*s == '{' || *s == '[') depth++;
            else if ((*s == '}' || *s == ']') && !--depth) return s + 1;
        }
        return s;
    }
    while (*s && *s != ',' && *s != '}' && *s != ']' && *s != '\n') s++;
    return s;
}

/* what a FreeBSD package runs around its install, from +MANIFEST, as sh scripts of mag's. "scripts" are sh already,
 * url-encoded; "lua_scripts" come in a few shapes the ports framework writes, put in sh here */

static int hexv(int c) { return isdigit(c) ? c - '0' : (c | 32) - 'a' + 10; }

static void buf_puts(struct buf *b, const char *s) { buf_add(b, s, strlen(s)); }

/* the string in quotes after key in s, under /usr/local unless absolute; NULL if there is none */
static char *lua_path(const char *s, const char *key)
{
    const char *q = strstr(s, key), *e;
    if (!q || !(q = strchr(q, '"')) || !(e = strchr(++q, '"'))) return NULL;
    return fmt("%s%.*s", *q == '/' ? "" : "/usr/local/", (int)(e - q), q);
}

/* the literal pkg.exec({"a", "b"}) calls of s as commands; how many */
static int lua_execs(const char *s, struct buf *out)
{
    int n = 0;
    while ((s = strstr(s, "pkg.exec({"))) {
        const char *e = strchr(s, '}'), *c;
        struct buf l = { 0 };
        int q = 0, bad = 0;
        if (!e) break;
        for (c = s + 10; c < e; c++) {
            if (*c == '"') { q = !q; buf_puts(&l, q ? "'" : "' "); }
            else if (q && *c == '\'') bad = 1;
            else if (q) buf_add(&l, c, 1);
            else if (!strchr(", \t\n", *c)) bad = 1;
        }
        if (!bad && l.n) { buf_add(out, l.p, l.n); buf_puts(out, "\n"); n++; }
        free(l.p);
        s = e;
    }
    return n;
}

static void lua_sh(const char *pkg, const char *when, const char *s, struct buf *out)
{
    int post = !strcmp(when, "post-install"), pre = !strcmp(when, "pre-deinstall");
    char *a, *b, *l = NULL;
    if (!strncmp(s, "-- args: ", 9)) {      /* @sample FILE [TARGET] */
        struct list w;
        char *line = xstrndup(s + 9, strcspn(s + 9, "\n"));
        size_t n;
        w = words(line);
        free(line);
        if (!w.n) return;
        a = fmt("%s%s", *w.v[0] == '/' ? "" : "/usr/local/", w.v[0]);
        if (w.n > 1) b = fmt("%s%s", *w.v[1] == '/' ? "" : "/usr/local/", w.v[1]);
        else { b = xstrdup(a); n = strlen(b); if (n > 7 && !strcmp(b + n - 7, ".sample")) b[n - 7] = 0; }
        if (post && strcmp(a, b)) l = fmt("[ -e '%s' ] || cp -p '%s' '%s'\n", b, a, b);
        else if (pre && strcmp(a, b)) l = fmt("cmp -s '%s' '%s' && rm -f '%s'\n", a, b, b);
        list_free(&w); free(a); free(b);
    } else if ((a = lua_path(s, "shell_path = pkg.prefixed_path("))) {     /* @shell */
        if (post) l = fmt("grep -qx '%s' /etc/shells 2>/dev/null || echo '%s' >>/etc/shells\n", a, a);
        else if (pre) l = fmt("grep -vx '%s' /etc/shells >/etc/shells.mag; cat /etc/shells.mag >/etc/shells; rm -f /etc/shells.mag\n", a);
        free(a);
    } else if (strstr(s, "\"mkfontscale\"") && (a = lua_path(s, "fontdir"))) {      /* @fontsdir */
        l = fmt("[ ! -d '%s' ] || { mkfontscale '%s'; mkfontdir '%s'; }\n", a, a, a);
        free(a);
    } else if (!lua_execs(s, out)) say("%s: its %s has a Lua step mag does not know, not run", pkg, when);
    if (l) buf_puts(out, l);
    free(l);
}

static void ctl_add(struct tar *t, const char *name, const struct buf *b)
{
    struct ent *e;
    t->ents = xrealloc(t->ents, (t->nents + 1) * sizeof *t->ents);
    e = &t->ents[t->nents++];
    e->name = fmt(".%s", name);
    e->data = *b;
}

static void bsd_scripts(const char *pkg, const char *m, struct tar *ctl)
{
    static const char *const when[] = { "pre-install", "post-install", "pre-deinstall", "post-deinstall" };
    struct buf out[4] = { { 0 } }, k = { 0 }, v = { 0 };
    int i;
    m = js_ws(m);
    if (*m != '{') return;
    for (m = js_ws(m + 1); *m == '"'; m = js_ws(m)) {
        int lua, w;
        m = js_ws(js_str(m, &k));
        if (*m == ':') m = js_ws(m + 1);
        buf_add(&k, "", 1);
        lua = !strcmp((char *)k.p, "lua_scripts");
        if ((!lua && strcmp((char *)k.p, "scripts")) || *m != '{') { m = js_skip(m); continue; }
        for (m = js_ws(m + 1); *m == '"'; m = js_ws(m)) {
            char name[32], *c, *d;
            m = js_ws(js_str(m, &k));
            if (*m == ':') m = js_ws(m + 1);
            snprintf(name, sizeof name, "%.*s", (int)k.n, (char *)k.p);
            for (w = 0; w < 4 && strcmp(name, when[w]); w++) ;
            if (lua && *m == '[') {
                for (m = js_ws(m + 1); *m == '"'; m = js_ws(m)) {
                    m = js_text(m, &v, 1);
                    buf_add(&v, "", 1);
                    if (w < 4) lua_sh(pkg, name, (char *)v.p, &out[w]);
                }
                if (*m == ']') m++;
                continue;
            }
            if (*m != '"') { m = js_skip(m); continue; }
            m = js_text(m, &v, 1);
            buf_add(&v, "", 1);
            for (c = d = (char *)v.p; *c; c++)
                if (*c == '%' && isxdigit((unsigned char)c[1]) && isxdigit((unsigned char)c[2])) { *d++ = hexv(c[1]) << 4 | hexv(c[2]); c += 2; }
                else *d++ = *c;
            *d = 0;
            /* install and deinstall run before and after, with PRE-INSTALL and the like as $2 */
            for (i = 0; i < 4; i++) {
                int both = !strcmp(name, i < 2 ? "install" : "deinstall");
                if (i != w && !both) continue;
                buf_puts(&out[i], "(\n");
                if (both) {
                    char *set = fmt("set -- %s %s-%s\n", pkg, i % 2 ? "POST" : "PRE", i < 2 ? "INSTALL" : "DEINSTALL");
                    buf_puts(&out[i], set);
                    free(set);
                }
                buf_puts(&out[i], (char *)v.p);
                buf_puts(&out[i], "\n) || rc=$?\n");
            }
        }
        if (*m == '}') m++;
    }
    for (i = 0; i < 4; i++) {
        struct buf b = { 0 };
        if (!out[i].n) continue;
        buf_puts(&b, "#!/bin/sh\nexport PKG_PREFIX=/usr/local PKG_NAME=");
        buf_puts(&b, pkg);
        buf_puts(&b, "\nrc=0\n");
        buf_add(&b, out[i].p, out[i].n);
        buf_puts(&b, "exit $rc\n");
        ctl_add(ctl, when[i], &b);
        if (i < 2) {    /* an upgrade runs them again, as pkg does */
            struct buf u = { 0 };
            buf_add(&u, b.p, b.n);
            ctl_add(ctl, i ? "post-upgrade" : "pre-upgrade", &u);
        }
        free(out[i].p);
    }
    free(k.p); free(v.p);
}

/* pkg's triggers, /usr/local/share/pkg/triggers/NAME.ucl: a path to watch and what to exec when it changed */
static void bsd_triggers(const struct list *changed)
{
    char *dir = fmt("%s/usr/local/share/pkg/triggers", root);
    DIR *d = opendir(dir);
    struct dirent *de;
    struct buf out = { 0 };
    int i;
    while (d && (de = readdir(d))) {
        size_t n = strlen(de->d_name);
        char *f, *t, *p, *e, *tr;
        if (n < 5 || strcmp(de->d_name + n - 4, ".ucl")) continue;
        f = fmt("%s/%s", dir, de->d_name);
        t = slurp(f, NULL);
        free(f);
        if (!t) continue;
        if ((tr = strstr(t, "\ntrigger:")) && !strncmp(t, "path_glob: \"*/share/icons/*\"", 28)) {
            for (i = 0; i < changed->n; i++) {
                char *ic = strstr(changed->v[i], "/share/icons/"), *l;
                if (!ic || !ic[13] || strchr(ic + 13, '/')) continue;
                l = fmt("[ ! -f '%s/index.theme' ] || /usr/local/bin/gtk-update-icon-cache -q -t -f '%s'\n", changed->v[i], changed->v[i]);
                buf_puts(&out, l);
                free(l);
            }
        } else if (tr && !strncmp(t, "path:", 5)) {
            int hit = 0;
            char *nl = strchr(t, '\n');
            if (nl) *nl = 0;
            for (p = t + 5; *p && !hit; p = e) {
                while (*p && *p != '/') p++;
                e = p + strcspn(p, "\", ]\t");
                for (i = 0; i < changed->n && e > p; i++)
                    if (!strncmp(changed->v[i], p, e - p) && (!changed->v[i][e - p] || changed->v[i][e - p] == '/')) hit = 1;
            }
            if (nl) *nl = '\n';
            if (hit) lua_execs(tr, &out);
        }
        free(t);
    }
    if (d) closedir(d);
    if (out.n) {
        struct list no = { 0 };
        struct buf b = { 0 };
        buf_puts(&b, "#!/bin/sh\n");
        buf_add(&b, out.p, out.n);
        db_put(".pkg-triggers", "run", (char *)b.p, b.n, 0755);
        script(".pkg-triggers", "run", &no);
        { char *x = dbdir(".pkg-triggers"); rmtree(x); free(x); }
        free(b.p);
    }
    free(out.p); free(dir);
}

static int bsd_unpack(const struct pkg *p, const char *file, const char *stage, struct tar *ctl)
{
    static const char *const meta[] = { "+COMPACT_MANIFEST", "+MANIFEST", "+MTREE_DIRS", "+DISPLAY" };
    char *f;
    struct in *r;
    struct tar t;
    int fd, ok = -1, i;
    memset(ctl, 0, sizeof *ctl);
    if (own == DFLY && !strcmp(p->name, "dragonfly-base")) {    /* bsdtar reads a disc as it is, GNU's tar does not */
        char *av[] = { "/bin/sh", "-c", "exec $(command -v bsdtar || echo tar) -xpf \"$0\" -C \"$1\" --exclude './boot' --exclude boot --exclude 'usr/share/man' --exclude 'usr/share/doc' "
            "--exclude 'usr/share/examples' --exclude 'usr/local' --exclude 'usr/src' --exclude 'usr/games' --exclude 'usr/lib/profile' --exclude dev --exclude var --exclude tmp "
            "--exclude root --exclude home --exclude proc --exclude mnt --exclude 'README*' --exclude 'index*' --exclude 'autorun*' --exclude 'usr/include' --exclude sys --exclude build --exclude 'boot.catalog' --exclude 'dflybsd.ico' --exclude etc.hdd", (char *)file, (char *)stage, NULL };
        rmtree(stage);
        mkpath(stage, 0755);
        if (run(av)) { say("%s: tar cannot read the disc", p->name); return -1; }
        return 0;
    }
    if (!bsd_sum_ok(file, p->csum)) { say("%s: the package does not match the index", p->name); return -1; }
    if ((fd = open(file, O_RDONLY)) < 0) return -1;
    r = xmalloc(sizeof *r);
    memset(&t, 0, sizeof t);
    rmtree(stage);
    mkpath(stage, 0755);
    t.dir = stage;
    in_open(r, fd, 0);
    do if (unpack_any(r, tar_out, &t) || t.bad) { say("%s: cannot unpack it", p->name); goto out; } while (!in_eof(r));
    f = fmt("%s/+MANIFEST", stage);
    { char *m = own == DFLY ? NULL : slurp(f, NULL); if (m) bsd_scripts(p->name, m, ctl); free(m); }
    free(f);
    for (i = 0; i < 4; i++) { f = fmt("%s/%s", stage, meta[i]); unlink(f); free(f); }
    ok = 0;
out:
    tar_free(&t);
    free(r);
    close(fd);
    return ok;
}

static long id_of(const char *file, const char *name);

/* ---- the AUR: its metadata dump is the index, a PKGBUILD is built with makepkg as nobody ---- */

static void to_buf(void *ctx, const unsigned char *p, size_t n) { buf_add(ctx, p, n); }

static int sync_aur(int i)
{
    char *url = fmt("%s/packages-meta-ext-v1.json.gz", repo_urls.v[i]), *d = tree_dir(i), *gz = fmt("%s/meta.json.gz", d), *ix = fmt("%s/INDEX", d), *tmp = fmt("%s.new", ix);
    struct in *r = xmalloc(sizeof *r);
    struct buf js = { 0 }, out = { 0 }, key = { 0 }, val = { 0 }, f[4] = { { 0 } }, l[3] = { { 0 } };
    int fd = -1, bad = 1, k;
    printf("==> %s\n", url);
    mkpath(d, 0755);
    if (download(url, gz)) say("could not fetch %s", url);
    else if ((fd = open(gz, O_RDONLY)) >= 0) {
        const char *s;
        in_open(r, fd, 0);
        if (gunzip(r, to_buf, &js) || !js.p) { say("%s is broken", url); goto out; }
        s = js_ws((char *)js.p);
        if (*s++ != '[') { say("%s is not the list it should be", url); goto out; }
        for (;;) {
            s = js_ws(s);
            if (*s != '{') break;
            for (k = 0; k < 4; k++) { f[k].n = 0; buf_add(&f[k], "", 0); }
            for (k = 0; k < 3; k++) { l[k].n = 0; buf_add(&l[k], "", 0); }
            for (s++;;) {
                const char *kn;
                int which = -1, list = -1, neg = 0;
                s = js_ws(s);
                if (*s == '}') { s++; break; }
                if (*s != '"') goto out;
                s = js_ws(js_str(s, &key));
                if (*s++ != ':') goto out;
                s = js_ws(s);
                kn = (char *)key.p;
                which = !strcmp(kn, "Name") ? 0 : !strcmp(kn, "Version") ? 1 : !strcmp(kn, "Description") ? 2 : !strcmp(kn, "PackageBase") ? 3 : -1;
                list = !strcmp(kn, "Depends") ? 0 : !strcmp(kn, "Conflicts") ? (neg = 1, 0) : !strcmp(kn, "MakeDepends") || !strcmp(kn, "CheckDepends") ? 1 : !strcmp(kn, "Provides") ? 2 : -1;
                if (*s == '"') {
                    s = js_str(s, &val);
                    if (which >= 0) { f[which].n = 0; buf_add(&f[which], val.p, val.n); }
                } else if (*s == '[') {
                    for (s++;;) {
                        s = js_ws(s);
                        if (*s == ']') { s++; break; }
                        if (*s != '"') goto out;
                        s = js_str(s, &val);
                        if (list >= 0 && val.n && !strchr((char *)val.p, ' ')) {
                            if (l[list].n) buf_add(&l[list], " ", 1);
                            if (neg) buf_add(&l[list], "!", 1);
                            buf_add(&l[list], val.p, val.n);
                        }
                    }
                } else while (*s && *s != ',' && *s != '}') s++;
            }
            if (f[0].n && f[1].n) {
                field(&out, 'P', (char *)f[0].p); field(&out, 'V', (char *)f[1].p); field(&out, 'T', (char *)f[2].p);
                field(&out, 'B', (char *)f[3].p); field(&out, 'D', (char *)l[0].p); field(&out, 'M', (char *)l[1].p); field(&out, 'p', (char *)l[2].p);
                buf_add(&out, "\n", 1);
            }
        }
        db_put_file(tmp, out.n ? (char *)out.p : "");
        bad = rename(tmp, ix) < 0;
    }
out:
    if (fd >= 0) close(fd);
    free(r); free(js.p); free(out.p); free(key.p); free(val.p);
    for (k = 0; k < 4; k++) free(f[k].p);
    for (k = 0; k < 3; k++) free(l[k].p);
    free(url); free(d); free(gz); free(ix); free(tmp);
    return bad;
}

/* systemd-sysusers makes Arch's nobody, and there may be no systemd */
static void nobody(const char *file, const char *line)
{
    char *f = fmt("%s/etc/%s", root, file);
    int fd = open(f, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0 || write(fd, line, strlen(line)) != (ssize_t)strlen(line)) die("cannot write %s", f);
    close(fd);
    free(f);
}

/* $0 is the recipe. a server that says nothing for 20 seconds is dead; what two rounds do not bring comes from the copies
   that /etc/mag/sources names, a url a line, and the recipe's checksums hold for those too */
static const char aur_sh[] =
    "cd \"$0\" && export PKGEXT=.pkg.tar.gz HOME=$PWD BUILDDIR=$PWD/build PKGDEST=$PWD/out SRCDEST=$PWD/src GNUPGHOME=$PWD/.gnupg && mkdir -p out src .gnupg && chmod 700 .gnupg || exit\n"
    "unset XDG_CONFIG_HOME MAKEPKG_CONF\n"
    "dead='--connect-timeout 10 --speed-limit 1000 --speed-time 20'\n"
    "echo 'DLAGENTS=(\"${DLAGENTS[@]/--retry 3 --retry-delay 3/'$dead'}\")' >.makepkg.conf\n"
    "for k in $(sed -n 's/^[[:space:]]*validpgpkeys = //p' .SRCINFO); do gpg --batch -q --keyserver hkps://keyserver.ubuntu.com --recv-keys \"$k\" || :; done\n"
    "get() { makepkg --nodeps --noconfirm --noprogressbar --verifysource; }\n"
    "copy() { curl -qgfL -C - $dead -o \"src/$1.part\" \"$2/$1\" && mv \"src/$1.part\" \"src/$1\"; }\n"
    "copies() {\n"
    "    sed -n 's/^[[:space:]]*source[_a-z0-9]* = //p' .SRCINFO | while read -r s; do\n"
    "        case $s in *::*) f=${s%%::*};; *) f=${s##*/};; esac\n"
    "        [ -e \"$f\" ] || [ -e \"src/$f\" ] || grep '^http' /etc/mag/sources | while read -r m; do\n"
    "            echo \"==> $f from $m\"\n"
    "            copy \"$f\" \"$m\" || { rm -f \"src/$f.part\"; copy \"$f\" \"$m\"; } && break\n"
    "        done\n"
    "    done\n"
    "}\n"
    "get || get || { [ -f /etc/mag/sources ] && copies; get; } || exit\n"
    "exec makepkg --nodeps --noconfirm --noprogressbar -f\n";

/* the snapshot of the package base, built by makepkg as nobody inside the root; the package it made goes into stage */
static void build_aur(const struct pkg *p, const char *stage, struct tar *ctl)
{
    const char *base = p->base ? p->base : p->name;
    char *top = fmt("%s/var/cache/mag/aur", root), *dir = fmt("%s/%s", top, base), *tgz = fmt("%s/%s.tar.gz", top, base),
        *url = fmt("%s/cgit/aur.git/snapshot/%s.tar.gz", repo_urls.v[p->repo], base), *in = fmt("/var/cache/mag/aur/%s", base), *outd, *built = NULL;
    struct list files = { 0 }, dirs = { 0 };
    struct in *r = xmalloc(sizeof *r);
    struct tar t;
    long uid = id_of("passwd", "nobody"), gid = id_of("group", "nobody");
    int fd, i;
    DIR *od;
    struct dirent *e;
    char *av[] = { "/bin/bash", "-c", (char *)aur_sh, NULL, NULL };
    if (uid < 0) { nobody("passwd", "nobody:x:65534:65534:Kernel Overflow User:/:/usr/bin/nologin\n"); uid = 65534; }
    if (gid < 0) { nobody("group", "nobody:x:65534:\n"); gid = 65534; }
    rmtree(dir);
    mkpath(top, 0755);
    printf("==> %s\n", url);
    if (download(url, tgz)) die("could not fetch %s", url);
    memset(&t, 0, sizeof t);
    t.dir = top;
    if ((fd = open(tgz, O_RDONLY)) < 0) die("cannot read %s", tgz);
    in_open(r, fd, 0);
    if (gunzip(r, tar_out, &t) || t.bad) die("%s: the snapshot is broken", p->name);
    close(fd);
    tar_free(&t);
    free(r);
    unlink(tgz);
    walk(dir, "", &files, &dirs);
    lchown(dir, uid, gid);
    for (i = 0; i < files.n; i++) { char *f = fmt("%s/%s", dir, files.v[i]); lchown(f, uid, gid); free(f); }
    for (i = 0; i < dirs.n; i++) { char *f = fmt("%s/%s", dir, dirs.v[i]); lchown(f, uid, gid); free(f); }
    list_free(&files); list_free(&dirs);
    printf("==> building %s from the AUR in %s\n", p->name, in);
    av[3] = in;
    run_uid = uid; run_gid = gid;
    i = run_in_root(av, NULL);
    run_uid = run_gid = -1;
    if (i) die("%s did not build; what makepkg left is in %s", p->name, in);
    outd = fmt("%s/out", dir);
    /* NAME-VERSION-RELEASE-ARCH.pkg.tar.*: the version can be newer than the index says, a -git one sets its own */
    if ((od = opendir(outd))) {
        while ((e = readdir(od)) && !built) {
            char *n = xstrdup(e->d_name), *x = strstr(n, ".pkg.tar"), *c;
            int dashes = 0;
            if (x && !strstr(n, ".sig")) {
                for (*x = 0, c = x; c > n && dashes < 3; ) if (*--c == '-') dashes++;
                if (dashes == 3) { *c = 0; if (!strcmp(n, p->name)) built = fmt("%s/%s", outd, e->d_name); }
            }
            free(n);
        }
        closedir(od);
    }
    if (!built) die("%s: makepkg made no package called that", p->name);
    if (pac_extract(p->name, built, stage, ctl)) die("%s: cannot unpack what makepkg made", p->name);
    for (i = 0; i < 3; i++) { char *f = fmt("%s/%s", dir, (const char *[]){ "src", "build", "out" }[i]); rmtree(f); free(f); }    /* the recipe stays */
    free(built); free(outd); free(top); free(dir); free(tgz); free(url); free(in);
}

/* ---- foreign repos ---- */

/* signatures in a file one after another, like Debian's Release.gpg: good if any is, armored or not */
static int pgp_verify_any(const char *file, unsigned char *sig, size_t n)
{
    unsigned char *bin = NULL;
    const unsigned char *p, *b, *s;
    size_t len;
    int res = 1, v;
    if (n > 10 && !memcmp(sig, "-----BEGIN", 10)) { bin = dearmor((char *)sig, &n); sig = bin; }
    for (p = sig; p < sig + n; ) {
        s = p;
        if (pgp_packet(&p, sig + n, &b, &len) < 0 || p <= s) break;
        if ((v = pgp_verify(file, s, p - s)) == 0) { res = 0; break; }
        if (v < 0) res = -1;
    }
    free(bin);
    return res;
}

static const char *deb_arch(void)
{
    static const char *map[][2] = { { "x86_64", "amd64" }, { "x86", "i386" }, { "aarch64", "arm64" }, { "armv7", "armhf" }, { "ppc64le", "ppc64el" }, { NULL, NULL } };
    int i;
    for (i = 0; map[i][0]; i++) if (!strcmp(arch, map[i][0])) return map[i][1];
    return arch;
}

static const char *rpm_arch(void) { return !strcmp(arch, "x86") ? "i686" : arch; }

/* a field of a Debian paragraph, its first line */
static char *deb_field(const char *t, const char *key)
{
    size_t kl = strlen(key);
    const char *s = t;
    while (s && *s) {
        if (!strncmp(s, key, kl) && s[kl] == ':') {
            s += kl + 1;
            while (*s == ' ' || *s == '\t') s++;
            return xstrndup(s, strcspn(s, "\n"));
        }
        if ((s = strchr(s, '\n'))) s++;
    }
    return NULL;
}

/* "libc6 (>= 2.34), libfoo | libbar [amd64]" as "libc6 libfoo|libbar": the names, to show */
static char *deb_deps(const char *a, const char *b)
{
    struct buf o = { 0 };
    const char *srcs[2] = { a, b }, *s;
    int i, sep = 0;
    char c, skip = 0;
    buf_add(&o, "", 0);
    for (i = 0; i < 2; i++) {
        if (!srcs[i]) continue;
        sep = o.n > 0;
        for (s = srcs[i]; (c = *s); s++) {
            if (skip) { if (c == skip) skip = 0; continue; }
            if (c == '(') { skip = ')'; continue; }
            if (c == '[') { skip = ']'; continue; }
            if (c == '<') { skip = '>'; continue; }
            if (c == ',') { sep = 1; continue; }
            if (c == '|') { buf_add(&o, "|", 1); sep = 0; continue; }
            if (c == ' ' || c == '\t' || c == '\n') continue;
            if (sep && o.n) buf_add(&o, " ", 1);
            sep = 0;
            buf_add(&o, &c, 1);
        }
    }
    if (!o.n) { free(o.p); return NULL; }
    return (char *)o.p;
}

static void deb_entry(struct buf *b, const char *t)
{
    char *name = deb_field(t, "Package"), *ver = deb_field(t, "Version"), *desc = deb_field(t, "Description"), *file = deb_field(t, "Filename"),
         *sum = deb_field(t, "SHA256"), *size = deb_field(t, "Size"), *isz = deb_field(t, "Installed-Size"), *dep = deb_field(t, "Depends"),
         *pre = deb_field(t, "Pre-Depends"), *prov = deb_field(t, "Provides"), *deps = deb_deps(pre, dep), *provs = deb_deps(prov, NULL), *is = NULL;
    if (isz) is = fmt("%lld", atoll(isz) * 1024);
    if (name && ver && file && sum) {
        field(b, 'P', name); field(b, 'V', ver); field(b, 'T', desc); field(b, 'F', file); field(b, 'C', sum);
        field(b, 'S', size); field(b, 'I', is); field(b, 'D', deps); field(b, 'p', provs);
        buf_add(b, "\n", 1);
    }
    free(name); free(ver); free(desc); free(file); free(sum); free(size); free(isz); free(dep); free(pre); free(prov); free(deps); free(provs); free(is);
}

/* the sha256 Release gives for path */
static char *release_sum(const char *rel, const char *path)
{
    const char *s = strstr(rel, "\nSHA256:");
    size_t pl = strlen(path);
    if (!s) return NULL;
    for (s = strchr(s + 1, '\n'); s && s[1] == ' '; s = strchr(s + 1, '\n')) {
        char h[65], sz[24], p[512];
        if (sscanf(s + 1, " %64s %23s %511s", h, sz, p) == 3 && strlen(p) == pl && !strcmp(p, path)) return xstrdup(h);
    }
    return NULL;
}

static int unpack_file(const char *file, outfn *out, void *ctx)
{
    struct in *r = xmalloc(sizeof *r);
    int fd = open(file, O_RDONLY), bad = -1;
    if (fd >= 0) { in_open(r, fd, 0); bad = unpack_any(r, out, ctx); close(fd); }
    free(r);
    return bad;
}

static int write_index(int i, struct buf *b)
{
    char *d = tree_dir(i), *ix = fmt("%s/INDEX", d), *tmp = fmt("%s.new", ix);
    int bad;
    db_put_file(tmp, b->n ? (char *)b->p : "");
    bad = rename(tmp, ix) < 0;
    free(d); free(ix); free(tmp);
    return bad;
}

/* "deb URL SUITE COMPONENT...": Release is checked against its signature, the Packages lists against Release */
static int sync_deb(int i)
{
    struct list w = words(repo_urls.v[i]);
    char *d = tree_dir(i), *relf, *sigf, *url, *rel = NULL;
    unsigned char *sig = NULL;
    size_t sn = 0;
    struct buf b = { 0 };
    int bad = 1, v, c;
    if (w.n < 3) { say("a deb repo is: deb URL SUITE COMPONENT..., like deb https://deb.debian.org/debian trixie main"); list_free(&w); free(d); return 1; }
    mkpath(d, 0755);
    relf = fmt("%s/Release", d); sigf = fmt("%s/Release.gpg", d);
    url = fmt("%s/dists/%s/Release", w.v[0], w.v[1]);
    printf("==> %s\n", url);
    if (download(url, relf)) { say("could not fetch %s", url); goto out; }
    free(url); url = fmt("%s/dists/%s/Release.gpg", w.v[0], w.v[1]);
    if (download(url, sigf) || !(sig = (unsigned char *)slurp(sigf, &sn))) { say("could not fetch %s", url); goto out; }
    if ((v = pgp_verify_any(relf, sig, sn))) {
        if (v > 0) say("%s %s is signed by a key mag does not have: its keyring (.gpg) goes in /etc/mag/keys or /usr/share/keyrings", w.v[0], w.v[1]);
        else say("%s %s: the signature of Release does not match, not using it", w.v[0], w.v[1]);
        goto out;
    }
    rel = slurp(relf, NULL);
    for (c = 2; c < w.n; c++) {
        static const char *const ext[] = { ".xz", ".gz", "" };
        char *path = NULL, *want = NULL, *got, *pf;
        struct buf t = { 0 };
        int e;
        for (e = 0; e < 3 && !want; e++) { free(path); path = fmt("%s/binary-%s/Packages%s", w.v[c], deb_arch(), ext[e]); want = release_sum(rel, path); }
        if (!want) { say("%s %s has no %s for %s", w.v[0], w.v[1], w.v[c], deb_arch()); free(path); continue; }
        free(url); url = fmt("%s/dists/%s/%s", w.v[0], w.v[1], path);
        pf = fmt("%s/Packages-%s", d, w.v[c]);
        printf("==> %s\n", url);
        if (download(url, pf)) { say("could not fetch %s", url); free(path); free(want); free(pf); goto out; }
        got = sha256_file(pf);
        if (!got || strcmp(got, want)) { say("%s does not match Release", url); free(got); free(path); free(want); free(pf); goto out; }
        free(got);
        buf_add(&t, "", 0);
        if (e - 1 < 2 ? unpack_file(pf, to_buf, &t) : (t.p = (unsigned char *)slurp(pf, &t.n)) == NULL) { say("%s is broken", url); free(t.p); free(path); free(want); free(pf); goto out; }
        {
            char *p = (char *)t.p, *next;
            for (; p && *p; p = next) {
                next = strstr(p, "\n\n");
                if (next) { *next = 0; next += 2; }
                deb_entry(&b, p);
            }
        }
        free(t.p); free(path); free(want); free(pf);
    }
    bad = write_index(i, &b);
out:
    list_free(&w); free(d); free(relf); free(sigf); free(url); free(rel); free(sig); free(b.p);
    return bad;
}

/* ---- .deb: an ar archive holding control.tar and data.tar, gz, xz, zst or plain ---- */

static int ar_member(int fd, const char *prefix, off_t *at, off_t *size)
{
    unsigned char h[60];
    char m[8], sz[11];
    off_t pos = 8;
    if (pread(fd, m, 8, 0) != 8 || memcmp(m, "!<arch>\n", 8)) return -1;
    while (pread(fd, h, 60, pos) == 60) {
        off_t n;
        memcpy(sz, h + 48, 10); sz[10] = 0;
        n = strtoll(sz, NULL, 10);
        if (!strncmp((char *)h, prefix, strlen(prefix))) { *at = pos + 60; *size = n; return 0; }
        pos += 60 + n + (n & 1);
    }
    return -1;
}

static int ar_tar(int fd, off_t at, off_t size, outfn *out, void *ctx)
{
    unsigned char b[65536];
    int bad = 0;
    if (pread(fd, b, 1, at) != 1) return -1;
    if (b[0] == 0x1f || b[0] == 0x28 || b[0] == 0xfd) {
        struct in *r = xmalloc(sizeof *r);
        in_open(r, fd, at);
        r->end = at + size;
        bad = unpack_any(r, out, ctx);
        free(r);
        return bad;
    }
    while (size > 0) {                            /* a plain data.tar */
        ssize_t n = pread(fd, b, size < (off_t)sizeof b ? (size_t)size : sizeof b, at);
        if (n <= 0) return -1;
        out(ctx, b, n);
        at += n; size -= n;
    }
    return 0;
}

static int local_repo(int kind)
{
    int i;
    for (i = 0; i < repo_urls.n; i++) if (kinds[i] == kind && !strcmp(repo_urls.v[i], "file")) return i;
    kinds = xrealloc(kinds, (repo_urls.n + 1) * sizeof *kinds);
    kinds[repo_urls.n] = kind;
    push(&repo_urls, xstrdup("file"));
    return repo_urls.n - 1;
}

static int is_local(const struct pkg *p) { return !strcmp(repo_urls.v[p->repo], "file"); }

static struct pkg *deb_local(const char *path)
{
    int fd = open(path, O_RDONLY);
    off_t at, sz;
    struct tar t;
    struct ent *e;
    struct pkg *p;
    char *c, *dep, *pre;
    memset(&t, 0, sizeof t);
    if (fd < 0 || ar_member(fd, "control.tar", &at, &sz) || ar_tar(fd, at, sz, tar_out, &t) || !(e = tar_find(&t, "control")))
        die("%s is not a .deb mag can read", path);
    close(fd);
    c = (char *)e->data.p;
    p = xmalloc(sizeof *p);
    memset(p, 0, sizeof *p);
    p->name = deb_field(c, "Package"); p->ver = deb_field(c, "Version"); p->desc = deb_field(c, "Description");
    dep = deb_field(c, "Depends"); pre = deb_field(c, "Pre-Depends");
    p->deps = deb_deps(pre, dep);
    free(dep); free(pre);
    if (!p->name || !p->ver) die("%s has no Package or Version", path);
    p->file = realpath(path, NULL);
    p->repo = local_repo(DEB);
    tar_free(&t);
    return p;
}

static int deb_extract(const char *name, const char *file, const char *stage, struct tar *ctl)
{
    struct tar t;
    off_t at, sz;
    int fd = open(file, O_RDONLY), bad = -1;
    memset(ctl, 0, sizeof *ctl);
    memset(&t, 0, sizeof t);
    if (fd < 0) return -1;
    rmtree(stage);
    mkpath(stage, 0755);
    t.dir = stage;
    if (ar_member(fd, "data.tar", &at, &sz)) say("%s: no data.tar in it", name);
    else if (ar_tar(fd, at, sz, tar_out, &t) || t.bad) say("%s: cannot unpack it", name);
    else bad = 0;
    tar_free(&t);
    close(fd);
    if (!bad) printf("==> %s is Debian's: its maintainer scripts are not run, its dependencies are not installed with it\n", name);
    return bad;
}

static int sum_ok(const struct pkg *p, const char *file)
{
    char *s;
    int ok;
    if (!p->csum) return 1;
    s = sha256_file(file);
    ok = s && !strcmp(s, p->csum);
    if (!ok) say("%s: the package does not match the index", p->name);
    free(s);
    return ok;
}

static int deb_unpack(const struct pkg *p, const char *file, const char *stage, struct tar *ctl)
{
    return sum_ok(p, file) ? deb_extract(p->name, file, stage, ctl) : -1;
}

/* ---- .rpm: a lead, a signature header, the header, then a cpio payload, gz, xz or zst ---- */

struct rpmh { unsigned char *p; uint32_t n, dl; };

static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int rpm_header(int fd, off_t *pos, struct rpmh *h)
{
    unsigned char b[16];
    size_t len;
    if (pread(fd, b, 16, *pos) != 16 || b[0] != 0x8e || b[1] != 0xad || b[2] != 0xe8) return -1;
    h->n = be32(b + 8); h->dl = be32(b + 12);
    if (h->n > 65536 || h->dl > 64u << 20) return -1;
    len = (size_t)h->n * 16 + h->dl;
    h->p = xmalloc(len + 1);
    if (pread(fd, h->p, len, *pos + 16) != (ssize_t)len) { free(h->p); h->p = NULL; return -1; }
    h->p[len] = 0;
    *pos += 16 + len;
    return 0;
}

static const unsigned char *rpm_tag(const struct rpmh *h, uint32_t tag, uint32_t *type, uint32_t *count)
{
    uint32_t i;
    for (i = 0; i < h->n; i++) {
        const unsigned char *e = h->p + i * 16;
        if (be32(e) == tag) {
            uint32_t off = be32(e + 8);
            if (off >= h->dl) return NULL;
            *type = be32(e + 4); *count = be32(e + 12);
            return h->p + h->n * 16 + off;
        }
    }
    return NULL;
}

static char *rpm_str(const struct rpmh *h, uint32_t tag)
{
    uint32_t type, count;
    const unsigned char *d = rpm_tag(h, tag, &type, &count);
    return d && (type == 6 || type == 8 || type == 9) ? xstrdup((const char *)d) : NULL;
}

/* a string array as words, without rpmlib()'s own and the file paths */
static char *rpm_strs(const struct rpmh *h, uint32_t tag)
{
    uint32_t type, count, i;
    const char *d = (const char *)rpm_tag(h, tag, &type, &count), *end = (const char *)h->p + h->n * 16 + h->dl;
    struct buf b = { 0 };
    if (!d || type != 8) return NULL;
    buf_add(&b, "", 0);
    for (i = 0; i < count && d < end; i++, d += strlen(d) + 1)
        if (strncmp(d, "rpmlib(", 7) && *d != '/' && !strchr(d, ' ')) { if (b.n) buf_add(&b, " ", 1); buf_add(&b, d, strlen(d)); }
    if (!b.n) { free(b.p); return NULL; }
    return (char *)b.p;
}

/* the header, and where the payload starts */
static int rpm_open(int fd, struct rpmh *h, off_t *payload)
{
    unsigned char lead[4];
    struct rpmh sig = { 0 };
    off_t pos = 96;
    if (pread(fd, lead, 4, 0) != 4 || lead[0] != 0xed || lead[1] != 0xab || lead[2] != 0xee || lead[3] != 0xdb) return -1;
    if (rpm_header(fd, &pos, &sig)) return -1;
    free(sig.p);
    pos = (pos + 7) & ~(off_t)7;
    if (rpm_header(fd, &pos, h)) return -1;
    *payload = pos;
    return 0;
}

static struct pkg *rpm_local(const char *path)
{
    int fd = open(path, O_RDONLY);
    struct rpmh h = { 0 };
    struct pkg *p;
    off_t pl;
    uint32_t type, count;
    const unsigned char *ep;
    char *v, *r;
    if (fd < 0 || rpm_open(fd, &h, &pl)) die("%s is not an .rpm mag can read", path);
    close(fd);
    p = xmalloc(sizeof *p);
    memset(p, 0, sizeof *p);
    p->name = rpm_str(&h, 1000); v = rpm_str(&h, 1001); r = rpm_str(&h, 1002);
    ep = rpm_tag(&h, 1003, &type, &count);
    if (!p->name || !v || !r) die("%s has no name or version", path);
    p->ver = ep && type == 4 && be32(ep) ? fmt("%u:%s-%s", be32(ep), v, r) : fmt("%s-%s", v, r);
    p->desc = rpm_str(&h, 1004);
    p->deps = rpm_strs(&h, 1049);
    p->file = realpath(path, NULL);
    p->repo = local_repo(RPM);
    free(v); free(r); free(h.p);
    return p;
}

/* cpio's newc format, streamed into a directory */
struct cpio {
    unsigned char h[110];
    size_t hn, nleft, npad;
    struct buf name, link;
    uint64_t left, pad;
    int st, fd, what, bad, end;
    unsigned mode;
    uint32_t ino, nlink;
    char *path;
    const char *dir;
    struct list waiting;        /* "ino path": hard links whose data comes with a later name */
};

static uint32_t hex8(const unsigned char *p) { char b[9]; memcpy(b, p, 8); b[8] = 0; return strtoul(b, NULL, 16); }

static void cpio_begin(struct cpio *c)
{
    char *rel, *full;
    unsigned type = c->mode & 0170000;
    c->what = 0;
    if (!strcmp((char *)c->name.p, "TRAILER!!!")) { c->end = 1; return; }
    if (!(rel = clean((char *)c->name.p))) return;
    full = fmt("%s/%s", c->dir, rel);
    mkparent(full);
    if (type == 0040000) { mkpath(full, 0755); chmod(full, c->mode & 07777); }
    else if (type == 0120000) { c->what = 2; c->link.n = 0; buf_add(&c->link, "", 0); free(c->path); c->path = xstrdup(full); }
    else if (type == 0100000) {
        if (c->nlink > 1 && !c->left) push(&c->waiting, fmt("%u %s", c->ino, full));
        else {
            unlink(full);
            if ((c->fd = open(full, O_WRONLY | O_CREAT | O_TRUNC, 0600)) < 0) c->bad = 1;
            else { c->what = 1; free(c->path); c->path = xstrdup(full); }
        }
    }
    free(full); free(rel);
}

static void cpio_done(struct cpio *c)
{
    if (c->what == 1) {
        int i;
        fchmod(c->fd, c->mode & 07777);
        if (close(c->fd) < 0) c->bad = 1;
        for (i = 0; c->nlink > 1 && i < c->waiting.n; i++) {
            char *sp = strchr(c->waiting.v[i], ' ');
            if (sp && (uint32_t)strtoul(c->waiting.v[i], NULL, 10) == c->ino) {
                unlink(sp + 1);
                if (link(c->path, sp + 1) < 0) c->bad = 1;
                *c->waiting.v[i] = 'x';
            }
        }
    } else if (c->what == 2) {
        unlink(c->path);
        if (symlink((char *)c->link.p, c->path) < 0) c->bad = 1;
    }
    c->what = 0;
}

static void cpio_out(void *ctx, const unsigned char *d, size_t n)
{
    struct cpio *c = ctx;
    while (n && !c->end && !c->bad) {
        size_t k;
        if (c->st == 0) {
            k = 110 - c->hn < n ? 110 - c->hn : n;
            memcpy(c->h + c->hn, d, k); c->hn += k; d += k; n -= k;
            if (c->hn < 110) continue;
            c->hn = 0;
            if (memcmp(c->h, "070701", 6) && memcmp(c->h, "070702", 6)) { say("the payload is not cpio's newc format"); c->bad = 1; return; }
            c->ino = hex8(c->h + 6); c->mode = hex8(c->h + 14); c->nlink = hex8(c->h + 38);
            c->left = hex8(c->h + 54); c->nleft = hex8(c->h + 94);
            c->npad = (4 - (110 + c->nleft) % 4) % 4;
            c->pad = (4 - c->left % 4) % 4;
            c->name.n = 0; buf_add(&c->name, "", 0);
            c->st = 1;
        } else if (c->st == 1) {
            if (c->nleft) { k = c->nleft < n ? c->nleft : n; buf_add(&c->name, d, k); c->nleft -= k; d += k; n -= k; continue; }
            if (c->npad) { k = c->npad < n ? c->npad : n; c->npad -= k; d += k; n -= k; continue; }
            cpio_begin(c);
            if (c->left) c->st = 2; else { cpio_done(c); c->st = 3; }
        } else if (c->st == 2) {
            k = c->left < n ? c->left : n;
            if (c->what == 1 && write(c->fd, d, k) != (ssize_t)k) c->bad = 1;
            else if (c->what == 2) buf_add(&c->link, d, k);
            c->left -= k; d += k; n -= k;
            if (!c->left) { cpio_done(c); c->st = 3; }
        } else {
            if (c->pad) { k = c->pad < n ? c->pad : n; c->pad -= k; d += k; n -= k; continue; }
            c->st = 0;
        }
    }
}

static int rpm_extract(const char *name, const char *file, const char *stage, struct tar *ctl)
{
    struct rpmh h = { 0 };
    struct cpio c;
    struct in *r;
    off_t pl;
    int fd = open(file, O_RDONLY), bad = -1, i;
    memset(ctl, 0, sizeof *ctl);
    memset(&c, 0, sizeof c);
    if (fd < 0) return -1;
    if (rpm_open(fd, &h, &pl)) { say("%s: not an rpm mag can read", name); close(fd); return -1; }
    rmtree(stage);
    mkpath(stage, 0755);
    c.dir = stage;
    r = xmalloc(sizeof *r);
    in_open(r, fd, pl);
    if (unpack_any(r, cpio_out, &c) || c.bad) say("%s: cannot unpack it", name);
    else bad = 0;
    for (i = 0; i < c.waiting.n; i++) {          /* links whose data never came: empty files */
        char *sp = strchr(c.waiting.v[i], ' ');
        int f;
        if (*c.waiting.v[i] != 'x' && sp && (f = open(sp + 1, O_WRONLY | O_CREAT | O_TRUNC, 0644)) >= 0) close(f);
    }
    list_free(&c.waiting); free(c.name.p); free(c.link.p); free(c.path); free(r); free(h.p);
    close(fd);
    if (!bad) printf("==> %s is an rpm: its scriptlets are not run, its dependencies are not installed with it\n", name);
    return bad;
}

static int rpm_unpack(const struct pkg *p, const char *file, const char *stage, struct tar *ctl)
{
    return sum_ok(p, file) ? rpm_extract(p->name, file, stage, ctl) : -1;
}

/* ---- repomd: Fedora, RHEL, openSUSE ---- */

static char *xml_unesc(const char *s, size_t n)
{
    struct buf b = { 0 };
    size_t i;
    buf_add(&b, "", 0);
    for (i = 0; i < n; i++) {
        static const char *const ent[][2] = { { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&apos;", "'" } };
        int k, done = 0;
        if (s[i] == '&')
            for (k = 0; k < 5 && !done; k++) {
                size_t l = strlen(ent[k][0]);
                if (i + l <= n && !strncmp(s + i, ent[k][0], l)) { buf_add(&b, ent[k][1], 1); i += l - 1; done = 1; }
            }
        if (!done) { char c = s[i] == '\n' || s[i] == '\t' ? ' ' : s[i]; buf_add(&b, &c, 1); }
    }
    return (char *)b.p;
}

/* the text of the first tag in s, or an attribute of it */
static char *xml_text(const char *s, const char *tag)
{
    const char *a = strstr(s, tag), *e;
    if (!a || !(a = strchr(a, '>')) || a[-1] == '/') return NULL;
    a++;
    if (!(e = strchr(a, '<'))) return NULL;
    return xml_unesc(a, e - a);
}

static char *xml_attr(const char *s, const char *tag, const char *attr)
{
    const char *a = strstr(s, tag), *end, *v;
    char *key;
    if (!a || !(end = strchr(a, '>'))) return NULL;
    key = fmt(" %s=\"", attr);
    v = strstr(a, key);
    if (v && v < end) { v += strlen(key); free(key); return xml_unesc(v, strcspn(v, "\"")); }
    free(key);
    return NULL;
}

/* the names in <rpm:requires> and the like */
static char *xml_names(const char *s, const char *open, const char *close)
{
    const char *a = strstr(s, open), *e = a ? strstr(a, close) : NULL;
    struct buf b = { 0 };
    if (!a || !e) return NULL;
    buf_add(&b, "", 0);
    for (a = strstr(a, "<rpm:entry name=\""); a && a < e; a = strstr(a, "<rpm:entry name=\"")) {
        size_t l;
        a += 17;
        l = strcspn(a, "\"");
        if (strncmp(a, "rpmlib(", 7) && *a != '/' && !memchr(a, ' ', l)) { if (b.n) buf_add(&b, " ", 1); buf_add(&b, a, l); }
    }
    if (!b.n) { free(b.p); return NULL; }
    return (char *)b.p;
}

static int sync_rpm(int i)
{
    const char *base = repo_urls.v[i];
    char *d = tree_dir(i), *mdf = fmt("%s/repomd.xml", d), *url = fmt("%s/repodata/repomd.xml", base), *md = NULL, *href = NULL, *want = NULL, *pf = NULL, *got;
    struct buf x = { 0 }, b = { 0 };
    int bad = 1;
    mkpath(d, 0755);
    printf("==> %s\n", url);
    if (download(url, mdf) || !(md = slurp(mdf, NULL))) { say("could not fetch %s", url); goto out; }
    {
        char *s = strstr(md, "<data type=\"primary\">"), *e = s ? strstr(s, "</data>") : NULL;
        if (!s || !e) { say("%s has no primary list", url); goto out; }
        *e = 0;
        href = xml_attr(s, "<location", "href");
        want = xml_text(s, "<checksum");
        if (!href || !want) { say("%s has no primary list", url); goto out; }
        if (!strstr(s, "<checksum type=\"sha256\"")) { free(want); want = NULL; }
    }
    free(url); url = fmt("%s/%s", base, href);
    pf = fmt("%s/primary", d);
    printf("==> %s\n", url);
    if (download(url, pf)) { say("could not fetch %s", url); goto out; }
    if (want && (!(got = sha256_file(pf)) || strcmp(got, want))) { say("%s does not match repomd.xml", url); goto out; }
    buf_add(&x, "", 0);
    if (unpack_file(pf, to_buf, &x)) { say("%s is broken", url); goto out; }
    {
        char *s = strstr((char *)x.p, "<package type=\"rpm\">"), *next;
        for (; s; s = next) {
            char save = 0, *name, *ar, *ep, *ve, *re, *sum, *desc, *sz, *isz, *loc, *req, *prov, *ver;
            if ((next = strstr(s + 1, "<package type=\"rpm\">"))) { save = *next; *next = 0; }
            name = xml_text(s, "<name>"); ar = xml_text(s, "<arch>");
            if (name && ar && (!strcmp(ar, rpm_arch()) || !strcmp(ar, "noarch"))) {
                ep = xml_attr(s, "<version", "epoch"); ve = xml_attr(s, "<version", "ver"); re = xml_attr(s, "<version", "rel");
                sum = xml_text(s, "<checksum"); desc = xml_text(s, "<summary>");
                sz = xml_attr(s, "<size", "package"); isz = xml_attr(s, "<size", "installed"); loc = xml_attr(s, "<location", "href");
                req = xml_names(s, "<rpm:requires>", "</rpm:requires>"); prov = xml_names(s, "<rpm:provides>", "</rpm:provides>");
                ver = ve && re ? (ep && strcmp(ep, "0") ? fmt("%s:%s-%s", ep, ve, re) : fmt("%s-%s", ve, re)) : NULL;
                if (ver && loc) {
                    field(&b, 'P', name); field(&b, 'V', ver); field(&b, 'T', desc); field(&b, 'F', loc); field(&b, 'C', strstr(s, "<checksum type=\"sha256\"") ? sum : NULL);
                    field(&b, 'S', sz); field(&b, 'I', isz); field(&b, 'D', req); field(&b, 'p', prov);
                    buf_add(&b, "\n", 1);
                }
                free(ep); free(ve); free(re); free(sum); free(desc); free(sz); free(isz); free(loc); free(req); free(prov); free(ver);
            }
            free(name); free(ar);
            if (next) *next = save;
        }
    }
    bad = write_index(i, &b);
out:
    free(d); free(mdf); free(url); free(md); free(href); free(want); free(pf); free(x.p); free(b.p);
    return bad;
}

/* ---- Gentoo: the snapshot's metadata/md5-cache is the index, no bash runs for it ---- */

/* pf, like gtk+-3.24.41-r1, as the name and the version: the version starts at the last - before a digit */
static void gentoo_pf(const char *pf, char **pn, char **ver)
{
    const char *s, *cut = NULL;
    for (s = pf; *s; s++) if (*s == '-' && isdigit((unsigned char)s[1])) cut = s;
    if (!cut) { *pn = xstrdup(pf); *ver = xstrdup("0"); return; }
    *pn = xstrndup(pf, cut - pf);
    *ver = xstrdup(cut + 1);
}

/* the names in an RDEPEND: no operators, versions, slots, USE flags or blockers */
static char *gentoo_deps(const char *s)
{
    struct buf b = { 0 };
    struct list w;
    int i;
    if (!s) return NULL;
    w = words(s);
    buf_add(&b, "", 0);
    for (i = 0; i < w.n; i++) {
        char *t = w.v[i], *name, *pn, *ver, *sl;
        size_t l = strlen(t);
        int op = 0;
        if (!strcmp(t, "||") || !strcmp(t, "(") || !strcmp(t, ")") || t[l - 1] == '?' || *t == '!') continue;
        while (*t == '<' || *t == '>' || *t == '=' || *t == '~') { t++; op = 1; }
        if ((sl = strchr(t, '['))) *sl = 0;
        if ((sl = strchr(t, ':'))) *sl = 0;
        if ((sl = strchr(t, '*'))) *sl = 0;
        if (!(name = strchr(t, '/'))) continue;
        name++;
        if (op) { gentoo_pf(name, &pn, &ver); free(ver); } else pn = xstrdup(name);
        if (*pn) {
            /* RDEPEND and DEPEND say a lot of the same */
            char *pad = fmt(" %s ", pn), *have = fmt(" %s ", (char *)b.p);
            if (!strstr(have, pad)) { if (b.n) buf_add(&b, " ", 1); buf_add(&b, pn, strlen(pn)); }
            free(pad); free(have);
        }
        free(pn);
    }
    list_free(&w);
    if (!b.n) { free(b.p); return NULL; }
    return (char *)b.p;
}

/* ---- Gentoo's binhost: Packages.gz is the index, a .gpkg.tar a tar with the files in image.tar.xz ----
 *
 * a name can be in several categories and have several slots. it stays bare when it is the only one; virtual/x,
 * app-alternatives/x and the acct ones get their category in front, a slot goes behind: python-3.13 */

struct gent { char *cp, *ver, *slot, *rdep, *path, *size, *desc, *name; long time; int score, multi; };
static struct gent *gents;
static int ngents;

static int cmp_gent(const void *a, const void *b)
{
    const struct gent *x = a, *y = b;
    int c = strcmp(x->cp, y->cp);
    if (!c) c = strcmp(x->slot, y->slot);
    if (!c) c = -vercmp(x->ver, y->ver);
    if (!c) c = y->score - x->score;
    return c ? c : (y->time > x->time) - (y->time < x->time);
}
static int cmp_gname(const void *a, const void *b) { return strcmp(strchr((*(struct gent *const *)a)->cp, '/'), strchr((*(struct gent *const *)b)->cp, '/')); }

/* the package an atom means, >=dev-lang/python-3.13:3.13[ssl] */
static struct gent *gent_find(const char *atom)
{
    char *a = xstrdup(atom), *t = a, *slot = NULL, *ver = NULL, *pn = NULL, *s;
    struct gent *best = NULL;
    int op = 0, eq = 0, lo = 0, hi = ngents;
    while (*t && strchr("<>=~", *t)) { if (*t == '=') eq = 1; else op = *t; t++; }
    if ((s = strchr(t, '['))) *s = 0;
    if ((s = strstr(t, "::"))) *s = 0;
    if ((s = strchr(t, ':'))) { *s++ = 0; slot = s; s[strcspn(s, "/=*")] = 0; if (!*slot) slot = NULL; }
    if ((s = strchr(t, '*'))) { *s = 0; op = '~'; }
    if (op || eq) { gentoo_pf(t, &pn, &ver); t = pn; }
    while (lo < hi) { int m = (lo + hi) / 2; if (strcmp(gents[m].cp, t) < 0) lo = m + 1; else hi = m; }
    for (; lo < ngents && !strcmp(gents[lo].cp, t); lo++) {
        struct gent *g = &gents[lo];
        int c = ver ? vercmp(g->ver, ver) : 0;
        if (slot && strcmp(g->slot, slot)) continue;
        if (ver && (op == '>' ? c < 0 || (!c && !eq) : op == '<' ? c > 0 || (!c && !eq) : strncmp(g->ver, ver, strlen(ver)) != 0)) continue;
        if (!best || vercmp(g->ver, best->ver) > 0) best = g;
    }
    free(a); free(pn); free(ver);
    return best;
}

/* one thing of an RDEPEND: an atom, a ( group ), or || ( a b ), of which the first that is there is taken */
static int gent_dep(const struct list *w, int *i, struct buf *out)
{
    const char *t = w->v[(*i)++];
    struct gent *g;
    int ok = 1;
    if (!strcmp(t, "||")) {
        if (*i < w->n && !strcmp(w->v[*i], "(")) ++*i;
        for (ok = 0; *i < w->n && strcmp(w->v[*i], ")"); ) {
            struct buf b = { 0 };
            if (gent_dep(w, i, &b) && !ok) { ok = 1; if (b.n) buf_add(out, b.p, b.n); }
            free(b.p);
        }
        ++*i;
        return ok;
    }
    if (!strcmp(t, "(")) {
        while (*i < w->n && strcmp(w->v[*i], ")")) ok &= gent_dep(w, i, out);
        ++*i;
        return ok;
    }
    if (t[strlen(t) - 1] == '?') return *i < w->n ? gent_dep(w, i, out) : 1;
    if (*t == '!' || !strcmp(t, ")")) return 1;
    if (!(g = gent_find(t))) return 0;
    buf_add(out, " ", 1); buf_puts(out, g->name);
    return 1;
}

static int sync_gentoo_bin(int i)
{
    static const char *const keys[] = { "CPV: ", "SLOT: ", "RDEPEND: ", "PATH: ", "SIZE: ", "DESC: ", "BUILD_TIME: ", "USE: " };
    static const char *const front[] = { "virtual/", "app-alternatives/", "acct-user/", "acct-group/" };
    char *d = tree_dir(i), *f = fmt("%s/Packages.gz", d), *url = fmt("%s/Packages.gz", repo_urls.v[i]), *p, *next;
    struct buf t = { 0 }, b = { 0 };
    struct gent **by = NULL;
    int bad = 1, j, k, n;
    mkpath(d, 0755);
    printf("==> %s\n", url);
    buf_add(&t, "", 0);
    if (download(url, f) || unpack_file(f, to_buf, &t)) { say("could not fetch %s", url); goto out; }
    ngents = 0;
    for (p = (char *)t.p; p && *p; p = next) {
        char *v[8] = { 0 }, *line, *ln, *sl, *use;
        struct gent g;
        if ((next = strstr(p, "\n\n"))) { *next = 0; next += 2; }
        for (line = p; line && *line; line = ln) {
            if ((ln = strchr(line, '\n'))) *ln++ = 0;
            for (k = 0; k < 8; k++) if (!strncmp(line, keys[k], strlen(keys[k]))) v[k] = line + strlen(keys[k]);
        }
        if (!v[0] || !v[3] || !strchr(v[0], '/')) continue;
        memset(&g, 0, sizeof g);
        gentoo_pf(v[0], &g.cp, &g.ver);
        g.slot = xstrdup(v[1] ? v[1] : "0");
        if ((sl = strchr(g.slot, '/'))) *sl = 0;
        g.rdep = v[2]; g.path = v[3]; g.size = v[4]; g.desc = v[5]; g.time = v[6] ? atol(v[6]) : 0;
        use = fmt(" %s ", v[7] ? v[7] : "");
        g.score = 2 * !strstr(use, " systemd ") + !strstr(use, " selinux ");
        free(use);
        if (ngents % 1024 == 0) gents = xrealloc(gents, (ngents + 1024) * sizeof *gents);
        gents[ngents++] = g;
    }
    if (!ngents) { say("%s is broken", url); goto out; }
    qsort(gents, ngents, sizeof *gents, cmp_gent);
    for (j = n = 0; j < ngents; j++)      /* the best build of the newest version in each slot */
        if (!n || strcmp(gents[n - 1].cp, gents[j].cp) || strcmp(gents[n - 1].slot, gents[j].slot)) gents[n++] = gents[j];
    ngents = n;
    by = xmalloc(n * sizeof *by);
    for (j = 0; j < n; j++) {
        by[j] = &gents[j];
        if ((j && !strcmp(gents[j - 1].cp, gents[j].cp)) || (j + 1 < n && !strcmp(gents[j + 1].cp, gents[j].cp))) gents[j].multi = 1;
        for (k = 0; k < 4; k++) if (!strncmp(gents[j].cp, front[k], strlen(front[k]))) gents[j].multi |= 2;
    }
    qsort(by, n, sizeof *by, cmp_gname);
    for (j = 0; j < n; j++) {
        int o;
        for (o = j - 1; o >= 0 && !cmp_gname(&by[o], &by[j]); o--)
            if (strcmp(by[o]->cp, by[j]->cp) && !(by[o]->multi & 2) && !(by[j]->multi & 2)) { by[o]->multi |= 4; by[j]->multi |= 4; }
    }
    for (j = 0; j < n; j++) {
        struct gent *g = &gents[j];
        char *pn = g->multi & 6 ? xstrdup(g->cp) : xstrdup(strchr(g->cp, '/') + 1), *s;
        if ((s = strchr(pn, '/'))) *s = '-';
        g->name = g->multi & 1 ? fmt("%s-%s", pn, g->slot) : xstrdup(pn);
        free(pn);
    }
    for (j = 0; j < n; j++) {
        struct gent *g = &gents[j];
        struct buf dep = { 0 }, prov = { 0 };
        struct list w = words(g->rdep ? g->rdep : "");
        char *bare = strchr(g->cp, '/') + 1;
        buf_puts(&dep, "baselayout app-alternatives-sh coreutils");
        for (k = 0; k < w.n; ) gent_dep(&w, &k, &dep);
        if (!strcmp(g->name, "baselayout")) { dep.n = 0; buf_add(&dep, "", 0); }
        if (strcmp(g->name, bare) && !(g->multi & 2)) { buf_puts(&prov, bare); buf_puts(&prov, "="); buf_puts(&prov, g->ver); }
        field(&b, 'P', g->name); field(&b, 'V', g->ver); field(&b, 'T', g->desc ? g->desc : g->cp); field(&b, 'F', g->path); field(&b, 'S', g->size);
        if (dep.n) field(&b, 'D', (char *)dep.p);
        if (prov.n) field(&b, 'p', (char *)prov.p);
        buf_add(&b, "\n", 1);
        free(dep.p); free(prov.p);
        list_free(&w);
    }
    bad = write_index(i, &b);
out:
    free(by); free(d); free(f); free(url); free(t.p); free(b.p);
    return bad;
}

/* a tar that is not compressed */
static int plain_unpack(const char *file, struct tar *t)
{
    static unsigned char b[65536];
    int fd = open(file, O_RDONLY);
    ssize_t n = -1;
    if (fd < 0) return -1;
    while ((n = read(fd, b, sizeof b)) > 0) tar_out(t, b, n);
    close(fd);
    return n < 0 || t->bad || t->left ? -1 : 0;
}

static int gpkg_unpack(const struct pkg *p, const char *file, const char *stage, struct tar *ctl)
{
    char *tmp = fmt("%s.gpkg", stage), *img = fmt("%s.img", stage), *f = NULL;
    struct list files = { 0 }, dirs = { 0 };
    struct tar t;
    int i, ok = -1;
    memset(ctl, 0, sizeof *ctl);
    memset(&t, 0, sizeof t);
    rmtree(stage); rmtree(tmp); rmtree(img);
    mkpath(tmp, 0755); mkpath(img, 0755);
    t.dir = tmp;
    if (plain_unpack(file, &t)) { say("%s: cannot unpack it", p->name); goto out; }
    tar_free(&t);
    walk(tmp, "", &files, &dirs);
    for (i = 0; i < files.n; i++) {
        size_t l = strlen(files.v[i]);
        if (strstr(files.v[i], "/image.tar") && strcmp(files.v[i] + l - 4, ".sig")) f = fmt("%s/%s", tmp, files.v[i]);
    }
    if (!f) { say("%s: there is no image in it", p->name); goto out; }
    memset(&t, 0, sizeof t);
    t.dir = img;
    if (unpack_file(f, tar_out, &t) || t.bad) { say("%s: cannot unpack its files", p->name); goto out; }
    free(f); f = fmt("%s/image", img);
    if (rename(f, stage) < 0) mkpath(stage, 0755);      /* a virtual has none */
    ok = 0;
out:
    tar_free(&t);
    rmtree(tmp); rmtree(img);
    list_free(&files); list_free(&dirs);
    free(tmp); free(img); free(f);
    return ok;
}

static int sync_gentoo(int i)
{
    const char *url = repo_urls.v[i];
    char *d = tree_dir(i), *f = fmt("%s/snapshot", d), *su = fmt("%s.gpgsig", url), *sf = fmt("%s/snapshot.gpgsig", d), *sig;
    struct tar t;
    struct buf b = { 0 };
    size_t sn;
    int bad = 1, j;
    if (strstr(url, "/binpackages/")) { free(d); free(f); free(su); free(sf); return sync_gentoo_bin(i); }
    memset(&t, 0, sizeof t);
    mkpath(d, 0755);
    printf("==> %s\n", url);
    if (download(url, f)) { say("could not fetch %s", url); goto out; }
    if (!download(su, sf) && (sig = slurp(sf, &sn))) {
        int v = pgp_verify_any(f, (unsigned char *)sig, sn), back;
        char *l = strstr(url, "-latest.");
        free(sig);
        /* a mirror's cache can have yesterday's -latest and today's signature. the ones with a date never change */
        for (back = 1; v < 0 && l && back < 4; back++) {
            time_t when = time(NULL) - back * 86400;
            struct tm tm;
            char day[16], *u, *us;
            gmtime_r(&when, &tm);
            strftime(day, sizeof day, "%Y%m%d", &tm);
            u = fmt("%.*s-%s.%s", (int)(l - url), url, day, l + 8);
            us = fmt("%s.gpgsig", u);
            printf("==> %s\n", u);
            if (!download(us, sf) && !download(u, f) && (sig = slurp(sf, &sn))) { v = pgp_verify_any(f, (unsigned char *)sig, sn); free(sig); }
            free(u); free(us);
        }
        if (v < 0) { say("%s: the signature does not match, not using it", url); goto out; }
        if (v > 0) say("%s: not checked, Gentoo's key (gentoo-release.gpg) is not in /etc/mag/keys", url);
    }
    t.keep = "/metadata/md5-cache/";
    if (unpack_file(f, tar_out, &t) || t.bad) { say("%s is broken", url); goto out; }
    for (j = 0; j < t.nents; j++) {
        char *n = strstr(t.ents[j].name, "/metadata/md5-cache/"), *cat, *pf, *pn, *ver, *c = (char *)t.ents[j].data.p, *desc, *rd, *dd, *src, *all, *deps, *rec;
        if (!n || !c) continue;
        cat = n + 20;
        if (!(pf = strchr(cat, '/')) || !strncmp(pf + 1, "Manifest", 8)) continue;
        *pf++ = 0;
        gentoo_pf(pf, &pn, &ver);
        {
            static const char *const keys[] = { "DESCRIPTION=", "RDEPEND=", "DEPEND=", "SRC_URI=" };
            char *v[4] = { 0 }, *line, *next;
            int k;
            for (line = c; line && *line; line = next) {
                next = strchr(line, '\n');
                for (k = 0; k < 4; k++) if (!strncmp(line, keys[k], strlen(keys[k])) && !v[k]) v[k] = xstrndup(line + strlen(keys[k]), next ? (size_t)(next - line) - strlen(keys[k]) : strlen(line + strlen(keys[k])));
                if (next) next++;
            }
            desc = v[0]; rd = v[1]; dd = v[2]; src = v[3];
        }
        all = fmt("%s %s", rd ? rd : "", dd ? dd : "");
        deps = gentoo_deps(all);
        rec = fmt("%s/%s/%s", cat, pn, pf);
        field(&b, 'P', pn); field(&b, 'V', ver); field(&b, 'T', desc); field(&b, 'D', deps); field(&b, 'R', rec); field(&b, 'U', src);
        buf_add(&b, "\n", 1);
        free(pn); free(ver); free(desc); free(rd); free(dd); free(src); free(all); free(deps); free(rec);
    }
    bad = write_index(i, &b);
out:
    tar_free(&t);
    free(d); free(f); free(su); free(sf); free(b.p);
    return bad;
}

/* ---- pkgsrc's pkg_summary, KEY=VALUE blocks ---- */

static void name_ver(const char *s, int first_digit, char **name, char **ver)
{
    const char *cut = NULL, *p;
    for (p = s; *p; p++) if (*p == '-' && (!first_digit || isdigit((unsigned char)p[1]))) { cut = p; if (first_digit) break; }
    if (!cut) { *name = xstrdup(s); *ver = xstrdup("0"); return; }
    *name = xstrndup(s, cut - s);
    *ver = xstrdup(cut + 1);
}

static int sync_pkgsrc(int i)
{
    const char *base = repo_urls.v[i];
    char *d = tree_dir(i), *f = fmt("%s/pkg_summary.gz", d), *url = fmt("%s/pkg_summary.gz", base), *p, *next;
    struct buf t = { 0 }, b = { 0 };
    int bad = 1;
    mkpath(d, 0755);
    printf("==> %s\n", url);
    buf_add(&t, "", 0);
    if (download(url, f) || unpack_file(f, to_buf, &t)) { say("could not fetch %s", url); goto out; }
    for (p = (char *)t.p; p && *p; p = next) {
        char *line, *ln, *name = NULL, *ver = NULL, *comment = NULL, *file = NULL, *size = NULL, *isz = NULL, *path = NULL;
        struct buf deps = { 0 };
        int xlib = 0;
        if ((next = strstr(p, "\n\n"))) { *next = 0; next += 2; }
        buf_puts(&deps, "netbsd-base");
        for (line = p; line && *line; line = ln) {
            char *eq;
            if ((ln = strchr(line, '\n'))) *ln++ = 0;
            if (!(eq = strchr(line, '='))) continue;
            *eq++ = 0;
            if (!strcmp(line, "PKGNAME") && !name) name_ver(eq, 0, &name, &ver);
            else if (!strcmp(line, "COMMENT") && !comment) comment = eq;
            else if (!strcmp(line, "FILE_NAME")) file = eq;
            else if (!strcmp(line, "FILE_SIZE")) size = eq;
            else if (!strcmp(line, "SIZE_PKG")) isz = eq;
            else if (!strcmp(line, "PKGPATH")) path = eq;
            else if (!strcmp(line, "REQUIRES") && !strncmp(eq, "/usr/X11R7/", 11)) xlib = 1;
            else if (!strcmp(line, "DEPENDS")) {
                size_t l;
                if (*eq == '{') eq++;
                l = strcspn(eq, "<>=[{*:,}");
                while (l && (eq[l - 1] == '-')) l--;
                if (l) { if (deps.n) buf_add(&deps, " ", 1); buf_add(&deps, eq, l); }
            }
        }
        if (xlib) buf_puts(&deps, " netbsd-xbase");
        if (name && ver) {
            char *fn = file ? xstrdup(file) : fmt("%s-%s.tgz", name, ver);
            field(&b, 'P', name); field(&b, 'V', ver); field(&b, 'T', comment); field(&b, 'F', fn); field(&b, 'S', size); field(&b, 'I', isz);
            field(&b, 'R', path); if (deps.n) field(&b, 'D', (char *)deps.p);
            buf_add(&b, "\n", 1);
            free(fn);
        }
        free(name); free(ver); free(deps.p);
    }
    {   /* .../NetBSD/x86_64/11.0/All: the system those were built on, whose libc and ld.elf_so they want */
        const char *e = strstr(base, "/x86_64/");
        int n = e ? strcspn(e + 8, "/_") : 0;
        if (n) {
            static const char *const set[] = { "base", "xbase" };
            for (int k = 0; k < 2; k++) {
                char *u = fmt("https://cdn.netbsd.org/pub/NetBSD/NetBSD-%.*s/amd64/binary/sets/%s.tar.xz", n, e + 8, set[k]), *nm = fmt("netbsd-%s", set[k]), *v = xstrndup(e + 8, n);
                field(&b, 'P', nm); field(&b, 'V', v); field(&b, 'T', "NetBSD itself, from its own sets"); field(&b, 'F', u); buf_add(&b, "\n", 1);
                free(u); free(nm); free(v);
            }
        }
    }
    bad = write_index(i, &b);
out:
    free(d); free(f); free(url); free(t.p); free(b.p);
    return bad;
}

/* ---- FreeBSD and DragonFly: packagesite, a line of JSON a package ---- */


static void bsd_entry(struct buf *b, const char *line)
{
    static const char *const keys[] = { "name", "version", "comment", "repopath", "sum", "pkgsize", "flatsize", "origin" };
    static const char lt[] = "PVTFCSIR";
    char *v[8] = { 0 };
    struct buf key = { 0 }, val = { 0 }, deps = { 0 };
    const char *s = js_ws(line);
    int k;
    if (*s != '{') return;
    for (s++;;) {
        s = js_ws(s);
        if (*s != '"') break;
        s = js_str(s, &key);
        s = js_ws(s);
        if (*s != ':') break;
        s = js_ws(s + 1);
        for (k = 0; k < 8 && strcmp((char *)key.p, keys[k]); k++) {}
        if (k < 8 && *s == '"') { s = js_str(s, &val); free(v[k]); v[k] = xstrdup((char *)val.p); }
        else if (k < 8 && isdigit((unsigned char)*s)) { const char *e = js_skip(s); free(v[k]); v[k] = xstrndup(s, e - s); s = e; }
        else if (!strcmp((char *)key.p, "deps") && *s == '{') {
            const char *q = js_ws(s + 1);
            while (*q == '"') {
                q = js_str(q, &val);
                if (deps.n) buf_add(&deps, " ", 1);
                buf_add(&deps, val.p, val.n);
                q = js_ws(q);
                if (*q == ':') q = js_ws(js_skip(js_ws(q + 1)));
            }
            s = js_skip(s);
        } else s = js_skip(s);
    }
    if (v[0] && v[1]) {
        for (k = 0; k < 8; k++) field(b, lt[k], v[k]);
        if (own == DFLY) buf_puts(&deps, deps.n ? " dragonfly-base" : "dragonfly-base");
        if (deps.n) field(b, 'D', (char *)deps.p);
        buf_add(b, "\n", 1);
    }
    for (k = 0; k < 8; k++) free(v[k]);
    free(key.p); free(val.p); free(deps.p);
}

/* DragonFly has no sets, only the disc: the newest 6.4.x for .../dragonfly:6.4:x86:64/LATEST */
static void dfly_base(struct buf *b, const char *base)
{
    const char *v = strstr(base, "/dragonfly:"), *site = "https://avalon.dragonflybsd.org/iso-images/";
    char *tmp = fmt("%s/var/cache/mag/ports/dfly.list", root), *t, *p, *want, *best = NULL;
    if (!v) return;
    v += 11;
    want = fmt("dfly-x86_64-%.*s.", (int)strcspn(v, ":"), v);
    if (!download(site, tmp) && (t = slurp(tmp, NULL))) {
        for (p = t; (p = strstr(p, want)); p++) {
            size_t n = strcspn(p + 12, "_<\"> ");
            char *c = xstrndup(p + 12, n);
            if (!strncmp(p + 12 + n, "_REL.iso.bz2", 12) && (!best || vercmp(c, best) > 0)) { free(best); best = c; } else free(c);
        }
        free(t);
    }
    unlink(tmp);
    if (best) {
        char *u = fmt("%sdfly-x86_64-%s_REL.iso.bz2", site, best);
        field(b, 'P', "dragonfly-base"); field(b, 'V', best); field(b, 'T', "DragonFly itself, from its disc"); field(b, 'F', u); buf_add(b, "\n", 1);
        free(u);
    } else say("no DragonFly %.*s disc found, its programs need one", (int)strcspn(v, ":"), v);
    free(tmp); free(want); free(best);
}

static int sync_freebsd(int i)
{
    const char *base = repo_urls.v[i];
    static const char *const names[] = { "packagesite.pkg", "packagesite.tzst", "packagesite.txz" };
    char *d = tree_dir(i), *f = fmt("%s/packagesite", d), *url = NULL;
    struct tar t;
    struct ent *e;
    struct buf b = { 0 };
    int bad = 1, n;
    memset(&t, 0, sizeof t);
    mkpath(d, 0755);
    for (n = 0; n < 3; n++) {
        free(url); url = fmt("%s/%s", base, names[n]);
        printf("==> %s\n", url);
        if (!download(url, f)) break;
    }
    if (n == 3) { say("could not fetch the packagesite of %s", base); goto out; }
    t.keep = "packagesite.yaml";
    if (unpack_file(f, tar_out, &t) || !(e = tar_find(&t, "packagesite.yaml"))) { say("%s is broken", url); goto out; }
    {
        char *p = (char *)e->data.p, *next;
        for (; p && *p; p = next) {
            if ((next = strchr(p, '\n'))) *next++ = 0;
            bsd_entry(&b, p);
        }
    }
    if (own == DFLY) dfly_base(&b, base);
    bad = write_index(i, &b);
out:
    tar_free(&t);
    free(d); free(f); free(url); free(b.p);
    return bad;
}

/* ---- OpenBSD: index.txt, the package directory as ls -l lists it ---- */

/* vim-9.1.0-gtk3 is the gtk3 flavor of vim 9.1.0, which pkg_add calls vim--gtk3 */
static void obsd_name(const char *stem, char **name, char **ver)
{
    char *fl;
    name_ver(stem, 1, name, ver);
    if ((fl = strchr(*ver, '-'))) {
        char *n = fmt("%s--%s", *name, fl + 1);
        *fl = 0;
        free(*name); *name = n;
    }
}

static int sync_openbsd(int i)
{
    const char *base = repo_urls.v[i];
    char *d = tree_dir(i), *f = fmt("%s/index.txt", d), *url = fmt("%s/index.txt", base), *t = NULL, *line, *next;
    struct buf b = { 0 };
    int bad = 1;
    mkpath(d, 0755);
    printf("==> %s\n", url);
    if (download(url, f) || !(t = slurp(f, NULL))) { say("could not fetch %s", url); goto out; }
    for (line = t; line && *line; line = next) {
        struct list w;
        if ((next = strchr(line, '\n'))) *next++ = 0;
        w = words(line);
        if (w.n >= 9) {
            char *file = w.v[w.n - 1], *stem, *name, *ver;
            size_t l = strlen(file);
            if (l > 4 && !strcmp(file + l - 4, ".tgz")) {
                stem = xstrndup(file, l - 4);
                obsd_name(stem, &name, &ver);
                field(&b, 'P', name); field(&b, 'V', ver); field(&b, 'F', file); field(&b, 'S', w.v[4]);
                buf_add(&b, "\n", 1);
                free(stem); free(name); free(ver);
            }
        }
        list_free(&w);
    }
    {   /* .../OpenBSD/8.0/packages/amd64: the release whose libc and ld.so they want, base80.tgz */
        const char *e = strstr(base, "/OpenBSD/"), *a = strrchr(base, '/');
        int n = e ? strcspn(e + 9, "/") : 0;
        if (n == 3 && a) {
            static const char *const set[] = { "base", "xbase" };
            for (int k = 0; k < 2; k++) {
                char *u = fmt("%.*s%.3s%s/%s%c%c.tgz", (int)(e + 9 - base), base, e + 9, a, set[k], e[9], e[11]), *nm = fmt("openbsd-%s", set[k]), *v = xstrndup(e + 9, n);
                field(&b, 'P', nm); field(&b, 'V', v); field(&b, 'T', "OpenBSD itself, from its own sets"); field(&b, 'F', u); buf_add(&b, "\n", 1);
                free(u); free(nm); free(v);
            }
        }
    }
    bad = write_index(i, &b);
out:
    free(d); free(f); free(url); free(t); free(b.p);
    return bad;
}

/* ---- the BSDs' own packages: a .tgz whose +CONTENTS says where its files go ---- */

/* OpenBSD's are several gzip streams one after the other */
static int streams_unpack(const char *file, struct tar *t)
{
    int fd = open(file, O_RDONLY), bad;
    struct in *r;
    if (fd < 0) return -1;
    r = xmalloc(sizeof *r);
    in_open(r, fd, 0);
    do bad = unpack_any(r, tar_out, t); while (!bad && !t->bad && !in_eof(r));
    free(r);
    close(fd);
    return bad || t->bad || t->left ? -1 : 0;
}

static char *tar_text(const char *file, const char *name)
{
    struct tar t;
    struct ent *e;
    char *s = NULL;
    memset(&t, 0, sizeof t);
    t.keep = name;
    if (!streams_unpack(file, &t) && (e = tar_find(&t, name))) s = xstrndup((char *)e->data.p, e->data.n);
    tar_free(&t);
    return s;
}

static char *pkg_file(const struct pkg *p);
static void fetch_pkg(const struct pkg *p, const char *file);

/* OpenBSD's list has no dependencies, only the packages do: @depend PATH:SPEC:NAME-VERSION, and @wantlib for X's */
static void obsd_deps(struct pkg *p)
{
    static const char *const xl[] = { "X", "x", "GL", "EGL", "GLU", "gbm", "drm", "ICE", "SM", "fontconfig", "freetype", "pixman-1", "vulkan" };
    char *file, *c, *line, *next;
    struct buf d = { 0 };
    int x = 0, i;
    if (p->deps || !strncmp(p->name, "openbsd-", 8)) return;
    file = pkg_file(p);
    if (!exists(file)) { mkparent(file); fetch_pkg(p, file); }
    if (!(c = tar_text(file, "+CONTENTS"))) die("%s has no list of its files", file);
    buf_puts(&d, "openbsd-base");
    for (line = c; line && *line; line = next) {
        if ((next = strchr(line, '\n'))) *next++ = 0;
        if (!strncmp(line, "@depend ", 8)) {
            char *s = strrchr(line, ':'), *n, *v;
            if (!s) continue;
            obsd_name(s + 1, &n, &v);
            buf_add(&d, " ", 1); buf_puts(&d, n);
            free(n); free(v);
        } else if (!strncmp(line, "@wantlib ", 9) && !strchr(line, '/')) {
            size_t n = strcspn(line + 9, ".");
            if (n > 1 && (line[9] == 'X' || !strncmp(line + 9, "xcb", 3))) x = 1;
            for (i = 2; i < 13; i++) if (strlen(xl[i]) == n && !strncmp(line + 9, xl[i], n)) x = 1;
        }
    }
    if (x) buf_puts(&d, " openbsd-xbase");
    p->deps = xstrdup((char *)d.p);
    free(d.p); free(c); free(file);
}

/* a system's own set: OpenBSD's has the kit it relinks its kernel from at boot, which is most of it */
static int set_unpack(const char *name, const char *file, const char *stage)
{
    static const char *const no[] = { "usr/share/relink", "dev", "tmp", "root", "home", "var/run", "var/tmp" };
    struct tar t;
    int i, bad;
    memset(&t, 0, sizeof t);
    t.dir = stage;
    bad = streams_unpack(file, &t);
    tar_free(&t);
    if (bad) { say("%s: cannot unpack it", name); return -1; }
    for (i = 0; i < 7; i++) { char *f = fmt("%s/%s", stage, no[i]); rmtree(f); free(f); }
    return 0;
}

static int tgz_unpack(const struct pkg *p, const char *file, const char *stage, struct tar *ctl)
{
    char *c = NULL, *in = NULL, *line, *next, *pre = NULL, *cwd = NULL, *last = NULL, *dir = NULL, *from, *to;
    struct tar t;
    DIR *d;
    struct dirent *e;
    struct stat st;
    int ok = -1;
    memset(ctl, 0, sizeof *ctl);
    memset(&t, 0, sizeof t);
    rmtree(stage);
    mkpath(stage, 0755);
    if (!strncmp(p->name, "openbsd-", 8) || (!strncmp(p->name, "netbsd-", 7) && strstr(p->file, "/sets/"))) return set_unpack(p->name, file, stage);
    if (!(c = tar_text(file, "+CONTENTS"))) { say("%s: it has no list of its files", p->name); return -1; }
    in = tar_text(file, "+INSTALL");
    line = !strncmp(c, "@cwd ", 5) ? c : strstr(c, "\n@cwd ");
    if (line) { line += *line == '\n' ? 6 : 5; pre = xstrndup(line, strcspn(line, "\n")); }
    else pre = xstrdup("/usr/local");
    dir = fmt("%s%s", stage, pre);
    mkpath(dir, 0755);
    t.dir = dir;
    if (streams_unpack(file, &t)) { say("%s: cannot unpack it", p->name); goto out; }
    if ((d = opendir(dir))) {
        while ((e = readdir(d))) if (*e->d_name == '+') { from = fmt("%s/%s", dir, e->d_name); if (lstat(from, &st) == 0 && S_ISREG(st.st_mode)) unlink(from); free(from); }
        closedir(d);
    }
    cwd = xstrdup(pre);
    for (line = c; line && *line; line = next) {
        char *f = line;
        if ((next = strchr(line, '\n'))) *next++ = 0;
        if (!strncmp(line, "@cwd ", 5)) { free(cwd); cwd = xstrdup(line + 5); continue; }
        if (!strncmp(line, "@sample ", 8) && last) {    /* the settings a new install starts with */
            size_t l;
            f = line + 8; l = strlen(f);
            to = *f == '/' ? fmt("%s%s", stage, f) : fmt("%s%s/%s", stage, pre, f);
            if (l && f[l - 1] == '/') mkpath(to, 0755);
            else if (lstat(last, &st) == 0 && S_ISREG(st.st_mode)) { mkparent(to); copy_into(last, to, &st); }
            free(to);
            continue;
        }
        if (*line == '@') {
            if (!(f = strchr(line, ' ')) || (strncmp(line, "@bin", 4) && strncmp(line, "@lib", 4) && strncmp(line, "@man", 4) && strncmp(line, "@so", 3)
                && strncmp(line, "@shell", 6) && strncmp(line, "@file", 5) && strncmp(line, "@info", 5) && strncmp(line, "@rcscript", 9) && strncmp(line, "@static-lib", 11))) continue;
            f++;
        }
        if (!*f || *f == '+' || f[strlen(f) - 1] == '/') continue;
        if (*f == '/') f++;
        from = fmt("%s/%s", dir, f);
        if (strcmp(cwd, pre)) {
            to = fmt("%s%s/%s", stage, !strcmp(cwd, "/") ? "" : cwd, f);
            if (lstat(from, &st) == 0) { mkparent(to); rename(from, to); free(from); from = to; } else free(to);
        }
        if (lstat(from, &st) < 0) { say("%s: %s is not in the package", p->name, f); free(from); goto out; }
        free(last); last = from;
    }
    /* pkgsrc's: "# FILE: /usr/pkg/etc/x c /usr/pkg/share/examples/x 0644" */
    for (line = in; line && *line; line = next) {
        struct list w;
        if ((next = strchr(line, '\n'))) *next++ = 0;
        if (strncmp(line, "# FILE: ", 8)) continue;
        w = words(line + 8);
        if (w.n >= 3 && strchr(w.v[1], 'c')) {
            from = *w.v[2] == '/' ? fmt("%s%s", stage, w.v[2]) : fmt("%s/%s", dir, w.v[2]);
            to = *w.v[0] == '/' ? fmt("%s%s", stage, w.v[0]) : fmt("%s/%s", dir, w.v[0]);
            if (lstat(from, &st) == 0 && S_ISREG(st.st_mode) && !exists(to)) { mkparent(to); copy_into(from, to, &st); }
            free(from); free(to);
        }
        list_free(&w);
    }
    ok = 0;
out:
    tar_free(&t);
    free(c); free(in); free(pre); free(cwd); free(last); free(dir);
    return ok;
}

/* ---- recipes and their sources: the ebuild or the port's Makefile, distfiles checked against its sums ---- */

static const char *recipe_base(int k)
{
    switch (k) {
    case GENTOO: return "https://raw.githubusercontent.com/gentoo-mirror/gentoo/stable";
    case PKGSRC: return "https://raw.githubusercontent.com/NetBSD/pkgsrc/trunk";
    case FREEBSD: return "https://raw.githubusercontent.com/freebsd/freebsd-ports/main";
    case DFLY: return "https://raw.githubusercontent.com/DragonFlyBSD/DPorts/master";
    }
    return NULL;
}

static char *recipe_url(const struct pkg *p)
{
    int k = kinds[p->repo];
    if (!p->recipe || !recipe_base(k)) return NULL;
    return k == GENTOO ? fmt("%s/%s.ebuild", recipe_base(k), p->recipe) : fmt("%s/%s", recipe_base(k), p->recipe);
}

/* SHA512 or SHA256 of a file, hex */
static char *file_sum(const char *file, int sha512_)
{
    size_t n;
    char *t;
    unsigned char d[64];
    if (!sha512_) return sha256_file(file);
    if (!(t = slurp(file, &n))) return NULL;
    sha512((unsigned char *)t, n, d);
    free(t);
    return hex(d, 64);
}

static int get_dist(const char *url, const char *dir, const char *name, const char *want, int sha512_)
{
    char *f = fmt("%s/%s", dir, name), *got;
    int bad = 0;
    mkparent(f);
    if (!exists(f)) { printf("==> %s\n", url); if (download(url, f)) { say("could not fetch %s", url); free(f); return 1; } }
    got = want ? file_sum(f, sha512_) : NULL;
    if (want && (!got || strcasecmp(got, want))) { say("%s does not match its sum, removed", name); unlink(f); bad = 1; }
    free(got); free(f);
    return bad;
}

static int fetch_recipe(const struct pkg *p)
{
    int k = kinds[p->repo], bad = 0, n;
    char *dir, *dist, *t = NULL, *line, *next;
    const char *const *files;
    static const char *const bsd[] = { "Makefile", "distinfo", "pkg-descr", NULL }, *const nb[] = { "Makefile", "distinfo", "DESCR", NULL };
    if (!p->recipe || !recipe_base(k)) { say("%s has no recipe mag knows where to find", p->name); return 1; }
    dir = fmt("%s/var/cache/mag/recipes/%s/%s", root, kind_name[k], p->recipe);
    dist = fmt("%s/var/cache/mag/distfiles", root);
    if (k == GENTOO) { char *s = strrchr(dir, '/'); *s = 0; }
    mkpath(dir, 0755);
    mkpath(dist, 0755);
    if (k == GENTOO) {
        char *rd = xstrdup(p->recipe), *pf = strrchr(rd, '/'), *u, *f;
        *pf++ = 0;
        u = fmt("%s/%s/%s.ebuild", recipe_base(k), rd, pf); f = fmt("%s/%s.ebuild", dir, pf);
        printf("==> %s\n", u);
        if (download(u, f)) { say("could not fetch %s", u); bad = 1; }
        free(u); free(f);
        u = fmt("%s/%s/Manifest", recipe_base(k), rd); f = fmt("%s/Manifest", dir);
        printf("==> %s\n", u);
        if (download(u, f)) { say("could not fetch %s", u); bad = 1; }
        free(u); free(f); free(rd);
    } else {
        files = k == PKGSRC ? nb : bsd;
        for (n = 0; files[n]; n++) {
            char *u = fmt("%s/%s/%s", recipe_base(k), p->recipe, files[n]), *f = fmt("%s/%s", dir, files[n]);
            printf("==> %s\n", u);
            if (download(u, f) && n < 2) { say("could not fetch %s", u); bad = 1; }
            free(u); free(f);
        }
    }
    if (bad) goto out;
    /* the distfiles */
    if (k == GENTOO) {
        char *mf = fmt("%s/Manifest", dir);
        struct list w = words(p->urls ? p->urls : "");
        int depth = 0, cond = 0, j;
        t = slurp(mf, NULL);
        free(mf);
        for (j = 0; j < w.n; j++) {               /* the sources with no USE flag in front: url, or url -> name */
            char *u = w.v[j], *name, *want = NULL, *at;
            size_t l = strlen(u);
            if (u[l - 1] == '?') { cond = depth + 1; continue; }
            if (!strcmp(u, "(")) { depth++; continue; }
            if (!strcmp(u, ")")) { if (cond == depth) cond = 0; depth--; continue; }
            if (cond || !strstr(u, "://")) continue;
            name = j + 2 < w.n && !strcmp(w.v[j + 1], "->") ? w.v[j + 2] : strrchr(u, '/') + 1;
            if (!strncmp(u, "mirror://", 9)) { say("%s: %s is on a Gentoo mirror list mag does not read, skipped", p->name, name); continue; }
            {
                char *key = fmt("DIST %s ", name);
                if (t && (at = strstr(t, key))) {
                    char *s = strstr(at, " SHA512 "), *nl = strchr(at, '\n');
                    if (s && (!nl || s < nl)) want = xstrndup(s + 8, 128);
                }
                free(key);
            }
            bad |= get_dist(u, dist, name, want, 1);
            free(want);
            if (j + 2 < w.n && !strcmp(w.v[j + 1], "->")) j += 2;
        }
        list_free(&w);
    } else {
        char *df = fmt("%s/distinfo", dir);
        int s512 = k == PKGSRC;
        const char *mirror = k == PKGSRC ? "https://cdn.netbsd.org/pub/pkgsrc/distfiles" : "http://distcache.freebsd.org/ports-distfiles";
        const char *tag = s512 ? "SHA512 (" : "SHA256 (";
        t = slurp(df, NULL);
        free(df);
        for (line = t; line && *line; line = next) {
            char *close, *name, *u;
            if ((next = strchr(line, '\n'))) *next++ = 0;
            if (strncmp(line, tag, 8) || !(close = strstr(line, ") = "))) continue;
            name = xstrndup(line + 8, close - line - 8);
            if (k == PKGSRC && (!strncmp(name, "patch-", 6) || strstr(name, "/patch-"))) { free(name); continue; }
            u = fmt("%s/%s", mirror, name);
            bad |= get_dist(u, dist, name, close + 4, s512);
            free(name); free(u);
        }
    }
    free(t);
    if (!bad) printf("==> %s's recipe is in %s, its sources in %s\n", p->name, dir, dist);
out:
    free(dir); free(dist);
    return bad;
}

/* ---- installing a package ---- */

static char *pkg_file(const struct pkg *p)
{
    const char *b;
    if (OTHER(kinds[p->repo]) && is_local(p)) return xstrdup(p->file);
    if (kinds[p->repo] == PACMAN) return fmt("%s/var/cache/mag/pkg/%s", root, p->file);
    if (kinds[p->repo] == FREEBSD) { b = strrchr(p->file, '/'); return fmt("%s/var/cache/mag/pkg/%s", root, b ? b + 1 : p->file); }
    if ((OTHER(kinds[p->repo]) || kinds[p->repo] == own) && p->file) { b = strrchr(p->file, '/'); return fmt("%s/var/cache/mag/pkg/%s", root, b ? b + 1 : p->file); }
    return fmt("%s/var/cache/mag/pkg/%s-%s.apk", root, p->name, p->ver);
}

static char *pkg_url(const struct pkg *p)
{
    int k = kinds[p->repo];
    char *b, *u;
    if (k == DEB) { struct list w = words(repo_urls.v[p->repo]); u = fmt("%s/%s", w.v[0], p->file); list_free(&w); return u; }
    if (!strncmp(p->file ? p->file : "", "https://", 8) || !strncmp(p->file ? p->file : "", "http://", 7)) return xstrdup(p->file);
    if (OTHER(k) || k == FREEBSD || k == own) return fmt("%s/%s", repo_urls.v[p->repo], p->file);
    b = pac_base(p->repo);
    u = k == PACMAN ? fmt("%s/%s", b, p->file) : fmt("%s/%s-%s.apk", b, p->name, p->ver);
    free(b);
    return u;
}

static int unpack_any(struct in *r, outfn *out, void *ctx);

/* the control part is checked against the index, the files against the control part, then they go into stage */
static int unpack(const struct pkg *p, const char *file, const char *stage, struct tar *ctl)
{
    int fd = open(file, O_RDONLY), ok = -1, n;
    struct in *r = xmalloc(sizeof *r);
    struct tar t;
    off_t at, data;
    unsigned char dig[32], want[64];
    char *datahash = NULL, *s;
    struct ent *info;
    memset(&t, 0, sizeof t);
    memset(ctl, 0, sizeof *ctl);
    if (fd < 0) goto out;
    in_open(r, fd, 0);
    if (gunzip(r, tar_out, &t)) goto out;
    tar_free(&t);
    at = in_tell(r);
    if (gunzip(r, tar_out, ctl)) goto out;
    data = in_tell(r);
    if (!p->csum || strlen(p->csum) < 3 || p->csum[0] != 'Q' || (p->csum[1] != '1' && p->csum[1] != '2')) { say("%s has no checksum in the index", p->name); goto out; }
    n = hash_range(fd, at, data, p->csum[1] == '1', dig);
    if ((int)unbase64(p->csum + 2, want) != n || memcmp(dig, want, n)) { say("%s: the package does not match the index", p->name); goto out; }
    if (!(info = tar_find(ctl, ".PKGINFO"))) { say("%s has no .PKGINFO", p->name); goto out; }
    s = (char *)info->data.p;
    if (strncmp(s, "datahash = ", 11)) s = strstr(s, "\ndatahash = ") ? strstr(s, "\ndatahash = ") + 1 : NULL;
    if (s) { s += 11; datahash = xstrndup(s, strcspn(s, "\n")); }
    if (!datahash) { say("%s has no datahash", p->name); goto out; }
    hash_range(fd, data, -1, 0, dig);
    s = hex(dig, 32);
    n = strcmp(s, datahash);
    free(s);
    if (n) { say("%s: the files do not match the package's own hash", p->name); goto out; }
    rmtree(stage);
    mkpath(stage, 0755);
    t.dir = stage;
    in_open(r, fd, data);
    do {
        if (unpack_any(r, tar_out, &t) || t.bad) { say("%s: cannot unpack it", p->name); tar_free(&t); goto out; }
    } while (!in_eof(r));
    tar_free(&t);
    ok = 0;
out:
    free(datahash);
    free(r);
    if (fd >= 0) close(fd);
    return ok;
}

static char *pkginfo(struct tar *ctl, const char *key)
{
    struct ent *e = tar_find(ctl, ".PKGINFO");
    char *s, *want = fmt("\n%s = ", key), *v = NULL;
    if (e && (s = strstr((char *)e->data.p, want))) { s += strlen(want); v = xstrndup(s, strcspn(s, "\n")); }
    free(want);
    return v;
}

static struct list changed_dirs;

static void fetch_pkg(const struct pkg *p, const char *file)
{
    char *url = pkg_url(p);
    printf("==> fetching %s\n", url);
    if (download(url, file)) die("could not fetch %s", url);
    free(url);
}

/* is the file at full still what the package put there, by the sums mag kept of its /etc files */
static int etc_untouched(const struct list *sums, const char *rel, const char *full)
{
    int i, same = 0;
    char *sum;
    for (i = 0; i < sums->n; i++) {
        const char *sp = strchr(sums->v[i], ' ');
        if (!sp || strcmp(sp + 1, rel)) continue;
        if ((sum = sha256_file(full))) { same = !strncmp(sums->v[i], sum, sp - sums->v[i]); free(sum); }
        break;
    }
    return same;
}

/* the id of NAME in the root's passwd or group file, or -1 */
static long id_of(const char *file, const char *name)
{
    char *f = fmt("%s/etc/%s", root, file), *t = slurp(f, NULL), *line, *next;
    long id = -1;
    size_t n = strlen(name);
    for (line = t; line && *line && id < 0; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (!strncmp(line, name, n) && line[n] == ':') {
            char *c = strchr(line + n + 1, ':');
            if (c) id = strtol(c + 1, NULL, 10);
        }
    }
    free(t); free(f);
    return id;
}

/* the owner a file of the package gets here: by the names in the package, once its pre-install made the users */
/* the last id found of each kind: a package's files mostly have the same owner */
static struct { char *name; long id; } ids[2];
static long id_again(int group, const char *name)
{
    long id;
    if (ids[group].name && !strcmp(ids[group].name, name)) return ids[group].id;
    if ((id = id_of(group ? "group" : "passwd", name)) < 0) return id;
    free(ids[group].name);
    ids[group].name = xstrdup(name);
    return ids[group].id = id;
}

/* named is "path\tuser\tgroup", sorted by path the first time it is asked after more came in */
static int cmp_named(const void *a, const void *b)
{
    const char *x = *(char *const *)a, *y = *(char *const *)b;
    while (*x && *x != '\t' && *x == *y) { x++; y++; }
    return (*x == '\t' ? 0 : (unsigned char)*x) - (*y == '\t' ? 0 : (unsigned char)*y);
}
static int owner_here(const char *rel, struct stat *st)
{
    char **e, *u, *g;
    long id;
    if (!named.n) return 0;
    if (!named_sorted) { qsort(named.v, named.n, sizeof *named.v, cmp_named); named_sorted = 1; }
    if (!(e = bsearch(&rel, named.v, named.n, sizeof *named.v, cmp_named))) return 0;
    u = strchr(*e, '\t') + 1;
    g = strchr(u, '\t');
    if (!g) return 0;
    *g = 0;
    if ((id = !strcmp(u, "root") ? 0 : id_again(0, u)) >= 0) st->st_uid = id;
    *g = '\t';
    if ((id = !strcmp(g + 1, "root") ? 0 : id_again(1, g + 1)) >= 0) st->st_gid = id;
    return 1;
}

/* apk: two packages giving the same versioned name (cmd:ld.lld=..) can't both be there, the new one replaces the old, as lld23 does lld22 */
static int replaces(const struct pkg *p, const char *other)
{
    char *t = db_get(other, "provides");
    struct list a = words(p->prov ? p->prov : ""), b = words(t ? t : "");
    int i, j, hit = 0;
    for (i = 0; i < a.n && !hit; i++) {
        size_t n = strcspn(a.v[i], "=");
        if (!a.v[i][n]) continue;
        for (j = 0; j < b.n && !hit; j++) hit = !strncmp(a.v[i], b.v[j], n + 1);
    }
    list_free(&a); list_free(&b); free(t);
    return hit;
}


static void install_one(struct pkg *p, int explicit, const struct list *planned)
{
    static const char *const scripts[] = { "pre-install", "post-install", "pre-upgrade", "post-upgrade", "pre-deinstall", "post-deinstall", "trigger" };
    char *file = pkg_file(p), *stage = fmt("%s/var/tmp/mag/%s", root, p->name), *oldver = db_get(p->name, "version"), *trig;
    struct list files = { 0 }, dirs = { 0 }, old, gone = { 0 }, deps = { 0 }, w, v = { 0 }, pr = { 0 }, sums, newsums = { 0 }, takes = { 0 }, kept = { 0 };
    struct tar ctl;
    int i, bad = 0, port = BUILT(kinds[p->repo]);
    int (*un)(const struct pkg *, const char *, const char *, struct tar *) = kinds[p->repo] == PACMAN ? pac_unpack : kinds[p->repo] == DEB ? deb_unpack
        : kinds[p->repo] == RPM ? rpm_unpack : kinds[p->repo] == FREEBSD || kinds[p->repo] == DFLY ? bsd_unpack
        : kinds[p->repo] == GENTOO ? gpkg_unpack : kinds[p->repo] == PKGSRC || kinds[p->repo] == OPENBSD ? tgz_unpack : unpack;
    durable = kinds[p->repo] == APK && !*root;
    list_free(&named);
    named_sorted = 0;
    for (i = 0; i < 2; i++) { free(ids[i].name); ids[i].name = NULL; }
    if (port) {
        memset(&ctl, 0, sizeof ctl);
        if (kinds[p->repo] == AUR) {
            after_run();        /* what it builds with came just now, and its certificates and users are made by hooks */
            build_aur(p, stage, &ctl);
        }
        else if (kinds[p->repo] == CRUX) build_port(p, stage); else build_tree(p, stage);
    } else {
        if (!exists(file)) fetch_pkg(p, file);
        if (un(p, file, stage, &ctl)) {
            if (OTHER(kinds[p->repo]) && is_local(p)) die("not installing %s", p->name);
            /* a download that came down wrong (a flaky link, a proxy) gets one clean retry before we give up;
             * the detached pacman .sig is cached next to it, so drop that too or the stale one is reused */
            char *sf = fmt("%s.sig", file);
            unlink(file); unlink(sf);
            fetch_pkg(p, file);
            if (un(p, file, stage, &ctl)) { unlink(file); unlink(sf); die("not installing %s", p->name); }
            free(sf);
        }
    }
    walk(stage, "", &files, &dirs);
    load_owners();
    old = db_read(p->name, "files");
    for (i = 0; i < files.n; i++) {
        struct stat st;
        const char *o = owner_of(files.v[i]);
        char *full = fmt("%s/%s", root, files.v[i]);
        /* a file a package that replaces this one has taken (winchester-init's /usr/bin/init, Artix's base's): it
         * stays that one's, or upgrading this would undo it */
        if (o && taken_from(files.v[i], p->name)) { push(&kept, xstrdup(files.v[i])); free(full); continue; }
        /* a file of a package this one replaces: written over, and both have it */
        if (o && strcmp(o, p->name) && p->repl && !has(planned, o)) {
            struct list w = words(p->repl);
            int r = has(&w, o);
            list_free(&w);
            if (r) { free(full); continue; }
        }
        /* a package upgraded in the same run may be letting go of the file, as chamesle-base did of /sbin/service */
        if (o && strcmp(o, p->name) && !has(planned, o) && (has(&takes, o) || (kinds[p->repo] == APK && replaces(p, o)))) { if (!has(&takes, o)) push(&takes, xstrdup(o)); }
        else if (o && strcmp(o, p->name) && !has(planned, o)) { if (bad < 5) say("%s wants /%s, which %s has", p->name, files.v[i], o); bad++; }
        else if (!o && exists(full) && !in_etc(files.v[i]) && !(lstat(full, &st) == 0 && S_ISLNK(st.st_mode))) {
            char *from = fmt("%s/%s", stage, files.v[i]);
            struct stat fs;
            /* an empty directory where the package has a link or a file, like Arch's /var/run, is nobody's */
            if (S_ISDIR(st.st_mode) && !lstat(from, &fs) && !S_ISDIR(fs.st_mode) && !rmdir(full)) { free(from); free(full); continue; }
            if (!same_file(from, full)) { if (bad < 5) say("%s wants /%s, which is there already and is different", p->name, files.v[i]); bad++; }
            free(from);
        }
        free(full);
    }
    if (bad > 5) say("and %d more", bad - 5);
    if (bad && !force) die("not installing %s, %d files are in the way, -f writes over them", p->name, bad);
    bad = 0;

    for (i = 0; i < 7; i++) {
        char *n = fmt(".%s", scripts[i]);
        struct ent *e = tar_find(&ctl, n);
        if (e) db_put(p->name, scripts[i], (char *)e->data.p, e->data.n, 0755);
        else { char *d = dbdir(p->name), *f = fmt("%s/%s", d, scripts[i]); unlink(f); free(d); free(f); }
        free(n);
    }
    for (i = 0; port && i < 2; i++) {
        char *d = tree_dir(p->repo), *f = fmt("%s/%s/%s", d, p->name, scripts[i]), *t;
        size_t n;
        if ((t = slurp(f, &n))) db_put(p->name, scripts[i], t, n, 0755);
        free(d); free(f); free(t);
    }
    if (oldver) script_or_later(p->name, "pre-upgrade", p->ver, oldver);
    else script_or_later(p->name, "pre-install", p->ver, NULL);

    sums = db_read(p->name, "etcsums");
    for (i = 0; durable && i < files.n; i++) {
        char *f = fmt("%s/%s", stage, files.v[i]);
        int fd = open(f, O_RDONLY | O_NOFOLLOW);
        if (fd >= 0) { if (fsync(fd) < 0) die("cannot write %s: %s", f, strerror(errno)); close(fd); }
        free(f);
    }
    for (i = 0; i < dirs.n; i++) {
        char *from = fmt("%s/%s", stage, dirs.v[i]), *to = fmt("%s/%s", root, dirs.v[i]);
        struct stat st;
        if (lstat(from, &st)) { free(from); free(to); continue; }
        if (!exists(to)) {
            owner_here(dirs.v[i], &st);
            mkpath(to, 0755);
            chmod(to, st.st_mode & 07777);
            if (!geteuid()) lchown(to, st.st_uid, st.st_gid);
        } else if (owner_here(dirs.v[i], &st) && !geteuid()) lchown(to, st.st_uid, st.st_gid);
        free(from); free(to);
    }
    for (i = 0; i < files.n; i++) {
        char *from, *to, *slash;
        struct stat st;
        if (has(&kept, files.v[i])) { say("keeping /%s, which a package that replaces %s has", files.v[i], p->name); continue; }
        from = fmt("%s/%s", stage, files.v[i]); to = fmt("%s/%s", root, files.v[i]);
        mkparent(to);
        if (lstat(from, &st) < 0) die("cannot stat %s", from);
        owner_here(files.v[i], &st);
        if (S_ISLNK(st.st_mode)) {
            char tgt[PATH_MAX];
            ssize_t n = readlink(from, tgt, sizeof tgt - 1);
            if (n < 0) die("cannot read link %s", from);
            tgt[n] = 0;
            if (!same_link(to, tgt)) {
                char *tmp = fmt("%s.mag-new", to);
                unlink(tmp);
                if (symlink(tgt, tmp) < 0) { say("cannot link %s: %s", to, strerror(errno)); bad = 1; }
                else {
                    if (!geteuid()) lchown(tmp, st.st_uid, st.st_gid);
                    if (rename(tmp, to) < 0) { say("cannot link %s: %s", to, strerror(errno)); unlink(tmp); bad = 1; }
                }
                free(tmp);
            }
        } else if (in_etc(files.v[i]) && exists(to) && !same_file(from, to) && !etc_untouched(&sums, files.v[i], to)) {
            char *alt = fmt("%s.new", to);
            printf("==> /%s is changed here, the new one is /%s.new\n", files.v[i], files.v[i]);
            if (copy_into(from, alt, &st) < 0) { say("cannot write %s: %s", alt, strerror(errno)); bad = 1; }
            free(alt);
        } else if ((in_etc(files.v[i]) ? copy_into : move_into)(from, to, &st) < 0) { say("cannot write %s: %s", to, strerror(errno)); bad = 1; }
        if (in_etc(files.v[i]) && S_ISREG(st.st_mode)) {
            char *sum = sha256_file(from);
            if (sum) { push(&newsums, fmt("%s %s", sum, files.v[i])); free(sum); }
        }
        /* the directory and the ones above it: shared-mime-info watches /usr/share/mime for files in packages/ */
        for (slash = strchr(files.v[i], '/'); slash; slash = strchr(slash + 1, '/')) {
            char *dir = fmt("/%.*s", (int)(slash - files.v[i]), files.v[i]);
            if (!has(&changed_dirs, dir)) push(&changed_dirs, dir); else free(dir);
        }
        free(from); free(to);
    }
    if (bad) die("%s did not install cleanly", p->name);
    {
        struct list in = sorted_of(&files);
        for (i = 0; i < old.n; i++) if (!has_sorted(&in, old.v[i]) && !owned_by_other(old.v[i], p->name)) push(&gone, old.v[i]);
        free(in.v);
    }
    if (alpm_order) {
        for (i = 0; i < files.n; i++) push(&did_files, fmt("%c %s", oldver && has(&old, files.v[i]) ? 'U' : 'I', files.v[i]));
        for (i = 0; i < dirs.n; i++) push(&did_files, fmt("%c %s/", oldver ? 'U' : 'I', dirs.v[i]));
        for (i = 0; i < gone.n; i++) push(&did_files, fmt("R %s", gone.v[i]));
        push(&did_pkgs, fmt("%c %s", oldver ? 'U' : 'I', p->name));
    }
    delete_files(&gone);
    rmtree(stage);

    w = words(p->deps);
    for (i = 0; i < w.n; i++) {
        struct dep d;
        const char *who = NULL;
        int j;
        dep_parse(w.v[i], &d);
        if (d.neg) continue;
        for (j = 0; j < planned->n && !who; j++) {
            struct pkg *q = newest(planned->v[j]);
            if (q && meets(&d, q->name, q->ver, q->prov)) who = q->name;
        }
        if (!who) who = installed_for(&d);
        if (who && strcmp(who, p->name) && !has(&deps, who)) push(&deps, xstrdup(who));
    }
    list_free(&w);
    push(&v, p->ver);
    push(&pr, p->prov ? p->prov : "");
    if (durable) {
        char *last = NULL;
        for (i = 0; i < files.n + dirs.n; i++) {
            char *dir = i < files.n ? fmt("%s/%s", root, files.v[i]) : fmt("%s/%s", root, dirs.v[i - files.n]), *sl = strrchr(dir, '/');
            if (i < files.n) *(sl == dir ? sl + 1 : sl) = 0;
            if (!last || strcmp(last, dir)) {
                int fd = open(dir, O_RDONLY | O_DIRECTORY);
                if (fd >= 0) { if (fsync(fd) < 0) die("cannot write %s: %s", dir, strerror(errno)); close(fd); }
            }
            free(last); last = dir;
        }
        free(last);
    }
    db_write(p->name, "deps", &deps);
    db_write(p->name, "provides", &pr);
    db_write(p->name, "files", &files);
    db_write(p->name, "etcsums", &newsums);
    db_write(p->name, "version", &v);
    if ((trig = pkginfo(&ctl, "triggers"))) db_put(p->name, "triggers", trig, strlen(trig), 0644);
    if (p->repl && *p->repl) db_put(p->name, "replaces", p->repl, strlen(p->repl), 0644);
    else { char *d = dbdir(p->name), *f = fmt("%s/replaces", d); unlink(f); free(d); free(f); }
    if (explicit) db_put(p->name, "explicit", "", 0, 0644);
    if (OTHER(kinds[p->repo])) db_put(p->name, "foreign", kind_name[kinds[p->repo]], strlen(kind_name[kinds[p->repo]]), 0644);
    else { char *d = dbdir(p->name), *f = fmt("%s/foreign", d); unlink(f); free(d); free(f); }
    if (port) db_put(p->name, "port", repo_urls.v[p->repo], strlen(repo_urls.v[p->repo]), 0644);
    else { char *d = dbdir(p->name), *f = fmt("%s/port", d); unlink(f); free(d); free(f); }
    free(trig);
    tar_free(&ctl);
    for (i = 0; i < takes.n; i++) {
        struct list qf = db_read(takes.v[i], "files"), left = { 0 };
        char *d = dbdir(takes.v[i]);
        int k;
        for (k = 0; k < qf.n; k++) if (!has(&files, qf.v[k])) push(&left, xstrdup(qf.v[k]));
        delete_files(&left);
        rmtree(d);
        printf("==> %s replaced %s\n", p->name, takes.v[i]);
        list_free(&qf); list_free(&left); free(d);
    }
    list_free(&takes); list_free(&kept);
    if (oldver) script_or_later(p->name, "post-upgrade", p->ver, oldver);
    else script_or_later(p->name, "post-install", p->ver, NULL);
    printf("==> installed %s %s%s%s\n", p->name, p->ver, oldver ? ", was " : "", oldver ? oldver : "");
    list_free(&files); list_free(&dirs); list_free(&old); list_free(&sums); list_free(&newsums); free(gone.v); list_free(&deps); free(v.v); free(pr.v);
    free(oldver); free(file); free(stage);
}

/* ---- working out what to install ---- */

static struct list wanted;

static void plan(struct pkg *p, struct list *order, struct list *stack);

/* a port is built with build-base, pkgconf and bash, which CRUX has in core, and the -dev of what it needs that comes built from a repo */
static void plan_tool(const char *name, struct list *order, struct list *stack)
{
    struct pkg *q = newest(name);
    if (q && !installed(name) && !has(order, name)) plan(q, order, stack);
}

/* the name a Void or Exherbo dependency goes by in the repos: Void's -devel is their -dev, and what comes built wins */
static char *port_dep(int kind, const char *w)
{
    static const char *const alias[][2] = { { "pkg-config", "pkgconf" }, { "liblzma", "xz" }, { "libuuid", "util-linux" }, { "gettext-tiny", "gettext" } };
    char *n = xstrdup(w), *c[3] = { 0 }, *best = NULL;
    size_t l = strlen(n);
    int i, dev = kind == VOID && l > 6 && !strcmp(n + l - 6, "-devel");
    struct pkg *q;
    if (dev) n[l - 6] = 0;
    for (i = 0; i < 4; i++) if (!strcmp(n, alias[i][0])) { free(n); n = xstrdup(alias[i][1]); break; }
    if (dev) { c[0] = fmt("%s-dev", n); if (!strncmp(n, "lib", 3)) c[1] = fmt("%s-dev", n + 3); }
    c[2] = xstrdup(n);
    for (i = 0; i < 3 && !best; i++) if (c[i] && (q = newest(c[i])) && kinds[q->repo] == APK) best = c[i];
    for (i = 0; i < 3 && !best; i++) if (c[i] && newest(c[i])) best = c[i];
    best = xstrdup(best ? best : n);
    for (i = 0; i < 3; i++) free(c[i]);
    free(n);
    return best;
}

static void plan(struct pkg *p, struct list *order, struct list *stack)
{
    struct list w;
    int i, j, k = kinds[p->repo], port = BUILT(k), tree = k == VOID || k == EXHERBO;
    char *all;
    if (has(order, p->name) || has(stack, p->name)) return;
    if (OTHER(k)) { push(order, p->name); return; }   /* another system's names: its dependencies are not ours to install */
    push(stack, p->name);
    if (k == OPENBSD) obsd_deps(p);
    if (port && k != AUR) { plan_tool("build-base", order, stack); plan_tool("pkgconf", order, stack); plan_tool("bash", order, stack); }
    if (tree) { plan_tool("tar", order, stack); plan_tool("xz", order, stack); }
    if (k == AUR) {
        static const char *const pack[] = { "pacman", "fakeroot", "binutils", "file", "gzip" };    /* what makepkg runs */
        size_t l = strlen(p->name);
        if (l > 4 && !strcmp(p->name + l - 4, "-bin")) for (i = 0; i < 5; i++) plan_tool(pack[i], order, stack);     /* built already: no compiler */
        else { plan_tool("base-devel", order, stack); plan_tool("git", order, stack); }
    }
    all = fmt("%s %s", p->deps ? p->deps : "", p->mdeps ? p->mdeps : "");
    w = words(all);
    free(all);
    for (i = 0; i < w.n; i++) {
        struct dep d;
        struct pkg *c;
        int done = 0;
        if (tree) { char *m = port_dep(k, w.v[i]); dep_parse(m, &d); free(m); }
        else dep_parse(w.v[i], &d);
        if (d.neg || !strcmp(d.key, p->name)) continue;
        for (j = 0; j < order->n && !done; j++) {
            struct pkg *q = newest(order->v[j]);
            done = q && meets(&d, q->name, q->ver, q->prov);
        }
        if (!done && !installed_for(&d)) {
            for (j = 0, c = NULL; j < wanted.n && !c; j++) {
                struct pkg *q = newest(wanted.v[j]);
                if (q && meets(&d, q->name, q->ver, q->prov)) c = q;
            }
            /* the AUR only for what no repo has: ffmpeg's sdl2 is sdl2-compat there, and an old sdl2 to build in the AUR */
            no_aur = 1;
            if (!c) c = pick(&d);
            no_aur = 0;
            if (!c && !(c = pick(&d))) {
                if (!tree) die("%s needs %s, which no repo has", p->name, w.v[i]);
                say("%s wants %s, which no repo has, building without it", p->name, w.v[i]);
                continue;
            }
            plan(c, order, stack);
        }
        if (port && k != AUR) {
            struct pkg *q = newest(d.key);
            char *dev = fmt("%s-dev", d.key), *m = dbdir(d.key), *f = fmt("%s/port", m);
            if (q && kinds[q->repo] == APK && !exists(f)) plan_tool(dev, order, stack);
            free(dev); free(m); free(f);
        }
    }
    list_free(&w);
    stack->n--;
    push(order, p->name);
}

/* install_if: a package that comes by itself once all it names is installed or coming, like foo-openrc with openrc and foo */
static int coming(const char *tok, const struct list *order)
{
    struct dep d;
    int j;
    dep_parse(tok, &d);
    for (j = 0; j < order->n; j++) {
        struct pkg *q = newest(order->v[j]);
        if (q && meets(&d, q->name, q->ver, q->prov)) return !d.neg;
    }
    return d.neg ? !installed_for(&d) : installed_for(&d) != NULL;
}

/* Artix keeps a daemon's OpenRC service in NAME-openrc (or BASE-openrc), which nothing depends on: it comes along */
static int plan_openrc(struct list *order, struct list *stack)
{
    int i, k, more = 0;
    for (i = 0; alpm_order && i < order->n; i++) {
        struct pkg *p = newest(order->v[i]), *s;
        const char *names[2];
        if (!p) continue;
        names[0] = p->name; names[1] = p->base;
        for (k = 0; k < 2; k++) {
            char *n;
            if (!names[k] || (k && !strcmp(names[0], names[1]))) continue;
            n = fmt("%s-openrc", names[k]);
            if (!has(order, n) && !installed(n) && (s = newest(n)) && kinds[s->repo] != AUR) { plan(s, order, stack); more = 1; }
            free(n);
        }
    }
    return more;
}

static void plan_install_ifs(struct list *order, struct list *stack)
{
    int i, j, ok, more = 1;
    while (more) {
        more = plan_openrc(order, stack);
        for (i = 0; i < npkgs; i++) {
            struct pkg *p = &pkgs[i];
            struct list w;
            if (!p->iif || has(order, p->name) || newest(p->name) != p || installed(p->name)) continue;
            w = words(p->iif);
            for (j = 0, ok = 1; j < w.n && ok; j++) ok = coming(w.v[j], order);
            list_free(&w);
            if (ok) { plan(p, order, stack); more = 1; }
        }
    }
}

/* the directories changed by a run that did not get to its triggers, so the next run runs them */
static char *pending_file(void) { return fmt("%s/var/lib/mag/.triggers", root); }

static void pending_save(void)
{
    char *f = pending_file();
    struct buf b = { 0 };
    int i;
    buf_add(&b, "", 0);
    for (i = 0; i < changed_dirs.n; i++) { buf_add(&b, changed_dirs.v[i], strlen(changed_dirs.v[i])); buf_add(&b, "\n", 1); }
    mkparent(f);
    db_put_file(f, (char *)b.p);
    free(b.p); free(f);
}

static void pending_load(void)
{
    char *f = pending_file(), *t = slurp(f, NULL), *line, *next;
    for (line = t; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (*line && !has(&changed_dirs, line)) push(&changed_dirs, xstrdup(line));
    }
    free(t); free(f);
}

static const char *bold(void) { return isatty(1) ? "\033[1m" : ""; }
static const char *plain(void) { return isatty(1) ? "\033[0m" : ""; }

static const char *hsize(double b)
{
    static char s[2][32];
    static int k;
    const char *u[] = { "B", "KiB", "MiB", "GiB" };
    int i = 0;
    for (; b >= 1024 && i < 3; i++) b /= 1024;
    k ^= 1;
    snprintf(s[k], sizeof s[k], i ? "%.1f %s" : "%.0f %s", b, u[i]);
    return s[k];
}

static char *repo_label(int i)
{
    const char *u = repo_urls.v[i], *s;
    if (kinds[i] == PACMAN) return pac_name(i);
    if (kinds[i] == AUR) return xstrdup("aur");
    if (OTHER(kinds[i])) return xstrdup(is_local(&(struct pkg){ .repo = i }) ? "this file" : kind_name[kinds[i]]);
    s = strrchr(u, '/');
    return xstrdup(s && s[1] ? s + 1 : u);
}

/* y/n on a terminal; -y or MAG_YES says yes without asking */
static int ask(const char *what)
{
    char c[16];
    ssize_t n;
    const char *e = getenv("MAG_YES");
    if (yes || (e && *e) || !isatty(0)) return 1;
    printf("%s? [Y/n] ", what);
    fflush(stdout);
    if ((n = read(0, c, sizeof c - 1)) <= 0) { putchar('\n'); return 0; }
    return *c == '\n' || *c == 'y' || *c == 'Y';
}

static int apply(const struct list *order, const struct list *want)
{
    int i;
    if (!dry && !geteuid()) {
        pending_load();
        if (!order->n && changed_dirs.n) {
            char *f = pending_file();
            puts("running the triggers a run before this one did not get to");
            triggers(&changed_dirs), bsd_triggers(&changed_dirs);
            unlink(f); free(f);
        }
    }
    if (!order->n) return 0;
    {
        double dl = 0, in = 0;
        int w = 0, wv = 0;
        for (i = 0; i < order->n; i++) {
            struct pkg *p = newest(order->v[i]);
            if ((int)strlen(p->name) > w) w = strlen(p->name);
            if ((int)strlen(p->ver) > wv) wv = strlen(p->ver);
        }
        printf("%sinstall (%d)%s\n", bold(), order->n, plain());
        for (i = 0; i < order->n; i++) {
            struct pkg *p = newest(order->v[i]);
            char *old = db_get(p->name, "version"), *from = repo_label(p->repo);
            printf("  %-*s  %-*s  %s", w, p->name, wv, p->ver, from);
            if (BUILT(kinds[p->repo])) printf(", built here");
            if (old) printf(", was %s", old);
            putchar('\n');
            if (!BUILT(kinds[p->repo]) && p->size) dl += atof(p->size);
            if (p->isize) in += atof(p->isize);
            free(old); free(from);
        }
        printf("\ndownload %s", hsize(dl));
        printf(", installed %s\n", hsize(in));
    }
    if (dry) return 0;
    if (geteuid()) die("this needs root");
    if (!ask("install")) return 1;
    {
        char *f = fmt("%s/etc/mag/arch", root);
        if (!exists(f)) { mkparent(f); db_put_file(f, arch); }
        free(f);
    }
    {
        struct list urls = { 0 }, files = { 0 };
        char *dir = NULL;
        for (i = 0; i < order->n; i++) {
            struct pkg *p = newest(order->v[i]);
            char *file, *base;
            if (BUILT(kinds[p->repo]) || exists(file = pkg_file(p))) continue;
            base = pac_base(p->repo);
            if (!dir) { dir = xstrdup(file); *strrchr(dir, '/') = 0; }
            push(&urls, pkg_url(p));
            push(&files, file);
            if (kinds[p->repo] == PACMAN && !p->sig) { push(&urls, fmt("%s/%s.sig", base, p->file)); push(&files, fmt("%s.sig", file)); }
            free(base);
        }
        if (urls.n > 1) { printf("==> fetching %d files\n", urls.n); fetch_all(&urls, &files, dir); }
        list_free(&urls); list_free(&files); free(dir);
    }
    for (i = 0; i < order->n; i++) {
        struct pkg *p = newest(order->v[i]);
        install_one(p, has(want, p->name), order);
        pending_save();
    }
    run_waiting();
    if (own < 0) triggers(&changed_dirs), bsd_triggers(&changed_dirs);
#ifdef __FreeBSD__
    if (own == GENTOO) {
        pid_t pid = fork();
        if (!pid) { if (!chroot(root) && !chdir("/")) execl("/sbin/ldconfig", "ldconfig", (char *)0); _exit(127); }
        wait_for(pid);
    }
#endif
    after_run();
    {
        char *f = pending_file();
        unlink(f); free(f);
    }
    return 0;
}

/* deb:NAME, pkgsrc:NAME and the like: the newest NAME in that kind of repo; NULL if arg has no such prefix */
static struct pkg *by_kind(const char *arg)
{
    struct pkg *p = NULL;
    int k, j;
    for (k = DEB; k < NKINDS; k++) {
        size_t kl = strlen(kind_name[k]);
        if (!strncmp(arg, kind_name[k], kl) && arg[kl] == ':') break;
    }
    if (k == NKINDS) return NULL;
    for (j = 0; j < npkgs; j++)
        if (kinds[pkgs[j].repo] == k && !strcmp(pkgs[j].name, arg + strlen(kind_name[k]) + 1) && (!p || vercmp(pkgs[j].ver, p->ver) > 0)) p = &pkgs[j];
    if (!p) die("%s is in no %s repo", arg + strlen(kind_name[k]) + 1, kind_name[k]);
    return p;
}

static int cmd_install(int n, char **names)
{
    struct list order = { 0 }, stack = { 0 }, want = { 0 };
    int i;
    load_index();
    for (i = 0; i < n; i++) {
        /* a .deb or .rpm file, or deb:NAME and the like: another system's package, asked for by name */
        size_t l = strlen(names[i]);
        struct pkg *p = NULL;
        if (l > 4 && (!strcmp(names[i] + l - 4, ".deb") || !strcmp(names[i] + l - 4, ".rpm")) && exists(names[i]))
            p = names[i][l - 1] == 'b' ? deb_local(names[i]) : rpm_local(names[i]);
        else p = by_kind(names[i]);
        if (p) {
            forced = xrealloc(forced, (nforced + 1) * sizeof *forced);
            forced[nforced++] = p;
            names[i] = p->name;
        }
    }
    for (i = 0; i < n; i++) push(&wanted, names[i]);
    for (i = 0; i < n; i++) prefer_deps(names[i]);
    for (i = 0; i < n; i++) {
        struct pkg *p = newest(names[i]);
        if (!p) {
            struct dep d;
            dep_parse(names[i], &d);
            if (!(p = pick(&d))) {
                /* none of ours has it: another system's, if one has it by that name */
                allow_foreign = 1;
                p = newest(names[i]);
                allow_foreign = 0;
                if (!p) die("%s is in no repo", names[i]);
                forced = xrealloc(forced, (nforced + 1) * sizeof *forced);
                forced[nforced++] = p;
            }
        }
        if (LISTED(kinds[p->repo]))
            die("%s is in %s's index, which mag lists but cannot install here: mag fetch %s:%s gets it to look at", p->name, kind_name[kinds[p->repo]], kind_name[kinds[p->repo]], p->name);
        push(&want, p->name);
        if (installed(p->name) && !force) {
            char *v = db_get(p->name, "version");
            int same = !strcmp(v, p->ver);
            if (same) {
                printf("%s %s is installed already\n", p->name, v);
                if (!dry) db_put(p->name, "explicit", "", 0, 0644);
            }
            free(v);
            if (same) continue;
        }
        plan(p, &order, &stack);
    }
    plan_install_ifs(&order, &stack);
    return apply(&order, &want);
}

static int cmd_upgrade(void)
{
    struct list all = db_all(), order = { 0 }, stack = { 0 }, want = { 0 };
    int i;
    load_index();
    for (i = 0; i < all.n; i++) { char *v = db_get(all.v[i], "port"); if (v) push(&from_ports, all.v[i]); free(v); }
    for (i = 0; i < all.n; i++) {
        struct pkg *p;
        char *v, *d, *e, *fo = db_get(all.v[i], "foreign");
        if (fo) { free(fo); continue; }           /* another system's package stays as it came, mag install updates it */
        p = newest(all.v[i]);
        v = db_get(all.v[i], "version"); d = dbdir(all.v[i]); e = fmt("%s/explicit", d);
        if (exists(e)) push(&want, all.v[i]);
        if (p && v && vercmp(p->ver, v) > 0) plan(p, &order, &stack);
        free(v); free(d); free(e);
    }
    plan_install_ifs(&order, &stack);
    if (!order.n) { puts("everything is up to date"); return 0; }
    return apply(&order, &want);
}

static int cmd_update(void)
{
    int i, bad = 0;
    for (i = 0; i < repo_urls.n; i++) {
        char *base, *url, *f, *tmp;
        if (kinds[i] == PACMAN) { bad |= sync_pacman(i); continue; }
        if (kinds[i] == AUR) { bad |= sync_aur(i); continue; }
        if (kinds[i] == DEB) { bad |= sync_deb(i); continue; }
        if (kinds[i] == RPM) { bad |= sync_rpm(i); continue; }
        if (kinds[i] == GENTOO) { bad |= sync_gentoo(i); continue; }
        if (kinds[i] == PKGSRC) { bad |= sync_pkgsrc(i); continue; }
        if (kinds[i] == FREEBSD || kinds[i] == DFLY) { bad |= sync_freebsd(i); continue; }
        if (kinds[i] == OPENBSD) { bad |= sync_openbsd(i); continue; }
        if (kinds[i] != APK) { bad |= kinds[i] == CRUX ? sync_tree(i) : sync_archive(i); continue; }
        base = repo_base(i); url = fmt("%s/APKINDEX.tar.gz", base); f = index_file(i); tmp = fmt("%s.new", f);
        char *none = fmt("%s.none", f);
        printf("==> %s\n", url);
        fflush(stdout);
        if (not_there(url)) { printf(":: %s has nothing for now, going on without it\n", repo_urls.v[i]); mkparent(none); db_put_file(none, ""); free(none); goto next; }
        unlink(none);
        free(none);
        if (download(url, tmp)) { say("could not fetch %s", url); bad = 1; }
        else if (check_signed(tmp)) { say("%s is not signed by a key mag has, not using it", url); unlink(tmp); bad = 1; }
        else rename(tmp, f);
    next:
        free(base); free(url); free(f); free(tmp);
    }
    load_index();
    printf("%d packages\n", npkgs);
    return bad;
}

static int cmd_build(int n, char **names)
{
    int i;
    load_index();
    for (i = 0; i < n; i++) {
        if (!port_of(names[i])) {
            int j;
            for (j = 0; j < npkgs; j++) {
                struct list pv;
                if (!BUILT(kinds[pkgs[j].repo]) || !pkgs[j].prov) continue;
                pv = words(pkgs[j].prov);
                if (has(&pv, names[i])) names[i] = pkgs[j].name;
                list_free(&pv);
            }
        }
        if (!port_of(names[i])) die("%s is in no port tree", names[i]);
        push(&from_ports, names[i]);
    }
    return cmd_install(n, names);
}

static int cmd_remove(int n, char **names)
{
    int i;
    for (i = 0; alpm_order && !dry && i < n; i++) {
        struct list files = installed(names[i]) ? db_read(names[i], "files") : (struct list){ 0 };
        int k;
        for (k = 0; k < files.n; k++) push(&did_files, fmt("R %s", files.v[k]));
        push(&did_pkgs, fmt("R %s", names[i]));
        list_free(&files);
    }
    if (!dry) {
        printf("%sremove (%d)%s\n ", bold(), n, plain());
        for (i = 0; i < n; i++) printf(" %s", names[i]);
        putchar('\n');
        if (!ask("remove")) return 1;
    }
    run_hooks(0);
    for (i = 0; i < n; i++) {
        struct list rd, files;
        char *d, *v;
        if (!installed(names[i])) die("%s is not installed", names[i]);
        rd = rdeps(names[i]);
        if (rd.n && !force) {
            int k;
            fprintf(stderr, "%s: %s is needed by", prog, names[i]);
            for (k = 0; k < rd.n; k++) fprintf(stderr, " %s", rd.v[k]);
            fputs(", -f removes it anyway\n", stderr);
            return 1;
        }
        files = db_read(names[i], "files");
        if (dry) { printf("would remove %s (%d files)\n", names[i], files.n); continue; }
        v = db_get(names[i], "version");
        script_or_later(names[i], "pre-deinstall", v, NULL);
        {   /* what another package owns too stays: base's /usr/bin/init when winchester-init goes */
            struct list mine = { 0 };
            int k;
            load_owners();
            for (k = 0; k < files.n; k++) if (!shared_with_other(files.v[k], names[i])) push(&mine, xstrdup(files.v[k]));
            delete_files(&mine);
            list_free(&mine);
        }
        script_or_later(names[i], "post-deinstall", v, NULL);
        nwaiting = 0;
        d = dbdir(names[i]);
        rmtree(d);
        free(d); free(v);
        list_free(&files); list_free(&rd);
        printf("==> removed %s\n", names[i]);
    }
    if (!dry) after_run();
    return 0;
}

static struct list orphans(void)
{
    struct list all = db_all(), out = { 0 };
    int i;
    for (i = 0; i < all.n; i++) {
        char *d = dbdir(all.v[i]), *e = fmt("%s/explicit", d);
        struct list rd = rdeps(all.v[i]);
        if (!exists(e) && !rd.n) push(&out, all.v[i]);
        free(d); free(e);
        list_free(&rd);
    }
    return out;
}

static int cmd_autoremove(void)
{
    int total = 0;
    for (;;) {
        struct list o = orphans();
        if (!o.n) break;
        if (cmd_remove(o.n, o.v)) return 1;
        total += o.n;
        if (dry) break;
    }
    if (!total) puts("nothing to remove");
    return 0;
}

/* ---- the small commands ---- */

static int cmd_list(void)
{
    struct list all = db_all();
    int i;
    for (i = 0; i < all.n; i++) { char *v = db_get(all.v[i], "version"); printf("%s %s\n", all.v[i], v ? v : "?"); free(v); }
    return 0;
}

static int cmd_info(const char *name)
{
    struct pkg *p;
    char *v = db_get(name, "version"), *port = db_get(name, "port");
    load_index();
    if (port) push(&from_ports, xstrdup(name));
    free(port);
    if (!(p = by_kind(name))) p = newest(name);
    if (!p) { allow_foreign = 1; p = newest(name); allow_foreign = 0; }
    if (!p && !v) die("%s is in no repo and not installed", name);
    if (p) {
        char *ru = recipe_url(p);
        printf("%s %s\n", p->name, p->ver);
        if (p->desc) printf("  %s\n", p->desc);
        if (p->deps) printf("  needs: %s%s\n", p->deps, OTHER(kinds[p->repo]) ? " (that system's names)" : "");
        if (p->size) printf("  size: %s bytes\n", p->size);
        printf("  from: %s%s%s\n", kind_name[kinds[p->repo]], kinds[p->repo] != APK ? " " : "", repo_urls.v[p->repo]);
        if (ru) printf("  recipe: %s\n", ru);
        if (LISTED(kinds[p->repo])) printf("  listed only: mag fetch %s:%s gets it to look at\n", kind_name[kinds[p->repo]], p->name);
        else if (OTHER(kinds[p->repo])) printf("  another system's package: it installs alone, without its dependencies or scripts\n");
        free(ru);
    } else printf("%s\n", name);
    if (v) printf("  installed: %s\n", v); else puts("  not installed");
    free(v);
    return 0;
}

static int cmd_search(const char *word)
{
    int i, found = 0;
    load_index();
    for (i = 0; i < npkgs; i++) {
        struct pkg *p = &pkgs[i];
        if (strstr(p->name, word) || (p->desc && strstr(p->desc, word))) {
            printf("%s %s  %s", p->name, p->ver, p->desc ? p->desc : "");
            if (OTHER(kinds[p->repo])) printf("  [%s]", kind_name[kinds[p->repo]]);
            putchar('\n');
            found = 1;
        }
    }
    return !found;
}

static int cmd_files(const char *name)
{
    struct list f;
    int i;
    if (!installed(name)) die("%s is not installed", name);
    f = db_read(name, "files");
    for (i = 0; i < f.n; i++) printf("/%s\n", f.v[i]);
    return 0;
}

static int cmd_owns(const char *path)
{
    const char *o;
    char *real = realpath(path, NULL), *rel;
    size_t rl = strlen(root);
    if (!real) die("%s: %s", path, strerror(errno));
    rel = real;
    if (rl && !strncmp(rel, root, rl)) rel += rl;
    while (*rel == '/') rel++;
    load_owners();
    o = owner_of(rel);
    if (!o) { printf("%s is not owned by any package\n", path); return 1; }
    printf("%s is owned by %s\n", path, o);
    return 0;
}

static int cmd_deps(const char *name, int reverse)
{
    struct list l;
    int i;
    if (reverse) l = rdeps(name);
    else if (installed(name)) l = db_read(name, "deps");
    else {
        struct pkg *p;
        load_index();
        if (!(p = newest(name))) die("%s is in no repo", name);
        l = words(p->deps);
    }
    for (i = 0; i < l.n; i++) puts(l.v[i]);
    return 0;
}

static int cmd_fetch(int n, char **names)
{
    int i;
    load_index();
    for (i = 0; i < n; i++) {
        struct pkg *p = by_kind(names[i]);
        char *file, *url;
        int k;
        if (!p) p = newest(names[i]);
        if (!p) { allow_foreign = 1; p = newest(names[i]); allow_foreign = 0; }
        if (!p) die("%s is in no repo", names[i]);
        k = kinds[p->repo];
        if (BUILT(k)) { printf("%s comes from a port tree, it is built and not fetched\n", p->name); continue; }
        if (k == GENTOO || k == PKGSRC || k == FREEBSD || k == DFLY) { if (fetch_recipe(p)) return 1; continue; }
        file = pkg_file(p); url = pkg_url(p);
        printf("==> fetching %s\n", url);
        if (download(url, file)) die("could not fetch %s", url);
        printf("==> %s\n", file);
        free(file); free(url);
    }
    return 0;
}

static void usage(void)
{
    puts("Usage: mag [-nfy] COMMAND [PACKAGE]...\n"
         "\n"
         "  update            get the index of every repo, checked against the keys\n"
         "  install PKG...    install packages and what they need\n"
         "  build PKG...      build them from a port tree and install them, even if a repo has them built\n"
         "  remove PKG...     take a package off\n"
         "  upgrade           install what the repos have a newer version of\n"
         "  autoremove        remove what was only installed as a dependency and is not needed now\n"
         "  list              what is installed\n"
         "  info PKG          what the repo says about it, and whether it is installed\n"
         "  search WORD       packages whose name or description has WORD\n"
         "  files PKG         the files a package put on the system\n"
         "  owns PATH         which package a file came from\n"
         "  deps PKG          what it needs, rdeps PKG for what needs it\n"
         "  fetch PKG...      only download them\n"
         "  svc COMMAND ...   winchester, the service manager (mag is also init, winchester and svc): mag svc help\n"
         "\n"
         "  -n  only say what would happen    -f  go on when files clash or something needs the package\n"
         "  -y  do not ask before installing or removing\n"
         "\n"
         "on Noel mag works on / itself, and Linux distributions have a root each: with repos in /compat/NAME/etc/mag/repos,\n"
         "mag install NAME:PKG installs there (parabola:htop) and mag run NAME PROGRAM runs what has no link in /usr/local/bin\n"
         "/etc/mag/repos has one repo url a line, /etc/mag/keys the public keys they are signed with, /etc/mag/arch\n"
         "which builds to get (written on the first install, the machine's own if it is not there). A line \"crux URL\" is a\n"
         "CRUX port tree, like crux https://crux.nu/ports/crux-3.8/opt; its key, opt.pub, goes in /etc/mag/keys too.\n"
         "\"void https://github.com/void-linux/void-packages\" builds Void's templates, \"exherbo https://gitlab.exherbo.org/exherbo/arbor\"\n"
         "Exherbo's exheres; those two come whole as a tarball on mag update and are not signed. What a\n"
         "repo has built wins over a port, mag build takes the port. Ports build with bash and the CFLAGS, CXXFLAGS and\n"
         "MAKEFLAGS of /etc/mag/build.conf, if it is there.\n"
         "\"pacman URL\" is a pacman repo like Parabola's, pacman https://repo.parabola.nu/extra/os: its\n"
         "packages are checked against the OpenPGP keyrings in /etc/mag/keys (*.gpg) and /usr/share/pacman/keyrings, and the\n"
         "hooks in /usr/share/libalpm/hooks run after them. A name in two pacman repos comes from the first one, as in pacman.\n"
         "\"aur https://aur.archlinux.org\" is the AUR: a PKGBUILD is built by makepkg as nobody in /var/cache/mag/aur.\n"
         "/etc/mag/sources there: a url a line where copies of its source files are, for when their own server is gone.\n"
         "\n"
         "Other systems' repos come after ours and never stand in for a dependency:\n"
         "  deb URL SUITE COMPONENT...  Debian or Ubuntu, like deb https://deb.debian.org/debian trixie main; Release is\n"
         "                              checked against the archive's keyring in /etc/mag/keys or /usr/share/keyrings\n"
         "  rpm URL                     a repomd repo: Fedora, RHEL, openSUSE (.../releases/43/Everything/x86_64/os)\n"
         "  gentoo URL                  Gentoo's snapshot, gentoo https://distfiles.gentoo.org/snapshots/gentoo-latest.tar.xz\n"
         "  pkgsrc URL                  NetBSD's packages, pkgsrc https://cdn.netbsd.org/pub/pkgsrc/packages/NetBSD/x86_64/10.0/All\n"
         "  freebsd URL                 FreeBSD's packages, freebsd https://pkg.freebsd.org/FreeBSD:15:amd64/latest\n"
         "  dragonfly URL               DragonFly's dports\n"
         "  openbsd URL                 cdn.openbsd.org/pub/OpenBSD/7.6/packages/amd64\n"
         "A deb or rpm installs when it is asked for by name (deb:NAME picks the repo) or as a file (mag install ./x.deb),\n"
         "alone: its dependencies are that system's names and its scripts are not run. FreeBSD's packages install like\n"
         "any repo's, with their dependencies, checked against the packagesite's sums; their scripts and triggers run too.\n"
         "The rest is listed for search and info; mag fetch gets the ebuild or the port's Makefile with its distfiles, checked against their sums.\n"
         "MAG_ROOT installs somewhere else than /, MAG_ARCH overrides the arch, MAG_FETCH is the download command, which gets a file and an url (curl, else wget, else ftp; plain http:// mag fetches itself)");
}

static int winchester_main(int argc, char **argv);

/* one binary, several names: init and winchester (or svc) are the service manager further down */
static int called(const char *a0, const char *name)
{
    size_t l = strlen(a0), n = strlen(name);
    return l >= n && !strcmp(a0 + l - n, name) && (l == n || a0[l - n - 1] == '/');
}

#ifdef __FreeBSD__
/* ---- Noel: the Linux families, each a root of its own in /compat ----
 *
 * a Linux distribution's packages want its libc, its shell and its names, which FreeBSD's would clash with. so every
 * /compat/NAME with an etc/mag/repos is a root mag keeps like any other: NAME:PKG installs there, update, upgrade,
 * search and list go through them all, and a program gets a link in /usr/local/bin if that name is free. */

static struct list families(void)
{
    struct list l = { 0 };
    DIR *d = *root ? NULL : opendir("/compat");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char *f = fmt("/compat/%s/etc/mag/repos", e->d_name);
        if (e->d_name[0] != '.' && exists(f)) push(&l, xstrdup(e->d_name));
        free(f);
    }
    if (d) closedir(d);
    qsort(l.v, l.n, sizeof *l.v, cmp_str);
    return l;
}

/* the running mag's own file, kern.proc.pathname */
static int self_path(char *b, size_t n)
{
    int mib[4] = { 1, 14, 12, -1 };
    return sys6(202, (long)mib, 4, (long)b, (long)&n, 0, 0) < 0 ? -1 : (int)n;
}

/* mag itself on a family's root */
static int fam_mag(const char *fam, const char *cmd, int n, char **a)
{
    char **av = xmalloc((n + 6) * sizeof *av), *r = fmt("/compat/%s", fam);
    int k = 0, i;
    pid_t pid;
    av[k++] = xstrdup("mag");
    if (yes) av[k++] = xstrdup("-y");
    if (dry) av[k++] = xstrdup("-n");
    if (force) av[k++] = xstrdup("-f");
    av[k++] = xstrdup(cmd);
    for (i = 0; i < n; i++) av[k++] = a[i];
    av[k] = NULL;
    fflush(stdout);
    if ((pid = fork()) < 0) die("cannot fork");
    if (!pid) {
        char self[4096];
        ssize_t l = self_path(self, sizeof self);
        setenv("MAG_ROOT", r, 1);
        if (l > 0) execv(self, av);
        execvp("mag", av);
        _exit(127);
    }
    i = wait_for(pid);
    free(av); free(r);
    return i;
}

/* a family's programs are the kernel's business: one in /compat/NAME finds absolute paths there first, then in /, with
 * /home, /tmp, /dev and the like always the real ones. what is left is /proc and /sys as Linux has them, the names of
 * the users, and a /dev for the packages' scripts, which run in a chroot */
static int fam_mounts(void)
{
    static const char sh[] =
        "r=/compat/$1; m() { mount -p | awk -v d=\"$1\" '$2 == d { f = 1 } END { exit !f }'; }\n"
        /* Gentoo's /bin and the rest are links into /usr, which its installer makes and not a package */
        "[ $1 != gentoo ] || [ -e $r/bin ] || { mkdir -p $r/usr/bin $r/usr/lib $r/usr/lib64; ln -s bin $r/usr/sbin; ln -s usr/bin $r/bin; ln -s usr/bin $r/sbin; ln -s usr/lib $r/lib; ln -s usr/lib64 $r/lib64; }\n"
        "for d in dev proc sys tmp home root etc run var/run; do [ -e $r/$d ] || mkdir -p $r/$d; done; chmod 1777 $r/tmp\n"
        /* what mag mounted when they ran in a chroot */
        "mount -p | awk -v r=$r/ '$3 == \"nullfs\" && index($2, r) == 1 { print $2 }' | sort -r | while read d; do umount -f $d; done\n"
        "m $r/dev || { mount -t devfs devfs $r/dev; devfs -m $r/dev ruleset 10 2>/dev/null && devfs -m $r/dev rule applyset; }\n"
        "case $1 in openbsd|netbsd|dragonfly) kldload -nq bsdpers;; *)\n"
        "    m $r/proc || mount -t linprocfs linprocfs $r/proc\n"
        "    m $r/dev/fd || mount -t fdescfs -o linrdlnk fdescfs $r/dev/fd\n"     /* bash's <(...), all over makepkg */
        "    m $r/sys || mount -t linsysfs linsysfs $r/sys\n"
        "    [ ! -d /dev/shm ] || m /dev/shm || mount -t tmpfs -o mode=1777 tmpfs /dev/shm\n"
        "    [ -d $(sysctl -n compat.linux.emul_path)/usr/lib ] || [ ! -d $r/usr/lib ] || sysctl compat.linux.emul_path=$r >/dev/null;; esac\n"
        "cp /etc/resolv.conf /etc/hosts /etc/localtime $r/etc/ 2>/dev/null\n"
        /* not before its first packages: theirs would not replace this passwd, and nobody would be missing */
        "[ ! -e $r/usr/lib ] || awk -F: '$3 >= 1000 && $3 < 65000' /etc/passwd | while IFS= read -r l; do\n"
        "    grep -q \"^${l%%:*}:\" $r/etc/passwd 2>/dev/null || echo \"$l\" | sed 's|:[^:]*$|:/bin/sh|' >>$r/etc/passwd; done\n"
        /* their ld.so knows /usr/local/lib from a file OpenBSD's boot scripts make */
        "[ $1 != openbsd ] || [ ! -x $r/sbin/ldconfig ] || $r/sbin/ldconfig $(for d in /usr/lib /usr/X11R6/lib /usr/local/lib; do [ -d $r$d ] && echo $d; done)\n"
        "exit 0\n";
    struct list f = families();
    int i, bad = 0;
    for (i = 0; i < f.n; i++) {
        pid_t pid = fork();
        if (!pid) {
            setenv("PATH", "/usr/bin:/bin:/usr/sbin:/sbin", 1);
            execl("/bin/sh", "sh", "-c", sh, "sh", f.v[i], (char *)0);
            _exit(127);
        }
        bad |= wait_for(pid);
    }
    list_free(&f);
    return bad;
}

static const char *const fam_dirs[] = { "usr/bin", "bin", "usr/sbin", "sbin", "usr/local/bin", "usr/local/sbin", "usr/pkg/bin", "usr/pkg/sbin" };

/* an absolute link inside a family, as Alpine's /bin/sh -> /bin/busybox, means the family's root and not ours: the file
 * at the end of it. a path without one comes back as it is */
static char *fam_real(const char *r, const char *path)
{
    char *p = xstrdup(path), b[4096], *s, *t;
    struct stat st;
    int i, abs = 0;
    for (i = 0; i < 16 && lstat(p, &st) == 0 && S_ISLNK(st.st_mode); i++) {
        ssize_t n = readlink(p, b, sizeof b - 1);
        if (n <= 0) break;
        b[n] = 0;
        if (*b == '/') { t = strncmp(b, "/compat/", 8) ? fmt("%s%s", r, b) : xstrdup(b); abs = 1; }
        else { s = strrchr(p, '/'); *s = 0; t = fmt("%s/%s", p, b); }
        free(p); p = t;
    }
    if (!abs) { free(p); p = xstrdup(path); }
    return p;
}

/* mag run NAME PROGRAM ARG...: that family's, when another's has the name on PATH */
static int fam_run(int n, char **a)
{
    char *r, *p;
    int i;
    if (n < 2) { say("run what? mag run NAME PROGRAM ARG..."); return 1; }
    r = fmt("/compat/%s", a[0]);
    if (strchr(a[0], '/') || !exists(r)) die("there is no /compat/%s", a[0]);
    errno = ENOENT;
    if (*a[1] == '/') { p = fmt("%s%s", r, a[1]); execv(fam_real(r, p), a + 1); }
    else for (i = 0; i < 8; i++) {
        char *q = fmt("%s/%s/%s", r, fam_dirs[i], a[1]);
        p = fam_real(r, q);
        free(q);
        if (!access(p, X_OK)) { execv(p, a + 1); break; }
        free(p);
    }
    fprintf(stderr, "%s: %s: %s\n", prog, a[1], strerror(errno));
    return errno == ENOENT ? 127 : 126;
}

static int on_path(const char *b)
{
    static const char *const d[] = { "/bin", "/sbin", "/usr/bin", "/usr/sbin", "/usr/local/bin", "/usr/local/sbin", "/usr/chamesle/bin" };
    int i, r = 0;
    for (i = 0; i < 7 && !r; i++) { char *f = fmt("%s/%s", d[i], b); struct stat st; r = lstat(f, &st) == 0; free(f); }
    return r;
}

/* a container is not for here: programs run beside each other. a family's bwrap, which Steam and others insist on, is
 * this one, which finds the program among its options and runs it */
static const char bwrap_sh[] =
    "#!/bin/bash\n"
    "# made by mag: on Noel a program runs beside the others and not in a container, so this bwrap only finds the command\n"
    "a=(\"$@\") b=() env=() cd=\n"
    "while [ ${#a[@]} -gt 0 ]; do\n"
    "\to=${a[0]}\n"
    "\tcase $o in\n"
    "\t--args) mapfile -d '' -t x <&\"${a[1]}\"; a=(\"${x[@]}\" \"${a[@]:2}\"); continue;;\n"
    "\t--version) echo \"bubblewrap 0.13.1\"; exit 0;;\n"
    "\t--setenv) case ${a[1]} in LD_*|PATH) ;; *) export \"${a[1]}=${a[2]}\";; esac; n=3;;\n"
    "\t--unsetenv) case ${a[1]} in LD_*|PATH) ;; *) unset \"${a[1]}\";; esac; n=2;;\n"
    "\t--bind|--bind-try|--dev-bind|--dev-bind-try|--ro-bind|--ro-bind-try) b+=(\"${a[2]}\" \"${a[1]}\"); n=3;;\n"
    "\t--symlink|--file|--bind-data|--ro-bind-data|--chmod|--bind-fd|--ro-bind-fd) n=3;;\n"
    "\t--overlay) n=4;;\n"
    "\t--chdir) cd=${a[1]}; n=2;;\n"
    "\t--unshare-*|--share-net|--die-with-parent|--as-pid-1|--new-session|--clearenv|--disable-userns|--assert-userns-disabled|--level-prefix) n=1;;\n"
    "\t--) a=(\"${a[@]:1}\"); break;;\n"
    "\t--*) n=2;;\n"
    "\t*) break;;\n"
    "\tesac\n"
    "\ta=(\"${a[@]:n}\")\n"
    "done\n"
    "# a name inside the container, as the file it was bound from\n"
    "real() {\n"
    "\tr=$1; l=0; i=0\n"
    "\twhile [ $i -lt ${#b[@]} ]; do\n"
    "\t\td=${b[i]%/}\n"
    "\t\tcase $1/ in \"$d\"/*) [ ${#d} -gt $l ] && { l=${#d}; r=${b[i+1]%/}${1#\"$d\"}; };; esac\n"
    "\t\ti=$((i + 2))\n"
    "\tdone\n"
    "\t[ -e \"$r\" ] || r=$1\n"
    "}\n"
    "case ${a[0]} in\n"
    "*/pv-adverb)\t# Steam's helper inside the container; the program is behind its --\n"
    "\twhile [ ${#a[@]} -gt 0 ] && [ \"${a[0]}\" != -- ]; do a=(\"${a[@]:1}\"); done\n"
    "\ta=(\"${a[@]:1}\");;\n"
    "esac\n"
    "case ${a[0]} in /*) real \"${a[0]}\"; a[0]=$r;; esac\n"
    "# libraries of the container's /usr that neither the system nor the program has\n"
    "own=${a[0]%/*}\n"
    "real /usr/lib\n"
    "if [ \"$r\" != /usr/lib ]; then\n"
    "\tt=${XDG_CACHE_HOME:-$HOME/.cache}/bwrap-libs/${own//\\//%}\n"
    "\tfor p in x86_64-linux-gnu:/usr/lib i386-linux-gnu:/usr/lib32; do\n"
    "\t\tm=${p%%:*} h=${p#*:} f=()\n"
    "\t\t[ -d \"$r/$m\" ] && [ -d \"$h\" ] || continue\n"
    "\t\tfor x in \"$r/$m\"/*.so* \"$r/$m\"/pulseaudio/*.so; do [ -e \"$h/${x##*/}\" ] || [ -e \"$own/${x##*/}\" ] || f+=(\"$x\"); done\n"
    "\t\tmkdir -p \"$t/$m\" && find \"$t/$m\" -type l ! -exec test -e {} \\; -delete\n"
    "\t\t[ ${#f[@]} -eq 0 ] || ln -sf -t \"$t/$m\" \"${f[@]}\"\n"
    "\t\texport LD_LIBRARY_PATH=${LD_LIBRARY_PATH:+$LD_LIBRARY_PATH:}$t/$m\n"
    "\tdone\n"
    "fi\n"
    "[ -z \"$cd\" ] || { real \"$cd\"; cd \"$r\" 2>/dev/null; }\n"
    "[ ${#a[@]} -gt 0 ] || exit 1\n"
    "exec \"${a[@]}\"\n";

/* Arch leaves the session bus to systemd */
static const char dbusl_sh[] =
    "#!/bin/bash\n"
    "# made by mag: nothing starts a session bus here before the first program that asks, so --autolaunch does; the rest is dbus's own\n"
    "auto= bin= sh=\n"
    "for o; do\n"
    "\tcase $o in --autolaunch*) auto=1;; --binary-syntax) bin=1;; --sh-syntax) sh=1;; esac\n"
    "done\n"
    "[ \"$auto\" ] || exec \"$0.linux\" \"$@\"\n"
    "umask 077\n"
    "d=/tmp/.dbus-$UID; f=$d/${DISPLAY//[^a-zA-Z0-9.]/_}\n"
    "mkdir -p \"$d\" && [ -O \"$d\" ] && [ ! -L \"$d\" ] || exit 1\n"
    "exec 9>\"$f.lock\"; flock 9\n"
    "{ read -r a; read -r p; } 2>/dev/null <\"$f\"\n"
    "if [ -z \"$p\" ] || ! kill -0 \"$p\" 2>/dev/null; then\n"
    "\t{ read -r a; read -r p; } < <(dbus-daemon --session --fork --print-address=1 --print-pid=1 9>&-)\n"
    "\t[ \"$p\" ] || exit 1\n"
    "\tprintf '%s\\n' \"$a\" \"$p\" >\"$f\"\n"
    "fi\n"
    "if [ \"$bin\" ]; then\n"
    "\tprintf '%s\\0' \"$a\"\n"
    "\tprintf \"\\\\x$(printf %02x $((p & 255)))\\\\x$(printf %02x $((p >> 8 & 255)))\\\\x$(printf %02x $((p >> 16 & 255)))\\\\x$(printf %02x $((p >> 24)))\"\n"
    "\tprintf '\\0\\0\\0\\0\\0\\0\\0\\0'\n"
    "else\n"
    "\t[ \"$sh\" ] && q=\"'\" || q=\n"
    "\techo \"DBUS_SESSION_BUS_ADDRESS=$q$a$q${sh:+;}\"; [ \"$sh\" ] && echo 'export DBUS_SESSION_BUS_ADDRESS;'\n"
    "\techo \"DBUS_SESSION_BUS_PID=$p${sh:+;}\"\n"
    "fi\n";

/* text in place of a family's usr/bin/NAME, which stays beside it as NAME.linux if keep */
static void fam_own(const char *r, const char *name, const char *text, int keep)
{
    char *f = fmt("%s/usr/bin/%s", r, name), *t = slurp(f, NULL), *n = fmt("%s.new", f), *o = fmt("%s.linux", f), *sh = fmt("%s/usr/bin/bash", r);
    int fd;
    if (t && exists(sh) && strcmp(t, text) && (fd = open(n, O_WRONLY | O_CREAT | O_TRUNC, 0755)) >= 0) {
        int ok = write(fd, text, strlen(text)) == (ssize_t)strlen(text);
        fchmod(fd, 0755);
        close(fd);
        if (ok && keep && strncmp(t, "#!/bin/bash\n# made by mag", 25)) ok = !rename(f, o);
        if (!ok || rename(n, f) < 0) unlink(n);
    }
    free(f); free(t); free(n); free(o); free(sh);
}

/* a link in /usr/local/bin for the programs of what was asked for by name, and one to its .desktop file for the menus.
 * the ones whose program is gone go, and so do the scripts mag made there before */
#define APPS "/usr/local/share/applications"
static void fam_links(void)
{
    struct list f = families(), all;
    DIR *d;
    struct dirent *e;
    int i, j, k;
    if ((d = opendir("/usr/local/bin"))) {
        while ((e = readdir(d))) {
            char *l = fmt("/usr/local/bin/%s", e->d_name), buf[512];
            struct stat st;
            ssize_t n;
            if (lstat(l, &st) == 0 && S_ISLNK(st.st_mode)) {
                n = readlink(l, buf, sizeof buf - 1);
                buf[n > 0 ? n : 0] = 0;
                if (!strncmp(buf, "/compat/", 8) && lstat(buf, &st) < 0) unlink(l);
            } else if (S_ISREG(st.st_mode) && st.st_size < (off_t)sizeof buf) {
                int fd = open(l, O_RDONLY);
                n = fd < 0 ? 0 : read(fd, buf, sizeof buf - 1);
                if (fd >= 0) close(fd);
                buf[n > 0 ? n : 0] = 0;
                if (strstr(buf, "# made by mag for ") && strstr(buf, "exec mag run ")) unlink(l);
            }
            free(l);
        }
        closedir(d);
    }
    if ((d = opendir(APPS))) {
        while ((e = readdir(d))) {
            char *l = fmt(APPS "/%s", e->d_name), buf[512];
            struct stat st;
            ssize_t n = readlink(l, buf, sizeof buf - 1);
            buf[n > 0 ? n : 0] = 0;
            if (!strncmp(buf, "/compat/", 8) && lstat(buf, &st) < 0) unlink(l);
            free(l);
        }
        closedir(d);
    }
    for (i = 0; i < f.n; i++) {
        char *r = fmt("/compat/%s", f.v[i]);
        fam_own(r, "bwrap", bwrap_sh, 0);
        fam_own(r, "dbus-launch", dbusl_sh, 1);
        root = r;
        all = db_all();
        for (j = 0; j < all.n; j++) {
            char *ex = db_get(all.v[j], "explicit");
            struct list fs;
            if (!ex) continue;
            free(ex);
            fs = db_read(all.v[j], "files");
            for (k = 0; k < fs.n; k++) {
                const char *p = fs.v[k], *b = strrchr(p, '/');
                char *full, *l;
                struct stat st;
                int bin = 0, x;
                if (b && strlen(b) > 9 && !strcmp(b + strlen(b) - 8, ".desktop") && b - p == 22 && !strncmp(p, "usr/share/applications", 22)) {
                    full = fmt("%s/%s", r, p); l = fmt(APPS "%s", b);
                    if (exists(full)) symlink(full, l);      /* the system's own stays */
                    free(full); free(l);
                    continue;
                }
                for (x = 0; b && x < 8; x++) bin |= strlen(fam_dirs[x]) == (size_t)(b - p) && !strncmp(p, fam_dirs[x], b - p);
                if (!bin || on_path(b + 1)) continue;
                full = fmt("%s/%s", r, p);
                if (lstat(full, &st) == 0 && (S_ISLNK(st.st_mode) || (S_ISREG(st.st_mode) && st.st_mode & 0111))) {
                    l = fmt("/usr/local/bin/%s", b + 1);
                    char *real = fam_real(r, full);
                    if (!symlink(real, l)) printf("==> %s is %s's\n", b + 1, f.v[i]);
                    free(l); free(real);
                }
                free(full);
            }
            list_free(&fs);
        }
        list_free(&all);
        root = "";
        free(r);
    }
    list_free(&f);
}

/* the families' share of a command. what is left of its arguments stays in a, *n of them; -1 if mag's own part goes on */
static int fam_cmd(const char *cmd, int *n, char **a)
{
    struct list f;
    int i, j, k = 0, rc = 0, had = 0;
    if (*root) return -1;
    if (!strcmp(cmd, "run")) return fam_run(*n, a);
    if (!strcmp(cmd, "mounts")) return fam_mounts();
    f = families();
    for (i = 0; i < f.n; i++) {
        size_t l = strlen(f.v[i]);
        char **mine = xmalloc((*n + 1) * sizeof *mine);
        int m = 0;
        for (j = k = 0; j < *n; j++)
            if (!strncmp(a[j], f.v[i], l) && a[j][l] == ':' && a[j][l + 1]) mine[m++] = a[j] + l + 1;
            else if (!strcmp(f.v[i], "netbsd") && !strncmp(a[j], "pkgsrc:", 7) && a[j][7]) mine[m++] = a[j] + 7;
            else a[k++] = a[j];
        *n = k;
        if (m) {
            if (!had++ && (!strcmp(cmd, "install") || !strcmp(cmd, "add") || !strcmp(cmd, "build"))) fam_mounts();
            rc |= fam_mag(f.v[i], cmd, m, mine);
        }
        free(mine);
    }
    list_free(&f);
    if (had && !dry && strcmp(cmd, "info") && strcmp(cmd, "files") && strcmp(cmd, "fetch")) { fam_mounts(); fam_links(); }
    return had && !*n ? rc : -1;
}

/* after mag's own: update, upgrade, search and list go on through the families */
static int fam_after(const char *cmd, int n, char **a)
{
    struct list f;
    int i, rc = 0;
    if (*root || (strcmp(cmd, "update") && strcmp(cmd, "upgrade") && strcmp(cmd, "search") && strcmp(cmd, "list"))) return 0;
    f = families();
    for (i = 0; i < f.n; i++) {
        if (strcmp(cmd, "list")) printf("\n%s:\n", f.v[i]);
        else { char *d = fmt("/compat/%s/var/lib/mag", f.v[i]); int e = exists(d); free(d); if (!e) continue; printf("\n%s:\n", f.v[i]); }
        rc |= fam_mag(f.v[i], cmd, n, a) && strcmp(cmd, "search");
    }
    if (!dry && !strcmp(cmd, "upgrade") && f.n) { fam_mounts(); fam_links(); }
    list_free(&f);
    return rc;
}
#endif

int main(int argc, char **argv)
{
    const char *r = getenv("MAG_ROOT");
    int i = 1, rc;
    /* PID 1 alone is not a boot: arch-chroot and unshare --pid make anything PID 1, mag install included.
     * mag boots as init, as winchester or svc (which then look at their command), or as plain mag with no command */
    if (called(argv[0], "init") || called(argv[0], "winchester") || called(argv[0], "svc") || (getpid() == 1 && argc < 2)) return winchester_main(argc, argv);
    if (argc > 1 && (!strcmp(argv[1], "winchester") || !strcmp(argv[1], "svc"))) return winchester_main(argc - 1, argv + 1);
    umask(022); /* a 077 umask under doas left the caches hooks make (mime, fonts) root-only */
    if (r && strcmp(r, "/")) { char *rr = xstrdup(r), *s = rr + strlen(rr); while (s > rr + 1 && s[-1] == '/') *--s = 0; root = rr; }
#ifdef __FreeBSD__
    if (i < argc && !strcmp(argv[i], "--native")) i++;   /* the default now: packages go to / itself */
#endif
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        const char *o;
        if (!strcmp(argv[i], "--")) { i++; break; }
        if (!strcmp(argv[i], "--help")) { usage(); return 0; }
        if (!strcmp(argv[i], "--version")) { puts("mag " VERSION); return 0; }
        for (o = argv[i] + 1; *o; o++) {
            if (*o == 'n') dry = 1; else if (*o == 'f') force = 1; else if (*o == 'y') yes = 1;
            else { say("unknown option -%c", *o); return 1; }
        }
    }
    {
        /* -y and the rest after the command too: mag install -y foo */
        int j, k = i;
        for (j = i; j < argc; j++) {
            if (argv[j][0] == '-' && argv[j][1] && strspn(argv[j] + 1, "nfy") == strlen(argv[j] + 1) && j > i) {
                const char *o;
                for (o = argv[j] + 1; *o; o++) { if (*o == 'n') dry = 1; else if (*o == 'f') force = 1; else yes = 1; }
            } else argv[k++] = argv[j];
        }
        argc = k;
    }
    if (i >= argc || !strcmp(argv[i], "help")) { usage(); return i >= argc ? 1 : 0; }
    arch = machine();
    {
        const char *cmd = argv[i++];
        int n = argc - i;
        char **a = argv + i;
#ifdef __FreeBSD__
        if ((rc = fam_cmd(cmd, &n, a)) >= 0) return rc;
#endif
        if (strcmp(cmd, "list") && strcmp(cmd, "files") && strcmp(cmd, "owns") && strcmp(cmd, "remove") && strcmp(cmd, "del")
            && strcmp(cmd, "rdeps") && strcmp(cmd, "autoremove")) load_repos();
        else {
            /* remove needs to know a pacman system for its hooks */
            char *d = confdir(), *f = fmt("%s/repos", d);
            if (exists(f)) load_repos();
            free(d); free(f);
        }
        if (!strcmp(cmd, "update") && !n) rc = cmd_update();
        else if (!strcmp(cmd, "install") || !strcmp(cmd, "add")) rc = n ? cmd_install(n, a) : (say("install what?"), 1);
        else if (!strcmp(cmd, "build")) rc = n ? cmd_build(n, a) : (say("build what?"), 1);
        else if (!strcmp(cmd, "remove") || !strcmp(cmd, "del")) rc = n ? cmd_remove(n, a) : (say("remove what?"), 1);
        else if (!strcmp(cmd, "upgrade") && !n) rc = cmd_upgrade();
        else if (!strcmp(cmd, "autoremove") && !n) rc = cmd_autoremove();
        else if (!strcmp(cmd, "list") && !n) rc = cmd_list();
        else if (!strcmp(cmd, "info") && n == 1) rc = cmd_info(a[0]);
        else if (!strcmp(cmd, "search") && n == 1) rc = cmd_search(a[0]);
        else if (!strcmp(cmd, "files") && n == 1) rc = cmd_files(a[0]);
        else if (!strcmp(cmd, "owns") && n == 1) rc = cmd_owns(a[0]);
        else if (!strcmp(cmd, "deps") && n == 1) rc = cmd_deps(a[0], 0);
        else if (!strcmp(cmd, "rdeps") && n == 1) rc = cmd_deps(a[0], 1);
        else if (!strcmp(cmd, "fetch") && n) rc = cmd_fetch(n, a);
        else { say("'%s' with %d argument%s makes no sense, mag help says what there is", cmd, n, n == 1 ? "" : "s"); return 1; }
#ifdef __FreeBSD__
        rc |= fam_after(cmd, n, a);
#endif
    }
    fflush(stdout);
    return rc;
}

/* ================================================================ winchester
 * Chamesle's PID 1 and service supervisor, inside mag: run as init, winchester or svc, or as mag svc.
 *
 * it reads the four common service formats where they already live and runs them side by side:
 *   /etc/init.d/<name>                      OpenRC scripts (sourced into sh with a small compat prelude)
 *   /etc/sv/<name>/run                      runit service directories (run, finish, log/run, down)
 *   /etc/dinit.d/<name>                     dinit service files
 *   /etc/systemd/system/<name>.service      systemd units (also /run/systemd/system, /usr/lib/systemd/system,
 *                                           /lib/systemd/system; drop-ins in <unit>.d/NAME.conf; templates foo@.service)
 * the first one found, in that order, is the service.
 *
 * one vocabulary for all of them: fire (start), cease (stop), reload (restart), magdump (kill -9 and cold start),
 * chamber (enable), unchamber (disable), status, list, logs. as PID 1 it mounts the API filesystems, sets the
 * hostname, applies sysctl, starts what is chambered in /etc/winchester/enabled in dependency order, reaps
 * orphans and powers the machine off or reboots it on signal. --standalone runs the same supervisor as an
 * ordinary process, for testing or for running beside another init. */
#if (defined(__x86_64__) || defined(__i386__)) && !defined(LIBC)
#define W_NSEC(st) (st).st_mtime_nsec
#else
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/reboot.h>
#include <sys/syscall.h>
#include <sys/un.h>
#define W_NSEC(st) (st).st_mtim.tv_nsec
#define W_SYS_reboot SYS_reboot
#define W_SYS_umount2 SYS_umount2
#define W_SYS_getpgid SYS_getpgid
#define sys1(n, a) syscall(n, a)
#define sys2(n, a, b) syscall(n, a, b)
#define sys4(n, a, b, c, d) syscall(n, a, b, c, d)
#endif

#define W_VERSION VERSION

#if defined(__FreeBSD__) && !defined(LIBC)
/* Noel: reboot(howto) and unmount(path, flags) */
#define W_SYS_reboot 55
#define W_SYS_umount2 22
#define W_SYS_getpgid 207
#elif (defined(__x86_64__) || defined(__i386__)) && !defined(LIBC)
#ifdef __i386__
#define W_SYS_reboot 88
#define W_SYS_umount2 52
#define W_SYS_getpgid 132
#else
#define W_SYS_reboot 169
#define W_SYS_umount2 166
#define W_SYS_getpgid 121
#endif
#endif
static long w_getpgid(pid_t p) { return sys1(W_SYS_getpgid, p); }
#ifdef __FreeBSD__
static long w_reboot(long how) { return sys1(W_SYS_reboot, how); }
static long w_umount_detach(const char *p) { return sys2(W_SYS_umount2, p, 0x80000 /* MNT_FORCE */); }
#define W_RB_AUTOBOOT 0
#define W_RB_HALT 0x8
#define W_RB_POWEROFF 0x4000
/* Noel: set a sysctl by name, as a number if it reads as one, else as text */
static int noel_sysctl(const char *k, const char *v)
{
    char *end;
    long n = strtol(v, &end, 0);
    int i = (int)n;
    if (*v && !*end) return fail(sys6(SYS___sysctlbyname, (long)k, strlen(k), 0, 0, (long)&i, sizeof i));
    return fail(sys6(SYS___sysctlbyname, (long)k, strlen(k), 0, 0, (long)v, strlen(v) + 1));
}
#else
static long w_reboot(long how) { return sys4(W_SYS_reboot, 0xfee1dead, 672274793, how, 0); }
static long w_umount_detach(const char *p) { return sys2(W_SYS_umount2, p, 2 /* MNT_DETACH */); }
#define W_RB_AUTOBOOT 0x01234567
#define W_RB_HALT 0xcdef0123
#define W_RB_POWEROFF 0x4321fedc
#define W_RB_CAD_OFF 0
#endif
#define W_MS_RDONLY 1
#define W_MS_NOSUID 2
#define W_MS_NODEV 4
#define W_MS_NOEXEC 8
#define W_MS_REMOUNT 32
#define W_MNT_DETACH 2
#define W_SO_PEERCRED 17
#define W_PR_SET_CHILD_SUBREAPER 36
#ifndef SIGUSR1
#define SIGUSR1 10
#endif
#ifndef SIGUSR2
#define SIGUSR2 12
#endif
#ifndef SIGCONT
#define SIGCONT 18
#endif
#ifndef SIGPIPE
#define SIGPIPE 13
#endif
#ifndef SIGHUP
#define SIGHUP 1
#endif

/* the OpenRC compat prelude: $1 service name, $2 script, $3 function to run (or __wch_parse), $4 root prefix */
static const char RC_PRELUDE[] =
    "RC_SVCNAME=$1 SVCNAME=$1 RC_SERVICE=$2 RC_CMD=$3 __wch_root=$4\n"
    "RC_RUNLEVEL=default RC_UNAME=Linux RC_GOT_FUNCTIONS=yes RC_LIBEXECDIR=/usr/lib/rc\n"
    "export RC_SVCNAME SVCNAME RC_SERVICE RC_CMD RC_RUNLEVEL RC_UNAME\n"
    "__wch_state=$__wch_root/run/winchester/state/$1\n"
    /* OpenRC's helper programs (mountinfo, fstabinfo, ewaitfile...), behind everything: the functions here win */
    "for __wch_d in /usr/libexec/rc/bin /lib/rc/bin /usr/lib/rc/bin; do [ -d \"$__wch_root$__wch_d\" ] && PATH=$PATH:$__wch_root$__wch_d; done\n"
    "ebegin() { printf ' * %s ...\\n' \"$*\" >&2; }\n"
    "eend() { __wch_r=${1:-0}; [ $# -gt 0 ] && shift; if [ \"$__wch_r\" != 0 ] && [ $# -gt 0 ]; then printf ' * %s\\n' \"$*\" >&2; fi; return \"$__wch_r\"; }\n"
    "ewend() { eend \"$@\"; }\n"
    "einfo() { printf ' * %s\\n' \"$*\" >&2; }\n"
    "einfon() { printf ' * %s' \"$*\" >&2; }\n"
    "ewarn() { printf ' * %s\\n' \"$*\" >&2; }\n"
    "ewarnn() { printf ' * %s' \"$*\" >&2; }\n"
    "eerror() { printf ' * %s\\n' \"$*\" >&2; }\n"
    "eerrorn() { printf ' * %s' \"$*\" >&2; }\n"
    "veinfo() { :; }\n"
    "vewarn() { :; }\n"
    "vebegin() { :; }\n"
    "veend() { return \"${1:-0}\"; }\n"
    "vewend() { return \"${1:-0}\"; }\n"
    "eindent() { :; }\n"
    "eoutdent() { :; }\n"
    "esyslog() { :; }\n"
    "yesno() {\n"
    "\t[ -z \"$1\" ] && return 1\n"
    "\tcase \"$1\" in\n"
    "\t[Yy][Ee][Ss]|[Tt][Rr][Uu][Ee]|[Oo][Nn]|1) return 0 ;;\n"
    "\t[Nn][Oo]|[Ff][Aa][Ll][Ss][Ee]|[Oo][Ff][Ff]|0) return 1 ;;\n"
    "\tesac\n"
    "\tcase \"$1\" in *[!A-Za-z0-9_]*) return 1 ;; esac\n"
    "\teval \"__wch_v=\\${$1-}\"\n"
    "\tcase \"$__wch_v\" in [Yy][Ee][Ss]|[Tt][Rr][Uu][Ee]|[Oo][Nn]|1) return 0 ;; esac\n"
    "\treturn 1\n"
    "}\n"
    "get_bootparam() { for __wch_w in $(cat /proc/cmdline 2>/dev/null); do case \"$__wch_w\" in \"$1\"|\"$1\"=*) return 0 ;; esac; done; return 1; }\n"
    "service_set_value() { mkdir -p \"$__wch_state\" && printf '%s\\n' \"$2\" >\"$__wch_state/$1\"; }\n"
    "service_get_value() { cat \"$__wch_state/$1\" 2>/dev/null; }\n"
    "mark_service_started() { :; }\n"
    "mark_service_stopped() { :; }\n"
    "mark_service_inactive() { :; }\n"
    "mark_service_failed() { :; }\n"
    "checkpath() {\n"
    "\t__wch_t= __wch_m= __wch_o=\n"
    "\twhile [ $# -gt 0 ]; do\n"
    "\t\tcase \"$1\" in\n"
    "\t\t-d|--directory|-D|--directory-truncate) __wch_t=d ;;\n"
    "\t\t-f|--file|-F|--file-truncate) __wch_t=f ;;\n"
    "\t\t-p|--pipe) __wch_t=p ;;\n"
    "\t\t-m|--mode) __wch_m=$2; shift ;;\n"
    "\t\t-o|--owner) __wch_o=$2; shift ;;\n"
    "\t\t--) shift; break ;;\n"
    "\t\t-*) ;;\n"
    "\t\t*) break ;;\n"
    "\t\tesac\n"
    "\t\tshift\n"
    "\tdone\n"
    "\tfor __wch_p; do\n"
    "\t\tcase \"$__wch_t\" in\n"
    "\t\td) mkdir -p \"$__wch_p\" ;;\n"
    "\t\tf) [ -e \"$__wch_p\" ] || : >\"$__wch_p\" ;;\n"
    "\t\tp) [ -p \"$__wch_p\" ] || mkfifo \"$__wch_p\" ;;\n"
    "\t\tesac || return 1\n"
    "\t\t[ -n \"$__wch_m\" ] && chmod \"$__wch_m\" \"$__wch_p\"\n"
    "\t\t[ -n \"$__wch_o\" ] && chown \"$__wch_o\" \"$__wch_p\"\n"
    "\tdone\n"
    "\treturn 0\n"
    "}\n"
    "__wch_main() {\n"
    "\tif [ \"$supervisor\" = supervise-daemon ] && [ -n \"$command_args_foreground\" ]; then\n"
    "\t\teval \"exec \\\"\\$command\\\" $command_args_foreground\"\n"
    "\tfi\n"
    "\teval \"exec \\\"\\$command\\\" $command_args\"\n"
    "}\n"
    "default_start() {\n"
    "\tif [ \"$supervisor\" = supervise-daemon ] || yesno \"$command_background\"; then\n"
    "\t\tmkdir -p \"$__wch_state\"\n"
    "\t\t( __wch_main ) &\n"
    "\t\techo $! >\"$__wch_state/pid\"\n"
    "\t\t[ -n \"$pidfile\" ] && echo $! >\"$pidfile\"\n"
    "\t\treturn 0\n"
    "\tfi\n"
    "\t( __wch_main )\n"
    "}\n"
    "default_stop() { :; }\n"
    "__wch_late() { [ -n \"$command\" ] || start_pre >/dev/null 2>&1; [ -n \"$command\" ] || return 0; default_start; }\n"
    "need() { for __wch_a; do printf 'need %s\\036' \"$__wch_a\" >&9; done; }\n"
    "use() { for __wch_a; do printf 'use %s\\036' \"$__wch_a\" >&9; done; }\n"
    "want() { for __wch_a; do printf 'want %s\\036' \"$__wch_a\" >&9; done; }\n"
    "after() { for __wch_a; do printf 'after %s\\036' \"$__wch_a\" >&9; done; }\n"
    "before() { for __wch_a; do printf 'before %s\\036' \"$__wch_a\" >&9; done; }\n"
    "provide() { for __wch_a; do printf 'provide %s\\036' \"$__wch_a\" >&9; done; }\n"
    "keyword() { :; }\n"
    "config() { :; }\n"
    "[ -r \"$__wch_root/etc/rc.conf\" ] && . \"$__wch_root/etc/rc.conf\"\n"
    "case \"$RC_SVCNAME\" in *.*) [ -r \"$__wch_root/etc/conf.d/${RC_SVCNAME%%.*}\" ] && . \"$__wch_root/etc/conf.d/${RC_SVCNAME%%.*}\" ;; esac\n"
    "[ -r \"$__wch_root/etc/conf.d/$RC_SVCNAME\" ] && . \"$__wch_root/etc/conf.d/$RC_SVCNAME\"\n"
    ". \"$RC_SERVICE\"\n"
    "if [ \"$RC_CMD\" = __wch_parse ]; then\n"
    "\tif type depend >/dev/null 2>&1; then depend; fi\n"
    "\tfor __wch_n in command command_args command_args_foreground command_background pidfile command_user directory output_log error_log supervisor respawn_delay respawn_max respawn_period description stopsig retry; do\n"
    "\t\teval \"__wch_x=\\${$__wch_n-}\"\n"
    "\t\tprintf 'var %s=%s\\036' \"$__wch_n\" \"$__wch_x\" >&9\n"
    "\tdone\n"
    "\texit 0\n"
    "fi\n"
    "\"$RC_CMD\"\n"
;

/* ---------------------------------------------------------------- small things */

static const char *R = "";          /* root prefix: WINCHESTER_ROOT, for tests */
static const char *SH = "/bin/sh";  /* WINCHESTER_SH */
static char *sockpath;
static int pid1, mypid, mypgid, shutting, shut_how, subreaper;
static long long w_now, shut_deadline;

static void *w_xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) { write(2, "winchester: out of memory\n", 26); _exit(111); }
    return p;
}
static void *w_xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p) { write(2, "winchester: out of memory\n", 26); _exit(111); }
    return p;
}
static void *w_xcalloc(size_t n) { void *p = w_xmalloc(n); memset(p, 0, n); return p; }
static char *w_xstrdup(const char *s) { size_t n = strlen(s) + 1; char *p = w_xmalloc(n); memcpy(p, s, n); return p; }
static char *w_xstrndup(const char *s, size_t n) { char *p = w_xmalloc(n + 1); memcpy(p, s, n); p[n] = 0; return p; }
static char *w_fmt(const char *f, ...)
{
    char t[8192]; va_list ap;
    va_start(ap, f); vsnprintf(t, sizeof t, f, ap); va_end(ap);
    return w_xstrdup(t);
}
#define rp(...) rootpath(w_fmt(__VA_ARGS__))
static char *rootpath(char *p) { if (!*R) return p; char *q = w_fmt("%s%s", R, p); free(p); return q; }
static void setstr(char **dst, const char *v) { free(*dst); *dst = v ? w_xstrdup(v) : 0; }

static long long mono(void)
{
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

struct w_buf { char *p; size_t n, cap; };
static void bput(struct w_buf *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) { b->cap = (b->n + n + 1) * 2; b->p = w_xrealloc(b->p, b->cap); }
    memcpy(b->p + b->n, s, n); b->n += n; b->p[b->n] = 0;
}
static void bprintf(struct w_buf *b, const char *f, ...)
{
    char t[4096]; va_list ap;
    va_start(ap, f); int n = vsnprintf(t, sizeof t, f, ap); va_end(ap);
    if (n > (int)sizeof t - 1) n = sizeof t - 1;
    if (n > 0) bput(b, t, n);
}

static void w_say(const char *f, ...)
{
    char t[2048]; va_list ap;
    int n = snprintf(t, sizeof t, "winchester: ");
    va_start(ap, f); n += vsnprintf(t + n, sizeof t - n - 1, f, ap); va_end(ap);
    if (n > (int)sizeof t - 2) n = sizeof t - 2;
    t[n++] = '\n';
    write(2, t, n);
}

typedef struct { char **v; int n, cap; } strv;
static void sv_add(strv *l, const char *s)
{
    if (l->n + 2 > l->cap) { l->cap = l->cap ? l->cap * 2 : 8; l->v = w_xrealloc(l->v, l->cap * sizeof *l->v); }
    l->v[l->n++] = w_xstrdup(s); l->v[l->n] = 0;
}
static void sv_free(strv *l) { for (int i = 0; i < l->n; i++) free(l->v[i]); free(l->v); l->v = 0; l->n = l->cap = 0; }
static int sv_has(const strv *l, const char *s) { for (int i = 0; i < l->n; i++) if (!strcmp(l->v[i], s)) return 1; return 0; }
static void sv_uadd(strv *l, const char *s) { if (!sv_has(l, s)) sv_add(l, s); }
static void sv_words(strv *l, const char *s)   /* whitespace separated words; an empty value empties the list */
{
    while (*s == ' ' || *s == '\t') s++;
    if (!*s) { sv_free(l); return; }
    while (*s) {
        const char *e = s;
        while (*e && *e != ' ' && *e != '\t') e++;
        char *w = w_xstrndup(s, e - s); sv_uadd(l, w); free(w);
        s = e; while (*s == ' ' || *s == '\t') s++;
    }
}
static int cmpstr(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* the names in a directory, sorted, without dot files */
static int listdir(const char *dir, strv *out)
{
    DIR *d = opendir(dir); struct dirent *e;
    if (!d) return -1;
    while ((e = readdir(d))) if (e->d_name[0] != '.') sv_add(out, e->d_name);
    closedir(d);
    if (out->n) qsort(out->v, out->n, sizeof *out->v, cmpstr);
    return 0;
}

static char *readfile(const char *p)
{
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    size_t n = 0, cap = 4096; char *b = w_xmalloc(cap);
    for (;;) {
        if (n + 1 >= cap) { cap *= 2; b = w_xrealloc(b, cap); }
        ssize_t r = read(fd, b + n, cap - n - 1);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        n += r;
    }
    close(fd); b[n] = 0;
    return b;
}
static int isreg(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }
static int isdir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static int isexec(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111); }
static long long mtimeof(const char *p)
{
    struct stat st;
    if (stat(p, &st)) return 0;
    return (long long)st.st_mtime * 1000000000LL + W_NSEC(st);
}
static void mkdirp(const char *path, int mode)
{
    char *p = w_xstrdup(path);
    for (char *s = p + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; }
    mkdir(p, mode);
    free(p);
}
static char *w_trim(char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}
static int w_yes(const char *v)
{
    return v && (!strcasecmp(v, "yes") || !strcasecmp(v, "true") || !strcasecmp(v, "on") || !strcmp(v, "1"));
}
static int validname(const char *n)
{
    if (!*n || *n == '.' || *n == '-' || strlen(n) > 200) return 0;
    for (; *n; n++) if (*n == '/' || *n <= ' ' || *n == '\\') return 0;
    return 1;
}

static const struct { const char *n; int s; } signames[] = {
    {"HUP", 1}, {"INT", 2}, {"QUIT", 3}, {"KILL", 9}, {"USR1", SIGUSR1}, {"USR2", SIGUSR2}, {"TERM", 15},
    {"CONT", SIGCONT}, {"STOP", SIGSTOP}, {"WINCH", SIGWINCH}, {"PWR", SIGPWR}, {0, 0}
};
static int parse_signal(const char *v, int w_def)
{
    if (!v || !*v) return w_def;
    if (*v >= '0' && *v <= '9') { int n = atoi(v); return n > 0 && n < 65 ? n : w_def; }
    if (!strncasecmp(v, "SIG", 3)) v += 3;
    for (int i = 0; signames[i].n; i++) if (!strcasecmp(v, signames[i].n)) return signames[i].s;
    return w_def;
}

/* "5", "5s", "300ms", "1min 30s", "2.5": milliseconds. unit_ms is what a bare number counts. 0 means no limit */
static long parse_span(const char *s, long unit_ms)
{
    if (!s) return 0;
    while (*s == ' ') s++;
    if (!strcmp(s, "infinity")) return 0;
    long total = 0;
    while (*s) {
        while (*s == ' ') s++;
        if (!*s) break;
        if (!(*s >= '0' && *s <= '9') && *s != '.') return total;
        long ip = 0, frac = 0, fd = 1;
        while (*s >= '0' && *s <= '9') ip = ip * 10 + (*s++ - '0');
        if (*s == '.') { s++; while (*s >= '0' && *s <= '9') { if (fd < 1000000) { frac = frac * 10 + (*s - '0'); fd *= 10; } s++; } }
        while (*s == ' ') s++;
        const char *u = s;
        while ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z')) s++;
        size_t ul = s - u; long m = unit_ms;
        if (ul) {
            if (!strncmp(u, "us", ul) || !strncmp(u, "usec", ul)) m = 0;
            else if (!strncmp(u, "ms", ul) || !strncmp(u, "msec", ul)) m = 1;
            else if (!strncmp(u, "s", ul) || !strncmp(u, "sec", ul) || !strncmp(u, "second", ul) || !strncmp(u, "seconds", ul)) m = 1000;
            else if (!strncmp(u, "m", ul) || !strncmp(u, "min", ul) || !strncmp(u, "minute", ul) || !strncmp(u, "minutes", ul)) m = 60000;
            else if (!strncmp(u, "h", ul) || !strncmp(u, "hr", ul) || !strncmp(u, "hour", ul) || !strncmp(u, "hours", ul)) m = 3600000;
            else if (!strncmp(u, "d", ul) || !strncmp(u, "day", ul) || !strncmp(u, "days", ul)) m = 86400000;
        }
        total += ip * m + frac * m / fd;
    }
    return total;
}

static void dur(long long ms, char *out, size_t cap)
{
    long long s = ms / 1000;
    if (s < 60) snprintf(out, cap, "%llds", s);
    else if (s < 3600) snprintf(out, cap, "%lldm%02llds", s / 60, s % 60);
    else if (s < 86400) snprintf(out, cap, "%lldh%02lldm", s / 3600, s / 60 % 60);
    else snprintf(out, cap, "%lldd%02lldh", s / 86400, s / 3600 % 24);
}

/* ---------------------------------------------------------------- services */

enum { F_BUILTIN, F_OPENRC, F_RUNIT, F_DINIT, F_SYSTEMD };
static const char *fmtname[] = { "builtin", "openrc", "runit", "dinit", "systemd" };
enum { K_PROCESS, K_FORKING, K_ONESHOT, K_SCRIPTED, K_INTERNAL };
static const char *kindname[] = { "process", "forking", "oneshot", "scripted", "internal" };
enum { RS_NO, RS_FAIL, RS_ALWAYS, RS_ABNORMAL, RS_SUCCESS };
static const char *rsname[] = { "no", "on-failure", "always", "on-abnormal", "on-success" };
enum { S_STOPPED, S_STARTING, S_RUNNING, S_DONE, S_STOPPING, S_WAITING, S_FAILED };
static const char *stname[] = { "stopped", "starting", "running", "done", "stopping", "restarting", "failed" };
enum { P_NONE, P_PRE, P_START, P_POST, P_STOP, P_KILL, P_FINISH };

#define CF_IGN 1      /* systemd '-': a failure does not count */
#define CF_ROOT 2     /* systemd '+', and OpenRC's start_pre and friends: not as User= */
#define CF_RCFN 4     /* an OpenRC function: line is its name */
#define CF_EXEC 8     /* a file run as it is (runit run and finish) */
#define CF_NOENV 16   /* no $VAR expansion (systemd ':', dinit without sub-vars) */
#define CF_ARGV0 32   /* systemd '@': the second word is argv[0] */

struct w_cmd { char *line; int fl; };
typedef struct { struct w_cmd *c; int n; } cmdv;
static void cv_add(cmdv *l, const char *line, int fl)
{
    l->c = w_xrealloc(l->c, (l->n + 1) * sizeof *l->c);
    l->c[l->n].line = w_xstrdup(line); l->c[l->n].fl = fl; l->n++;
}
static void cv_free(cmdv *l) { for (int i = 0; i < l->n; i++) free(l->c[i].line); free(l->c); l->c = 0; l->n = 0; }

struct w_def {    /* what a service file says */
    int w_fmt, kind, restart, remain, down, console;
    char *path, *dir, *inst, *desc, *pidfile, *user, *group, *workdir, *logfile, *logrun, *tty;
    long long mtime;
    strv need, want, use, after, before, provide, env, envfile;
    cmdv pre, start, post, stop, finish;
    long restart_ms, stop_ms, start_ms, limit_ms;
    int killsig, killgroup, limit_n, workdir_opt;
};
struct svc {
    char *name;
    struct w_def d;
    int state, phase, pi, want, queued, stopq, crash, killed, foreign, vis, rank;
    pid_t pid, apid, lpid, pgid;
    int lfd[2];
    long long since, deadline, next_try, hist[16];
    int nhist, restarts, laststatus;
    char *err;
};
static struct svc **S; static int nS;

static void def_init(struct w_def *d)
{
    memset(d, 0, sizeof *d);
    d->restart_ms = 100; d->stop_ms = 10000; d->killsig = SIGTERM; d->killgroup = 1;
    d->limit_n = 5; d->limit_ms = 10000;
}
static void def_free(struct w_def *d)
{
    free(d->path); free(d->dir); free(d->inst); free(d->desc); free(d->pidfile); free(d->user); free(d->group);
    free(d->workdir); free(d->logfile); free(d->logrun); free(d->tty);
    sv_free(&d->need); sv_free(&d->want); sv_free(&d->use); sv_free(&d->after); sv_free(&d->before);
    sv_free(&d->provide); sv_free(&d->env); sv_free(&d->envfile);
    cv_free(&d->pre); cv_free(&d->start); cv_free(&d->post); cv_free(&d->stop); cv_free(&d->finish);
}

static char *logpath(struct svc *s) { return s->d.logfile ? w_xstrdup(s->d.logfile) : rp("/var/log/winchester/%s.log", s->name); }
static int openlog_fd(struct svc *s)
{
    char *p = logpath(s), *sl = strrchr(p, '/');
    if (sl && sl != p) { *sl = 0; mkdirp(p, 0755); *sl = '/'; }
    int fd = open(p, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOCTTY, 0640);
    free(p);
    if (fd < 0) fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
    return fd;
}
static void svclog(struct svc *s, const char *f, ...)
{
    char t[2048]; va_list ap; time_t tt = time(0); struct tm tm;
    localtime_r(&tt, &tm);
    int n = strftime(t, 64, "[winchester %Y-%m-%d %H:%M:%S] ", &tm);
    va_start(ap, f); n += vsnprintf(t + n, sizeof t - n - 1, f, ap); va_end(ap);
    if (n > (int)sizeof t - 2) n = sizeof t - 2;
    t[n++] = '\n';
    int fd = openlog_fd(s);
    if (fd >= 0) { write(fd, t, n); close(fd); }
    t[n - 1] = 0;
    w_say("%s: %s", s->name, strchr(t, ']') + 2);
}

/* ---------------------------------------------------------------- word splitting and the environment */

static const char *env_get(const strv *e, const char *k)
{
    size_t l = strlen(k);
    for (int i = 0; i < e->n; i++) if (!strncmp(e->v[i], k, l) && e->v[i][l] == '=') return e->v[i] + l + 1;
    return 0;
}
static void env_set(strv *e, const char *kv)
{
    const char *eq = strchr(kv, '=');
    if (!eq || eq == kv) return;
    size_t l = eq - kv + 1;
    for (int i = 0; i < e->n; i++) if (!strncmp(e->v[i], kv, l)) { free(e->v[i]); e->v[i] = w_xstrdup(kv); return; }
    sv_add(e, kv);
}

/* split a command line the way systemd does: quotes, backslash escapes, ${VAR} as one word, $VAR alone as many.
 * env NULL: no variables at all */
static void split_cmd(const char *s, const strv *env, strv *out)
{
    struct w_buf w = {0}; int inword = 0;
    #define FLUSH() do { if (inword) { sv_add(out, w.p ? w.p : ""); w.n = 0; if (w.p) w.p[0] = 0; inword = 0; } } while (0)
    while (*s) {
        char c = *s;
        if (c == ' ' || c == '\t' || c == '\n') { FLUSH(); s++; continue; }
        if (c == '"' || c == '\'') {
            char q = c; s++; inword = 1;
            while (*s && *s != q) {
                if (*s == '\\' && s[1]) {
                    s++; char e = *s++;
                    char r = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e;
                    bput(&w, &r, 1); continue;
                }
                if (*s == '$' && env && q == '"') goto var;
                bput(&w, s++, 1); continue;
            var:
                if (s[1] == '$') { bput(&w, "$", 1); s += 2; continue; }
                if (s[1] == '{') {
                    const char *e = strchr(s + 2, '}');
                    if (!e) { bput(&w, s++, 1); continue; }
                    char *k = w_xstrndup(s + 2, e - s - 2); const char *v = env_get(env, k); free(k);
                    if (v) bput(&w, v, strlen(v));
                    s = e + 1; continue;
                }
                {
                    const char *e = s + 1;
                    while ((*e >= 'A' && *e <= 'Z') || (*e >= 'a' && *e <= 'z') || (*e >= '0' && *e <= '9') || *e == '_') e++;
                    if (e == s + 1) { bput(&w, s++, 1); continue; }
                    char *k = w_xstrndup(s + 1, e - s - 1); const char *v = env_get(env, k); free(k);
                    if (v) bput(&w, v, strlen(v));
                    s = e; continue;
                }
            }
            if (*s) s++;
            continue;
        }
        if (c == '\\' && s[1]) {
            s++; char e = *s++;
            char r = e == 'n' ? '\n' : e == 't' ? '\t' : e;
            if (e == '\n') continue;
            bput(&w, &r, 1); inword = 1; continue;
        }
        if (c == '$' && env) {
            if (s[1] == '$') { bput(&w, "$", 1); s += 2; inword = 1; continue; }
            if (s[1] == '{') {
                const char *e = strchr(s + 2, '}');
                if (e) {
                    char *k = w_xstrndup(s + 2, e - s - 2); const char *v = env_get(env, k); free(k);
                    if (v) bput(&w, v, strlen(v));
                    s = e + 1; inword = 1; continue;
                }
            } else {
                const char *e = s + 1;
                while ((*e >= 'A' && *e <= 'Z') || (*e >= 'a' && *e <= 'z') || (*e >= '0' && *e <= '9') || *e == '_') e++;
                if (e > s + 1) {
                    char *k = w_xstrndup(s + 1, e - s - 1); const char *v = env_get(env, k); free(k);
                    int alone = !inword && (!*e || *e == ' ' || *e == '\t' || *e == '\n');
                    if (alone) {   /* $VAR as a word of its own: split at whitespace, maybe into nothing */
                        if (v) { strv tmp = {0}; sv_words(&tmp, v); for (int i = 0; i < tmp.n; i++) sv_add(out, tmp.v[i]); sv_free(&tmp); }
                    } else {
                        if (v) bput(&w, v, strlen(v));
                        inword = 1;
                    }
                    s = e; continue;
                }
            }
        }
        bput(&w, s++, 1); inword = 1;
    }
    FLUSH();
    #undef FLUSH
    free(w.p);
}

/* KEY=VALUE lines, as systemd's EnvironmentFile and dinit's env-file read them */
static int env_file(strv *e, const char *path)
{
    char *t = readfile(path);
    if (!t) return -1;
    for (char *l = strtok(t, "\n"); l; l = strtok(0, "\n")) {
        char *s = w_trim(l);
        if (!*s || *s == '#' || *s == ';') continue;
        if (!strncmp(s, "export ", 7)) s = w_trim(s + 7);
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = w_trim(s), *v = w_trim(eq + 1);
        size_t vl = strlen(v);
        if (vl >= 2 && (v[0] == '"' || v[0] == '\'') && v[vl - 1] == v[0]) { v[vl - 1] = 0; v++; }
        char *kv = w_fmt("%s=%s", k, v); env_set(e, kv); free(kv);
    }
    free(t);
    return 0;
}

/* ---------------------------------------------------------------- finding a service */

static const char *sd_dirs[] = { "/etc/systemd/system", "/run/systemd/system", "/usr/lib/systemd/system", "/lib/systemd/system", 0 };

static char *strip_service(const char *n)
{
    size_t l = strlen(n);
    if (l > 8 && !strcmp(n + l - 8, ".service")) return w_xstrndup(n, l - 8);
    return w_xstrdup(n);
}
static int is_unit_other(const char *n)    /* foo.target, foo.socket: systemd units winchester has no use for */
{
    const char *d = strrchr(n, '.');
    if (!d) return 0;
    static const char *k[] = { ".target", ".socket", ".mount", ".device", ".slice", ".scope", ".path", ".timer", ".swap", ".automount", 0 };
    for (int i = 0; k[i]; i++) if (!strcmp(d, k[i])) return 1;
    return 0;
}

/* which file is the service: returns the format, path in *path */
static int discover(const char *name, char **path)
{
    char *p;
    size_t nl = strlen(name);
    if (!(nl > 3 && !strcmp(name + nl - 3, ".sh"))) {
        p = rp("/etc/init.d/%s", name);
        if (isreg(p)) { *path = p; return F_OPENRC; }
        free(p);
    }
    p = rp("/etc/sv/%s/run", name);
    if (isreg(p)) { *path = p; return F_RUNIT; }
    free(p);
    p = rp("/etc/dinit.d/%s", name);
    if (isreg(p)) { *path = p; return F_DINIT; }
    free(p);
    for (int i = 0; sd_dirs[i]; i++) {
        p = rp("%s/%s.service", sd_dirs[i], name);
        if (isreg(p)) { *path = p; return F_SYSTEMD; }
        free(p);
    }
    const char *at = strchr(name, '@');
    if (at && at[1]) {
        for (int i = 0; sd_dirs[i]; i++) {
            p = rp("%s/%.*s@.service", sd_dirs[i], (int)(at - name), name);
            if (isreg(p)) { *path = p; return F_SYSTEMD; }
            free(p);
        }
    }
    return -1;
}

/* every service there is, by name, with its format */
static void discover_all(strv *names, strv *fmts)
{
    strv l = {0}; char *d;
    d = rp("/etc/init.d"); listdir(d, &l);
    for (int i = 0; i < l.n; i++) {
        size_t n = strlen(l.v[i]); char *p = w_fmt("%s/%s", d, l.v[i]);
        if (!(n > 3 && !strcmp(l.v[i] + n - 3, ".sh")) && isexec(p) && !sv_has(names, l.v[i])) { sv_add(names, l.v[i]); sv_add(fmts, "openrc"); }
        free(p);
    }
    free(d); sv_free(&l);
    d = rp("/etc/sv"); listdir(d, &l);
    for (int i = 0; i < l.n; i++) {
        char *p = w_fmt("%s/%s/run", d, l.v[i]);
        if (isreg(p) && !sv_has(names, l.v[i])) { sv_add(names, l.v[i]); sv_add(fmts, "runit"); }
        free(p);
    }
    free(d); sv_free(&l);
    d = rp("/etc/dinit.d"); listdir(d, &l);
    for (int i = 0; i < l.n; i++) {
        char *p = w_fmt("%s/%s", d, l.v[i]);
        if (isreg(p) && !sv_has(names, l.v[i])) { sv_add(names, l.v[i]); sv_add(fmts, "dinit"); }
        free(p);
    }
    free(d); sv_free(&l);
    for (int j = 0; sd_dirs[j]; j++) {
        d = rp("%s", sd_dirs[j]); listdir(d, &l);
        for (int i = 0; i < l.n; i++) {
            size_t n = strlen(l.v[i]);
            if (n <= 8 || strcmp(l.v[i] + n - 8, ".service") || l.v[i][n - 9] == '@') continue;
            char *p = w_fmt("%s/%s", d, l.v[i]), *nm = w_xstrndup(l.v[i], n - 8);
            if (isreg(p) && !sv_has(names, nm)) { sv_add(names, nm); sv_add(fmts, "systemd"); }
            free(p); free(nm);
        }
        free(d); sv_free(&l);
    }
}

/* ---------------------------------------------------------------- OpenRC */

static int has_fn(const char *text, const char *fn)   /* a line "fn() {", "fn ()" ... */
{
    size_t l = strlen(fn);
    for (const char *s = text; s && *s; ) {
        while (*s == ' ' || *s == '\t') s++;
        if (!strncmp(s, fn, l)) {
            const char *e = s + l;
            while (*e == ' ' || *e == '\t') e++;
            if (*e == '(') { e++; while (*e == ' ' || *e == '\t') e++; if (*e == ')') return 1; }
        }
        s = strchr(s, '\n'); if (s) s++;
    }
    return 0;
}

/* run the script under sh in parse mode and read back what depend() and the variables say */
static char *rc_dump(const char *name, const char *path, int *ok)
{
    int pfd[2]; *ok = 0;
    if (pipe2(pfd, O_CLOEXEC) < 0) return 0;
    pid_t p = fork();
    if (p < 0) { close(pfd[0]); close(pfd[1]); return 0; }
    if (!p) {
        sigset_t m; sigemptyset(&m); sigprocmask(SIG_SETMASK, &m, 0);
        int nul = open("/dev/null", O_RDWR);
        dup2(nul, 0); dup2(nul, 1); dup2(nul, 2);
        dup2(pfd[1], 9);
        char *av[] = { (char *)SH, "-c", (char *)RC_PRELUDE, "winchester-rc", (char *)name, (char *)path, "__wch_parse", (char *)R, 0 };
        execve(SH, av, environ);
        _exit(127);
    }
    close(pfd[1]);
    struct w_buf b = {0}; char t[4096]; long long end = mono() + 5000;
    for (;;) {
        struct pollfd pf = { pfd[0], POLLIN, 0 };
        long long left = end - mono();
        if (left <= 0) { kill(p, SIGKILL); break; }
        int r = poll(&pf, 1, (int)left);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { kill(p, SIGKILL); break; }
        ssize_t n = read(pfd[0], t, sizeof t);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        bput(&b, t, n);
    }
    close(pfd[0]);
    int st;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR) ;
    *ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    if (!b.p) b.p = w_xstrdup("");
    return b.p;
}

static int parse_openrc(struct svc *s, struct w_def *d, char **why)
{
    char *text = readfile(d->path);
    if (!text) { *why = w_fmt("%s: %s", d->path, strerror(errno)); return -1; }
    int ok; char *dump = rc_dump(s->name, d->path, &ok);
    if (!dump || !ok) { *why = w_fmt("%s: the script fails under %s", d->path, SH); free(text); free(dump); return -1; }
    char *command = 0, *background = 0, *supervisor = 0, *respawn_delay = 0, *respawn_max = 0, *respawn_period = 0;
    for (char *r = dump, *e; *r; r = e + 1) {
        e = strchr(r, '\036');
        if (!e) break;
        *e = 0;
        char *sp = strchr(r, ' ');
        if (!sp) continue;
        *sp = 0; char *v = sp + 1;
        if (!strcmp(r, "var")) {
            char *eq = strchr(v, '='); if (!eq) continue;
            *eq = 0; char *k = v; v = eq + 1;
            if (!*v) continue;
            if (!strcmp(k, "command")) command = v;
            else if (!strcmp(k, "command_background")) background = v;
            else if (!strcmp(k, "supervisor")) supervisor = v;
            else if (!strcmp(k, "pidfile")) setstr(&d->pidfile, v);
            else if (!strcmp(k, "command_user")) {
                char *c = strchr(v, ':');
                if (c) { *c = 0; setstr(&d->group, c + 1); }
                setstr(&d->user, v);
            }
            else if (!strcmp(k, "directory")) setstr(&d->workdir, v);
            else if (!strcmp(k, "output_log")) setstr(&d->logfile, v);
            else if (!strcmp(k, "description")) setstr(&d->desc, v);
            else if (!strcmp(k, "stopsig")) d->killsig = parse_signal(v, SIGTERM);
            else if (!strcmp(k, "respawn_delay")) respawn_delay = v;
            else if (!strcmp(k, "respawn_max")) respawn_max = v;
            else if (!strcmp(k, "respawn_period")) respawn_period = v;
            else if (!strcmp(k, "retry")) { long t = parse_span(v, 1000); if (t) d->stop_ms = t; }
            continue;
        }
        if (!strcmp(v, "*")) continue;   /* "after *": everything; ordering against the whole world is not kept */
        if (!strcmp(r, "need")) { sv_uadd(&d->need, v); sv_uadd(&d->after, v); }
        else if (!strcmp(r, "use")) { sv_uadd(&d->use, v); sv_uadd(&d->after, v); }
        else if (!strcmp(r, "want")) { sv_uadd(&d->want, v); sv_uadd(&d->after, v); }
        else if (!strcmp(r, "after")) sv_uadd(&d->after, v);
        else if (!strcmp(r, "before")) sv_uadd(&d->before, v);
        else if (!strcmp(r, "provide")) sv_uadd(&d->provide, v);
    }
    int custom_start = has_fn(text, "start"), custom_stop = has_fn(text, "stop");
    if (has_fn(text, "start_pre")) cv_add(&d->pre, "start_pre", CF_RCFN | CF_ROOT);
    if (custom_start) { d->kind = K_SCRIPTED; cv_add(&d->start, "start", CF_RCFN | CF_ROOT); }
    else if (!command && has_fn(text, "start_pre")) {
        /* the command is set by start_pre (eudev's udev): OpenRC's default start then runs it. a step is a shell of
         * its own, so this one asks start_pre for the command again */
        d->kind = K_SCRIPTED; cv_add(&d->start, "__wch_late", CF_RCFN | CF_ROOT);
    }
    else if (!command) d->kind = K_SCRIPTED;   /* nothing to run: a virtual service, up once start_pre says so */
    else {
        d->kind = (supervisor && !strcmp(supervisor, "supervise-daemon")) || w_yes(background) ? K_PROCESS : K_FORKING;
        cv_add(&d->start, "__wch_main", CF_RCFN);
    }
    if (has_fn(text, "start_post")) cv_add(&d->post, "start_post", CF_RCFN | CF_ROOT);
    if (has_fn(text, "stop_pre")) cv_add(&d->stop, "stop_pre", CF_RCFN | CF_ROOT);
    if (custom_stop) cv_add(&d->stop, "stop", CF_RCFN | CF_ROOT);
    if (has_fn(text, "stop_post")) cv_add(&d->finish, "stop_post", CF_RCFN | CF_ROOT);
    if (supervisor && !strcmp(supervisor, "supervise-daemon")) {
        d->restart = RS_ALWAYS;
        d->restart_ms = respawn_delay ? parse_span(respawn_delay, 1000) : 0;
        if (respawn_max) { d->limit_n = atoi(respawn_max); d->limit_ms = respawn_period ? parse_span(respawn_period, 1000) : 0; }
        if (d->limit_n && !d->limit_ms) d->limit_ms = 24 * 3600 * 1000L;
    }
    free(text); free(dump);
    return 0;
}

/* ---------------------------------------------------------------- runit */

static int parse_runit(struct svc *s, struct w_def *d, char **why)
{
    char *dir = rp("/etc/sv/%s", s->name);
    if (!isexec(d->path)) { *why = w_fmt("%s is not executable", d->path); free(dir); return -1; }
    d->dir = dir; d->kind = K_PROCESS; d->restart = RS_ALWAYS; d->limit_n = 0; d->killgroup = 0;
    d->workdir = w_xstrdup(dir);
    cv_add(&d->start, d->path, CF_EXEC);
    char *p = w_fmt("%s/finish", dir);
    if (isexec(p)) cv_add(&d->finish, p, CF_EXEC);
    free(p);
    p = w_fmt("%s/log/run", dir);
    if (isexec(p)) d->logrun = p; else free(p);
    p = w_fmt("%s/down", dir);
    d->down = isreg(p) || isdir(p) ? 1 : 0;
    free(p);
    p = w_fmt("%s/description", dir);   /* not runit's, but handy */
    char *t = readfile(p); free(p);
    if (t) { d->desc = w_xstrdup(w_trim(t)); free(t); }
    return 0;
}

/* ---------------------------------------------------------------- dinit */

static int parse_dinit(struct svc *s, struct w_def *d, char **why)
{
    char *text = readfile(d->path);
    if (!text) { *why = w_fmt("%s: %s", d->path, strerror(errno)); return -1; }
    char *dir = w_xstrdup(d->path); char *sl = strrchr(dir, '/'); if (sl) *sl = 0;
    struct w_buf command = {0}, stopcmd = {0};
    int lineno = 0, err = 0;
    d->kind = K_PROCESS; d->restart = RS_NO; d->restart_ms = 200; d->limit_n = 3; d->limit_ms = 10000;
    char *save = 0;
    for (char *l = strtok_r(text, "\n", &save); l; l = strtok_r(0, "\n", &save)) {
        lineno++;
        char *x = w_trim(l);
        if (!*x || *x == '#') continue;
        char *sep = x + strcspn(x, "=:");
        if (!*sep) { *why = w_fmt("%s:%d: expected 'setting = value'", d->path, lineno); err = 1; break; }
        int append = sep > x && sep[-1] == '+' && *sep == '=';
        char sc = *sep; *sep = 0;
        if (append) sep[-1] = 0;
        char *k = w_trim(x), *v = w_trim(sep + 1);
        (void)sc;
        if (!strcmp(k, "type")) {
            if (!strcmp(v, "process")) d->kind = K_PROCESS;
            else if (!strcmp(v, "bgprocess")) d->kind = K_FORKING;
            else if (!strcmp(v, "scripted")) d->kind = K_SCRIPTED;
            else if (!strcmp(v, "internal") || !strcmp(v, "triggered")) d->kind = K_INTERNAL;
            else { *why = w_fmt("%s:%d: unknown type '%s'", d->path, lineno, v); err = 1; break; }
        }
        else if (!strcmp(k, "command")) { if (!append) command.n = 0; else bput(&command, " ", 1); bput(&command, v, strlen(v)); }
        else if (!strcmp(k, "stop-command")) { if (!append) stopcmd.n = 0; else bput(&stopcmd, " ", 1); bput(&stopcmd, v, strlen(v)); }
        else if (!strcmp(k, "depends-on") || !strcmp(k, "depends-ms")) { sv_uadd(&d->need, v); sv_uadd(&d->after, v); }
        else if (!strcmp(k, "waits-for")) { sv_uadd(&d->want, v); sv_uadd(&d->after, v); }
        else if (!strcmp(k, "depends-on.d") || !strcmp(k, "waits-for.d") || !strcmp(k, "depends-ms.d")) {
            char *dd = *v == '/' ? w_xstrdup(v) : w_fmt("%s/%s", dir, v);
            strv l2 = {0}; listdir(dd, &l2);
            for (int i = 0; i < l2.n; i++) {
                if (k[0] == 'w') sv_uadd(&d->want, l2.v[i]); else sv_uadd(&d->need, l2.v[i]);
                sv_uadd(&d->after, l2.v[i]);
            }
            sv_free(&l2); free(dd);
        }
        else if (!strcmp(k, "after")) sv_uadd(&d->after, v);
        else if (!strcmp(k, "before")) sv_uadd(&d->before, v);
        else if (!strcmp(k, "restart")) d->restart = w_yes(v) ? RS_ALWAYS : !strcmp(v, "on-failure") ? RS_FAIL : RS_NO;
        else if (!strcmp(k, "smooth-recovery")) { if (w_yes(v)) d->restart = RS_ALWAYS; }
        else if (!strcmp(k, "restart-delay")) d->restart_ms = parse_span(v, 1000);
        else if (!strcmp(k, "restart-limit-interval")) d->limit_ms = parse_span(v, 1000);
        else if (!strcmp(k, "restart-limit-count")) d->limit_n = atoi(v);
        else if (!strcmp(k, "stop-timeout")) d->stop_ms = parse_span(v, 1000);
        else if (!strcmp(k, "start-timeout")) d->start_ms = parse_span(v, 1000);
        else if (!strcmp(k, "logfile")) setstr(&d->logfile, v);
        else if (!strcmp(k, "pid-file")) setstr(&d->pidfile, v);
        else if (!strcmp(k, "working-dir")) setstr(&d->workdir, v);
        else if (!strcmp(k, "run-as")) {
            char *c = strchr(v, ':');
            if (c) { *c = 0; setstr(&d->group, c + 1); }
            setstr(&d->user, v);
        }
        else if (!strcmp(k, "env-file")) sv_add(&d->envfile, *v == '/' ? v : w_fmt("%s/%s", dir, v));
        else if (!strcmp(k, "term-signal") || !strcmp(k, "termsignal")) d->killsig = parse_signal(v, SIGTERM);
        else if (!strcmp(k, "load-options")) { if (strstr(v, "sub-vars")) d->remain |= 0x100; }
        else if (!strcmp(k, "options")) { if (strstr(v, "runs-on-console") || strstr(v, "starts-on-console")) { d->console = 1; setstr(&d->tty, "/dev/console"); } }
        else if (!strcmp(k, "description")) setstr(&d->desc, v);
        /* socket-listen, chain-to, inittab-id, ready-notification and the rest: not kept */
    }
    if (!err) {
        int fl = (d->remain & 0x100) ? 0 : CF_NOENV;
        d->remain &= ~0x100;
        if (command.p && command.n) cv_add(&d->start, command.p, fl);
        if (stopcmd.p && stopcmd.n) cv_add(&d->stop, stopcmd.p, fl);
        if (d->kind != K_INTERNAL && d->kind != K_SCRIPTED && !d->start.n) { *why = w_fmt("%s: no command", d->path); err = 1; }
        if (d->kind == K_SCRIPTED) d->remain = 1;
    }
    free(command.p); free(stopcmd.p); free(dir); free(text);
    return err ? -1 : 0;
}

/* ---------------------------------------------------------------- systemd */

static char *sd_unescape(const char *s)   /* %I: \x2d back to '-', '-' to '/' */
{
    struct w_buf b = {0};
    for (; *s; s++) {
        if (s[0] == '\\' && s[1] == 'x' && s[2] && s[3]) {
            char h[3] = { s[2], s[3], 0 }; char c = (char)strtol(h, 0, 16);
            bput(&b, &c, 1); s += 3;
        } else bput(&b, *s == '-' ? "/" : s, 1);
    }
    if (!b.p) b.p = w_xstrdup("");
    return b.p;
}
static char *sd_spec(struct svc *s, const char *v)   /* %n %N %p %i %I %t %% */
{
    struct w_buf b = {0};
    const char *at = strchr(s->name, '@');
    for (; *v; v++) {
        if (*v != '%' || !v[1]) { bput(&b, v, 1); continue; }
        v++;
        char *t = 0;
        switch (*v) {
        case '%': bput(&b, "%", 1); break;
        case 'n': t = w_fmt("%s.service", s->name); break;
        case 'N': t = w_xstrdup(s->name); break;
        case 'p': t = at ? w_xstrndup(s->name, at - s->name) : w_xstrdup(s->name); break;
        case 'i': t = w_xstrdup(at ? at + 1 : ""); break;
        case 'I': t = sd_unescape(at ? at + 1 : ""); break;
        case 't': t = rp("/run"); break;
        case 'H': { char h[256] = ""; gethostname(h, sizeof h - 1); t = w_xstrdup(h); break; }
        default: bput(&b, "%", 1); bput(&b, v, 1);
        }
        if (t) { bput(&b, t, strlen(t)); free(t); }
    }
    if (!b.p) b.p = w_xstrdup("");
    return b.p;
}

static int sd_exec(cmdv *l, const char *v)   /* one Exec*= line; empty resets */
{
    if (!*v) { cv_free(l); return 0; }
    int fl = 0;
    for (;; v++) {
        if (*v == '-') fl |= CF_IGN;
        else if (*v == '+' || *v == '!') fl |= CF_ROOT;
        else if (*v == ':') fl |= CF_NOENV;
        else if (*v == '@') fl |= CF_ARGV0;
        else break;
    }
    cv_add(l, v, fl);
    return 0;
}

static int sd_file(struct svc *s, struct w_def *d, const char *path, char **why, int *have_type, char **type)
{
    char *text = readfile(path);
    if (!text) { *why = w_fmt("%s: %s", path, strerror(errno)); return -1; }
    /* join continuation lines */
    for (char *p = text; *p; p++) if (p[0] == '\\' && p[1] == '\n') { p[0] = ' '; p[1] = ' '; }
    char sect[64] = "";
    char *save = 0;
    for (char *l = strtok_r(text, "\n", &save); l; l = strtok_r(0, "\n", &save)) {
        char *x = w_trim(l);
        if (!*x || *x == '#' || *x == ';') continue;
        if (*x == '[') { char *e = strchr(x, ']'); if (e) { *e = 0; snprintf(sect, sizeof sect, "%s", x + 1); } continue; }
        char *eq = strchr(x, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = w_trim(x), *raw = w_trim(eq + 1);
        char *v = sd_spec(s, raw);
        if (!strcmp(sect, "Unit")) {
            if (!strcmp(k, "Description")) setstr(&d->desc, v);
            else if (!strcmp(k, "Requires") || !strcmp(k, "Requisite") || !strcmp(k, "BindsTo")) sv_words(&d->need, v);
            else if (!strcmp(k, "Wants")) sv_words(&d->want, v);
            else if (!strcmp(k, "After")) sv_words(&d->after, v);
            else if (!strcmp(k, "Before")) sv_words(&d->before, v);
        } else if (!strcmp(sect, "Service")) {
            if (!strcmp(k, "Type")) { *have_type = 1; setstr(type, v); }
            else if (!strcmp(k, "ExecStartPre")) sd_exec(&d->pre, v);
            else if (!strcmp(k, "ExecStart")) sd_exec(&d->start, v);
            else if (!strcmp(k, "ExecStartPost")) sd_exec(&d->post, v);
            else if (!strcmp(k, "ExecStop")) sd_exec(&d->stop, v);
            else if (!strcmp(k, "ExecStopPost")) sd_exec(&d->finish, v);
            else if (!strcmp(k, "PIDFile")) setstr(&d->pidfile, *v ? v : 0);
            else if (!strcmp(k, "User")) setstr(&d->user, *v ? v : 0);
            else if (!strcmp(k, "Group")) setstr(&d->group, *v ? v : 0);
            else if (!strcmp(k, "WorkingDirectory")) {
                d->workdir_opt = *v == '-';
                setstr(&d->workdir, *v ? v + (*v == '-') : 0);
            }
            else if (!strcmp(k, "Environment")) {
                if (!*v) sv_free(&d->env);
                strv t = {0}; split_cmd(v, 0, &t);
                for (int i = 0; i < t.n; i++) if (strchr(t.v[i], '=')) env_set(&d->env, t.v[i]);
                sv_free(&t);
            }
            else if (!strcmp(k, "EnvironmentFile")) { if (!*v) sv_free(&d->envfile); else sv_add(&d->envfile, v); }
            else if (!strcmp(k, "Restart")) {
                d->restart = !strcmp(v, "always") ? RS_ALWAYS : !strcmp(v, "on-failure") ? RS_FAIL :
                             !strcmp(v, "on-abnormal") || !strcmp(v, "on-abort") || !strcmp(v, "on-watchdog") ? RS_ABNORMAL :
                             !strcmp(v, "on-success") ? RS_SUCCESS : RS_NO;
            }
            else if (!strcmp(k, "RestartSec")) d->restart_ms = parse_span(v, 1000);
            else if (!strcmp(k, "TimeoutStopSec")) d->stop_ms = parse_span(v, 1000);
            else if (!strcmp(k, "TimeoutStartSec")) d->start_ms = parse_span(v, 1000);
            else if (!strcmp(k, "TimeoutSec")) d->stop_ms = d->start_ms = parse_span(v, 1000);
            else if (!strcmp(k, "KillSignal")) d->killsig = parse_signal(v, SIGTERM);
            else if (!strcmp(k, "KillMode")) d->killgroup = strcmp(v, "process") && strcmp(v, "none");
            else if (!strcmp(k, "RemainAfterExit")) d->remain = w_yes(v);
            else if (!strcmp(k, "StandardOutput") || !strcmp(k, "StandardError")) {
                if (!strncmp(v, "file:", 5) || !strncmp(v, "append:", 7)) setstr(&d->logfile, strchr(v, ':') + 1);
                else if (!strcmp(v, "tty") && !d->tty) { d->console = 1; setstr(&d->tty, "/dev/console"); }
            }
            else if (!strcmp(k, "StandardInput")) { if (!strncmp(v, "tty", 3)) { d->console = 1; if (!d->tty) setstr(&d->tty, "/dev/console"); } }
            else if (!strcmp(k, "TTYPath")) setstr(&d->tty, v);
        }
        free(v);
    }
    free(text);
    return 0;
}

static int parse_systemd(struct svc *s, struct w_def *d, char **why)
{
    int have_type = 0; char *type = 0;
    d->restart = RS_NO; d->stop_ms = 90000;
    if (sd_file(s, d, d->path, why, &have_type, &type)) return -1;
    /* drop-ins: <unit>.d/NAME.conf in every unit directory, by file name */
    const char *base = strrchr(d->path, '/') + 1;
    strv conf = {0}, paths = {0};
    for (int i = 0; sd_dirs[i]; i++) {
        char *dd = rp("%s/%s.d", sd_dirs[i], base); strv l = {0};
        listdir(dd, &l);
        if (strchr(s->name, '@') && strcmp(base, s->name)) {   /* an instance also reads the template's drop-ins */
            char *d2 = rp("%s/%s.service.d", sd_dirs[i], s->name); listdir(d2, &l);
            free(d2);
        }
        for (int j = 0; j < l.n; j++) {
            size_t n = strlen(l.v[j]);
            if (n < 6 || strcmp(l.v[j] + n - 5, ".conf") || sv_has(&conf, l.v[j])) continue;
            sv_add(&conf, l.v[j]);
            char *p = w_fmt("%s/%s", dd, l.v[j]);
            if (!isreg(p)) { free(p); p = rp("%s/%s.service.d/%s", sd_dirs[i], s->name, l.v[j]); }
            sv_add(&paths, p); free(p);
        }
        sv_free(&l); free(dd);
    }
    /* sort drop-ins by name, keeping their paths alongside */
    for (int i = 1; i < conf.n; i++)
        for (int j = i; j > 0 && strcmp(conf.v[j - 1], conf.v[j]) > 0; j--) {
            char *t = conf.v[j]; conf.v[j] = conf.v[j - 1]; conf.v[j - 1] = t;
            t = paths.v[j]; paths.v[j] = paths.v[j - 1]; paths.v[j - 1] = t;
        }
    for (int i = 0; i < paths.n; i++) if (sd_file(s, d, paths.v[i], why, &have_type, &type)) { sv_free(&conf); sv_free(&paths); free(type); return -1; }
    sv_free(&conf); sv_free(&paths);
    const char *t = have_type && type ? type : (d->start.n ? "simple" : "oneshot");
    if (!strcmp(t, "simple") || !strcmp(t, "exec") || !strcmp(t, "notify") || !strcmp(t, "notify-reload") || !strcmp(t, "dbus") || !strcmp(t, "idle")) d->kind = K_PROCESS;
    else if (!strcmp(t, "forking")) d->kind = K_FORKING;
    else if (!strcmp(t, "oneshot")) { d->kind = K_ONESHOT; if (!have_type || !d->start_ms) d->start_ms = 0; }
    else { *why = w_fmt("%s: unknown Type=%s", d->path, t); free(type); return -1; }
    free(type);
    if (d->kind != K_ONESHOT && d->start.n != 1) { *why = w_fmt("%s: needs exactly one ExecStart= for Type=%s", d->path, kindname[d->kind]); return -1; }
    /* drop names of units that are not services, keep .service names bare */
    strv *ls[] = { &d->need, &d->want, &d->after, &d->before, 0 };
    for (int i = 0; ls[i]; i++) {
        strv n = {0};
        for (int j = 0; j < ls[i]->n; j++) {
            if (is_unit_other(ls[i]->v[j])) continue;
            char *b = strip_service(ls[i]->v[j]); sv_uadd(&n, b); free(b);
        }
        sv_free(ls[i]); *ls[i] = n;
    }
    return 0;
}

/* ---------------------------------------------------------------- loading */

static struct svc *find(const char *name)
{
    for (int i = 0; i < nS; i++) if (!strcmp(S[i]->name, name)) return S[i];
    return 0;
}
static struct svc *resolve(const char *name)   /* a loaded service by name or by what it provides */
{
    char *n = strip_service(name);
    struct svc *s = find(n);
    if (!s) for (int i = 0; i < nS && !s; i++) if (sv_has(&S[i]->d.provide, n)) s = S[i];
    free(n);
    return s;
}
static int active(struct svc *s) { return s->state != S_STOPPED && s->state != S_FAILED; }
static int up(struct svc *s) { return s->state == S_RUNNING || s->state == S_DONE; }

static int parse_into(struct svc *s, struct w_def *d, char **why)
{
    char *path = 0;
    def_init(d);
    int f = discover(s->name, &path);
    if (f < 0) { *why = w_fmt("%s: no such service", s->name); return -1; }
    d->w_fmt = f; d->path = path; d->mtime = mtimeof(path);
    switch (f) {
    case F_OPENRC: return parse_openrc(s, d, why);
    case F_RUNIT: return parse_runit(s, d, why);
    case F_DINIT: return parse_dinit(s, d, why);
    default: return parse_systemd(s, d, why);
    }
}

static struct svc *load(const char *name0, char **why)
{
    char *name = strip_service(name0);
    *why = 0;
    if (!validname(name)) { *why = w_fmt("%s: not a service name", name0); free(name); return 0; }
    struct svc *s = find(name);
    if (s && (s->d.w_fmt == F_BUILTIN || active(s) || (mtimeof(s->d.path) == s->d.mtime && s->d.mtime))) { free(name); return s; }
    struct svc tmp = {0}; tmp.name = name;
    struct w_def d;
    if (parse_into(&tmp, &d, why)) { def_free(&d); free(name); return s; }
    if (s) { def_free(&s->d); s->d = d; free(name); return s; }
    s = w_xcalloc(sizeof *s); s->name = name; s->d = d; s->lfd[0] = s->lfd[1] = -1;
    S = w_xrealloc(S, (nS + 1) * sizeof *S); S[nS++] = s;
    return s;
}

static int enabled(const char *name)
{
    char *p = rp("/etc/winchester/enabled/%s", name); struct stat st;
    int r = lstat(p, &st) == 0;
    free(p);
    return r;
}

/* ---------------------------------------------------------------- running things */

/* find and set the groups of a user: /etc/group's member lists */
static int user_groups(const char *user, gid_t base, gid_t *out, int max)
{
    int n = 0; out[n++] = base;
    char *t = readfile("/etc/group");
    if (!t) return n;
    for (char *l = strtok(t, "\n"); l && n < max; l = strtok(0, "\n")) {
        char *f[4] = {0}; int i = 0;
        for (char *p = l; i < 4; i++) { f[i] = p; p = strchr(p, ':'); if (!p) break; *p++ = 0; }
        if (i < 3 || !f[3]) continue;
        for (char *m = f[3]; *m; ) {
            char *c = strchr(m, ','); size_t ml = c ? (size_t)(c - m) : strlen(m);
            if (ml == strlen(user) && !strncmp(m, user, ml)) { gid_t g = (gid_t)atoi(f[2]); if (g != base) out[n++] = g; break; }
            if (!c) break;
            m = c + 1;
        }
    }
    free(t);
    return n;
}

static int become(const char *user, const char *group, strv *env)
{
    uid_t uid; gid_t gid; const char *home = "/", *shell = "/bin/sh", *uname = user;
    struct passwd *pw = getpwnam(user);
    if (pw) { uid = pw->pw_uid; gid = pw->pw_gid; home = pw->pw_dir; shell = pw->pw_shell; uname = pw->pw_name; }
    else if (*user >= '0' && *user <= '9') { uid = atoi(user); gid = uid; }
    else { errno = ENOENT; return -1; }
    if (group) {
        struct group *gr = getgrnam(group);
        if (gr) gid = gr->gr_gid;
        else if (*group >= '0' && *group <= '9') gid = atoi(group);
        else { errno = ENOENT; return -1; }
    }
    if (env) {
        char *t;
        t = w_fmt("HOME=%s", home); env_set(env, t); free(t);
        t = w_fmt("USER=%s", uname); env_set(env, t); free(t);
        t = w_fmt("LOGNAME=%s", uname); env_set(env, t); free(t);
        t = w_fmt("SHELL=%s", shell && *shell ? shell : "/bin/sh"); env_set(env, t); free(t);
    }
    if ((uid_t)getuid() == uid && getgid() == gid && geteuid() == uid) return 0;
    gid_t gl[64]; int ng = user_groups(uname, gid, gl, 64);
    if (setgroups(ng, gl) < 0 && errno != EPERM) return -1;
    if (setresgid(gid, gid, gid) < 0 || setresuid(uid, uid, uid) < 0) return -1;
    return 0;
}

static void build_env(struct svc *s, strv *e, int *bad)
{
    *bad = 0;
    for (char **p = environ; p && *p; p++) {
        if (!strncmp(*p, "WINCHESTER_", 11) && strncmp(*p, "WINCHESTER_SOCK=", 16)) continue;
        sv_add(e, *p);
    }
    if (!env_get(e, "PATH")) env_set(e, "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin");
    for (int i = 0; i < s->d.envfile.n; i++) {
        const char *f = s->d.envfile.v[i]; int opt = *f == '-';
        if (env_file(e, f + opt) < 0 && !opt) { *bad = 1; svclog(s, "environment file %s: %s", f, strerror(errno)); }
    }
    for (int i = 0; i < s->d.env.n; i++) env_set(e, s->d.env.v[i]);
    if (s->pid) { char *t = w_fmt("MAINPID=%d", (int)s->pid); env_set(e, t); free(t); }
}

#define ROLE_AUX 0
#define ROLE_MAIN 1
#define ROLE_LOG 2

/* fork and exec one command of a service. returns the pid, or -1 when it could not even be run */
static pid_t spawn_cmd(struct svc *s, struct w_cmd *c, int role, char **extra)
{
    strv env = {0}, argv = {0}; int bad;
    build_env(s, &env, &bad);
    if (bad) { sv_free(&env); return -1; }
    if (c->fl & CF_RCFN) {
        sv_add(&argv, SH); sv_add(&argv, "-c"); sv_add(&argv, RC_PRELUDE); sv_add(&argv, "winchester-rc");
        sv_add(&argv, s->name); sv_add(&argv, s->d.path); sv_add(&argv, c->line); sv_add(&argv, R);
    } else if (c->fl & CF_EXEC) {
        sv_add(&argv, c->line);
        for (int i = 0; extra && extra[i]; i++) sv_add(&argv, extra[i]);
    } else {
        split_cmd(c->line, (c->fl & CF_NOENV) ? 0 : &env, &argv);
        if (!argv.n) { svclog(s, "empty command"); sv_free(&env); return -1; }
    }
    const char *file = argv.v[0]; char **av = argv.v;
    if ((c->fl & CF_ARGV0) && argv.n > 1) av = argv.v + 1;
    int out = -1, in = -1;
    if (role == ROLE_LOG) { in = s->lfd[0]; out = openlog_fd(s); }
    else {
        out = openlog_fd(s);
        if (role == ROLE_MAIN && s->lfd[1] >= 0) in = -2;   /* runit: stdout into log/run */
    }
    int ep[2];
    if (pipe2(ep, O_CLOEXEC) < 0) { close(out); sv_free(&env); sv_free(&argv); return -1; }
    pid_t p = fork();
    if (p < 0) { close(ep[0]); close(ep[1]); close(out); sv_free(&env); sv_free(&argv); return -1; }
    if (!p) {
        sigset_t m; sigemptyset(&m);
        for (int i = 1; i < 65; i++) { if (i == SIGKILL || i == SIGSTOP) continue; signal(i, SIG_DFL); }
        sigprocmask(SIG_SETMASK, &m, 0);
        setsid();
        int e = 0;
        if (s->d.console && role != ROLE_LOG) {
            int t = open(s->d.tty ? s->d.tty : "/dev/console", O_RDWR);
            if (t >= 0) { ioctl(t, TIOCSCTTY, 0); dup2(t, 0); dup2(t, 1); dup2(t, 2); if (t > 2) close(t); }
            else e = errno;
        } else {
            int nul = open("/dev/null", O_RDWR);
            dup2(in >= 0 ? in : nul, 0);
            dup2(in == -2 ? s->lfd[1] : out, 1);
            dup2(out, 2);
            if (nul > 2) close(nul);
        }
        if (!e && s->d.workdir) {
            const char *w = s->d.workdir;
            if (!strcmp(w, "~")) w = env_get(&env, "HOME") ? env_get(&env, "HOME") : "/";
            if (chdir(w) < 0 && !s->d.workdir_opt) e = errno;
        } else if (!e) chdir("/");
        if (!e && s->d.user && !(c->fl & CF_ROOT) && become(s->d.user, s->d.group, &env) < 0) e = errno ? errno : EPERM;
        else if (!e && !s->d.user && s->d.group && !(c->fl & CF_ROOT)) {
            struct group *gr = getgrnam(s->d.group);
            if (!gr || setresgid(gr->gr_gid, gr->gr_gid, gr->gr_gid) < 0) e = gr ? errno : ENOENT;
        }
        if (!e) {
            environ = env.v;
            execvp(file, av);
            e = errno;
        }
        write(ep[1], &e, sizeof e);
        _exit(127);
    }
    close(ep[1]); close(out);
    int e = 0; ssize_t r;
    while ((r = read(ep[0], &e, sizeof e)) < 0 && errno == EINTR) ;
    close(ep[0]);
    if (r == (ssize_t)sizeof e) {
        int st; while (waitpid(p, &st, 0) < 0 && errno == EINTR) ;
        svclog(s, "cannot run %s: %s", c->line, strerror(e));
        sv_free(&env); sv_free(&argv);
        errno = e;
        return -1;
    }
    sv_free(&env); sv_free(&argv);
    return p;
}

static void spawn_log(struct svc *s)
{
    if (!s->d.logrun || s->lpid) return;
    if (s->lfd[0] < 0 && pipe2(s->lfd, O_CLOEXEC) < 0) return;
    char *old = s->d.workdir; char *ld = w_fmt("%s/log", s->d.dir);
    s->d.workdir = ld;
    struct w_cmd c = { s->d.logrun, CF_EXEC };
    pid_t p = spawn_cmd(s, &c, ROLE_LOG, 0);
    s->d.workdir = old; free(ld);
    if (p > 0) s->lpid = p;
}
static void stop_log(struct svc *s)
{
    if (s->lfd[1] >= 0) { close(s->lfd[1]); s->lfd[1] = -1; }
    if (s->lfd[0] >= 0) { close(s->lfd[0]); s->lfd[0] = -1; }
    if (s->lpid > 0) { kill(s->lpid, SIGTERM); kill(s->lpid, SIGCONT); }
}

static int parent_of(pid_t p)
{
    char *f = w_fmt("/proc/%d/stat", (int)p), *t = readfile(f); free(f);
    if (!t) return -1;
    char *e = strrchr(t, ')'); int pp = -1;
    if (e && e[1] == ' ' && e[2] && e[3] == ' ') pp = atoi(e + 4);
    free(t);
    return pp;
}
static pid_t read_pidfile(const char *path)
{
    char *t = readfile(path);
    if (!t) return 0;
    pid_t p = (pid_t)atoi(w_trim(t)); free(t);
    return p > 1 ? p : 0;
}
static int claimed(pid_t p)
{
    for (int i = 0; i < nS; i++) if (S[i]->pid == p || S[i]->apid == p || S[i]->lpid == p) return 1;
    return 0;
}
static pid_t guess_child(void)   /* a forked daemon with no pid file: the newest orphan handed to us */
{
    DIR *d = opendir("/proc"); struct dirent *e; pid_t best = 0;
    if (!d) return 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        pid_t p = atoi(e->d_name);
        if (p == mypid || claimed(p)) continue;
        if (parent_of(p) == mypid && p > best) best = p;
    }
    closedir(d);
    return best;
}

static void sig_main(struct svc *s, int sig)
{
    if (s->pid <= 1 || s->pid == mypid) return;
    if (s->d.killgroup && s->pgid > 1 && s->pgid != mypgid) killpg(s->pgid, sig); else kill(s->pid, sig);
    if (sig != SIGKILL && sig != SIGCONT) {
        if (s->d.killgroup && s->pgid > 1 && s->pgid != mypgid) killpg(s->pgid, SIGCONT); else kill(s->pid, SIGCONT);
    }
}
static void kill_aux(struct svc *s)
{
    if (s->apid > 1) { killpg(s->apid, SIGKILL); kill(s->apid, SIGKILL); }
    s->apid = 0;   /* its exit is reaped as nobody's */
}

/* ---------------------------------------------------------------- the state machine */

static void w_step(struct svc *s);
static void stop_step(struct svc *s);
static void finish_step(struct svc *s);
static int dirty;

static void describe(int st, char *out, size_t cap)
{
    if (WIFEXITED(st)) snprintf(out, cap, "exited with status %d", WEXITSTATUS(st));
    else if (WIFSIGNALED(st)) snprintf(out, cap, "killed by signal %d", WTERMSIG(st));
    else snprintf(out, cap, "ended (%#x)", st);
}

static void decide_restart(struct svc *s, int st)
{
    int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0, sig = WIFSIGNALED(st), r = 0;
    if (s->want && !shutting) switch (s->d.restart) {
        case RS_ALWAYS: r = 1; break;
        case RS_FAIL: r = !ok; break;
        case RS_ABNORMAL: r = sig; break;
        case RS_SUCCESS: r = ok; break;
    }
    if (r && s->d.limit_n > 0) {
        int n = 0;
        for (int i = 0; i < s->nhist; i++) if (!s->d.limit_ms || w_now - s->hist[i] < s->d.limit_ms) n++;
        if (n >= s->d.limit_n && n >= 1) {
            r = 0; free(s->err); s->err = w_fmt("restarting too fast (%d times in %lds)", n, s->d.limit_ms / 1000);
            svclog(s, "%s, giving up", s->err);
            s->state = S_FAILED; s->want = 0; s->queued = 0; dirty = 1;
            return;
        }
    }
    if (r) {
        if (s->nhist == (int)(sizeof s->hist / sizeof *s->hist)) { memmove(s->hist, s->hist + 1, sizeof s->hist - sizeof *s->hist); s->nhist--; }
        s->hist[s->nhist++] = w_now;
        long delay = s->d.restart_ms;
        if (s->d.w_fmt == F_RUNIT) delay = w_now - s->since < 1000 ? 1000 : 0;
        s->state = S_WAITING; s->next_try = w_now + delay; s->restarts++;
        svclog(s, "restarting in %ldms", delay);
    } else {
        s->state = ok && !s->err ? S_STOPPED : S_FAILED;
        if (s->state == S_FAILED && !s->err) { char t[64]; describe(st, t, sizeof t); s->err = w_xstrdup(t); }
        s->queued = 0;
    }
    dirty = 1;
}

static void stopped_now(struct svc *s)
{
    s->phase = P_NONE; s->deadline = 0; s->pid = 0; s->foreign = 0;
    if (s->crash) { s->crash = 0; decide_restart(s, s->laststatus); }
    else { s->state = S_STOPPED; svclog(s, "stopped"); }
    if (s->state != S_WAITING) stop_log(s);
    dirty = 1;
}

static void start_svc(struct svc *s)
{
    free(s->err); s->err = 0;
    s->state = S_STARTING; s->phase = P_PRE; s->pi = 0; s->since = w_now; s->crash = 0; s->killed = 0;
    s->deadline = s->d.start_ms ? w_now + s->d.start_ms : 0;
    svclog(s, "starting (%s %s)", fmtname[s->d.w_fmt], kindname[s->d.kind]);
    spawn_log(s);
    dirty = 1;
    w_step(s);
}

static void start_failed(struct svc *s, const char *why, int st)
{
    kill_aux(s);
    if (s->pid > 1) { sig_main(s, SIGKILL); s->pid = 0; }
    free(s->err); s->err = w_xstrdup(why);
    svclog(s, "start failed: %s", why);
    s->laststatus = st; s->crash = 1; s->state = S_STOPPING;
    s->phase = P_FINISH; s->pi = 0;
    finish_step(s);
}

/* run one helper command as the service's aux process: 1 running, 0 failed but ignored, -1 failed */
static int runstep(struct svc *s, struct w_cmd *c, char **extra)
{
    pid_t p = spawn_cmd(s, c, ROLE_AUX, extra);
    if (p > 0) { s->apid = p; return 1; }
    return (c->fl & CF_IGN) ? 0 : -1;
}

static void track_pid(struct svc *s)
{
    pid_t p = 0;
    if (s->d.pidfile) {
        for (int i = 0; i < 20 && !(p = read_pidfile(s->d.pidfile)); i++) { struct timespec ts = {0, 25000000}; nanosleep(&ts, 0); }
    }
    if (!p && s->d.w_fmt == F_OPENRC) { char *f = rp("/run/winchester/state/%s/pid", s->name); p = read_pidfile(f); unlink(f); free(f); }
    if (!p) p = guess_child();
    if (p > 1 && p != mypid && kill(p, 0) == 0) {
        s->pid = p;
        s->pgid = (pid_t)w_getpgid(p);
        if (s->pgid <= 1 || s->pgid == mypgid) s->pgid = 0;
        s->foreign = parent_of(p) != mypid;
        svclog(s, "main process %d", (int)p);
    }
}

static void w_step(struct svc *s)
{
    for (;;) switch (s->phase) {
    case P_PRE:
        if (s->pi < s->d.pre.n) {
            int r = runstep(s, &s->d.pre.c[s->pi], 0);
            if (r == 1) return;
            if (r < 0) { start_failed(s, "start-pre command could not run", 127 << 8); return; }
            s->pi++; continue;
        }
        s->phase = P_START; s->pi = 0; continue;
    case P_START:
        if (s->d.kind == K_PROCESS) {
            pid_t p = spawn_cmd(s, &s->d.start.c[0], ROLE_MAIN, 0);
            if (p < 0) { char *w = w_fmt("cannot run %s: %s", s->d.start.c[0].line, strerror(errno)); start_failed(s, w, 127 << 8); free(w); return; }
            s->pid = p; s->pgid = p; s->state = S_RUNNING; s->since = w_now; s->deadline = 0;
            svclog(s, "running, pid %d", (int)p);
            s->phase = P_POST; s->pi = 0; dirty = 1; continue;
        }
        if (s->d.kind != K_INTERNAL && s->pi < s->d.start.n) {
            int r = runstep(s, &s->d.start.c[s->pi], 0);
            if (r == 1) return;
            if (r < 0) { start_failed(s, "start command could not run", 127 << 8); return; }
            s->pi++; continue;
        }
        if (s->d.kind == K_FORKING || s->d.kind == K_SCRIPTED) track_pid(s);
        if (s->d.kind == K_FORKING && !s->pid && s->d.pidfile) { start_failed(s, "no main process (pid file empty or stale)", 1 << 8); return; }
        s->state = s->d.kind == K_ONESHOT ? S_DONE : S_RUNNING; s->since = w_now; s->deadline = 0;
        svclog(s, "%s", s->state == S_DONE ? "done" : "running");
        s->phase = P_POST; s->pi = 0; dirty = 1; continue;
    case P_POST:
        if (s->pi < s->d.post.n) {
            int r = runstep(s, &s->d.post.c[s->pi], 0);
            if (r == 1) return;
            if (r < 0) { start_failed(s, "start-post command could not run", 127 << 8); return; }
            s->pi++; continue;
        }
        s->phase = P_NONE; return;
    default:
        return;
    }
}

static void stop_svc(struct svc *s)
{
    s->stopq = 0;
    if (s->state == S_STOPPED || s->state == S_FAILED) return;
    if (s->state == S_WAITING) { s->state = S_STOPPED; stop_log(s); svclog(s, "stopped"); dirty = 1; return; }
    if (s->state == S_STOPPING) return;
    int was_done = s->state == S_DONE;
    s->state = S_STOPPING; s->crash = 0; dirty = 1;
    svclog(s, "stopping");
    kill_aux(s);
    if (was_done && !s->d.remain) { stopped_now(s); return; }
    s->phase = P_STOP; s->pi = 0; s->deadline = s->d.stop_ms ? w_now + s->d.stop_ms : 0;
    stop_step(s);
}

static void stop_step(struct svc *s)
{
    while (s->pi < s->d.stop.n) {
        if (runstep(s, &s->d.stop.c[s->pi], 0) == 1) return;
        s->pi++;
    }
    if (s->pid > 1) {
        s->phase = P_KILL; s->killed = 0;
        sig_main(s, s->d.killsig);
        s->deadline = w_now + (s->d.stop_ms ? s->d.stop_ms : 10000);
        return;
    }
    s->phase = P_FINISH; s->pi = 0;
    finish_step(s);
}

static void finish_step(struct svc *s)
{
    while (s->pi < s->d.finish.n) {
        char a[16], b[16]; char *extra[3] = { a, b, 0 };
        int st = s->laststatus;
        snprintf(a, sizeof a, "%d", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
        snprintf(b, sizeof b, "%d", WIFSIGNALED(st) ? WTERMSIG(st) : 0);
        if (runstep(s, &s->d.finish.c[s->pi], extra) == 1) { s->deadline = w_now + 10000; return; }
        s->pi++;
    }
    stopped_now(s);
}

static void main_exit(struct svc *s, int st)
{
    char t[64]; describe(st, t, sizeof t);
    svclog(s, "process %d %s", (int)s->pid, t);
    s->pid = 0; s->laststatus = st; s->foreign = 0; dirty = 1;
    if (s->state == S_STOPPING) {
        if (s->phase == P_KILL) { s->phase = P_FINISH; s->pi = 0; s->deadline = 0; finish_step(s); }
        return;   /* P_STOP: the stop command is still running; it finishes the job */
    }
    /* it died on its own */
    kill_aux(s);
    s->crash = 1; s->state = S_STOPPING; s->phase = P_FINISH; s->pi = 0; s->deadline = 0;
    finish_step(s);
}

static void aux_exit(struct svc *s, int st)
{
    s->apid = 0; dirty = 1;
    int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    struct w_cmd *c = 0;
    switch (s->phase) {
    case P_PRE: c = &s->d.pre.c[s->pi]; break;
    case P_START: c = &s->d.start.c[s->pi]; break;
    case P_POST: c = &s->d.post.c[s->pi]; break;
    case P_STOP: s->pi++; stop_step(s); return;
    case P_FINISH: s->pi++; finish_step(s); return;
    default: return;
    }
    if (!ok && !(c->fl & CF_IGN)) {
        char t[64], *w; describe(st, t, sizeof t);
        w = w_fmt("%s %s", s->phase == P_PRE ? "start-pre" : s->phase == P_POST ? "start-post" : "start", t);
        start_failed(s, w, st); free(w);
        return;
    }
    s->pi++;
    w_step(s);
}

static void log_exit(struct svc *s, int st)
{
    (void)st;
    s->lpid = 0;
    if (s->state == S_STOPPED || s->state == S_FAILED) { if (s->lfd[0] >= 0) stop_log(s); }
}

static void reaped(pid_t p, int st)
{
    for (int i = 0; i < nS; i++) {
        struct svc *s = S[i];
        if (s->apid == p) { aux_exit(s, st); return; }
        if (s->pid == p) { main_exit(s, st); return; }
        if (s->lpid == p) { log_exit(s, st); return; }
    }
}

/* ---------------------------------------------------------------- dependencies and scheduling */

static int gen;
/* the services s is ordered after: its after list, and everything that says "before s" */
static int orderdeps(struct svc *s, struct svc **out, int max)
{
    int n = 0;
    for (int i = 0; i < s->d.after.n && n < max; i++) {
        struct svc *d = resolve(s->d.after.v[i]);
        if (d && d != s) out[n++] = d;
    }
    for (int i = 0; i < nS && n < max; i++) {
        struct svc *t = S[i];
        if (t == s) continue;
        int hit = sv_has(&t->d.before, s->name);
        for (int j = 0; !hit && j < s->d.provide.n; j++) hit = sv_has(&t->d.before, s->d.provide.v[j]);
        if (hit) out[n++] = t;
    }
    return n;
}
static int rankn;
static void visit(struct svc *s)
{
    if (s->vis == gen * 2 + 1) return;
    if (s->vis == gen * 2) { svclog(s, "dependency loop: ignoring an ordering edge"); return; }
    s->vis = gen * 2;
    struct svc *d[128]; int n = orderdeps(s, d, 128);
    for (int i = 0; i < n; i++) visit(d[i]);
    s->vis = gen * 2 + 1; s->rank = rankn++;
}
static void ranks(void) { gen++; rankn = 0; for (int i = 0; i < nS; i++) visit(S[i]); }

static void fail_dep(struct svc *s, const char *why)
{
    free(s->err); s->err = w_xstrdup(why); s->queued = 0; s->state = S_FAILED; dirty = 1;
    svclog(s, "not started: %s", why);
}

/* pull a service and what it needs into the set that should be up */
static int mark(const char *name, int soft, struct w_buf *msg, int depth)
{
    char *why = 0; struct svc *s = load(name, &why);
    if (!s) {
        if (msg && !soft) bprintf(msg, "%s\n", why ? why : "no such service");
        free(why); return -1;
    }
    free(why);
    if (s->vis == -gen || depth > 64) return up(s) || s->queued || s->state == S_STARTING ? 0 : 0;
    s->vis = -gen;
    s->want = 1; dirty = 1;
    if (s->state == S_WAITING) { s->state = S_STOPPED; }
    if (s->state == S_STOPPED || s->state == S_FAILED || s->state == S_STOPPING) s->queued = 1;
    for (int i = 0; i < s->d.need.n; i++) {
        const char *n = s->d.need.v[i];
        if (resolve(n) && resolve(n) != s) { mark(resolve(n)->name, 0, msg, depth + 1); continue; }
        char *p = 0; char *b = strip_service(n); int f = discover(b, &p); free(p); free(b);
        if (f < 0) {
            /* no such service: OpenRC's needs are often virtual (net, logger) with no provider chambered */
            int virt = s->d.w_fmt == F_OPENRC;
            for (int j = 0; virt && j < nS; j++) if (sv_has(&S[j]->d.provide, n)) virt = 0;
            if (virt) { svclog(s, "needs '%s', which nothing provides: going on without it", n); continue; }
            char *w = w_fmt("needs '%s', which does not exist", n);
            if (msg) bprintf(msg, "%s: %s\n", s->name, w);
            fail_dep(s, w); free(w);
            return -1;
        }
        if (mark(n, 0, msg, depth + 1) < 0) { char *w = w_fmt("dependency '%s' cannot start", n); fail_dep(s, w); free(w); return -1; }
    }
    for (int i = 0; i < s->d.want.n; i++) {
        struct svc *d = resolve(s->d.want.v[i]);
        if (d != s) mark(d ? d->name : s->d.want.v[i], 1, 0, depth + 1);
    }
    for (int i = 0; i < s->d.use.n; i++) {
        struct svc *d = resolve(s->d.use.v[i]);
        if (d == s) continue;
        if ((d && d->want) || enabled(s->d.use.v[i])) mark(d ? d->name : s->d.use.v[i], 1, 0, depth + 1);
    }
    return 0;
}

static int fire(const char *name, struct w_buf *msg)
{
    gen++;
    int r = mark(name, 0, msg, 0);
    gen++;
    return r;
}

/* stop a service, and what needs it first */
static void cease(struct svc *s, int cascade)
{
    s->want = 0; s->queued = 0; dirty = 1;
    if (s->state == S_WAITING) { stop_svc(s); return; }
    if (active(s)) s->stopq = 1;
    if (!cascade) return;
    for (int i = 0; i < nS; i++) {
        struct svc *t = S[i];
        if (t == s || !t->want) continue;
        int hit = 0;
        for (int j = 0; j < t->d.need.n && !hit; j++) hit = resolve(t->d.need.v[j]) == s;
        if (hit) cease(t, 1);
    }
}

static void schedule(void)
{
    for (int round = 0; round < 64; round++) {
        dirty = 0;
        ranks();
        for (int i = 0; i < nS; i++) {
            struct svc *s = S[i];
            if (s->queued && (s->state == S_STOPPED || s->state == S_FAILED)) {
                struct svc *d[128]; int n = orderdeps(s, d, 128), blocked = 0;
                for (int j = 0; j < n; j++)
                    if (d[j]->rank < s->rank && (d[j]->queued || d[j]->state == S_STARTING || d[j]->state == S_WAITING || (d[j]->state == S_STOPPING && d[j]->want))) blocked = 1;
                const char *badneed = 0;
                for (int j = 0; j < s->d.need.n; j++) {
                    struct svc *t = resolve(s->d.need.v[j]);
                    if (t && t != s && !t->queued && !active(t) && t->state != S_DONE) {
                        int ordered = 0;
                        for (int k = 0; k < n; k++) if (d[k] == t) ordered = 1;
                        if (ordered || t->state == S_FAILED) badneed = t->name;
                    }
                }
                if (badneed) { char *w = w_fmt("dependency '%s' %s", badneed, resolve(badneed)->state == S_FAILED ? "failed" : "is not running"); fail_dep(s, w); free(w); continue; }
                if (blocked) continue;
                s->queued = 0;
                start_svc(s);
            }
            if (s->stopq && s->state != S_STOPPING) {
                int blocked = 0;
                for (int j = 0; j < nS && !blocked; j++) {
                    struct svc *t = S[j];
                    if (t == s || t->rank <= s->rank) continue;
                    if (!(t->stopq || t->state == S_STOPPING)) continue;
                    struct svc *d[128]; int n = orderdeps(t, d, 128);
                    for (int k = 0; k < n; k++) if (d[k] == s) blocked = 1;
                }
                if (!blocked) stop_svc(s);
            }
        }
        if (!dirty) break;
    }
}

/* ---------------------------------------------------------------- reports */

static void status_line(struct w_buf *b, struct svc *s, int verbose)
{
    char t[32];
    bprintf(b, "%s: %s", s->name, stname[s->state]);
    if (s->pid > 0) bprintf(b, ", pid %d", (int)s->pid);
    if (up(s)) { dur(w_now - s->since, t, sizeof t); bprintf(b, ", up %s", t); }
    if (s->state == S_WAITING) { dur(s->next_try - w_now + 999, t, sizeof t); bprintf(b, " in %s", t); }
    if (s->restarts) bprintf(b, ", %d restart%s", s->restarts, s->restarts == 1 ? "" : "s");
    if (s->err && (s->state == S_FAILED || s->state == S_WAITING)) bprintf(b, " (%s)", s->err);
    bprintf(b, "\n");
    if (!verbose) return;
    if (s->d.desc) bprintf(b, "  %s\n", s->d.desc);
    bprintf(b, "  %s %s, %s\n", fmtname[s->d.w_fmt], kindname[s->d.kind], s->d.path ? s->d.path : "built in");
    char *lp = logpath(s); bprintf(b, "  log %s\n", lp); free(lp);
    if (enabled(s->name)) bprintf(b, "  chambered\n");
}

static void show_def(struct w_buf *b, struct svc *s)
{
    struct w_def *d = &s->d;
    bprintf(b, "name      %s\nformat    %s\nfile      %s\ntype      %s\n", s->name, fmtname[d->w_fmt], d->path, kindname[d->kind]);
    if (d->desc) bprintf(b, "desc      %s\n", d->desc);
    struct { const char *k; strv *l; } ls[] = { {"need", &d->need}, {"want", &d->want}, {"use", &d->use}, {"after", &d->after}, {"before", &d->before}, {"provide", &d->provide}, {"env", &d->env}, {"envfile", &d->envfile}, {0, 0} };
    for (int i = 0; ls[i].k; i++) if (ls[i].l->n) {
        bprintf(b, "%-9s", ls[i].k);
        for (int j = 0; j < ls[i].l->n; j++) bprintf(b, " %s", ls[i].l->v[j]);
        bprintf(b, "\n");
    }
    struct { const char *k; cmdv *l; } cs[] = { {"pre", &d->pre}, {"start", &d->start}, {"post", &d->post}, {"stop", &d->stop}, {"finish", &d->finish}, {0, 0} };
    for (int i = 0; cs[i].k; i++) for (int j = 0; j < cs[i].l->n; j++) {
        int f = cs[i].l->c[j].fl;
        bprintf(b, "%-9s %s%s%s%s\n", cs[i].k, f & CF_RCFN ? "sh: " : "", f & CF_IGN ? "-" : "", f & CF_ROOT && !(f & CF_RCFN) ? "+" : "", cs[i].l->c[j].line);
    }
    if (d->pidfile) bprintf(b, "pidfile   %s\n", d->pidfile);
    if (d->user) bprintf(b, "user      %s%s%s\n", d->user, d->group ? ":" : "", d->group ? d->group : "");
    else if (d->group) bprintf(b, "group     %s\n", d->group);
    if (d->workdir) bprintf(b, "workdir   %s\n", d->workdir);
    if (d->logrun) bprintf(b, "logger    %s\n", d->logrun);
    char *lp = logpath(s); bprintf(b, "log       %s\n", lp); free(lp);
    bprintf(b, "restart   %s", rsname[d->restart]);
    if (d->restart != RS_NO) {
        if (d->w_fmt == F_RUNIT) bprintf(b, " (1s if it lived under 1s)");
        else bprintf(b, " after %ldms", d->restart_ms);
        if (d->limit_n) bprintf(b, ", at most %d in %lds", d->limit_n, d->limit_ms / 1000);
    }
    bprintf(b, "\n");
    if (d->kind == K_ONESHOT) bprintf(b, "remain    %s\n", d->remain ? "yes" : "no");
    if (d->down) bprintf(b, "down      yes (not started at boot)\n");
    if (d->console) bprintf(b, "console   %s\n", d->tty ? d->tty : "/dev/console");
}

/* ---------------------------------------------------------------- the control socket */

enum { OP_FIRE, OP_CEASE, OP_RESTART, OP_MAGDUMP };
struct waiter { int fd, op, phase, n, code; struct svc *v[64]; struct w_buf out; };
static struct waiter *W[64]; static int nW;
struct conn { int fd; uid_t uid; char b[1024]; int n; };
static struct conn *C[64]; static int nC;
static int lfd = -1, sigp[2];

static void reply(int fd, struct w_buf *b, int code)
{
    bprintf(b, "=%d\n", code);
    fcntl(fd, F_SETFL, 0);
    struct timeval tv = { 2, 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    for (size_t o = 0; o < b->n; ) {
        ssize_t r = write(fd, b->p + o, b->n - o);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        o += r;
    }
    close(fd);
    free(b->p); b->p = 0; b->n = b->cap = 0;
}

static void check_waiters(void)
{
    for (int i = 0; i < nW; i++) {
        struct waiter *w = W[i]; int done = 1;
        for (int j = 0; j < w->n; j++) {
            struct svc *s = w->v[j];
            if (!s) continue;
            if (w->op == OP_FIRE || (w->op == OP_RESTART && w->phase == 1)) {
                if (up(s)) { bprintf(&w->out, "%s: %s\n", s->name, s->state == S_DONE ? "done" : "fired"); w->v[j] = 0; }
                else if (s->state == S_FAILED || s->state == S_WAITING || (s->state == S_STOPPED && !s->queued)) {
                    bprintf(&w->out, "%s: %s%s%s\n", s->name, s->state == S_WAITING ? "crashed, restarting" : "failed",
                            s->err ? ": " : "", s->err ? s->err : "");
                    w->code = 1; w->v[j] = 0;
                } else done = 0;
            } else {
                if ((s->state == S_STOPPED || s->state == S_FAILED) && !s->stopq) {
                    if (w->op == OP_RESTART) { done = 0; continue; }
                    bprintf(&w->out, "%s: ceased\n", s->name); w->v[j] = 0;
                } else done = 0;
            }
        }
        if (w->op == OP_RESTART && w->phase == 0) {
            int all = 1;
            for (int j = 0; j < w->n; j++) if (w->v[j] && !((w->v[j]->state == S_STOPPED || w->v[j]->state == S_FAILED) && !w->v[j]->stopq)) all = 0;
            if (all) {
                w->phase = 1;
                for (int j = 0; j < w->n; j++) if (w->v[j]) {
                    w->v[j]->restarts = 0; w->v[j]->nhist = 0;
                    if (fire(w->v[j]->name, &w->out) < 0) { w->code = 1; w->v[j] = 0; }
                }
                schedule();
                i--; continue;   /* look again: it may be up already */
            }
            continue;
        }
        if (done) {
            reply(w->fd, &w->out, w->code);
            free(w); W[i] = W[--nW]; i--;
        }
    }
}

static void begin_shutdown(int how);

static void handle(struct conn *c, char *line)
{
    struct w_buf out = {0}; int code = 0;
    char *av[70]; int ac = 0;
    for (char *t = strtok(line, " \t\r"); t && ac < 69; t = strtok(0, " \t\r")) av[ac++] = t;
    av[ac] = 0;
    if (!ac) { reply(c->fd, &out, 2); return; }
    const char *w_cmd = av[0];
    int priv = c->uid == 0 || c->uid == (uid_t)getuid();
    int ro = !strcmp(w_cmd, "status") || !strcmp(w_cmd, "list") || !strcmp(w_cmd, "logpath") || !strcmp(w_cmd, "ping");
    if (!priv && !ro) { bprintf(&out, "winchester: %s: permission denied\n", w_cmd); reply(c->fd, &out, 1); return; }
    if (!strcmp(w_cmd, "ping")) { bprintf(&out, "winchester %s, pid %d%s\n", W_VERSION, mypid, pid1 ? " (init)" : subreaper ? " (subreaper)" : ""); reply(c->fd, &out, 0); return; }
    if (!strcmp(w_cmd, "status")) {
        if (ac == 1) { for (int i = 0; i < nS; i++) if (active(S[i]) || S[i]->want || S[i]->state == S_FAILED) status_line(&out, S[i], 0); }
        for (int i = 1; i < ac; i++) {
            char *why = 0; struct svc *s = load(av[i], &why);
            if (!s) { bprintf(&out, "%s\n", why); code = 1; }
            else { status_line(&out, s, 1); if (!up(s)) code = code ? code : 3; }
            free(why);
        }
        reply(c->fd, &out, code); return;
    }
    if (!strcmp(w_cmd, "list")) {
        strv names = {0}, fmts = {0};
        discover_all(&names, &fmts);
        for (int i = 0; i < nS; i++) if (!sv_has(&names, S[i]->name)) { sv_add(&names, S[i]->name); sv_add(&fmts, fmtname[S[i]->d.w_fmt]); }
        for (int i = 0; i < names.n; i++) {
            struct svc *s = find(names.v[i]);
            bprintf(&out, "%-28s %-8s %-10s %s\n", names.v[i], fmts.v[i], s ? stname[s->state] : "stopped", enabled(names.v[i]) ? "chambered" : "");
        }
        sv_free(&names); sv_free(&fmts);
        reply(c->fd, &out, 0); return;
    }
    if (!strcmp(w_cmd, "logpath")) {
        if (ac < 2) { reply(c->fd, &out, 2); return; }
        char *why = 0; struct svc *s = load(av[1], &why);
        if (s) { char *p = logpath(s); bprintf(&out, "%s\n", p); free(p); }
        else { bprintf(&out, "%s\n", why); code = 1; }
        free(why);
        reply(c->fd, &out, code); return;
    }
    if (!strcmp(w_cmd, "reboot") || !strcmp(w_cmd, "poweroff") || !strcmp(w_cmd, "halt") || !strcmp(w_cmd, "exit")) {
        int how = w_cmd[0] == 'r' ? W_RB_AUTOBOOT : w_cmd[0] == 'p' ? W_RB_POWEROFF : W_RB_HALT;
        if (!pid1 && strcmp(w_cmd, "exit")) { bprintf(&out, "winchester: not init here; use 'exit' to stop the supervisor\n"); reply(c->fd, &out, 1); return; }
        bprintf(&out, "winchester: %s\n", pid1 ? w_cmd : "exiting");
        reply(c->fd, &out, 0);
        begin_shutdown(how);
        return;
    }
    int op = !strcmp(w_cmd, "fire") || !strcmp(w_cmd, "start") ? OP_FIRE :
             !strcmp(w_cmd, "cease") || !strcmp(w_cmd, "stop") ? OP_CEASE :
             !strcmp(w_cmd, "reload") || !strcmp(w_cmd, "restart") ? OP_RESTART :
             !strcmp(w_cmd, "magdump") ? OP_MAGDUMP : -1;
    if (op < 0) { bprintf(&out, "winchester: unknown command '%s'\n", w_cmd); reply(c->fd, &out, 2); return; }
    if (ac < 2) { bprintf(&out, "winchester: %s what?\n", w_cmd); reply(c->fd, &out, 2); return; }
    if (shutting) { bprintf(&out, "winchester: shutting down\n"); reply(c->fd, &out, 1); return; }
    struct waiter *w = w_xcalloc(sizeof *w);
    w->fd = c->fd; w->op = op == OP_MAGDUMP ? OP_FIRE : op;
    for (int i = 1; i < ac && w->n < 64; i++) {
        char *why = 0; struct svc *s = load(av[i], &why);
        if (!s) { bprintf(&w->out, "%s\n", why); w->code = 1; free(why); continue; }
        free(why);
        if (op == OP_FIRE) {
            s->restarts = 0; s->nhist = 0;
            if (fire(s->name, &w->out) < 0 && s->state != S_FAILED) { w->code = 1; continue; }
        } else if (op == OP_CEASE) cease(s, 1);
        else if (op == OP_RESTART) { if (active(s)) cease(s, 0); s->want = 1; }
        else {   /* magdump: kill -9 the lot, no stop scripts, and start cold */
            kill_aux(s);
            if (s->pid > 1) { s->d.killgroup = s->d.killgroup; sig_main(s, SIGKILL); }
            if (active(s)) svclog(s, "magdump: killed");
            s->pid = 0; s->phase = P_NONE; s->state = S_STOPPED; s->stopq = 0; s->deadline = 0;
            s->restarts = 0; s->nhist = 0; stop_log(s);
            fire(s->name, &w->out);
        }
        w->v[w->n++] = s;
    }
    W[nW++] = w;
    schedule();
    check_waiters();
}

static int open_socket(void)
{
    struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
    if (strlen(sockpath) >= sizeof a.sun_path) { w_say("socket path too long: %s", sockpath); return -1; }
    strcpy(a.sun_path, sockpath);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0) { close(fd); w_say("another winchester answers on %s", sockpath); return -2; }
    close(fd);
    unlink(sockpath);
    char *d = w_xstrdup(sockpath), *sl = strrchr(d, '/');
    if (sl && sl != d) { *sl = 0; mkdirp(d, 0755); }
    free(d);
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, 16) < 0) {
        w_say("%s: %s", sockpath, strerror(errno)); if (fd >= 0) close(fd); return -1;
    }
    chmod(sockpath, 0666);   /* anyone may ask for status; only root (or our own user) may change things */
    return fd;
}

/* ---------------------------------------------------------------- PID 1 */

static int is_mountpoint(const char *p)
{
    struct stat a, b; char *up = w_fmt("%s/..", p);
    int r = stat(p, &a) == 0 && stat(up, &b) == 0 && (a.st_dev != b.st_dev || a.st_ino == b.st_ino);
    free(up);
    return r;
}
static void mnt(const char *src, const char *dir, const char *type, unsigned long fl, const char *data)
{
    char *p = rp("%s", dir);
    mkdirp(p, 0755);
    if (!is_mountpoint(p) && mount(src, p, type, fl, data) < 0) w_say("mount %s on %s: %s", type, p, strerror(errno));
    free(p);
}

static void run_hook(const char *name, long timeout_ms)
{
    char *p = rp("/etc/winchester/%s", name);
    if (!isreg(p)) { free(p); return; }
    w_say("running %s", p);
    pid_t c = fork();
    if (c == 0) {
        sigset_t m; sigemptyset(&m); sigprocmask(SIG_SETMASK, &m, 0);
        char *av[] = { (char *)SH, p, 0 };
        if (isexec(p)) execve(p, av + 1, environ);
        execve(SH, av, environ);
        _exit(127);
    }
    if (c < 0) { free(p); return; }
    long long end = mono() + timeout_ms;
    for (;;) {
        int st; pid_t r = waitpid(-1, &st, WNOHANG);
        if (r == c) { if (!WIFEXITED(st) || WEXITSTATUS(st)) w_say("%s failed", p); break; }
        if (r > 0) { reaped(r, st); continue; }
        if (r < 0 && errno == ECHILD) break;
        if (timeout_ms && mono() > end) { w_say("%s takes too long, killing it", p); kill(c, SIGKILL); }
        struct timespec ts = {0, 20000000}; nanosleep(&ts, 0);
    }
    free(p);
}

static void set_hostname(void)
{
    char *p = rp("/etc/hostname"), *t = readfile(p), *h = 0;
    free(p);
    if (t) h = w_trim(t);
    else {
        p = rp("/etc/conf.d/hostname"); t = readfile(p); free(p);
        if (t) {
            char *k = strstr(t, "hostname=");
            if (k) { h = k + 9; h[strcspn(h, "\n")] = 0; h = w_trim(h); size_t n = strlen(h); if (n >= 2 && (*h == '"' || *h == '\'')) { h[n - 1] = 0; h++; } }
        }
    }
    if (h && *h) {
        h[strcspn(h, " \t\n")] = 0;
        if (sethostname(h, strlen(h)) < 0) w_say("hostname %s: %s", h, strerror(errno));
    }
    free(t);
}

static void sysctl_apply(void)
{
    const char *dirs[] = { "/usr/lib/sysctl.d", "/lib/sysctl.d", "/run/sysctl.d", "/etc/sysctl.d", 0 };
    strv names = {0}, paths = {0};
    for (int i = 0; dirs[i]; i++) {
        char *d = rp("%s", dirs[i]); strv l = {0}; listdir(d, &l);
        for (int j = 0; j < l.n; j++) {
            size_t n = strlen(l.v[j]);
            if (n < 6 || strcmp(l.v[j] + n - 5, ".conf")) continue;
            char *p = w_fmt("%s/%s", d, l.v[j]); int k;
            for (k = 0; k < names.n; k++) if (!strcmp(names.v[k], l.v[j])) break;
            if (k < names.n) { free(paths.v[k]); paths.v[k] = p; }   /* a later directory overrides */
            else { sv_add(&names, l.v[j]); sv_add(&paths, p); free(p); }
        }
        sv_free(&l); free(d);
    }
    for (int i = 1; i < names.n; i++)
        for (int j = i; j > 0 && strcmp(names.v[j - 1], names.v[j]) > 0; j--) {
            char *t = names.v[j]; names.v[j] = names.v[j - 1]; names.v[j - 1] = t;
            t = paths.v[j]; paths.v[j] = paths.v[j - 1]; paths.v[j - 1] = t;
        }
    char *etc = rp("/etc/sysctl.conf"); sv_add(&paths, etc); free(etc);
    const char *base = getenv("WINCHESTER_SYSCTL");
    char *sys = base ? w_xstrdup(base) : rp("/proc/sys");
    for (int i = 0; i < paths.n; i++) {
        char *t = readfile(paths.v[i]);
        if (!t) continue;
        for (char *l = strtok(t, "\n"); l; l = strtok(0, "\n")) {
            char *x = w_trim(l);
            if (!*x || *x == '#' || *x == ';') continue;
            int quiet = *x == '-'; if (quiet) x++;
            char *eq = strchr(x, '='); if (!eq) continue;
            *eq = 0;
            char *k = w_trim(x), *v = w_trim(eq + 1);
            size_t fs = strcspn(k, "./");
            int slashes = k[fs] == '/';
            char *p = w_fmt("%s/%s", sys, k);
            if (!slashes) for (char *q = p + strlen(sys) + 1; *q; q++) if (*q == '.') *q = '/';
#ifdef __FreeBSD__
            (void)slashes;
            if (noel_sysctl(k, v) < 0 && !quiet) w_say("sysctl %s: %s", k, strerror(errno));
#else
            int fd = open(p, O_WRONLY | O_CLOEXEC);
            if (fd < 0 || write(fd, v, strlen(v)) < 0) { if (!quiet) w_say("sysctl %s: %s", k, strerror(errno)); }
            if (fd >= 0) close(fd);
#endif
            free(p);
        }
        free(t);
    }
    free(sys); sv_free(&names); sv_free(&paths);
}

static int kernel_single(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "single") || !strcmp(argv[i], "-s") || !strcmp(argv[i], "S") || !strcmp(argv[i], "emergency")) return 1;
    char *t = readfile("/proc/cmdline"); int r = 0;
    if (t) { for (char *w = strtok(t, " \n"); w; w = strtok(0, " \n")) if (!strcmp(w, "winchester.rescue") || !strcmp(w, "single")) r = 1; free(t); }
    return r;
}

#ifdef __FreeBSD__
/*
 * Noel's boot: the modules, linprocfs on /proc (winchester reads
 * /proc/PID/stat), and the hardening knobs.
 */
static int root_run(const char *a, const char *b, const char *c, const char *d, const char *e)
{
    pid_t pid = fork();
    int st = 0;
    if (!pid) { sigset_t m; sigemptyset(&m); sigprocmask(SIG_SETMASK, &m, 0); execl(a, a, b, c, d, e, (char *)0); _exit(127); }
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return pid < 0 || !WIFEXITED(st) ? 126 : WEXITSTATUS(st);
}

/* after a power cut / is not clean, and the kernel leaves it read-only until it is. -p does what is safe, from the
 * journal; when that is not enough -y, as nobody could log in to answer. ZFS needs none of it */
static void root_check(void)
{
    struct statfs f;
    const char *how[] = { "-p", "-y" }, *dev = f.f_mntfromname;
    char other[1100];
    int i, r = 0, ext;
    if (statfs("/", &f) < 0) return;
    ext = !strcmp(f.f_fstypename, "ext2fs");
    /* e2fsck will not touch what is mounted, even read-only, and knows it by its name alone */
    if (ext && !strncmp(dev, "/dev/", 5)) { snprintf(other, sizeof other, "/dev//%s", dev + 5); dev = other; }
    if (!ext && strcmp(f.f_fstypename, "ufs")) return;
    for (i = 0; i < 2; i++) {
        r = ext ? root_run("/usr/sbin/e2fsck", how[i], dev, 0, 0) : root_run("/sbin/fsck_ffs", how[i], dev, 0, 0);
        if (ext ? r < 4 : r == 0) break;
        w_say("%s: the check said %d", f.f_mntfromname, r);
    }
    /* what the check wrote is on the disk, and what the kernel read before that is old */
    if (!ext) root_run("/sbin/mount", "-u", "-o", "reload", "/");
    else if (r < 126 && r & 3) { w_say("%s was repaired, starting again", f.f_mntfromname); w_reboot(W_RB_AUTOBOOT); }
}

static void noel_boot(void)
{
    static const char *mods[] = { "fdescfs", "linprocfs", "linsysfs", "acpi_ibm", "if_iwlwifi", 0 };
    static const char *hard[][2] = {
        { "security.bsd.see_other_uids", "0" }, { "security.bsd.see_other_gids", "0" },
        { "security.bsd.see_jail_proc", "0" }, { "security.bsd.unprivileged_read_msgbuf", "0" },
        { "security.bsd.hardlink_check_uid", "1" },
        { "security.bsd.hardlink_check_gid", "1" }, { "kern.randompid", "1" }, { 0, 0 } };
    struct stat st;
    long r;
    int i;

    if (!*R) root_check();
    /* the root as rw: the kernel may have mounted it read-only */
    if (!*R && mount("", "/", "", W_MS_REMOUNT, "") < 0) w_say("remount / rw: %s", strerror(errno));
    /* /etc/winchester/rc-host: /etc/rc runs as a service and does the rest, winchester only needs /proc and /run */
    char *host = rp("/etc/winchester/rc-host");
    r = stat(host, &st);
    free(host);
    if (!r) {
        if ((r = sys1(SYS_kldload, "linprocfs")) < 0 && r != -EEXIST) w_say("kldload linprocfs: %s", strerror((int)-r));
        mnt("linprocfs", "/proc", "linprocfs", W_MS_NOSUID | W_MS_NOEXEC, 0);
        mnt("run", "/run", "tmpfs", W_MS_NOSUID, "mode=0755");
        return;
    }
    for (i = 0; mods[i]; i++)
        if ((r = sys1(SYS_kldload, mods[i])) < 0 && r != -EEXIST && r != -ENOENT)
            w_say("kldload %s: %s", mods[i], strerror((int)-r));
    /* and what /etc/winchester/modules lists, a name a line: i915kms, nvidia-drm, ... */
    char *mf = rp("/etc/winchester/modules"), *list = readfile(mf);
    free(mf);
    for (char *l = list ? strtok(list, "\n") : 0; l; l = strtok(0, "\n")) {
        char *m = w_trim(l);
        if (!*m || *m == '#') continue;
        if ((r = sys1(SYS_kldload, m)) < 0 && r != -EEXIST) w_say("kldload %s: %s", m, strerror((int)-r));
    }
    free(list);
    mnt("linprocfs", "/proc", "linprocfs", W_MS_NOSUID | W_MS_NOEXEC, 0);
    mnt("linsysfs", "/sys", "linsysfs", W_MS_NOSUID | W_MS_NOEXEC, 0);
    mnt("fdescfs", "/dev/fd", "fdescfs", 0, 0);
    mnt("shm", "/dev/shm", "tmpfs", W_MS_NOSUID, "mode=1777");
    mnt("run", "/run", "tmpfs", W_MS_NOSUID, "mode=0755");
    mnt("tmp", "/tmp", "tmpfs", W_MS_NOSUID, "mode=1777");
    if (!*R)
        for (i = 0; hard[i][0]; i++)
            if (noel_sysctl(hard[i][0], hard[i][1]) < 0) w_say("sysctl %s: %s", hard[i][0], strerror(errno));
}
#endif

static void pid1_boot(void)
{
    umask(022);
    /* the usual PATH for the services and the hooks: the kernel gives none, and an initramfs its own (PATH=/bin) */
    setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
    setsid();
#ifdef __FreeBSD__
    if (!*R) {          /* Noel's kernel has devfs on /dev already: the console first, so we see what fails */
        int fd = open("/dev/console", O_WRONLY | O_NOCTTY | O_CLOEXEC), nul = open("/dev/null", O_RDONLY | O_CLOEXEC);
        /* no one reads the console: it can be the VT con owns, and its keys are con's */
        if (nul >= 0) { dup2(nul, 0); close(nul); }
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); close(fd); }
    }
    w_say("winchester %s: Noel: modules and file systems", W_VERSION);
    noel_boot();
#else
    mnt("proc", "/proc", "proc", W_MS_NOSUID | W_MS_NODEV | W_MS_NOEXEC, 0);
    mnt("sysfs", "/sys", "sysfs", W_MS_NOSUID | W_MS_NODEV | W_MS_NOEXEC, 0);
    mnt("dev", "/dev", "devtmpfs", W_MS_NOSUID, "mode=0755");
    mnt("devpts", "/dev/pts", "devpts", W_MS_NOSUID | W_MS_NOEXEC, "gid=5,mode=0620,ptmxmode=000");
    mnt("shm", "/dev/shm", "tmpfs", W_MS_NOSUID | W_MS_NODEV, "mode=1777");
    mnt("run", "/run", "tmpfs", W_MS_NOSUID | W_MS_NODEV, "mode=0755");
    mnt("tmp", "/tmp", "tmpfs", W_MS_NOSUID | W_MS_NODEV, "mode=1777");
    static const char *ln[][2] = { {"/proc/self/fd", "/dev/fd"}, {"/proc/self/fd/0", "/dev/stdin"}, {"/proc/self/fd/1", "/dev/stdout"}, {"/proc/self/fd/2", "/dev/stderr"} };
    for (int i = 0; i < 4; i++) { char *p = rp("%s", ln[i][1]); symlink(ln[i][0], p); free(p); }
#endif
    char *p = rp("/run/lock"); mkdir(p, 01777); chmod(p, 01777); free(p);
#ifndef __FreeBSD__
    if (!*R) {
        int fd = open("/dev/console", O_RDWR | O_NOCTTY | O_CLOEXEC);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); close(fd); }
    }
#endif
#ifndef __FreeBSD__    /* Noel's kernel sends ctrl-alt-del to init as SIGINT already */
    w_reboot(W_RB_CAD_OFF);   /* ctrl-alt-del: SIGINT to us */
#endif
    w_say("winchester %s: booting", W_VERSION);
    set_hostname();
    run_hook("boot", 0);
    sysctl_apply();
}

#ifdef __FreeBSD__
/* Noel lists its mounts with getfsstat; the newest last, so walk back */
static void umount_all(void)
{
    static const char *keep[] = { "devfs", "fdescfs", "linprocfs", "linsysfs", "procfs", "tmpfs", 0 };
    struct statfs *f = w_xcalloc(64 * sizeof *f);
    int n = fail(sys3(SYS_getfsstat, f, 64 * sizeof *f, 2 /* MNT_NOWAIT */));
    for (int i = n - 1; i >= 0; i--) {
        int api = 0;
        for (int k = 0; keep[k]; k++) if (!strcmp(f[i].f_fstypename, keep[k])) api = 1;
        if (api || !strcmp(f[i].f_mntonname, "/")) continue;
        if (*R && strncmp(f[i].f_mntonname, R, strlen(R))) continue;
        if (w_umount_detach(f[i].f_mntonname) < 0) w_say("umount %s failed", f[i].f_mntonname);
    }
    free(f);
}
#else
static void umount_all(void)
{
    char *t = readfile("/proc/self/mounts");
    if (!t) return;
    strv m = {0};
    static const char *keep[] = { "proc", "sysfs", "devtmpfs", "devpts", "tmpfs", "cgroup", "cgroup2", "securityfs", "debugfs", "tracefs", "pstore", "efivarfs", "bpf", "mqueue", "hugetlbfs", "configfs", "fusectl", "binfmt_misc", "autofs", "rootfs", 0 };
    for (char *l = strtok(t, "\n"); l; l = strtok(0, "\n")) {
        char *f[3] = {0}; int i = 0;
        for (char *s = l; i < 3 && s; i++) { f[i] = s; s = strchr(s, ' '); if (s) *s++ = 0; }
        if (i < 3) continue;
        int api = 0;
        for (int k = 0; keep[k]; k++) if (!strcmp(f[2], keep[k])) api = 1;
        if (api || !strcmp(f[1], "/")) continue;
        /* \040 and friends */
        char *o = f[1];
        for (char *s = f[1]; *s; s++) {
            if (s[0] == '\\' && s[1] >= '0' && s[1] <= '7' && s[2] && s[3]) { *o++ = (char)((s[1] - '0') * 64 + (s[2] - '0') * 8 + (s[3] - '0')); s += 3; }
            else *o++ = *s;
        }
        *o = 0;
        if (*R && strncmp(f[1], R, strlen(R))) continue;   /* a test root: only what is under it */
        sv_add(&m, f[1]);
    }
    free(t);
    for (int i = m.n - 1; i >= 0; i--)
        if (w_umount_detach(m.v[i]) < 0) w_say("umount %s failed", m.v[i]);
    sv_free(&m);
}
#endif

static void reap_for(long ms)
{
    long long end = mono() + ms;
    for (;;) {
        int st; pid_t r = waitpid(-1, &st, WNOHANG);
        if (r > 0) continue;
        if (r < 0 && errno == ECHILD) return;
        if (mono() >= end) return;
        struct timespec ts = {0, 20000000}; nanosleep(&ts, 0);
    }
}

static void pid1_final(int how)
{
    run_hook("shutdown", 10000);
    w_say("sending all processes the TERM signal");
    kill(-1, SIGTERM); kill(-1, SIGCONT);
    reap_for(3000);
    w_say("sending all processes the KILL signal");
    kill(-1, SIGKILL);
    reap_for(1000);
#ifdef __FreeBSD__
    /* a disk or a server that no longer answers can hold sync and umount forever: then without them */
    if (!fork()) { struct timespec ts = {60, 0}; nanosleep(&ts, 0); w_say("a file system does not let go, going without it"); w_reboot(how | 0x4 /* RB_NOSYNC */); _exit(1); }
#endif
    sync();
    umount_all();
    /* busy when an upgrade replaced what still runs, us among it: the kernel's own unmount, after us, is forced */
    if (!*R && mount("", "/", "", W_MS_REMOUNT | W_MS_RDONLY, "") < 0 && errno != EBUSY) w_say("remount / read-only: %s", strerror(errno));
    sync();
    w_say("%s", how == W_RB_AUTOBOOT ? "rebooting" : how == W_RB_POWEROFF ? "powering off" : "halting");
    w_reboot(how);
    w_say("reboot: %s", strerror(errno));
    for (;;) pause();   /* PID 1 must not return */
}

static void begin_shutdown(int how)
{
    if (shutting) return;
    shutting = 1; shut_how = how; shut_deadline = mono() + 30000;
    w_say("%s: stopping services", pid1 ? "shutting down" : "exiting");
    for (int i = 0; i < nS; i++) {
        struct svc *s = S[i];
        s->want = 0; s->queued = 0;
        if (s->state == S_WAITING) { s->state = S_STOPPED; stop_log(s); }
        else if (active(s)) s->stopq = 1;
    }
    dirty = 1;
}

static void finish_shutdown(void)
{
    for (int i = 0; i < nS; i++) {   /* whatever would not stop in time */
        struct svc *s = S[i];
        if (s->pid > 1) sig_main(s, SIGKILL);
        if (s->apid > 1) kill_aux(s);
        if (s->lpid > 1) kill(s->lpid, SIGKILL);
    }
    for (int i = 0; i < nC; i++) close(C[i]->fd);
    for (int i = 0; i < nW; i++) close(W[i]->fd);
    if (lfd >= 0) { close(lfd); unlink(sockpath); }
    if (pid1) pid1_final(shut_how);
    reap_for(500);
    w_say("stopped");
    _exit(0);
}

/* ---------------------------------------------------------------- the daemon */

static void on_signal(int sig) { char c = (char)sig; int e = errno; write(sigp[1], &c, 1); errno = e; }

static void boot_services(int rescue)
{
    if (rescue) {
        struct svc *s = w_xcalloc(sizeof *s);
        s->name = w_xstrdup("rescue"); s->lfd[0] = s->lfd[1] = -1;
        def_init(&s->d);
        s->d.w_fmt = F_BUILTIN; s->d.kind = K_PROCESS; s->d.restart = RS_ALWAYS; s->d.restart_ms = 500; s->d.limit_n = 0;
        s->d.console = 1; s->d.tty = w_xstrdup("/dev/console"); s->d.desc = w_xstrdup("rescue shell on the console");
        cv_add(&s->d.start, SH, CF_EXEC);
        S = w_xrealloc(S, (nS + 1) * sizeof *S); S[nS++] = s;
        w_say("rescue: starting a shell on the console instead of the chambered services");
        fire("rescue", 0);
        return;
    }
    strv l = {0}; char *d = rp("/etc/winchester/enabled");
    listdir(d, &l); free(d);
    for (int i = 0; i < l.n; i++) {
        char *why = 0; struct svc *s = load(l.v[i], &why);
        if (!s) { w_say("%s", why); free(why); continue; }
        free(why);
        if (s->d.down) continue;
        struct w_buf msg = {0};
        if (fire(s->name, &msg) < 0 && msg.p) w_say("%s", w_trim(msg.p));
        free(msg.p);
    }
    sv_free(&l);
}

static int daemon_main(int argc, char **argv, int start_enabled)
{
    mypid = getpid();
    mypgid = (int)w_getpgid(0);
    /* the kernel opens nothing for init: 0 to 2 are the console's later, so nothing else may get them */
    int low; while ((low = socket(AF_UNIX, SOCK_STREAM, 0)) >= 0 && low < 3) ;
    if (low >= 0) close(low);
    if (pipe2(sigp, O_CLOEXEC | O_NONBLOCK) < 0) { w_say("pipe: %s", strerror(errno)); return 1; }
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal; sa.sa_flags = SA_RESTART | SA_NOCLDSTOP; sigfillset(&sa.sa_mask);
    int sigs[] = { SIGCHLD, SIGTERM, SIGINT, SIGHUP, SIGUSR1, SIGUSR2, 0 };
    for (int i = 0; sigs[i]; i++) sigaction(sigs[i], &sa, 0);
    signal(SIGPIPE, SIG_IGN);
    int rescue = 0;
    if (pid1) { pid1_boot(); rescue = kernel_single(argc, argv); }
    else if (prctl(W_PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) == 0) subreaper = 1;
    lfd = open_socket();
    if (lfd == -2 && !pid1) return 1;
    if (lfd < 0 && !pid1) return 1;
    char *st = rp("/run/winchester/state"); mkdirp(st, 0755); free(st);
    w_now = mono();
    if (pid1 && !rescue) {   /* nothing chambered: a machine you cannot log in to is no use; give it a shell */
        strv l = {0}; char *d = rp("/etc/winchester/enabled"); listdir(d, &l); free(d);
        if (!l.n) rescue = 1;
        sv_free(&l);
    }
    if (start_enabled || pid1) boot_services(rescue);
#ifdef __FreeBSD__
    if (pid1 && !rescue) dup2(0, 2);    /* the screen is the login's from here */
#endif
    if (!pid1) w_say("supervising on %s, pid %d", sockpath, mypid);
    for (;;) {
        w_now = mono();
        schedule();
        check_waiters();
        if (shutting) {
            int busy = 0;
            for (int i = 0; i < nS; i++) if (active(S[i]) || S[i]->stopq) busy = 1;
            if (!busy || w_now >= shut_deadline) finish_shutdown();
        }
        long long next = w_now + 60000;
        for (int i = 0; i < nS; i++) {
            struct svc *s = S[i];
            if (s->state == S_WAITING && s->next_try < next) next = s->next_try;
            if (s->deadline && s->deadline < next) next = s->deadline;
            if ((s->foreign && s->pid > 1) || (s->d.logrun && !s->lpid && (up(s) || s->state == S_WAITING))) if (w_now + 1000 < next) next = w_now + 1000;
        }
        if (shutting && shut_deadline < next) next = shut_deadline;
        struct pollfd pf[2 + 64]; int np = 0;
        pf[np++] = (struct pollfd){ sigp[0], POLLIN, 0 };
        if (lfd >= 0) pf[np++] = (struct pollfd){ lfd, POLLIN, 0 };
        for (int i = 0; i < nC; i++) pf[np++] = (struct pollfd){ C[i]->fd, POLLIN, 0 };
        long long wait = next - w_now; if (wait < 0) wait = 0;
        poll(pf, np, (int)wait);
        w_now = mono();
        /* signals */
        char sb[64]; ssize_t n;
        while ((n = read(sigp[0], sb, sizeof sb)) > 0) for (ssize_t i = 0; i < n; i++) {
            int sg = sb[i];
            if (sg == SIGCHLD) continue;
            if (pid1) {
                if (sg == SIGTERM || sg == SIGINT) begin_shutdown(W_RB_AUTOBOOT);
                else if (sg == SIGUSR1) begin_shutdown(W_RB_HALT);
                else if (sg == SIGUSR2) begin_shutdown(W_RB_POWEROFF);
            } else if (sg == SIGTERM || sg == SIGINT) begin_shutdown(0);
        }
        for (;;) {
            int ws; pid_t p = waitpid(-1, &ws, WNOHANG);
            if (p <= 0) break;
            reaped(p, ws);
        }
        /* timers */
        for (int i = 0; i < nS; i++) {
            struct svc *s = S[i];
            if (s->state == S_WAITING && w_now >= s->next_try) { s->state = S_STOPPED; if (s->want) s->queued = 1; dirty = 1; }
            if (s->foreign && s->pid > 1 && kill(s->pid, 0) < 0 && errno == ESRCH) main_exit(s, 0);
            if (s->d.logrun && !s->lpid && (up(s) || s->state == S_STARTING)) spawn_log(s);
            if (!s->deadline || w_now < s->deadline) continue;
            s->deadline = 0;
            switch (s->phase) {
            case P_KILL:
                if (!s->killed) { svclog(s, "still alive after %lds: KILL", s->d.stop_ms / 1000); sig_main(s, SIGKILL); s->killed = 1; s->deadline = w_now + 3000; }
                else { svclog(s, "process %d will not die; leaving it", (int)s->pid); s->pid = 0; s->phase = P_FINISH; s->pi = 0; finish_step(s); }
                break;
            case P_STOP: svclog(s, "stop command takes too long"); kill_aux(s); s->pi++; s->deadline = w_now + (s->d.stop_ms ? s->d.stop_ms : 10000); stop_step(s); break;
            case P_FINISH: kill_aux(s); s->pi++; finish_step(s); break;
            case P_PRE: case P_START: case P_POST: start_failed(s, "timed out starting", 1 << 8); break;
            }
        }
        /* the socket */
        if (lfd >= 0) for (;;) {
            int fd = accept4(lfd, 0, 0, SOCK_CLOEXEC | SOCK_NONBLOCK);
            if (fd < 0) break;
            if (nC >= 64 || nW >= 60) { close(fd); continue; }
            struct conn *c = w_xcalloc(sizeof *c); c->fd = fd; c->uid = (uid_t)-1;
#ifdef __FreeBSD__
            struct { unsigned version; uid_t uid; short ngroups; gid_t groups[16]; long pid; } cr; socklen_t cl = sizeof cr;
            if (getsockopt(fd, 0 /* SOL_LOCAL */, 1 /* LOCAL_PEERCRED */, &cr, &cl) == 0) c->uid = cr.uid;
#else
            struct { int pid; uid_t uid; gid_t gid; } cr; socklen_t cl = sizeof cr;
            if (getsockopt(fd, SOL_SOCKET, W_SO_PEERCRED, &cr, &cl) == 0) c->uid = cr.uid;
#endif
            C[nC++] = c;
        }
        for (int i = 0; i < nC; i++) {
            struct conn *c = C[i];
            ssize_t r = read(c->fd, c->b + c->n, sizeof c->b - 1 - c->n);
            if (r < 0 && (errno == EAGAIN || errno == EINTR)) continue;
            if (r <= 0 && !memchr(c->b, '\n', c->n)) { close(c->fd); free(c); C[i--] = C[--nC]; continue; }
            if (r > 0) c->n += r;
            c->b[c->n] = 0;
            char *nl = strchr(c->b, '\n');
            if (!nl && c->n < (int)sizeof c->b - 1) continue;
            if (nl) *nl = 0;
            C[i--] = C[--nC];
            handle(c, c->b);
            free(c);
        }
    }
}

/* ---------------------------------------------------------------- the client */

static int talk(const char *line, struct w_buf *out)
{
    struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s", sockpath);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { if (fd >= 0) close(fd); return -1; }
    size_t l = strlen(line);
    if (write(fd, line, l) != (ssize_t)l || write(fd, "\n", 1) != 1) { close(fd); return -1; }
    char t[4096]; ssize_t n;
    for (;;) {
        n = read(fd, t, sizeof t);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        bput(out, t, n);
    }
    close(fd);
    int code = 1;
    if (out->p) {
        char *e = out->p + out->n;
        if (e > out->p && e[-1] == '\n') e--;
        char *s = e; while (s > out->p && s[-1] != '\n') s--;
        if (*s == '=') { code = atoi(s + 1); *s = 0; out->n = s - out->p; }
    }
    return code;
}

/* the film of a magdump, once they are dead: the bullet's gap grows, the one behind it shrinks. By torter */
static void film(int argc, char **argv)
{
    struct winsize ws;
    const char *t = getenv("TERM");
    if (!isatty(1) || !t || !strcmp(t, "dumb") || ioctl(1, TIOCGWINSZ, &ws)) return;
    for (int k = 1; k < argc; k++) {
        int n = 29 + strlen(argv[k]);
        if (n >= ws.ws_col) continue;
        for (int i = 0; i < 20; i++) {
            printf("=--= %*s - %*s %s\r", i, "", 20 - i, "", argv[k]);
            fflush(stdout);
            usleep(50000 / (argc - 1));
        }
        printf("%*s\r%s is dead\n", n, "", argv[k]);
    }
}

static int client(int argc, char **argv)
{
    struct w_buf line = {0};
    for (int i = 0; i < argc; i++) {
        if (i) bput(&line, " ", 1);
        bput(&line, argv[i], strlen(argv[i]));
    }
    struct w_buf out = {0};
    int code = talk(line.p, &out);
    if (code < 0) {
        fprintf(stderr, "winchester: not running (nothing answers on %s)\n", sockpath);
        return 4;
    }
    if (!code && !strcmp(argv[0], "magdump")) film(argc, argv);
    if (out.p) fputs(out.p, stdout);
    fflush(stdout);
    free(line.p); free(out.p);
    return code;
}

static void w_tail(const char *path, int lines)
{
    char *t = readfile(path);
    if (!t) { fprintf(stderr, "winchester: %s: %s\n", path, strerror(errno)); return; }
    size_t n = strlen(t); char *s = t + n;
    if (s > t && s[-1] == '\n') s--;
    int k = 0;
    while (s > t) { if (s[-1] == '\n' && ++k >= lines) break; s--; }
    fputs(s, stdout);
    free(t);
}

static int cmd_logs(int argc, char **argv)
{
    int follow = 0, lines = 50; const char *name = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-f")) follow = 1;
        else if (!strcmp(argv[i], "-n") && i + 1 < argc) lines = atoi(argv[++i]);
        else name = argv[i];
    }
    if (!name) { fprintf(stderr, "usage: winchester logs [-f] [-n lines] name\n"); return 2; }
    char *path = 0;
    char *l = w_fmt("logpath %s", name); struct w_buf out = {0};
    int code = talk(l, &out); free(l);
    if (code == 0 && out.p) path = w_xstrdup(w_trim(out.p));
    else if (code > 0) { if (out.p) fputs(out.p, stderr); return code; }
    else {
        /* nobody running: read the definition here */
        char *why = 0; struct svc *s = load(name, &why);
        if (!s) { fprintf(stderr, "%s\n", why); return 1; }
        path = logpath(s);
    }
    free(out.p);
    w_tail(path, lines);
    fflush(stdout);
    if (follow) {
        struct stat st; off_t at = stat(path, &st) == 0 ? st.st_size : 0;
        for (;;) {
            struct timespec ts = {0, 300000000}; nanosleep(&ts, 0);
            if (stat(path, &st) < 0) continue;
            if (st.st_size < at) at = 0;
            if (st.st_size == at) continue;
            int fd = open(path, O_RDONLY | O_CLOEXEC);
            if (fd < 0) continue;
            lseek(fd, at, SEEK_SET);
            char b[4096]; ssize_t n;
            while ((n = read(fd, b, sizeof b)) > 0) { write(1, b, n); at += n; }
            close(fd);
        }
    }
    free(path);
    return 0;
}

static int cmd_chamber(int on, int argc, char **argv)
{
    int code = 0;
    if (argc < 2) { fprintf(stderr, "usage: winchester %s name...\n", on ? "chamber" : "unchamber"); return 2; }
    char *dir = rp("/etc/winchester/enabled");
    for (int i = 1; i < argc; i++) {
        char *name = strip_service(argv[i]);
        if (!validname(name)) { fprintf(stderr, "winchester: %s: not a service name\n", argv[i]); code = 1; free(name); continue; }
        char *link = w_fmt("%s/%s", dir, name);
        if (on) {
            char *path = 0;
            if (discover(name, &path) < 0) { fprintf(stderr, "winchester: %s: no such service\n", name); code = 1; }
            else {
                mkdirp(dir, 0755);
                unlink(link);
                if (symlink(path, link) < 0) { fprintf(stderr, "winchester: %s: %s\n", link, strerror(errno)); code = 1; }
                else printf("%s: chambered\n", name);
            }
            free(path);
        } else {
            if (unlink(link) < 0) { fprintf(stderr, "winchester: %s: %s\n", name, errno == ENOENT ? "not chambered" : strerror(errno)); code = 1; }
            else printf("%s: unchambered\n", name);
        }
        free(link); free(name);
    }
    free(dir);
    return code;
}

static int cmd_show(int argc, char **argv)
{
    int code = 0;
    for (int i = 1; i < argc; i++) {
        char *why = 0; struct svc *s = load(argv[i], &why);
        if (!s) { fprintf(stderr, "winchester: %s\n", why); code = 1; free(why); continue; }
        struct w_buf b = {0}; show_def(&b, s);
        if (i > 1) fputs("\n", stdout);
        fputs(b.p, stdout); free(b.p);
    }
    return code;
}

static int cmd_list_offline(void)
{
    strv names = {0}, fmts = {0};
    discover_all(&names, &fmts);
    for (int i = 0; i < names.n; i++) printf("%-28s %-8s %-10s %s\n", names.v[i], fmts.v[i], "-", enabled(names.v[i]) ? "chambered" : "");
    return 0;
}

static void w_usage(void)
{
    fputs("usage: winchester command [name...]   (also: svc command, mag svc command)\n"
          "  fire name...        start (alias: start), with what it needs\n"
          "  cease name...       stop (alias: stop), and what needs it first\n"
          "  reload name...      stop and start again (alias: restart)\n"
          "  magdump name...     kill -9 everything of it, then start it cold\n"
          "  chamber name...     start it at boot (alias: enable)\n"
          "  unchamber name...   no longer start it at boot (alias: disable)\n"
          "  status [name...]    what is running, or one service in full\n"
          "  list                every service there is, in any format\n"
          "  logs [-f] [-n N] name\n"
          "  show name...        what winchester reads in a service file\n"
          "  reboot | poweroff | halt    (as init)   exit    (--standalone)\n"
          "  --standalone [-n]   supervise without being PID 1; -n: do not start the chambered services\n"
          "services: /etc/init.d (OpenRC), /etc/sv (runit), /etc/dinit.d (dinit), systemd .service units\n"
          "env: WINCHESTER_ROOT (path prefix), WINCHESTER_SOCK (control socket), WINCHESTER_SH (shell for OpenRC)\n", stderr);
}

static int cli_command(const char *c)
{
    static const char *const cmds[] = { "fire", "start", "cease", "stop", "reload", "restart", "magdump", "chamber", "enable",
        "unchamber", "disable", "status", "list", "logs", "log", "show", "help", "-h", "--help", "version", "--version",
        "reboot", "poweroff", "halt", "exit", "--standalone", 0 };
    for (int i = 0; cmds[i]; i++) if (!strcmp(c, cmds[i])) return 1;
    return 0;
}

static int winchester_main(int argc, char **argv)
{
    const char *e;
    if ((e = getenv("WINCHESTER_ROOT")) && *e) R = e;
    if ((e = getenv("WINCHESTER_SH")) && *e) SH = e;
    sockpath = (e = getenv("WINCHESTER_SOCK")) && *e ? w_xstrdup(e) : rp("/run/winchester.sock");
    const char *base = strrchr(argv[0], '/'); base = base ? base + 1 : argv[0];
    w_now = mono();
    mypid = getpid();
    /* PID 1 boots, unless it was given one of the commands: svc chamber in arch-chroot is PID 1 too */
    if ((mypid == 1 && !(argc > 1 && cli_command(argv[1]))) || (argc > 1 && !strcmp(argv[1], "--pid1"))) { pid1 = 1; return daemon_main(argc, argv, 1); }
    if (!strcmp(base, "init")) {
        /* not PID 1: mounting over /run and /tmp of a running system would wreck it, so init here is telinit */
        static char *tel[] = { 0, 0 };
        if (argc == 2 && (!strcmp(argv[1], "0") || !strcmp(argv[1], "6"))) { tel[0] = argv[1][0] == '0' ? "poweroff" : "reboot"; return client(1, tel); }
        fputs("winchester: init runs as PID 1; here it only takes 0 (power off) and 6 (reboot). see 'winchester help'\n", stderr);
        return 1;
    }
    if (argc < 2 || !strcmp(argv[1], "help") || !strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) { w_usage(); return argc < 2 ? 2 : 0; }
    const char *c = argv[1];
    if (!strcmp(c, "--standalone")) return daemon_main(argc, argv, !(argc > 2 && !strcmp(argv[2], "-n")));
    if (!strcmp(c, "version") || !strcmp(c, "--version")) { printf("winchester %s\n", W_VERSION); return 0; }
    if (!strcmp(c, "chamber") || !strcmp(c, "enable")) return cmd_chamber(1, argc - 1, argv + 1);
    if (!strcmp(c, "unchamber") || !strcmp(c, "disable")) return cmd_chamber(0, argc - 1, argv + 1);
    if (!strcmp(c, "show")) return cmd_show(argc - 1, argv + 1);
    if (!strcmp(c, "logs") || !strcmp(c, "log")) return cmd_logs(argc - 1, argv + 1);
    if (!strcmp(c, "list")) {
        struct w_buf out = {0}; int code = talk("list", &out);
        if (code < 0) return cmd_list_offline();
        if (out.p) fputs(out.p, stdout);
        return code;
    }
    static const char *known[] = { "fire", "start", "cease", "stop", "reload", "restart", "magdump", "status", "reboot", "poweroff", "halt", "exit", "ping", 0 };
    for (int i = 0; known[i]; i++) if (!strcmp(c, known[i])) {
        for (int j = 2; j < argc; j++) if (!validname(argv[j])) { fprintf(stderr, "winchester: %s: not a service name\n", argv[j]); return 2; }
        return client(argc - 1, argv + 1);
    }
    fprintf(stderr, "winchester: unknown command '%s'\n", c);
    w_usage();
    return 2;
}
#endif /* !MAG_BOOT */

/* ================================================================ mag-boot
 * mag is also Chamesle's boot loader: cc -DMAG_EFI makes BOOTX64.EFI, cc -DMAG_BIOS the BIOS one. It finds the
 * partition with /boot/noel/kernel on it (UFS, ext4 or ZFS), reads /boot/device.hints and /boot/loader.conf from
 * there, shows the menu, puts the kernel, the modules they name and the microcode in memory and starts Noel.
 *
 * Other systems go in /boot/mag.cfg on the EFI partition, after Chamesle's own lines:
 *
 *     set timeout=5
 *     menuentry "Windows" {
 *         chainload /EFI/Microsoft/Boot/bootmgfw.efi
 *         options a=b
 *     }
 */
#ifdef MAG_BOOT

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

struct disk { void *h; u32 shift; u64 n; int unit, first; };    /* sectors of 1 << shift bytes, n of them */
struct part { struct disk *d; u64 at, len; int num; };          /* bytes */

/* what the firmware's half gives */
static void put(const char *s);
static int getkey(long ms);             /* a character or K_UP..., 0 after ms milliseconds, ms < 0 waits */
static int disk_io(struct disk *d, u64 lba, u32 n, void *buf);
static void *balloc(u64 n);             /* zeroed; 0 if there is no more */
static void bfree(void *p, u64 n);
static void cls(void);
static void color(int sel);
static void trace(const char *s, const char *t);   /* how far it got, for the next system to read */
enum { K_UP = 256, K_DOWN };
#ifdef MAG_EFI
static void tick(void);                 /* the picture's wheel */
static void text(void);                 /* from the picture to letters */
static int picture(long left);          /* 0: there is none here, or letters are wanted */
#else
#define tick()
#define text()
#define picture(left) 0
#endif

#define B_MAXDISK 16
static struct disk disks[B_MAXDISK];
static int ndisks;

/* ---- strings ---- */

static size_t b_len(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static int b_eq(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }
static int b_pre(const char *s, const char *p) { while (*p && *s == *p) s++, p++; return !*p; }
static int b_end(const char *s, const char *e) { size_t n = b_len(s), k = b_len(e); return n > k && b_eq(s + n - k, e); }
static void b_cpy(char *d, const char *s, size_t n) { while (n > 1 && *s) *d++ = *s++, n--; *d = 0; }
static void b_cat(char *d, const char *s, size_t n) { size_t k = b_len(d); if (k < n) b_cpy(d + k, s, n - k); }
static int b_low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int b_yes(const char *s) { return s && b_low(s[0]) == 'y' && b_low(s[1]) == 'e' && b_low(s[2]) == 's' && !s[3]; }
static int b_num(const char *s) { int n = 0; while (*s >= '0' && *s <= '9') n = n * 10 + *s++ - '0'; return n; }
static char *b_dup(const char *s) { size_t n = b_len(s) + 1; char *p = balloc(n); if (p) memcpy(p, s, n); return p; }

static char *b_dec(u32 v)
{
    static char b[4][12];
    static int k;
    char *p = b[k = (k + 1) & 3] + 11;
    *p = 0;
    do *--p = '0' + v % 10; while (v /= 10);
    return p;
}
static void b_hex(char *d, u64 v, int digits)
{
    int i;
    for (i = digits - 1; i >= 0; i--, v >>= 4) d[i] = "0123456789abcdef"[v & 15];
    d[digits] = 0;
}

static u16 g16(const void *p) { const u8 *b = p; return b[0] | b[1] << 8; }
static u32 g32(const void *p) { const u8 *b = p; return b[0] | b[1] << 8 | b[2] << 16 | (u32)b[3] << 24; }
static u64 g64(const void *p) { return g32(p) | (u64)g32((const u8 *)p + 4) << 32; }

/* ---- bytes of a partition ---- */

static u8 *bounce;
#define BOUNCE 65536u

static int dread(struct part *p, u64 off, u64 len, void *buf)
{
    struct disk *d = p->d;
    u32 ss = 1u << d->shift;
    u8 *b = buf;
    if (off > p->len || len > p->len - off) return -1;
    off += p->at;
    if (!bounce && !(bounce = balloc(BOUNCE))) return -1;
    while (len) {
        tick();
        u32 skip = (u32)off & (ss - 1), n;
        if (skip || len < ss || (size_t)b & 4095) {
            u32 secs;
            n = BOUNCE - skip;
            if (n > len) n = (u32)len;
            secs = (skip + n + ss - 1) >> d->shift;
            if (disk_io(d, off >> d->shift, secs, bounce)) return -1;
            memcpy(b, bounce + skip, n);
        } else {
            n = len > 1048576 ? 1048576 : (u32)len & ~(ss - 1);
            if (disk_io(d, off >> d->shift, n >> d->shift, b)) return -1;
        }
        off += n; b += n; len -= n;
    }
    return 0;
}

/* ---- file systems ---- */

enum { F_UFS = 1, F_EXT, F_ZFS };
#define N_REG 0100000
#define N_DIR 0040000
#define N_LNK 0120000
#define N_FMT 0170000

struct node { u64 ino, size; u32 mode; u8 raw[1024], spill[128]; };

struct zpool;
struct bfs {
    int kind;
    struct part p;
    u32 bs, bsh;                    /* a block, and its shift */
    u32 fsize, ipg, fpg, iblk;      /* ufs; ext has ipg */
    u32 isize, dsize, first;        /* ext */
    u64 root;
    struct zpool *z;
    u8 *ind[4]; u64 indat[4];       /* the last indirect block of each level */
    char mountfrom[300], label[64];
};

typedef int dirfn(void *arg, const char *name, int len, u64 ino);

static int fs_block(struct bfs *f, int lev, u64 at)
{
    if (!f->ind[lev] && !(f->ind[lev] = balloc(f->bs))) return -1;
    if (f->indat[lev] == at) return 0;
    f->indat[lev] = 0;
    if (dread(&f->p, at, f->bs, f->ind[lev])) return -1;
    f->indat[lev] = at;
    return 0;
}

/* UFS2 */

static int ufs_mount(struct bfs *f)
{
    u8 *s = balloc(8192);
    if (!s || dread(&f->p, 65536, 8192, s) || g32(s + 1372) != 0x19540119) { bfree(s, 8192); return -1; }
    f->bs = g32(s + 48); f->fsize = g32(s + 52); f->iblk = g32(s + 16); f->ipg = g32(s + 184); f->fpg = g32(s + 188);
    if (f->bs < 4096 || f->bs > 65536 || f->bs & (f->bs - 1) || !f->ipg || f->fsize < 512) return -1;
    for (f->bsh = 0; 1u << f->bsh < f->bs; f->bsh++) {}
    b_cpy(f->label, (char *)s + 680, 33);
    f->root = 2;
    bfree(s, 8192);
    return 0;
}

static int ufs_iget(struct bfs *f, u64 ino, struct node *n)
{
    u32 cg = (u32)ino / f->ipg, in = (u32)ino % f->ipg;
    if (ino >> 32 || dread(&f->p, ((u64)cg * f->fpg + f->iblk) * f->fsize + (u64)in * 256, 256, n->raw)) return -1;
    n->mode = g16(n->raw);
    n->size = g64(n->raw + 16);
    return 0;
}

/* where a block of the file is, in bytes; 0 for a hole, 1 when it cannot be read */
static u64 ufs_bmap(struct bfs *f, struct node *n, u64 lbn)
{
    int sh = f->bsh - 3, lev;
    u64 b;
    if (lbn < 12) return g64(n->raw + 112 + 8 * lbn) * f->fsize;
    lbn -= 12;
    for (lev = 0; lev < 3; lev++) {
        if (lbn >> (sh * (lev + 1)) == 0) break;
        lbn -= (u64)1 << (sh * (lev + 1));
    }
    if (lev == 3) return 1;
    for (b = g64(n->raw + 208 + 8 * lev) * f->fsize; b; ) {
        if (fs_block(f, lev, b)) return 1;
        b = g64(f->ind[lev] + ((lbn >> (sh * lev) & ((1u << sh) - 1)) << 3)) * f->fsize;
        if (lev-- == 0) break;
    }
    return b;
}

/* ext2, 3 and 4 */

static int ext_mount(struct bfs *f)
{
    u8 s[1024];
    u32 inc;
    if (dread(&f->p, 1024, 1024, s) || g16(s + 56) != 0xef53) return -1;
    inc = g32(s + 96);
    if (g32(s + 24) > 6 || inc & ~(0x2u | 0x4 | 0x40 | 0x80 | 0x100 | 0x200 | 0x400 | 0x2000 | 0x4000)) return -1;
    f->bsh = 10 + g32(s + 24); f->bs = 1u << f->bsh;
    f->ipg = g32(s + 40); f->first = g32(s + 20);
    f->isize = g32(s + 76) ? g16(s + 88) : 128;
    f->dsize = inc & 0x80 ? g16(s + 254) : 32;
    if (!f->ipg || f->isize < 128 || f->dsize < 32) return -1;
    b_cpy(f->label, (char *)s + 120, 17);
    f->root = 2;
    return 0;
}

static int ext_iget(struct bfs *f, u64 ino, struct node *n)
{
    u32 g = (u32)(ino - 1) / f->ipg, in = (u32)(ino - 1) % f->ipg;
    u8 d[64];
    u64 t;
    if (!ino || ino >> 32 || dread(&f->p, ((u64)(f->first + 1) << f->bsh) + (u64)g * f->dsize, f->dsize < 64 ? f->dsize : 64, d)) return -1;
    t = g32(d + 8) | (f->dsize >= 64 ? (u64)g32(d + 0x28) << 32 : 0);
    if (dread(&f->p, (t << f->bsh) + (u64)in * f->isize, 128, n->raw)) return -1;
    n->mode = g16(n->raw);
    n->size = g32(n->raw + 4) | (u64)g32(n->raw + 108) << 32;
    return 0;
}

static u64 ext_bmap(struct bfs *f, struct node *n, u64 lbn)
{
    int sh = f->bsh - 2, lev;
    u64 b;
    if (g32(n->raw + 32) & 0x80000) {       /* extents */
        const u8 *h = n->raw + 40, *e;
        int i, k, depth = g16(h + 6);
        if (depth > 3) return 1;
        for (;;) {
            if (g16(h) != 0xf30a) return 1;
            k = g16(h + 2);
            e = 0;
            for (i = 1; i <= k && g32(h + 12 * i) <= lbn; i++) e = h + 12 * i;
            if (!e) return 0;
            if (depth == 0) {
                u32 len = g16(e + 4), hole = len > 32768;
                if (hole) len -= 32768;
                if (lbn - g32(e) >= len || hole) return 0;
                return ((g32(e + 8) | (u64)g16(e + 6) << 32) + lbn - g32(e)) << f->bsh;
            }
            depth--;
            if (fs_block(f, depth, (g32(e + 4) | (u64)g16(e + 8) << 32) << f->bsh)) return 1;
            h = f->ind[depth];
        }
    }
    if (lbn < 12) return (u64)g32(n->raw + 40 + 4 * lbn) << f->bsh;
    lbn -= 12;
    for (lev = 0; lev < 3; lev++) {
        if (lbn >> (sh * (lev + 1)) == 0) break;
        lbn -= (u64)1 << (sh * (lev + 1));
    }
    if (lev == 3) return 1;
    for (b = (u64)g32(n->raw + 88 + 4 * lev) << f->bsh; b; ) {
        if (fs_block(f, lev, b)) return 1;
        b = (u64)g32(f->ind[lev] + ((lbn >> (sh * lev) & ((1u << sh) - 1)) << 2)) << f->bsh;
        if (lev-- == 0) break;
    }
    return b;
}

/* ---- ZFS: one disk or a mirror; the newest uberblock whose tree can be read ---- */

struct zc { u64 at, birth; u32 n, cap; u32 used; u8 *b; };
#define Z_CACHE 32
struct zpool {
    struct part *p;
    char name[256], ds[256];
    struct zc c[Z_CACHE];
    u32 tick;
    u8 mos[1024], os[1024];         /* the meta dnodes of the pool and of the root's dataset */
    struct zst *zst;
    const char *err;
};

static void fletcher4(const u8 *p, u32 n, u64 *c)
{
    u64 a = 0, b = 0, d = 0, e = 0;
    u32 i;
    for (i = 0; i + 4 <= n; i += 4) { a += g32(p + i); b += a; d += b; e += d; }
    c[0] = a; c[1] = b; c[2] = d; c[3] = e;
}

static int lz4(const u8 *s, u32 n, u8 *d, u32 cap)
{
    const u8 *e = s + n;
    u8 *o = d, *oe = d + cap;
    while (s < e) {
        u32 t = *s++, l = t >> 4, off;
        if (l == 15) do { if (s >= e) return -1; l += *s; } while (*s++ == 255);
        if (l > (u32)(e - s) || l > (u32)(oe - o)) return -1;
        memcpy(o, s, l); o += l; s += l;
        if (s >= e) break;
        if (e - s < 2) return -1;
        off = s[0] | s[1] << 8; s += 2;
        l = (t & 15) + 4;
        if (l == 19) do { if (s >= e) return -1; l += *s; } while (*s++ == 255);
        if (!off || off > (u32)(o - d) || l > (u32)(oe - o)) return -1;
        while (l--) { *o = *(o - off); o++; }
    }
    return o == oe ? 0 : -1;
}

static int lzjb(const u8 *s, u32 n, u8 *d, u32 cap)
{
    const u8 *e = s + n;
    u8 *o = d, *oe = d + cap;
    u32 map = 0, bit = 128;
    while (o < oe) {
        if ((bit <<= 1) == 256) { if (s >= e) return -1; bit = 1; map = *s++; }
        if (map & bit) {
            u32 l, off;
            if (e - s < 2) return -1;
            l = (s[0] >> 2) + 3; off = (s[0] << 8 | s[1]) & 1023; s += 2;
            if (!off || off > (u32)(o - d)) return -1;
            while (l-- && o < oe) { *o = *(o - off); o++; }
        } else { if (s >= e) return -1; *o++ = *s++; }
    }
    return 0;
}

static int zle(const u8 *s, u32 n, u8 *d, u32 cap)
{
    const u8 *e = s + n;
    u8 *o = d, *oe = d + cap;
    while (s < e && o < oe) {
        u32 l = 1 + *s++;
        if (l <= 64) { if (l > (u32)(e - s) || l > (u32)(oe - o)) return -1; while (l--) *o++ = *s++; }
        else { l -= 64; while (l-- && o < oe) *o++ = 0; }
    }
    return o == oe ? 0 : -1;
}

/* zlib, for a dataset with compression=gzip */
struct bz { const u8 *s, *e; u32 w; int k; };
static int bz_bits(struct bz *b, int n)
{
    int v;
    while (b->k < n) { if (b->s >= b->e) return -1; b->w |= (u32)*b->s++ << b->k; b->k += 8; }
    v = b->w & ((1u << n) - 1); b->w >>= n; b->k -= n;
    return v;
}
struct bh { u16 cnt[16], sym[288]; };
static void bh_make(struct bh *h, const u8 *l, int n)
{
    u16 at[16];
    int i;
    for (i = 0; i < 16; i++) h->cnt[i] = 0;
    for (i = 0; i < n; i++) h->cnt[l[i]]++;
    h->cnt[0] = 0;
    for (at[1] = 0, i = 1; i < 15; i++) at[i + 1] = at[i] + h->cnt[i];
    for (i = 0; i < n; i++) if (l[i]) h->sym[at[l[i]]++] = i;
}
static int bh_get(struct bz *b, const struct bh *h)
{
    int code = 0, first = 0, at = 0, i, v;
    for (i = 1; i < 16; i++) {
        if ((v = bz_bits(b, 1)) < 0) return -1;
        code |= v;
        if (code - h->cnt[i] < first) return h->sym[at + code - first];
        at += h->cnt[i]; first = (first + h->cnt[i]) << 1; code <<= 1;
    }
    return -1;
}
static int zlib(const u8 *s, u32 n, u8 *d, u32 cap)
{
    static const u16 lb[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const u8 lx[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const u16 db[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const u8 ord[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
    static struct bh hl, hd;
    struct bz b = { s + 2, s + n, 0, 0 };
    u8 l[320], *o = d, *oe = d + cap;
    int last, type, i, k, nl, nd, nc;
    if (n < 6) return -1;
    do {
        last = bz_bits(&b, 1); type = bz_bits(&b, 2);
        if (last < 0 || type < 0 || type == 3) return -1;
        if (type == 0) {
            u32 c;
            b.w = 0; b.k = 0;
            if (b.e - b.s < 4) return -1;
            c = g16(b.s); b.s += 4;
            if (c > (u32)(b.e - b.s) || c > (u32)(oe - o)) return -1;
            memcpy(o, b.s, c); o += c; b.s += c;
            continue;
        }
        if (type == 1) {
            for (i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            bh_make(&hl, l, 288);
            for (i = 0; i < 30; i++) l[i] = 5;
            bh_make(&hd, l, 30);
        } else {
            nl = bz_bits(&b, 5) + 257; nd = bz_bits(&b, 5) + 1; nc = bz_bits(&b, 4) + 4;
            if (nl > 286 || nd > 30 || nc < 4) return -1;
            for (i = 0; i < 19; i++) l[i] = 0;
            for (i = 0; i < nc; i++) l[ord[i]] = bz_bits(&b, 3);
            bh_make(&hl, l, 19);
            for (i = 0; i < nl + nd; ) {
                int v = bh_get(&b, &hl), r, x;
                if (v < 0) return -1;
                if (v < 16) { l[i++] = v; continue; }
                if (v == 16 && !i) return -1;
                x = v == 16 ? l[i - 1] : 0;
                r = v == 16 ? 3 + bz_bits(&b, 2) : v == 17 ? 3 + bz_bits(&b, 3) : 11 + bz_bits(&b, 7);
                if (i + r > nl + nd) return -1;
                while (r--) l[i++] = x;
            }
            bh_make(&hl, l, nl);
            bh_make(&hd, l + nl, nd);
        }
        while ((k = bh_get(&b, &hl)) != 256) {
            u32 len, off;
            if (k < 0) return -1;
            if (k < 256) { if (o >= oe) return -1; *o++ = k; continue; }
            if ((k -= 257) > 28) return -1;
            len = lb[k] + bz_bits(&b, lx[k]);
            if ((k = bh_get(&b, &hd)) < 0 || k > 29) return -1;
            off = db[k] + bz_bits(&b, k < 4 ? 0 : k / 2 - 1);
            if (off > (u32)(o - d) || len > (u32)(oe - o)) return -1;
            while (len--) { *o = *(o - off); o++; }
        }
    } while (!last);
    return o == oe ? 0 : -1;
}

/* one frame without its magic, after ZFS's own eight bytes */
static int zfs_zstd(struct zpool *z, const u8 *s, u32 n, u8 *d, u32 cap)
{
    struct zst *t = z->zst;
    const u8 *e;
    u32 clen, fhd, last;
    if (n < 9) return -1;
    clen = (u32)s[0] << 24 | s[1] << 16 | s[2] << 8 | s[3];
    s += 8;
    if (clen < 2 || clen > n - 8) return -1;
    e = s + clen;
    if (!t && !(t = z->zst = balloc(sizeof *t))) return -1;
    t->w = d; t->wn = 0; t->cap = t->lim = cap;
    t->rep[0] = 1; t->rep[1] = 4; t->rep[2] = 8;
    t->hufok = t->llok = t->ofok = t->mlok = 0;
    fhd = *s++;
    if (fhd & 8) return -1;
    if (!(fhd >> 5 & 1)) s++;
    s += "\0\1\2\4"[fhd & 3];
    s += fhd >> 6 ? 1 << (fhd >> 6) : fhd >> 5 & 1;
    do {
        u32 h, size, type;
        if (e - s < 3) return -1;
        h = s[0] | s[1] << 8 | s[2] << 16; s += 3;
        last = h & 1; type = h >> 1 & 3; size = h >> 3;
        if (type == 3 || size > 131072 || (type == 1 ? 1 : size) > (u32)(e - s)) return -1;
        if (type == 2) { if (z_block(t, s, size)) return -1; s += size; }
        else {
            if (size > cap - t->wn) return -1;
            if (type) memset(d + t->wn, *s++, size); else { memcpy(d + t->wn, s, size); s += size; }
            t->wn += size;
        }
    } while (!last);
    return t->wn == cap ? 0 : -1;
}

static int bp_hole(const u8 *bp) { u32 i; for (i = 0; i < 48; i++) if (bp[i]) return 0; return 1; }

static int zio_raw(struct zpool *z, const u8 *bp, u8 *buf, u32 n, int depth)
{
    u64 prop = g64(bp + 48), c[4];
    int k;
    for (k = 0; k < 3; k++) {
        u64 w0 = g64(bp + 16 * k), w1 = g64(bp + 16 * k + 8);
        if (!w1 && !w0) continue;
        if ((w0 >> 32 & 0xffffff) != 0) { z->err = "the pool has more than one top-level disk"; continue; }
        if (w1 >> 63) {         /* a gang block: its header has three more */
            u8 g[512];
            u32 at = 0, i;
            if (depth > 2 || dread(z->p, ((w1 & ~((u64)1 << 63)) << 9) + 0x400000, 512, g)) continue;
            for (i = 0; i < 3 && at < n; i++) {
                u32 pn;
                if (bp_hole(g + 128 * i)) continue;
                pn = ((u32)(g64(g + 128 * i + 48) >> 16 & 0xffff) + 1) << 9;
                if (pn > n - at || zio_raw(z, g + 128 * i, buf + at, pn, depth + 1)) break;
                at += pn;
            }
            if (at == n) return 0;
            continue;
        }
        if (dread(z->p, (w1 << 9) + 0x400000, n, buf)) continue;
        if ((prop >> 40 & 0xff) == 7) {
            fletcher4(buf, n, c);
            if (c[0] != g64(bp + 96) || c[1] != g64(bp + 104) || c[2] != g64(bp + 112) || c[3] != g64(bp + 120)) continue;
        }
        return 0;
    }
    return -1;
}

/* a block, unpacked, from the cache or the disk; good until 32 others have been read */
static const u8 *zio(struct zpool *z, const u8 *bp, u32 *size)
{
    u64 prop = g64(bp + 48), at = g64(bp + 8), birth = g64(bp + 80);
    u32 lsize, psize, comp = prop >> 32 & 0x7f, i, k, bad;
    struct zc *c = 0;
    u8 em[112], *src = 0;
    if (prop >> 39 & 1) {       /* the data is in the pointer itself */
        lsize = (u32)(prop & 0x1ffffff) + 1; psize = (u32)(prop >> 25 & 0x7f) + 1;
        if (psize > 112 || (prop >> 40 & 0xff) != 0) return 0;
        for (i = k = 0; i < 16; i++) if (i != 6 && i != 10) { memcpy(em + k, bp + 8 * i, 8); k += 8; }
        src = em; at = 0;
    } else {
        lsize = ((u32)(prop & 0xffff) + 1) << 9; psize = ((u32)(prop >> 16 & 0xffff) + 1) << 9;
        if (prop >> 61 & 1) { z->err = "the pool is encrypted"; return 0; }
        if (!(prop >> 63)) { z->err = "the pool is from a big-endian machine"; return 0; }
        for (i = 0; i < Z_CACHE; i++) if (z->c[i].at == at && z->c[i].birth == birth && z->c[i].n == lsize) { z->c[i].used = ++z->tick; *size = lsize; return z->c[i].b; }
    }
    for (i = 0; i < Z_CACHE; i++) if (!c || z->c[i].used < c->used) c = &z->c[i];
    c->at = c->birth = 0;
    if (c->cap < lsize) { bfree(c->b, c->cap); c->cap = 0; if (!(c->b = balloc(lsize))) return 0; c->cap = lsize; }
    if (!src) {
        if (comp == 2) { if (zio_raw(z, bp, c->b, lsize, 0)) return 0; }
        else {
            if (!(src = balloc(psize))) return 0;
            if (zio_raw(z, bp, src, psize, 0)) { bfree(src, psize); return 0; }
        }
    }
    if (src) {
        u32 n = psize;
        if (comp == 15) { n = (u32)src[0] << 24 | src[1] << 16 | src[2] << 8 | src[3]; bad = n > psize - 4 || lz4(src + 4, n, c->b, lsize); }
        else if (comp == 3 || comp == 1) bad = lzjb(src, n, c->b, lsize);
        else if (comp >= 5 && comp <= 13) bad = zlib(src, n, c->b, lsize);
        else if (comp == 14) bad = zle(src, n, c->b, lsize);
        else if (comp == 16) bad = zfs_zstd(z, src, n, c->b, lsize);
        else if (comp == 2 && n >= lsize) { memcpy(c->b, src, lsize); bad = 0; }
        else { z->err = "a compression mag-boot does not have"; bad = 1; }
        if (src != em) bfree(src, psize);
        if (bad) return 0;
    }
    c->at = at; c->birth = birth; c->n = lsize; c->used = ++z->tick;
    *size = lsize;
    return c->b;
}

/* len bytes at off of what the dnode dn has */
static int dn_read(struct zpool *z, const u8 *dn, u64 off, u64 len, void *buf)
{
    static const u8 none[128];
    u32 dbs = (u32)g16(dn + 8) << 9, ish = dn[1] - 7, levels = dn[2], nbp = dn[3], lev, size;
    u64 max = g64(dn + 16);
    u8 *out = buf;
    if (!dbs || !levels || levels > 7 || !nbp) return -1;
    while (len) {
        u64 blk = 0;
        u32 in, n;
        const u8 *bp, *b;
        if (max) { u32 sh = 0; if (dbs & (dbs - 1)) return -1; while (1u << sh < dbs) sh++; blk = off >> sh; in = (u32)off & (dbs - 1); }
        else { if (off >= dbs) return -1; in = (u32)off; }
        if (blk > max || blk >> (ish * (levels - 1)) >= nbp) return -1;
        bp = dn + 64 + 128 * (u32)(blk >> (ish * (levels - 1)));
        for (lev = levels - 1; lev && !bp_hole(bp); lev--) {
            if (!(b = zio(z, bp, &size))) return -1;
            bp = b + 128 * ((u32)(blk >> (ish * (lev - 1))) & ((1u << ish) - 1));
        }
        if (lev) bp = none;
        n = dbs - in;
        if (n > len) n = (u32)len;
        if (bp_hole(bp)) memset(out, 0, n);
        else { if (!(b = zio(z, bp, &size)) || size < in + n) return -1; memcpy(out, b + in, n); }
        off += n; out += n; len -= n;
    }
    return 0;
}

static int dn_get(struct zpool *z, const u8 *meta, u64 obj, u8 *raw, u8 *spill)
{
    if (dn_read(z, meta, obj << 9, 512, raw) || !raw[0]) return -1;
    if (raw[12]) {
        u32 size = (raw[12] + 1u) << 9;
        if (dn_read(z, meta, (obj << 9) + 512, 512, raw + 512)) return -1;
        if (spill && dn_read(z, meta, (obj << 9) + size - 128, 128, spill)) return -1;
    } else if (spill) memcpy(spill, raw + 384, 128);
    return 0;
}

/* every name of a ZAP object with its first number */
static int zap_walk(struct zpool *z, const u8 *dn, dirfn *fn, void *arg)
{
    u32 bs = (u32)g16(dn + 8) << 9, i, k;
    u8 *b = balloc(bs);
    u64 max = g64(dn + 16), blk;
    int r = -1;
    if (!b || dn_read(z, dn, 0, bs, b)) goto out;
    if (g64(b) == 0x8000000000000003ull) {
        for (i = 64; i + 64 <= bs; i += 64)
            if (b[i + 14] && (r = fn(arg, (char *)b + i + 14, b_len((char *)b + i + 14), g64(b + i))) > 0) goto out;
        r = 0;
        goto out;
    }
    if (g64(b) != 0x8000000000000001ull) goto out;
    for (blk = 1; blk <= max; blk++) {
        u32 at = 48 + 2 * (bs >> 5), nch = (bs - 2 * (bs >> 5)) / 24 - 2;
        if (dn_read(z, dn, blk * bs, bs, b)) goto out;
        if (g64(b) != 0x8000000000000000ull || g32(b + 24) != 0x2ab1eaf) continue;
        for (i = 0; i < nch; i++) {
            const u8 *c = b + at + 24 * i;
            char name[257];
            u64 v = 0;
            u32 len, ch, got;
            if (c[0] != 252) continue;
            len = g16(c + 6);
            if (len > 256) continue;
            for (got = 0, ch = g16(c + 4); got < len && ch < nch; ch = g16(b + at + 24 * ch + 22))
                for (k = 0; k < 21 && got < len; k++) name[got++] = b[at + 24 * ch + 1 + k];
            if (got) name[got - 1] = 0; else name[0] = 0;
            ch = g16(c + 8);
            if (ch < nch) for (k = 0; k < c[1] && k < 8; k++) v = v << 8 | b[at + 24 * ch + 1 + k];
            if ((r = fn(arg, name, b_len(name), v)) > 0) goto out;
        }
    }
    r = 0;
out:
    bfree(b, bs);
    return r;
}

struct find { const char *name; int len; u64 ino; char *out; };
static int find_fn(void *a, const char *name, int len, u64 ino)
{
    struct find *f = a;
    int i;
    if (len != f->len) return 0;
    for (i = 0; i < len; i++) if (name[i] != f->name[i]) return 0;
    f->ino = ino;
    return 1;
}
static int byval_fn(void *a, const char *name, int len, u64 ino)
{
    struct find *f = a;
    (void)len;
    if (ino != f->ino) return 0;
    b_cpy(f->out, name, 256);
    return 1;
}
static int zap_get(struct zpool *z, const u8 *dn, const char *name, u64 *v)
{
    struct find f = { name, b_len(name), 0, 0 };
    if (zap_walk(z, dn, find_fn, &f) <= 0) return -1;
    *v = f.ino;
    return 0;
}

/* the dataset obj, its name in ds and its file system's meta dnode in os */
static int zfs_dataset(struct zpool *z, u64 obj)
{
    u8 dn[1024], dd[1024];
    const u8 *b;
    char name[256], old[256];
    u64 dir;
    u32 size, hops;
    if (dn_get(z, z->mos, obj, dn, 0)) return -1;
    b = dn + 64 + 128 * dn[3];
    dir = g64(b);
    if (!(b = zio(z, b + 128, &size)) || size < 1024) return -1;
    memcpy(z->os, b, 1024 < size ? 512 : size);
    z->ds[0] = 0;
    for (hops = 0; dir && hops < 32; hops++) {
        struct find f = { 0, 0, dir, name };
        u64 parent, kids;
        if (dn_get(z, z->mos, dir, dd, 0)) return -1;
        if (!(parent = g64(dd + 64 + 128 * dd[3] + 16))) break;
        if (dn_get(z, z->mos, parent, dd, 0)) return -1;
        kids = g64(dd + 64 + 128 * dd[3] + 32);
        if (dn_get(z, z->mos, kids, dn, 0) || zap_walk(z, dn, byval_fn, &f) <= 0) return -1;
        b_cpy(old, z->ds, sizeof old);
        b_cpy(z->ds, "/", sizeof z->ds); b_cat(z->ds, name, sizeof z->ds); b_cat(z->ds, old, sizeof z->ds);
        dir = parent;
    }
    return 0;
}

/* a string or a number of the label's nvlist, by its name: XDR, so each pair says how long it is */
static int nv_find(const u8 *p, const u8 *e, const char *name, u32 type, const u8 **val)
{
#define BE32(q) ((u32)(q)[0] << 24 | (q)[1] << 16 | (q)[2] << 8 | (q)[3])
    size_t n = b_len(name);
    p += 12;        /* encoding, version, flags */
    while (p + 16 <= e && BE32(p)) {
        u32 size = BE32(p), len = BE32(p + 8), i;
        const u8 *q = p + 12 + ((len + 3) & ~3u);
        if (size < 20 || size > (u32)(e - p) || len > size) return -1;
        for (i = 0; i < len && i < n && p[12 + i] == (u8)name[i]; i++) {}
        if (i == n && len == n && BE32(q) == type) { *val = q + 8; return 0; }
        p += size;
    }
    return -1;
}

static int zfs_mount(struct bfs *f)
{
    struct zpool *z = balloc(sizeof *z);
    u8 *l = balloc(262144), dn[1024];
    const u8 *v, *b;
    u64 cap = ~(u64)0, rootds, bootfs = 0, obj, labels[4];
    u32 size, k, i, tries;
    if (!z || !l || f->p.len < 0x4000000) return -1;
    z->p = &f->p;
    labels[0] = 0; labels[1] = 262144;
    labels[2] = (f->p.len & ~(u64)262143) - 524288; labels[3] = labels[2] + 262144;
    for (k = 0; k < 4; k++) {
        if (dread(&f->p, labels[k], 262144, l) || nv_find(l + 16384, l + 131072, "name", 9, &v) || BE32(v) > 255) continue;
        memcpy(z->name, v + 4, BE32(v));
        break;
    }
    if (k == 4) goto no;
    for (i = 16384; i < 131072 - 8; i += 4) if (BE32(l + i) == 5 && !memcmp(l + i + 4, "raidz", 5)) { put("mag-boot: a raidz pool, which it cannot read\n"); goto no; }
    /* newest first, until one's tree reads: a torn write leaves the one before it */
    for (tries = 0; tries < 16; tries++) {
        u64 best = 0;
        const u8 *ub = 0;
        for (i = 131072; i < 262144; i += 1024)
            if (g64(l + i) == 0x00bab10c && g64(l + i + 16) < cap && g64(l + i + 16) > best) { best = g64(l + i + 16); ub = l + i; }
        if (!ub) break;
        cap = best;
        if (!(b = zio(z, ub + 40, &size)) || size < 1024) continue;
        memcpy(z->mos, b, 512);
        if (dn_get(z, z->mos, 1, dn, 0) || zap_get(z, dn, "root_dataset", &rootds)) continue;
        if (!zap_get(z, dn, "pool_props", &obj) && !dn_get(z, z->mos, obj, dn, 0)) zap_get(z, dn, "bootfs", &bootfs);
        if (!bootfs) { put("mag-boot: the pool "); put(z->name); put(" has no bootfs\n"); goto no; }
        if (zfs_dataset(z, bootfs) || dn_get(z, z->os, 1, dn, 0) || zap_get(z, dn, "ROOT", &f->root)) continue;
        f->z = z;
        b_cpy(f->mountfrom, "zfs:", sizeof f->mountfrom);
        b_cat(f->mountfrom, z->name, sizeof f->mountfrom); b_cat(f->mountfrom, z->ds, sizeof f->mountfrom);
        bfree(l, 262144);
        return 0;
    }
    if (z->err) { put("mag-boot: "); put(z->name); put(": "); put(z->err); put("\n"); }
no:
    bfree(l, 262144);
    return -1;
}

static int zfs_iget(struct bfs *f, u64 ino, struct node *n)
{
    struct zpool *z = f->z;
    const u8 *b;
    u32 size;
    if (dn_get(z, z->os, ino, n->raw, n->spill)) return -1;
    b = n->raw + 64 + 128 * n->raw[3];
    if (n->raw[4] == 44) {      /* system attributes: a header, then mode and size first, as ZFS always lays them */
        if (!g16(n->raw + 10)) { if (!(n->raw[7] & 4) || !(b = zio(z, n->spill, &size))) return -1; }
        if (g32(b) != 0x2f505a) return -1;
        b += (g16(b + 4) >> 10 & 63) << 3;
        n->mode = (u32)g64(b); n->size = g64(b + 8);
    } else if (n->raw[4] == 17) { n->mode = (u32)g64(b + 72); n->size = g64(b + 80); }
    else return -1;
    return 0;
}

static int zfs_link(struct bfs *f, struct node *n, char *buf)
{
    const u8 *b = n->raw + 64 + 128 * n->raw[3];
    u32 size, hdr;
    if (n->raw[4] == 44) {      /* the last attribute, in the bonus, or alone in the spill block; its length is the header's last */
        u32 have = g16(n->raw + 10), k;
        hdr = (g16(b + 4) >> 10 & 63) << 3;
        for (k = hdr - 2; k >= 6 && !g16(b + k); k -= 2) {}
        if (have >= n->size + hdr + 16 && k >= 6 && g16(b + k) == n->size) { memcpy(buf, b + have - n->size, n->size); return 0; }
        if (!(n->raw[7] & 4) || !(b = zio(f->z, n->spill, &size))) return -1;
        hdr = (g16(b + 4) >> 10 & 63) << 3;
        if (hdr + n->size > size) return -1;
        memcpy(buf, b + hdr, n->size);
        return 0;
    }
    if (n->size + 264 <= g16(n->raw + 10)) { memcpy(buf, b + 264, n->size); return 0; }
    return dn_read(f->z, n->raw, 0, n->size, buf);
}

/* ---- the same for all of them ---- */

static int fs_mount(struct bfs *f, struct part *p)
{
    memset(f, 0, sizeof *f);
    f->p = *p;
    if (!ufs_mount(f)) f->kind = F_UFS;
    else if (!ext_mount(f)) f->kind = F_EXT;
    else if (!zfs_mount(f)) f->kind = F_ZFS;
    return f->kind ? 0 : -1;
}

static int fs_iget(struct bfs *f, u64 ino, struct node *n)
{
    n->ino = ino;
    return f->kind == F_UFS ? ufs_iget(f, ino, n) : f->kind == F_EXT ? ext_iget(f, ino, n) : zfs_iget(f, ino, n);
}

static int fs_read(struct bfs *f, struct node *n, u64 off, u64 len, void *buf)
{
    u8 *b = buf;
    if (off > n->size || len > n->size - off) return -1;
    if (f->kind == F_ZFS) return dn_read(f->z, n->raw, off, len, buf);
    while (len) {
        u64 lbn = off >> f->bsh, at = f->kind == F_UFS ? ufs_bmap(f, n, lbn) : ext_bmap(f, n, lbn), next;
        u32 in = (u32)off & (f->bs - 1);
        u64 run = f->bs - in;
        if (at == 1) return -1;
        while (at && run < len && run < 1048576) {      /* blocks that follow each other go in one read */
            next = f->kind == F_UFS ? ufs_bmap(f, n, (off + run) >> f->bsh) : ext_bmap(f, n, (off + run) >> f->bsh);
            if (next != at + in + run) break;
            run += f->bs;
        }
        if (run > len) run = len;
        if (!at) memset(b, 0, run); else if (dread(&f->p, at + in, run, b)) return -1;
        off += run; b += run; len -= run;
    }
    return 0;
}

static int fs_link(struct bfs *f, struct node *n, char *buf, size_t cap)
{
    if (n->size >= cap) return -1;
    buf[n->size] = 0;
    if (f->kind == F_ZFS) return zfs_link(f, n, buf);
    if (f->kind == F_UFS && n->size < 120 && !g64(n->raw + 24)) { memcpy(buf, n->raw + 112, n->size); return 0; }
    if (f->kind == F_EXT && n->size < 60 && !(g32(n->raw + 32) & 0x80000)) { memcpy(buf, n->raw + 40, n->size); return 0; }
    return fs_read(f, n, 0, n->size, buf);
}

static int fs_dir(struct bfs *f, struct node *n, dirfn *fn, void *arg)
{
    u64 off;
    u8 *b;
    int r = 0;
    if ((n->mode & N_FMT) != N_DIR) return -1;
    if (f->kind == F_ZFS) return zap_walk(f->z, n->raw, fn, arg);
    if (!(b = balloc(f->bs))) return -1;
    for (off = 0; off < n->size && r <= 0; off += f->bs) {
        u32 len = n->size - off < f->bs ? (u32)(n->size - off) : f->bs, i, rec;
        if (fs_read(f, n, off, len, b)) { r = -1; break; }
        for (i = 0; i + 8 <= len; i += rec) {
            u32 nl = f->kind == F_UFS ? b[i + 7] : b[i + 6];
            rec = g16(b + i + 4);
            if (rec < 8 || i + rec > len) break;
            if (g32(b + i) && nl && nl + 8 <= rec && !(nl == 1 && b[i + 8] == '.') && !(nl == 2 && b[i + 8] == '.' && b[i + 9] == '.'))
                if ((r = fn(arg, (char *)b + i + 8, nl, g32(b + i))) > 0) break;
        }
    }
    bfree(b, f->bs);
    return r;
}

/* a path to its node, through symbolic links */
static int fs_walk(struct bfs *f, const char *path, struct node *n)
{
    u64 up[32];
    int depth = 0, links = 0;
    char left[1024], tmp[1024];
    const char *p = left;
    b_cpy(left, path, sizeof left);
    up[0] = f->root;
    if (fs_iget(f, f->root, n)) return -1;
    for (;;) {
        struct find d;
        while (*p == '/') p++;
        if (!*p) return 0;
        d.name = p;
        for (d.len = 0; p[d.len] && p[d.len] != '/'; d.len++) {}
        p += d.len;
        if (d.len == 1 && d.name[0] == '.') continue;
        if (d.len == 2 && d.name[0] == '.' && d.name[1] == '.') { if (depth) depth--; if (fs_iget(f, up[depth], n)) return -1; continue; }
        if (fs_dir(f, n, find_fn, &d) <= 0) return -1;
        if (f->kind == F_ZFS) d.ino &= ((u64)1 << 48) - 1;
        if (fs_iget(f, d.ino, n)) return -1;
        if ((n->mode & N_FMT) == N_LNK) {
            if (++links > 8 || fs_link(f, n, tmp, sizeof tmp)) return -1;
            b_cat(tmp, p, sizeof tmp);
            memcpy(left, tmp, sizeof left);
            p = left;
            if (*p == '/') depth = 0;
            if (fs_iget(f, up[depth], n)) return -1;
            continue;
        }
        if (depth < 31) up[++depth] = d.ino; else return -1;
    }
}

/* a whole file with a NUL after it */
static u8 *fs_slurp(struct bfs *f, const char *path, u64 *len)
{
    struct node n;
    u8 *b;
    if (fs_walk(f, path, &n) || (n.mode & N_FMT) != N_REG || n.size > 1u << 30 || !(b = balloc(n.size + 1))) return 0;
    if (fs_read(f, &n, 0, n.size, b)) { bfree(b, n.size + 1); return 0; }
    b[n.size] = 0;
    if (len) *len = n.size;
    return b;
}

/* ---- the kernel's environment and what loader.conf asks for ---- */

#define B_MAXENV 600
static char *env[B_MAXENV];
static int nenv;

static int env_at(const char *name)
{
    size_t n = b_len(name);
    int i;
    for (i = 0; i < nenv; i++) if (b_pre(env[i], name) && env[i][n] == '=') return i;
    return -1;
}
static const char *env_get(const char *name) { int i = env_at(name); return i < 0 ? 0 : env[i] + b_len(name) + 1; }
static void env_unset(const char *name) { int i = env_at(name); if (i >= 0) env[i] = env[--nenv]; }
static void env_set(const char *name, const char *v)
{
    int i = env_at(name);
    size_t n = b_len(name) + b_len(v) + 2;
    char *s;
    if (i < 0) { if (nenv == B_MAXENV) return; i = nenv++; env[i] = 0; }
    if (!(s = balloc(n))) { env[i] = env[--nenv]; return; }
    b_cpy(s, name, n); b_cat(s, "=", n); b_cat(s, v, n);
    env[i] = s;
}
static void env_hex(const char *name, u64 v) { char b[20] = "0x"; b_hex(b + 2, v, 16); env_set(name, b); }

/* NAME_load, NAME_name and NAME_type say what to load with the kernel */
struct bmod { char name[64], path[128], type[40]; int load; };
#define B_MAXMOD 64
static struct bmod mods[B_MAXMOD];
static int nmods;

static struct bmod *mod_get(const char *s, size_t n)
{
    int i;
    if (n >= sizeof mods[0].name) return 0;
    for (i = 0; i < nmods; i++) if (b_len(mods[i].name) == n && b_pre(s, mods[i].name)) return &mods[i];
    if (nmods == B_MAXMOD) return 0;
    b_cpy(mods[nmods].name, s, n + 1);
    return &mods[nmods++];
}

static int mod_line(const char *name, const char *v)
{
    static const char *const end[] = { "_load", "_name", "_type", "_flags", "_before", "_after", "_error" };
    struct bmod *m;
    int i;
    for (i = 0; i < 7; i++) if (b_end(name, end[i])) break;
    if (i == 7) return 0;
    if (i > 2 || !(m = mod_get(name, b_len(name) - 5))) return 1;
    if (i == 0) m->load = b_yes(v); else b_cpy(i == 1 ? m->path : m->type, v, i == 1 ? sizeof m->path : sizeof m->type);
    return 1;
}

/* name="value" lines, # to the end of the line */
static void conf_parse(char *t)
{
    char *l, *e, *v, *q;
    for (l = t; l && *l; l = e) {
        for (e = l; *e && *e != '\n'; e++) {}
        if (*e) *e++ = 0;
        while (*l == ' ' || *l == '\t') l++;
        if (!*l || *l == '#') continue;
        for (v = l; *v && *v != '=' && *v != ' ' && *v != '#'; v++) {}
        if (*v != '=') continue;
        *v++ = 0;
        if (*v == '"') { for (q = ++v; *q && *q != '"'; q++) {} } else for (q = v; *q && *q != ' ' && *q != '\t' && *q != '#' && *q != '\r'; q++) {}
        *q = 0;
        if (b_eq(l, "exec") || b_eq(l, "loader_conf_files") || b_eq(l, "loader_conf_dirs")) continue;
        if (!mod_line(l, v)) env_set(l, v);
    }
}

static struct bfs root;

static void conf_file(const char *path)
{
    u64 n;
    char *t = (char *)fs_slurp(&root, path, &n);
    if (!t) return;
    conf_parse(t);
    bfree(t, n + 1);
}

struct names { char *v[64]; int n; const char *dir, *end; };
static int names_fn(void *a, const char *name, int len, u64 ino)
{
    struct names *l = a;
    char b[128];
    int i;
    (void)ino;
    if (len > 100 || l->n == 64) return 0;
    memcpy(b, name, len); b[len] = 0;
    if (l->end && !b_end(b, l->end)) return 0;
    for (i = l->n++; i > 0; i--) {
        const char *x = l->v[i - 1], *y = b;
        while (*x && *x == *y) x++, y++;
        if ((u8)*x <= (u8)*y) break;
        l->v[i] = l->v[i - 1];
    }
    l->v[i] = b_dup(b);
    return 0;
}
static void names(struct names *l, const char *dir, const char *end)
{
    struct node n;
    memset(l, 0, sizeof *l);
    l->end = end;
    if (!fs_walk(&root, dir, &n)) fs_dir(&root, &n, names_fn, l);
}

static struct { char v[16][64]; int n, sel; } kernels;

static void path3(char *d, size_t n, const char *a, const char *b, const char *c) { b_cpy(d, a, n); b_cat(d, b, n); b_cat(d, c, n); }

static void read_conf(void)
{
    struct names l;
    struct node n;
    char p[256];
    const char *k;
    int i;
    nenv = nmods = 0;
    conf_file("/boot/device.hints");
    conf_file("/boot/defaults/loader.conf");
    conf_file("/boot/loader.conf");
    names(&l, "/boot/loader.conf.d", ".conf");
    for (i = 0; i < l.n; i++) { path3(p, sizeof p, "/boot/loader.conf.d/", l.v[i], ""); conf_file(p); }
    conf_file("/boot/loader.conf.local");
    /* every directory in /boot with a kernel in it, the one loader.conf names first */
    kernels.n = kernels.sel = 0;
    if ((k = env_get("kernel"))) { path3(p, sizeof p, "/boot/", k, "/kernel"); if (!fs_walk(&root, p, &n)) b_cpy(kernels.v[kernels.n++], k, 64); }
    names(&l, "/boot", 0);
    for (i = 0; i < l.n && kernels.n < 16; i++) {
        path3(p, sizeof p, "/boot/", l.v[i], "/kernel");
        if ((!kernels.n || !b_eq(kernels.v[0], l.v[i])) && !fs_walk(&root, p, &n) && (n.mode & N_FMT) == N_REG) b_cpy(kernels.v[kernels.n++], l.v[i], 64);
    }
}

/* ---- Noel in memory ----
 *
 * the kernel is linked for 2 MB and may sit at any 2 MB of memory; X is an address as if it were at 2 MB, at(X) where
 * that really is. after it come the modules, the environment and the list of it all, md, as FreeBSD's loader makes it */

#define X0 0x200000ull
static u8 *stage;           /* where X0 is */
static u64 stage_n, xend;

static u8 *at(u64 x) { return stage + (x - X0); }
static u64 up(u64 v, u64 a) { return a > 1 ? (v + a - 1) & ~(a - 1) : v; }

struct bfile { char name[128]; const char *type; u8 *b; u64 n, x, size; u8 md[4096], *shdr; u32 mdn, shdrn; };
#define B_MAXFILE 65
static struct bfile *files;
static int nfiles;

static void md_put(u8 **p, u32 type, const void *v, u32 n, u8 *base)
{
    memcpy(*p, &type, 4); memcpy(*p + 4, &n, 4); memcpy(*p + 8, v, n);
    *p = base + up((u64)(*p + 8 - base) + n, 8);
}
static void md_add(struct bfile *f, u32 type, const void *v, u32 n)
{
    u8 *p = f->md + f->mdn;
    if (f->mdn + n + 16 > sizeof f->md) return;
    md_put(&p, 0x8000 | type, v, n, f->md);
    f->mdn = p - f->md;
}

static struct bfile *file_add(const char *path, const char *type)
{
    struct bfile *f;
    if (nfiles == B_MAXFILE) return 0;
    f = &files[nfiles];
    memset(f, 0, sizeof *f);
    if (!(f->b = fs_slurp(&root, path, &f->n))) return 0;
    b_cpy(f->name, path, sizeof f->name);
    f->type = type;
    nfiles++;
    return f;
}

#define PH(f, i) ((f)->b + g64((f)->b + 32) + 56 * (i))
#define SH(f, i) ((f)->b + g64((f)->b + 40) + 64 * (i))

static int elf_ok(struct bfile *f, int type)
{
    u8 *h = f->b;
    return f->n > 64 && g32(h) == 0x464c457f && h[4] == 2 && h[5] == 1 && g16(h + 16) == type && g16(h + 18) == 62 && g16(h + 54) == (type == 2 ? 56 : 0) &&
        g16(h + 58) == 64 && g64(h + 40) <= f->n && (u64)g16(h + 60) * 64 <= f->n - g64(h + 40) &&
        g64(h + 32) <= f->n && (u64)g16(h + 56) * g16(h + 54) <= f->n - g64(h + 32);
}

/* the most room a file can take */
static u64 file_room(struct bfile *f)
{
    u64 n = f->n + 65536, x;
    int i;
    if (f == files) {
        for (x = 0, i = 0; i < g16(f->b + 56); i++) if (g32(PH(f, i)) == 1 && g64(PH(f, i) + 24) + g64(PH(f, i) + 40) > x) x = g64(PH(f, i) + 24) + g64(PH(f, i) + 40);
        return x + n;
    }
    if (g32(f->b) == 0x464c457f) for (i = 0; i < g16(f->b + 60); i++) if (g32(SH(f, i) + 4) == 8) n += g64(SH(f, i) + 32) + 4096;
    return n + 16 * 4096;
}

static int put_kernel(struct bfile *f)
{
    u8 *h = f->b;
    u64 x = 0, sym, v;
    int i, k, st = -1;
    for (i = 0; i < g16(h + 56); i++) {
        u8 *p = PH(f, i);
        u64 off = g64(p + 8), pa = g64(p + 24), fsz = g64(p + 32), msz = g64(p + 40);
        if (g32(p) == 2) { v = g64(p + 16); md_add(f, 5, &v, 8); }      /* _DYNAMIC */
        if (g32(p) != 1) continue;
        if (pa < X0 || fsz > msz || off > f->n || fsz > f->n - off || pa - X0 + msz > stage_n) return -1;
        memcpy(at(pa), h + off, fsz);
        memset(at(pa) + fsz, 0, msz - fsz);
        if (pa + msz > x) x = pa + msz;
    }
    if (!x) return -1;
    f->x = X0;
    x = up(x, 8);
    for (i = 0; i < g16(h + 60); i++) if (g32(SH(f, i) + 4) == 2) st = i;
    if (st >= 0) {
        sym = x;
        for (i = st, k = 0; k < 2; k++, i = g32(SH(f, st) + 40)) {
            u64 off, n;
            if (i >= g16(h + 60)) return -1;
            off = g64(SH(f, i) + 24); n = g64(SH(f, i) + 32);
            if (off > f->n || n > f->n - off) return -1;
            memcpy(at(x), &n, 8); x += 8;
            memcpy(at(x), h + off, n); x = up(x + n, 8);
        }
        md_add(f, 3, &sym, 8); md_add(f, 4, &x, 8);
    }
    md_add(f, 2, h, 64);
    f->size = x - f->x;
    xend = x;
    return 0;
}

/* a .ko: its sections one after the other, and the header table with where they went */
static int put_module(struct bfile *f)
{
    u8 *h = f->b, *s;
    int n = g16(h + 60), i, st = -1, ss;
    u64 x = xend = up(xend, 4096), v;
#define PLACE(i) (x = up(x, g64(SH(f, i) + 48)), v = x, memcpy(s + 64 * (i) + 16, &v, 8), x += g64(SH(f, i) + 32))
    f->shdrn = 64 * n;
    if (!(s = f->shdr = balloc(f->shdrn))) return -1;
    memcpy(s, SH(f, 0), f->shdrn);
    for (i = 0; i < n; i++) memset(s + 64 * i + 16, 0, 8);
    for (i = 0; i < n; i++) {
        u32 t = g32(SH(f, i) + 4);
        if (g64(SH(f, i) + 32) && (t == 1 || t == 8 || t == 14 || t == 15 || t == 0x70000001) && g64(SH(f, i) + 8) & 2) PLACE(i);
        if (t == 2) st = i;
    }
    ss = st < 0 ? n : (int)g32(SH(f, st) + 40);
    if (ss >= n || g16(h + 62) >= n) return -1;
    PLACE(st); PLACE(ss); PLACE(g16(h + 62));
    for (i = 0; i < n; i++) {
        u32 t = g32(SH(f, i) + 4), to = g32(SH(f, i) + 44);
        if ((t == 4 || t == 9) && to < (u32)n && g64(SH(f, to) + 8) & 2) PLACE(i);
    }
    if (x - X0 > stage_n) return -1;
    memset(at(xend), 0, x - xend);
    for (i = 0; i < n; i++) {
        u64 off = g64(SH(f, i) + 24), len = g64(SH(f, i) + 32);
        if (!g64(s + 64 * i + 16) || g32(SH(f, i) + 4) == 8) continue;
        if (off > f->n || len > f->n - off) return -1;
        memcpy(at(g64(s + 64 * i + 16)), h + off, len);
    }
    f->x = xend; f->size = x - xend;
    md_add(f, 2, h, 64);
    xend = x;
    return 0;
}

static u64 stage_alloc(u64 n);      /* 2 MB aligned, below 4 GB; how much it got */
static int machine_md(struct bfile *k);     /* the screen, the memory map; after this the firmware is gone */
static u8 *machine_big(u8 *q, u8 *base);  /* what is too big for md: the memory map */
static void enter(u64 entry, u64 modulep, u64 kernend) __attribute__((noreturn));

/* the modules of loader.conf, each tried where the kernel is and in /boot/modules */
static void load_modules(const char *kdir)
{
    char p[256];
    int i;
    for (i = 0; i < nmods; i++) {
        struct bmod *m = &mods[i];
        const char *n = m->path[0] ? m->path : m->name;
        struct bfile *f = 0;
        if (!m->load) continue;
        if (m->type[0]) { if (n[0] == '/') f = file_add(n, m->type); }      /* not a module: microcode and the like */
        else {
            const char *ko = b_end(n, ".ko") ? "" : ".ko";
            if (n[0] == '/') { path3(p, sizeof p, n, ko, ""); f = file_add(p, "elf obj module"); }
            if (!f) { path3(p, sizeof p, kdir, "/", n); b_cat(p, ko, sizeof p); f = file_add(p, "elf obj module"); }
            if (!f) { path3(p, sizeof p, "/boot/modules/", n, ko); f = file_add(p, "elf obj module"); }
            if (f && !elf_ok(f, 1)) { nfiles--; f = 0; }
            if (!f) { put("mag-boot: no module "); put(n); put("\n"); }
        }
        if (f) { put("  "); put(f->name); put("\n"); }
    }
}

static u32 howto(void)
{
    static const struct { const char *n; u32 f; } t[] = { { "boot_askname", 1 }, { "boot_single", 2 }, { "boot_dfltroot", 0x20 }, { "boot_ddb", 0x40 },
        { "boot_verbose", 0x800 }, { "boot_serial", 0x1000 }, { "boot_cdrom", 0x2000 }, { "boot_gdb", 0x8000 }, { "boot_mute", 0x10000 },
        { "boot_pause", 0x100000 }, { "boot_multicons", 0x20000000 } };
    const char *c = env_get("console"), *v;
    u32 r = 0;
    size_t i;
    for (i = 0; i < sizeof t / sizeof *t; i++) if ((v = env_get(t[i].n)) && b_low(*v) != 'n' && *v != '0') r |= t[i].f;
    if (c && b_eq(c, "comconsole")) r |= 0x1000;
    if (c && b_eq(c, "nullconsole")) r |= 0x10000;
    return r;
}

/* what / is, when loader.conf does not say: fstab's line, or where we are */
static void root_from(void)
{
    char *t, *l, v[300];
    u64 n;
    int i;
    if (env_get("vfs.root.mountfrom")) return;
    if (root.kind != F_ZFS && (t = (char *)fs_slurp(&root, "/etc/fstab", &n))) {
        for (l = t; *l; ) {
            char *w[4];
            for (i = 0; i < 4 && *l && *l != '\n'; i++) {
                while (*l == ' ' || *l == '\t') l++;
                for (w[i] = l; *l && *l != ' ' && *l != '\t' && *l != '\n'; l++) {}
                if (*l && *l != '\n') *l++ = 0;
            }
            if (i == 4 && w[0][0] != '#' && b_eq(w[1], "/")) {
                if (*l == '\n') *l++ = 0;
                path3(v, sizeof v, w[2], ":", w[0]);
                env_set("vfs.root.mountfrom", v); env_set("vfs.root.mountfrom.options", w[3]);
                return;
            }
            while (*l && *l != '\n') l++;
            if (*l) l++;
        }
    }
    if (root.kind == F_ZFS) env_set("vfs.root.mountfrom", root.mountfrom);
    else if (root.label[0]) {
        path3(v, sizeof v, root.kind == F_UFS ? "ufs:/dev/ufs/" : "ext2fs:/dev/ext2fs/", root.label, "");
        env_set("vfs.root.mountfrom", v);
    }
}

static void safe_graphics(void)     /* the gpu service reads the variable; these keep loader.conf's drivers out too */
{
    int i;
    if (!b_yes(env_get("chamesle.safe_graphics"))) return;
    for (i = 0; i < nmods; i++) if (b_eq(mods[i].name, "i915kms") || b_eq(mods[i].name, "amdgpu") || b_eq(mods[i].name, "radeonkms") || b_eq(mods[i].name, "drm")) mods[i].load = 0;
}

/* comes back only when it could not */
static void fail(const char *s, const char *t) { text(); put("mag-boot: "); put(s); put(t); put("\n"); trace(s, t); }

static void start(void)
{
    char dir[128], p[256];
    u64 need = 0, entry, envx, mdx, kend;
    u32 h, i;
    u8 *q, *base;
    struct bfile *k;
    int hole;
    if (!kernels.n) { fail("there is no kernel in /boot", ""); return; }
    path3(dir, sizeof dir, "/boot/", kernels.v[kernels.sel], "");
    path3(p, sizeof p, dir, "/kernel", "");
    if (!files && !(files = balloc(sizeof *files * B_MAXFILE))) { fail("out of memory", ""); return; }
    for (i = 0; i < (u32)nfiles; i++) bfree(files[i].b, files[i].n + 1);
    nfiles = 0;
    root_from();
    safe_graphics();
    put("Noel, "); put(p); put("\n");
    if (!(k = file_add(p, "elf kernel")) || !elf_ok(k, 2)) { fail("can't load kernel ", p); return; }
    load_modules(dir);
    env_set("kernelname", p);
    env_set("loader", "mag-boot");
    env_set("kernel_path", p);
    path3(p, sizeof p, dir, ";", env_get("module_path") ? env_get("module_path") : "/boot/modules");
    if (!env_get("module_path") || !b_pre(env_get("module_path"), dir)) env_set("module_path", p);
    for (i = 0; i < (u32)nfiles; i++) need += file_room(&files[i]);
    need += 4 << 20;            /* the environment and the list */
    /* the kernel makes its first page tables right after what it is given */
    if (!(stage_n = stage_alloc(need + (24 << 20)))) { fail("not enough memory below 4 GB", ""); return; }
    if (put_kernel(k)) { fail("the kernel is damaged", ""); return; }
    for (i = 1; i < (u32)nfiles; i++) {
        struct bfile *f = &files[i];
        if (f->type[0] == 'e' && b_eq(f->type, "elf obj module")) { if (put_module(f)) { fail("damaged: ", f->name); return; } }
        else { f->x = up(xend, 4096); f->size = f->n; memcpy(at(f->x), f->b, f->n); xend = f->x + f->n; }
    }
    trace("started ", k->name);
    entry = g64(k->b + 24);
    envx = up(xend, 4096);
    for (q = at(envx), i = 0; i < (u32)nenv; i++) { size_t n = b_len(env[i]) + 1; memcpy(q, env[i], n); q += n; }
    *q++ = 0;
    mdx = up(envx + (u64)(q - at(envx)), 4096);
    h = howto();
    md_add(k, 7, &h, 4); md_add(k, 6, &envx, 8);
    hole = k->mdn + 8;
    kend = 0; md_add(k, 8, &kend, 8);
    md_add(k, 0x1006, &mdx, 8);
    base = q = at(mdx);
    for (i = 0; i < (u32)nfiles; i++) {
        struct bfile *f = &files[i];
        md_put(&q, 1, f->name, b_len(f->name) + 1, base);
        md_put(&q, 2, f->type, b_len(f->type) + 1, base);
        md_put(&q, 3, &f->x, 8, base);
        md_put(&q, 4, &f->size, 8, base);
        if (i == 0) {       /* the memory map is the last thing the firmware is asked */
            u8 *m;
            if (machine_md(k)) { fail("the firmware would not let go", ""); return; }
            m = q;
            memcpy(q, k->md, k->mdn); q += k->mdn;
            hole += m - base;
            q = machine_big(q, base);
        } else {
            memcpy(q, f->md, f->mdn); q += f->mdn;
            if (f->shdr) md_put(&q, 0x8000 | 9, f->shdr, f->shdrn, base);
        }
    }
    memset(q, 0, 8); q += 8;
    kend = up(mdx + (u64)(q - base), 4096);
    memcpy(base + hole, &kend, 8);
    enter(entry, mdx, kend);
}

/* ---- the menu ---- */

struct bentry { char title[80], path[256], opts[256]; };
#define B_MAX 8
static struct bentry ent[B_MAX];
static int nent;
static void chain(struct bentry *e);
static void start(void);
static void machine_env(void);          /* acpi.rsdp, smbios */
static void reboot(int off);
static void logo(void);
static struct part *root_part;

static int readline(const char *prompt, char *s, size_t cap)
{
    size_t n = b_len(s);
    char c[2] = { 0, 0 };
    int k;
    put(prompt); put(s);
    for (;;) {
        k = getkey(-1);
        if (k == 27) { put("\n"); return 0; }
        if (k == '\r' || k == '\n') { put("\n"); return 1; }
        if (k == 8 || k == 127) { if (n) { s[--n] = 0; put("\b \b"); } continue; }
        if (k >= ' ' && k < 127 && n + 1 < cap) { s[n++] = c[0] = (char)k; s[n] = 0; put(c); }
    }
}

static int ls_fn(void *a, const char *name, int len, u64 ino)
{
    char b[84];
    int *n = a;
    (void)ino;
    if (len > 80) len = 80;
    memcpy(b, name, len); b[len] = 0;
    put(b); put("\n");
    if (++*n % 22 == 0) { put("-- more, q stops --"); if (getkey(-1) == 'q') { put("\n"); return 1; } put("\r                   \r"); }
    return 0;
}

static void prompt(void)
{
    static char line[256];
    char *a, *v;
    struct node n;
    int i, k;
    put("\nset NAME=VALUE, unset NAME, show, ls DIR, cat FILE, lsdev, boot [KERNEL], menu, reboot, poweroff\n");
    for (;;) {
        line[0] = 0;
        if (!readline("mag-boot> ", line, sizeof line)) continue;
        for (a = line; *a && *a != ' '; a++) {}
        if (*a) *a++ = 0;
        while (*a == ' ') a++;
        if (b_eq(line, "set") || b_eq(line, "unset")) {
            for (v = a; *v && *v != '='; v++) {}
            if (!*a) { put("which?\n"); continue; }
            if (line[0] == 'u') { env_unset(a); continue; }
            if (*v) *v++ = 0;
            if (*v == '"') { v++; k = b_len(v); if (k && v[k - 1] == '"') v[k - 1] = 0; }
            if (!mod_line(a, v)) env_set(a, v);
        } else if (b_eq(line, "show")) {
            for (i = k = 0; i < nenv; i++) if (!*a || b_pre(env[i], a)) if (ls_fn(&k, env[i], b_len(env[i]), 0)) break;
        } else if (b_eq(line, "ls")) {
            if (fs_walk(&root, *a ? a : "/", &n)) { put(a); put(": not there\n"); continue; }
            k = 0; fs_dir(&root, &n, ls_fn, &k);
        } else if (b_eq(line, "cat")) {
            u64 len;
            char *t = (char *)fs_slurp(&root, a, &len);
            if (!t) { put(a); put(": not there\n"); continue; }
            put(t); bfree(t, len + 1);
        } else if (b_eq(line, "lsdev")) {
            for (i = 0; i < ndisks; i++) { put("disk"); put(b_dec(i)); put("  "); put(b_dec((u32)(disks[i].n >> (30 - disks[i].shift)))); put(" GB"); put(root_part && root_part->d == &disks[i] ? "  Chamesle is here, partition " : "\n"); if (root_part && root_part->d == &disks[i]) { put(b_dec(root_part->num)); put("\n"); } }
        } else if (b_eq(line, "boot")) {
            for (i = 0; *a && i < kernels.n; i++) if (b_eq(kernels.v[i], a)) { kernels.sel = i; break; }
            if (*a && i == kernels.n) { put(a); put(": no such kernel\n"); continue; }
            start();
        } else if (b_eq(line, "menu") || b_eq(line, "exit")) return;
        else if (b_eq(line, "reboot")) reboot(0);
        else if (b_eq(line, "poweroff")) reboot(1);
        else if (*line) { put(line); put(": no such command\n"); }
    }
}

static void flip(const char *name) { if (b_yes(env_get(name))) env_unset(name); else env_set(name, "YES"); }

/* loader.conf's loader_entry_N="Title|name=value": Chamesle again, with that in its environment */
static void loader_entries(void)
{
    char k[] = "loader_entry_1", *v, *p;
    for (; k[13] <= '4' && nent < B_MAX; k[13]++) {
        if (!(v = (char *)env_get(k))) continue;
        for (p = v; *p && *p != '|'; p++) {}
        if (!*p) continue;
        b_cpy(ent[nent].title, v, (size_t)(p - v) + 1 < sizeof ent->title ? (size_t)(p - v) + 1 : sizeof ent->title);
        b_cpy(ent[nent].opts, p + 1, sizeof ent->opts);
        ent[nent++].path[0] = 0;
    }
}

static void go(struct bentry *m)
{
    char name[64], *v;
    if (m->path[0]) { chain(m); return; }
    b_cpy(name, m->opts, sizeof name);
    for (v = name; *v && *v != '='; v++) {}
    if (*v) *v++ = 0;
    env_set(name, v);
    start();
    env_unset(name);
}

static const char *start_title(const char *s) { const char *t = env_get("loader_start_title"); return t ? t : s; }

static void line(int sel, int me, const char *key, const char *s, const char *t)
{
    color(sel == me);
    put("   "); put(key); put("  "); put(s); put(t); put(" ");
    color(0);
    put("\n");
}

static void menu(void)
{
    const char *d = env_get("autoboot_delay"), *t;
    long left = d ? (b_low(*d) == 'n' ? -1 : b_num(d) * 1000L) : 5000;
    int sel = 0, i, k, all;
    if (picture(d ? left : 2000)) left = -1;
    if (left == 0 && getkey(300) != 0) left = -1;
    if (left == 0) start();
    for (;;) {
        cls();
        t = env_get("loader_menu_title");
        put("\n   "); put(t ? t : "Chamesle"); put("\n\n");
        line(sel, 0, "1", start_title("Start"), "");
        line(sel, 1, "2", "Start in single user mode", "");
        line(sel, 2, "3", "mag-boot prompt", "");
        line(sel, 3, "4", "Restart", "");
        put("\n");
        line(sel, 4, "5", "Kernel: ", kernels.n ? kernels.v[kernels.sel] : "none");
        line(sel, 5, "6", "Safe graphics: ", b_yes(env_get("chamesle.safe_graphics")) ? "on" : "off");
        line(sel, 6, "7", "Verbose: ", b_yes(env_get("boot_verbose")) ? "on" : "off");
        all = 7 + nent;
        if (nent) put("\n");
        for (i = 0; i < nent; i++) line(sel, 7 + i, i < 2 ? (i ? "9" : "8") : " ", ent[i].title, "");
        put("\n");
        if (left > 0) { put("   Starting in "); put(b_dec((u32)((left + 999) / 1000))); put(" seconds, any key stops that\n"); }
        logo();
        k = getkey(left > 0 ? (left > 1000 ? 1000 : left) : -1);
        if (!k) { if ((left -= 1000) <= 0) { left = -1; put("\n"); start(); getkey(-1); } continue; }
        left = -1;
        if (k == K_UP) { sel = sel ? sel - 1 : all - 1; continue; }
        if (k == K_DOWN) { sel = sel + 1 < all ? sel + 1 : 0; continue; }
        i = k == '\r' || k == '\n' ? sel : k >= '1' && k < '1' + all && k <= '9' ? k - '1' : -1;
        if (k == 27) i = 2;
        if (i < 0) continue;
        sel = i;
        if (i > 1 && i != 2 && i < 4) reboot(0);
        if (i == 4) { if (kernels.n) kernels.sel = (kernels.sel + 1) % kernels.n; continue; }
        if (i == 5) { flip("chamesle.safe_graphics"); continue; }
        if (i == 6) { flip("boot_verbose"); continue; }
        put("\n");
        if (i == 2) { prompt(); continue; }
        if (i >= 7) go(&ent[i - 7]);
        else {
            if (i == 1) env_set("boot_single", "YES");
            start();
            env_unset("boot_single");
        }
        put("press a key\n");
        getkey(-1);
    }
}

/* the first partition with Chamesle's kernel on it, the disk we came from first */
static int find_root(void)
{
    static struct part p, best;
    struct node n;
    int pass, d, i;
    u8 *h = balloc(4096), *t;
    for (pass = 0; h && pass < 2; pass++)
        for (d = 0; d < ndisks; d++) {
            struct part whole = { &disks[d], 0, disks[d].n << disks[d].shift, 0 };
            u32 ss = 1u << disks[d].shift, esz, cnt;
            u64 at;
            if (disks[d].first != !pass) continue;
            if (dread(&whole, ss, ss < 4096 ? 512 : 4096, h) || g64(h) != 0x5452415020494645ull) continue;
            esz = g32(h + 84); cnt = g32(h + 80); at = g64(h + 72);
            if (esz < 128 || esz > 4096 || cnt > 256 || !(t = balloc((u64)esz * cnt))) continue;
            if (!dread(&whole, at << disks[d].shift, (u64)esz * cnt, t))
                for (i = 0; i < (int)cnt; i++) {
                    u8 *e = t + esz * i;
                    u32 ty = g32(e);
                    /* freebsd-ufs, freebsd-zfs, Linux data, Linux x86-64 root */
                    if (ty != 0x516e7cb6 && ty != 0x516e7cba && ty != 0x0fc63daf && ty != 0x4f68bce3) continue;
                    p.d = &disks[d]; p.at = g64(e + 32) << disks[d].shift; p.len = ((g64(e + 40) - g64(e + 32)) + 1) << disks[d].shift; p.num = i + 1;
                    if (fs_mount(&root, &p) || (fs_walk(&root, "/boot/noel/kernel", &n) && fs_walk(&root, "/boot/loader.conf", &n))) continue;
                    best = p; root_part = &best;
                    return 0;
                }
            bfree(t, (u64)esz * cnt);
        }
    return -1;
}

static void run(void)
{
    if (find_root()) { fail("no disk here has Chamesle on it", ""); if (!nent) { put("press a key to restart\n"); getkey(-1); reboot(0); } }
    else { read_conf(); loader_entries(); machine_env(); }
    menu();
}

#ifndef MAG_BOOTTEST
/* ---- what the kernel is told about the machine ---- */

static void smbios_str(const u8 *s, int at, const char *name)
{
    const char *p = (const char *)s + s[1];
    int k = at < s[1] ? s[at] : 0;
    if (!k) return;
    while (--k && *p) p += b_len(p) + 1;
    if (*p) env_set(name, p);
}

static void smbios(const u8 *t, u32 len, int ver)
{
    static const struct { u8 type, at; const char *name; } s[] = {
        { 0, 4, "smbios.bios.vendor" }, { 0, 5, "smbios.bios.version" }, { 0, 8, "smbios.bios.reldate" },
        { 1, 4, "smbios.system.maker" }, { 1, 5, "smbios.system.product" }, { 1, 6, "smbios.system.version" }, { 1, 7, "smbios.system.serial" },
        { 1, 0x19, "smbios.system.sku" }, { 1, 0x1a, "smbios.system.family" },
        { 2, 4, "smbios.planar.maker" }, { 2, 5, "smbios.planar.product" }, { 2, 6, "smbios.planar.version" }, { 2, 7, "smbios.planar.serial" },
        { 3, 4, "smbios.chassis.maker" }, { 3, 6, "smbios.chassis.version" }, { 3, 7, "smbios.chassis.serial" } };
    const u8 *p = t, *e = t + len;
    size_t i;
    u32 seen = 0;
    while (p + 4 <= e && p[1] >= 4) {
        const u8 *q;
        if (p[0] < 4 && !(seen >> p[0] & 1)) {
            seen |= 1 << p[0];
            for (i = 0; i < sizeof s / sizeof *s; i++) if (s[i].type == p[0]) smbios_str(p, s[i].at, s[i].name);
            if (p[0] == 1 && p[1] >= 0x18) {
                char b[40], *o = b;
                const u8 *u = p + 8;
                static const char w[] = { 3, 2, 1, 0, -1, 5, 4, -1, 7, 6, -1, 8, 9, -1, 10, 11, 12, 13, 14, 15 };
                for (i = 0; i < sizeof w; i++) if (w[i] < 0) *o++ = '-'; else { b_hex(o, u[(int)w[i]], 2); o += 2; }
                *o = 0;
                env_set("smbios.system.uuid", b);
            }
        }
        if (p[0] == 127) break;
        for (q = p + p[1]; q + 1 < e && (q[0] || q[1]); q++) {}
        p = q + 2;
    }
    { char b[16]; path3(b, sizeof b, b_dec(ver >> 8), ".", b_dec(ver & 255)); env_set("smbios.version", b); }
}

static void acpi(const u8 *r)
{
    char b[8];
    env_hex("acpi.rsdp", (size_t)r);
    env_set("acpi.revision", b_dec(r[15] ? r[15] : 1));
    memcpy(b, r + 9, 6); b[6] = 0;
    env_set("acpi.oem", b);
    env_hex("acpi.rsdt", g32(r + 16));
    if (r[15] >= 2) { env_hex("acpi.xsdt", g64(r + 24)); env_set("acpi.xsdt_length", b_dec(g32(r + 20))); }
}

/* the kernel's first page tables, in nine pages of pt: 4 GB as they are, and the last 2 GB on the kernel. gives a small
 * stack in the tenth, whose first half has room for code */
static u64 *tables(u64 *t)
{
    u64 *p3l = t + 512, *p3u = t + 1024, *p2 = t + 1536, *p2u = t + 1536 + 2048;
    int i;
    t[0] = (size_t)p3l | 3; t[511] = (size_t)p3u | 3;
    for (i = 0; i < 4; i++) p3l[i] = (size_t)(p2 + 512 * i) | 3;
    for (i = 0; i < 2048; i++) p2[i] = (u64)i << 21 | 0x83;
    p3u[510] = (size_t)p2u | 3; p3u[511] = (size_t)(p2u + 512) | 3;
    p2u[0] = 0x83;
    for (i = 1; i < 1024; i++) p2u[i] = ((u64)(size_t)stage + ((u64)(i - 1) << 21)) | 0x83;
    return t + 9 * 512 + 256;
}

#endif

#ifdef MAG_EFI
/* ---- UEFI ---- */

static EFI_SYSTEM_TABLE *ST;
static EFI_BOOT_SERVICES *BS;
static EFI_HANDLE self, espdev;

static int pic;         /* the picture is on the screen, put() says nothing */

static void put(const char *s)
{
    CHAR16 buf[130];
    int n = 0;
    if (pic) return;
    for (; *s; s++) {
        if (*s == '\n') buf[n++] = '\r';
        buf[n++] = (u8)*s;
        if (n >= 120 || !s[1]) { buf[n] = 0; ST->ConOut->OutputString(ST->ConOut, buf); n = 0; }
    }
}
static void cls(void) { ST->ConOut->SetAttribute(ST->ConOut, EFI_LIGHTGRAY); ST->ConOut->ClearScreen(ST->ConOut); }
static void color(int sel) { ST->ConOut->SetAttribute(ST->ConOut, sel ? EFI_WHITE | EFI_BG_BLUE : EFI_LIGHTGRAY); }

static int getkey(long ms)
{
    EFI_INPUT_KEY k;
    for (;;) {
        if (ST->ConIn->ReadKeyStroke(ST->ConIn, &k) == EFI_SUCCESS) {
            if (k.UnicodeChar) return k.UnicodeChar < 128 ? k.UnicodeChar : '?';
            if (k.ScanCode == SCAN_UP || k.ScanCode == SCAN_LEFT) return K_UP;
            if (k.ScanCode == SCAN_DOWN || k.ScanCode == SCAN_RIGHT) return K_DOWN;
            if (k.ScanCode == SCAN_ESC) return 27;
            continue;
        }
        if (ms == 0) return 0;
        BS->Stall(10000);
        if (ms > 0) ms = ms > 10 ? ms - 10 : 0;
    }
}

/* efivar -p -n 6d61672d-626f-6f74-8000-4368616d6573-MagBoot */
static void trace(const char *s, const char *t)
{
    static const EFI_GUID id = { 0x6d61672d, 0x626f, 0x6f74, { 0x80, 0x00, 0x43, 0x68, 0x61, 0x6d, 0x65, 0x73 } };
    static const CHAR16 name[] = { 'M', 'a', 'g', 'B', 'o', 'o', 't', 0 };
    char b[200];
    b_cpy(b, s, sizeof b); b_cat(b, t, sizeof b);
    ST->RuntimeServices->SetVariable((CHAR16 *)name, (EFI_GUID *)&id, 7, b_len(b), b);
}

static void reboot(int off) { ST->RuntimeServices->ResetSystem(off ? EFI_RESET_SHUTDOWN : EFI_RESET_COLD, 0, 0, 0); }

/* pages, so that a disk can write to them and big ones do not break a small pool */
static void *balloc(u64 n)
{
    EFI_PHYSICAL_ADDRESS a = 0xffffffff;
    void *p;
    if (n < 4096) {
        if (BS->AllocatePool(EFI_LOADER_DATA, (UINTN)n, &p) != EFI_SUCCESS) return 0;
    } else {
        if (BS->AllocatePages(1, EFI_LOADER_DATA, (UINTN)((n + 4095) >> 12), &a) != EFI_SUCCESS) return 0;
        p = (void *)(UINTN)a;
    }
    memset(p, 0, (size_t)n);
    return p;
}
static void bfree(void *p, u64 n)
{
    if (!p) return;
    if (n < 4096) BS->FreePool(p); else BS->FreePages((UINTN)p, (UINTN)((n + 4095) >> 12));
}

static int disk_io(struct disk *d, u64 lba, u32 n, void *buf)
{
    EFI_BLOCK_IO *b = d->h;
    return b->ReadBlocks(b, b->Media->MediaId, lba, (UINTN)n << d->shift, buf) == EFI_SUCCESS ? 0 : -1;
}

static UINTN dp_len(EFI_DEVICE_PATH *p)
{
    EFI_DEVICE_PATH *n = p;
    while (n->Type != DP_END) n = (EFI_DEVICE_PATH *)((u8 *)n + (n->Length[0] | n->Length[1] << 8));
    return (u8 *)n - (u8 *)p;
}

static void find_disks(void)
{
    EFI_HANDLE *h;
    EFI_BLOCK_IO *b;
    EFI_DEVICE_PATH *me = 0, *dp;
    UINTN n, i, l;
    if (BS->LocateHandleBuffer(2, &EFI_BLOCK_IO_GUID, 0, &n, &h) != EFI_SUCCESS) return;
    BS->HandleProtocol(espdev, &EFI_DEVICE_PATH_GUID, (void **)&me);
    for (i = 0; i < n && ndisks < B_MAXDISK; i++) {
        struct disk *d = &disks[ndisks];
        if (BS->HandleProtocol(h[i], &EFI_BLOCK_IO_GUID, (void **)&b) != EFI_SUCCESS || !b->Media->MediaPresent || b->Media->LogicalPartition ||
            b->Media->BlockSize < 512 || b->Media->BlockSize > 4096 || b->Media->BlockSize & (b->Media->BlockSize - 1)) continue;
        d->h = b;
        for (d->shift = 9; 1u << d->shift < b->Media->BlockSize; d->shift++) {}
        d->n = b->Media->LastBlock + 1;
        d->unit = ndisks;
        d->first = 0;
        if (me && BS->HandleProtocol(h[i], &EFI_DEVICE_PATH_GUID, (void **)&dp) == EFI_SUCCESS && (l = dp_len(dp)) <= dp_len(me))
            d->first = !memcmp(dp, me, l);
        ndisks++;
    }
}

/* ---- the picture: a grey screen, the C, a wheel that turns while it loads, and the disks to choose from ---- */

#define GREY 0xdadada
#define DARK 0x6e7278
#define INK 0x3c3f44

static EFI_GRAPHICS_OUTPUT *gop;
static int sw, sh, big, dsize, dsel, phase;     /* the screen, 2 on a dense one; for the shapes: their size, chosen, the wheel */
static u64 beat, last;                          /* a twelfth of a second, in cycles */

/* 0 to 2, the ring of the C at a point of 0 to 1330 each way, or -1: three rings cut open, three bars each side of the
 * middle, a quarter turn clockwise, as the vector logo has it */
static int ring(int x, int y)
{
    static const short r[3][2] = { { 471, 579 }, { 301, 409 }, { 131, 239 } };
    static const short ends[3][2] = { { 1607, 1585 }, { 1545, 1523 }, { 1538, 1517 } }, low[3][2] = { { 1396, 1375 }, { 1430, 1409 }, { 1464, 1443 } };
    int X = 300 + y, Y = 1630 - x, dx = X - 902, dy = Y - 911, d = dx * dx + dy * dy, ay = dy < 0 ? -dy : dy, k;
    for (k = 0; k < 3; k++) {
        int in = r[k][0], out = r[k][1];
        if (dx <= 0) { if (d >= in * in && d <= out * out) return k; }
        else if (ay >= in && ay <= out) {
            int t = dy < 0 ? out + dy : ay - in;    /* down from the bar's top */
            const short *e = dy < 0 ? ends[k] : low[k];
            if (X <= e[0] - (e[0] - e[1]) * t / (out - in)) return k;
        }
    }
    return -1;
}

/* a shape gives the colour at a point, in half pixels; four points make a pixel */
static void draw(u32 (*shape)(int, int), int x0, int y0, int w, int h)
{
    u32 *px = balloc((u64)w * h * 4);
    int x, y, i;
    if (!px) return;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            u32 r = 0, g = 0, b = 0;
            for (i = 0; i < 4; i++) {
                u32 c = shape(x * 2 + (i & 1), y * 2 + (i >> 1));
                r += c >> 16; g += c >> 8 & 255; b += c & 255;
            }
            px[y * w + x] = r / 4 << 16 | g / 4 << 8 | b / 4;
        }
    gop->Blt(gop, px, 2, 0, 0, x0, y0, w, h, 0);
    bfree(px, (u64)w * h * 4);
}

static void fill(u32 c, int x, int y, int w, int h) { gop->Blt(gop, &c, 0, 0, 0, x, y, w, h, 0); }
static u32 mix(u32 a, u32 b, int t)     /* t of 256 */
{
    u32 c = 0;
    int i;
    for (i = 0; i < 24; i += 8) c |= (u32)(((int)(a >> i & 255) * (256 - t) + (int)(b >> i & 255) * t) >> 8) << i;
    return c;
}

static u32 s_colour(int x, int y)
{
    static const u32 c[] = { 0xff3333, 0x00bf63, 0x3b5bff };
    int k = ring(x * 665 / dsize, y * 665 / dsize);
    return k < 0 ? 0 : c[k];
}
static u32 s_grey(int x, int y) { return ring(x * 665 / dsize, y * 665 / dsize) < 0 ? GREY : DARK; }

static u32 s_wheel(int x, int y)
{
    static const short c[] = { 256, 222, 128, 0, -128, -222, -256, -222, -128, 0, 128, 222 };
    int i, u, v;
    x -= dsize; y -= dsize;
    for (i = 0; i < 12; i++) {
        u = (x * c[i] + y * c[(i + 9) % 12]) / 256; v = (y * c[i] - x * c[(i + 9) % 12]) / 256;
        if (u >= dsize * 9 / 20 && u <= dsize * 19 / 20 && v * 11 <= dsize && v * 11 >= -dsize) return mix(INK, GREY, 40 + (phase + 12 - i) % 12 * 17);
    }
    return GREY;
}

static int in_box(int x, int y, int x0, int y0, int x1, int y1, int r)
{
    int dx = x < x0 + r ? x0 + r - x : x > x1 - r ? x - x1 + r : 0, dy = y < y0 + r ? y0 + r - y : y > y1 - r ? y - y1 + r : 0;
    return dx <= r && dy <= r && dx * dx + dy * dy <= r * r;
}

static u32 s_disk(int x, int y)
{
    int k;
    x = x * 512 / dsize; y = y * 512 / dsize;       /* 0 to 1023 */
    if (!in_box(x, y, 100, 150, 924, 900, 70)) return GREY;
    if (!in_box(x, y, 112, 162, 912, 888, 60)) return 0x63676d;
    if (y > 740) {
        if ((x - 830) * (x - 830) + (y - 815) * (y - 815) < 500) return 0x2fd06a;
        return y < 752 ? 0x54585e : mix(0x9b9fa6, 0x74787f, (y - 740) * 256 / 160);
    }
    k = x > 332 && x < 692 && y > 260 && y < 620 ? ring((x - 332) * 1330 / 360, (y - 260) * 1330 / 360) : -1;
    if (k >= 0 && !dsel) return 0x7d828a;
    return y < 174 ? 0xffffff : mix(0xf7f8f9, 0xb4b8be, (y - 160) * 256 / 580);
}

static u32 s_arrow(int x, int y)
{
    int dx = x - dsize, dy = y - dsize, d = dx * dx + dy * dy, t = y - dsize * 5 / 9, w = dx < 0 ? -dx : dx;
    if (d > dsize * dsize) return GREY;
    if (d > dsize * dsize * 7 / 8) return INK;
    if (t >= 0 && t < dsize * 4 / 9 && w <= t) return 0xffffff;
    if (t >= dsize * 4 / 9 && t < dsize * 17 / 18 && w < dsize / 6) return 0xffffff;
    return DARK;
}

/* beside the menu of letters, in colour */
static void logo(void)
{
    if (!gop && (BS->LocateProtocol(&EFI_GOP_GUID, 0, (void **)&gop) != EFI_SUCCESS || !gop->Mode || !gop->Mode->Info)) { gop = 0; return; }
    sw = gop->Mode->Info->HorizontalResolution; sh = gop->Mode->Info->VerticalResolution;
    dsize = (sw < sh ? sw : sh) / 3;
    if (dsize >= 120) draw(s_colour, sw - sw / 6 - dsize, sh / 8, dsize, dsize);
}

/* the firmware's letters: written once, and read back from the screen */
static u8 *face;
static int cw, ch;

static void letters(void)
{
    CHAR16 c[49];
    u32 *px;
    int i, k, x, y, x0, y0;
    if (face || !(px = balloc((u64)sw * sh * 4))) return;
    cls();
    ST->ConOut->SetAttribute(ST->ConOut, EFI_BG_BLUE);
    c[0] = ' '; c[1] = 0; ST->ConOut->OutputString(ST->ConOut, c);
    gop->Blt(gop, px, 1, 0, 0, 0, 0, sw, sh, 0);
#define LIT(x, y) (px[(y) * sw + (x)] & 0xffffff)
    for (i = 0; i < sw * sh && !(px[i] & 0xffffff); i++) {}
    x0 = i % sw; y0 = i / sw;
    if (i < sw * sh) {
        for (cw = 0; x0 + cw < sw && LIT(x0 + cw, y0); cw++) {}
        for (ch = 0; y0 + ch < sh && LIT(x0, y0 + ch); ch++) {}
    }
    if (cw >= 6 && cw <= 32 && ch >= 10 && ch <= 64 && x0 + 48 * cw <= sw && y0 + 2 * ch <= sh && (face = balloc((u64)96 * cw * ch))) {
        cls();
        for (k = 0; k < 2; k++) {
            for (i = 0; i < 48; i++) c[i] = 32 + k * 48 + i < 127 ? 32 + k * 48 + i : ' ';
            c[48] = 0;
            ST->ConOut->SetCursorPosition(ST->ConOut, 0, k);
            ST->ConOut->OutputString(ST->ConOut, c);
        }
        gop->Blt(gop, px, 1, 0, 0, 0, 0, sw, sh, 0);
        for (i = 0; i < 96; i++) for (y = 0; y < ch; y++) for (x = 0; x < cw; x++)
            face[(i * ch + y) * cw + x] = LIT(x0 + i % 48 * cw + x, y0 + i / 48 * ch + y) != 0;
    }
#undef LIT
    bfree(px, (u64)sw * sh * 4);
}

static void say(const char *s, int cx, int y0)
{
    int n = b_len(s), w = cw * big, h = ch * big, x, y;
    u32 *px;
    if (n * w > sw) n = sw / w;
    if (!n || !(px = balloc((u64)n * w * h * 4))) return;
    for (y = 0; y < h; y++)
        for (x = 0; x < n * w; x++) {
            u8 c = s[x / w];
            px[y * n * w + x] = c > 32 && c < 127 && face[((c - 32) * ch + y / big) * cw + x % w / big] ? INK : GREY;
        }
    x = cx - n * w / 2;
    if (x < 0) x = 0;
    if (x + n * w > sw) x = sw - n * w;
    gop->Blt(gop, px, 2, 0, 0, x, y0, n * w, h, 0);
    bfree(px, (u64)n * w * h * 4);
}

static void text(void) { if (pic) { pic = 0; cls(); } }

static void tick(void)
{
    u64 now;
    if (pic != 1 || (now = __builtin_ia32_rdtsc()) - last < beat) return;
    last = now;
    phase = (phase + 1) % 12;
    dsize = 36 * big;
    draw(s_wheel, (sw - dsize) / 2, sh * 3 / 4 - dsize / 2, dsize, dsize);
}

static void waiting(void)
{
    pic = 1;
    fill(GREY, 0, 0, sw, sh);
    dsize = (sw < sh ? sw : sh) / 5;
    draw(s_grey, (sw - dsize) / 2, sh / 2 - dsize * 2 / 3, dsize, dsize);
    last = 0;
    tick();
}

/* until a key or the time is up */
static int pause(long ms)
{
    int k = 0;
    for (; ms > 0 && !k; ms -= 40) { tick(); k = getkey(40); }
    return k;
}

static const char *onoff(char *b, const char *s, const char *name) { path3(b, 40, s, b_yes(env_get(name)) ? "on" : "off", ""); return b; }

/* the start disks in a row; 0 when the menu of letters is wanted */
static int choose(void)
{
    char a[40], b[40], c[200];
    int sel = 0, n = 1 + nent, i, k, w = 128 * big, step, x, y;
    letters();
    if (!face) return 0;
    pic = 2;
    fill(GREY, 0, 0, sw, sh);
    step = w + w / 2;
    if (step * n > sw) step = sw / n;
    if (w > step) w = step;
    y = sh / 2 - w;
    for (i = 0; i < n; i++) {
        dsize = w; dsel = i;
        x = sw / 2 - step * n / 2 + step * i + step / 2;
        draw(s_disk, x - w / 2, y, w, w);
        path3(c, step / (cw * big) < 80 ? step / (cw * big) : 80, i ? ent[i - 1].title : start_title("Chamesle"), "", "");
        say(c, x, y + w + 4 * big);
    }
    for (;;) {
        fill(GREY, 0, y + w + (ch + 12) * big, sw, 48 * big);
        dsize = 30 * big;
        draw(s_arrow, sw / 2 - step * n / 2 + step * sel + step / 2 - dsize / 2, y + w + (ch + 16) * big, dsize, dsize);
        fill(GREY, 0, sh - 5 * ch * big, sw, 4 * ch * big);
        say("Arrows choose, Enter starts.  S single user   P prompt   T text menu   R restart   O off", sw / 2, sh - 5 * ch * big);
        path3(c, sizeof c, onoff(a, "G safe graphics: ", "chamesle.safe_graphics"), "   ", onoff(b, "V messages: ", "boot_verbose"));
        b_cat(c, "   K kernel: ", sizeof c); b_cat(c, kernels.n ? kernels.v[kernels.sel] : "none", sizeof c);
        say(c, sw / 2, sh - 5 * ch * big / 2 - ch * big);
        k = getkey(-1);
        if (k >= 'A' && k <= 'Z') k += 32;
        if (k == K_UP) sel = sel ? sel - 1 : n - 1;
        else if (k == K_DOWN) sel = sel + 1 < n ? sel + 1 : 0;
        else if (k == 'g') flip("chamesle.safe_graphics");
        else if (k == 'v') flip("boot_verbose");
        else if (k == 'k') { if (kernels.n) kernels.sel = (kernels.sel + 1) % kernels.n; }
        else if (k == 'r' || k == 'o') reboot(k == 'o');
        else if (k == 't' || k == 27) return 0;
        else if (k == 'p') { text(); prompt(); return choose(); }
        else if (k == 's' || k == '\r' || k == '\n') {
            if (sel && k != 's') { go(&ent[sel - 1]); }
            else {
                if (k == 's') env_set("boot_single", "YES");
                if (k == 's' || b_yes(env_get("boot_verbose"))) text(); else waiting();
                start();
                env_unset("boot_single");
            }
            text(); put("press a key\n"); getkey(-1);
            return 0;
        }
    }
}

static int picture(long left)
{
    const char *c = env_get("console");
    u64 t;
    if (!kernels.n || (c && b_pre(c, "comconsole")) || BS->LocateProtocol(&EFI_GOP_GUID, 0, (void **)&gop) != EFI_SUCCESS || !gop->Mode || !gop->Mode->Info) return 0;
    sw = gop->Mode->Info->HorizontalResolution; sh = gop->Mode->Info->VerticalResolution;
    if (sw < 640 || sh < 480) return 0;
    big = sh >= 1400 ? 2 : 1;
    ST->ConOut->EnableCursor(ST->ConOut, 0);
    t = __builtin_ia32_rdtsc(); BS->Stall(20000); beat = (__builtin_ia32_rdtsc() - t) * 4;
    if (left >= 0) {
        waiting();
        if (!pause(left ? left : 300)) {
            if (b_yes(env_get("boot_verbose"))) text();
            start();
            text(); put("press a key\n"); getkey(-1);
            return 1;
        }
    }
    choose();
    text();
    ST->ConOut->EnableCursor(ST->ConOut, 1);
    return 1;
}

/* ---- other systems: mag.cfg, and starting what it names ---- */

static void wpath(const char *p, CHAR16 *w) { for (; *p; p++) *w++ = *p == '/' ? '\\' : (u8)*p; *w = 0; }

static void read_cfg(void)
{
    EFI_SIMPLE_FILE_SYSTEM *fs;
    EFI_FILE *vol, *f;
    CHAR16 w[32];
    static char t[8193];
    char *l, *e, *q;
    struct bentry *m = 0;
    UINTN n = 8192;
    size_t i;
    if (BS->HandleProtocol(espdev, &EFI_SIMPLE_FILE_SYSTEM_GUID, (void **)&fs) != EFI_SUCCESS || fs->OpenVolume(fs, &vol) != EFI_SUCCESS) return;
    wpath("/boot/mag.cfg", w);
    if (vol->Open(vol, &f, w, EFI_FILE_MODE_READ, 0) != EFI_SUCCESS) return;
    if (f->Read(f, &n, t) != EFI_SUCCESS) n = 0;
    t[n] = 0;
    f->Close(f);
    for (l = t; *l; l = e) {
        for (e = l; *e && *e != '\n'; e++) {}
        if (*e) *e++ = 0;
        while (*l == ' ' || *l == '\t') l++;
        for (i = b_len(l); i && (l[i - 1] == '\r' || l[i - 1] == ' '); i--) l[i - 1] = 0;
        if (b_pre(l, "menuentry ") && nent < B_MAX) {
            m = &ent[nent++];
            for (q = l + 10; *q && *q != '"'; q++) {}
            if (*q) q++;
            for (i = 0; q[i] && q[i] != '"' && i < sizeof m->title - 1; i++) m->title[i] = q[i];
        } else if (m && b_pre(l, "chainload ")) b_cpy(m->path, l + 10, sizeof m->path);
        else if (m && b_pre(l, "options ")) b_cpy(m->opts, l + 8, sizeof m->opts);
        else if (*l == '}') m = 0;
    }
}

static void chain(struct bentry *m)
{
    EFI_LOADED_IMAGE *child;
    EFI_DEVICE_PATH *dp;
    EFI_HANDLE h;
    CHAR16 *o;
    u8 *p, *out;
    size_t head, flen = (b_len(m->path) + 1) * 2, i, n = b_len(m->opts);
    if (BS->HandleProtocol(espdev, &EFI_DEVICE_PATH_GUID, (void **)&dp) != EFI_SUCCESS) return;
    head = dp_len(dp);
    if (!(out = p = balloc(head + flen + 8))) return;
    memcpy(p, dp, head); p += head;
    p[0] = DP_MEDIA; p[1] = DP_FILEPATH; p[2] = (u8)(4 + flen); p[3] = (u8)((4 + flen) >> 8);
    wpath(m->path, (CHAR16 *)(p + 4)); p += 4 + flen;
    p[0] = DP_END; p[1] = 0xff; p[2] = 4; p[3] = 0;
    if (BS->LoadImage(0, self, (EFI_DEVICE_PATH *)out, 0, 0, &h) != EFI_SUCCESS) { put("mag-boot: cannot load "); put(m->path); put("\n"); return; }
    if (n && BS->HandleProtocol(h, &EFI_LOADED_IMAGE_GUID, (void **)&child) == EFI_SUCCESS && (o = balloc((n + 1) * 2))) {
        for (i = 0; i <= n; i++) o[i] = (u8)m->opts[i];
        child->LoadOptions = o;
        child->LoadOptionsSize = (UINT32)((n + 1) * 2);
    }
    BS->StartImage(h, 0, 0);
    put("mag-boot: "); put(m->path); put(" came back\n");
}

/* ---- handing over ---- */

static u64 stage_alloc(u64 n)
{
    static EFI_PHYSICAL_ADDRESS a;
    static UINTN pages;
    if (pages) BS->FreePages(a, pages);
    n = up(n, 0x200000);
    pages = (UINTN)((n + 0x200000) >> 12);
    a = 0xffffffff;
    if (BS->AllocatePages(1, EFI_LOADER_DATA, pages, &a) != EFI_SUCCESS) { pages = 0; return 0; }
    stage = (u8 *)(UINTN)up(a, 0x200000);
    return n;
}

static u8 *mmap;
static UINTN mmcap;
static u64 *pt;

static int machine_md(struct bfile *k)
{
    EFI_GRAPHICS_OUTPUT *g;
    struct { u64 addr, size; u32 h, w, stride, r, gr, b, x; } fb;
    u64 st = (UINTN)ST;
    UINTN key, dsz = 0, sz = 0;
    u32 ver = 0;
    int i;
    if (BS->LocateProtocol(&EFI_GOP_GUID, 0, (void **)&g) == EFI_SUCCESS && g->Mode && g->Mode->FrameBufferBase && g->Mode->Info->PixelFormat < 3) {
        EFI_GOP_INFO *in = g->Mode->Info;
        memset(&fb, 0, sizeof fb);
        fb.addr = g->Mode->FrameBufferBase; fb.size = g->Mode->FrameBufferSize;
        fb.h = in->VerticalResolution; fb.w = in->HorizontalResolution; fb.stride = in->PixelsPerScanLine;
        fb.r = in->PixelFormat == 0 ? 0xff : in->PixelFormat == 1 ? 0xff0000 : in->RedMask;
        fb.gr = in->PixelFormat < 2 ? 0xff00 : in->GreenMask;
        fb.b = in->PixelFormat == 0 ? 0xff0000 : in->PixelFormat == 1 ? 0xff : in->BlueMask;
        fb.x = in->PixelFormat < 2 ? 0xff000000 : in->ReservedMask;
        md_add(k, 0x1005, &fb, sizeof fb);
    }
    md_add(k, 0xc, &st, 8);
    md_add(k, 0x1008, sizeof(void *) == 8 ? "amd64" : "i386", 6);
    if (!pt) {      /* enter() runs from its last page: code, or a strict firmware's page tables stop it */
        EFI_PHYSICAL_ADDRESS a = 0xffffffff;
        if (BS->AllocatePages(1, EFI_LOADER_CODE, 10, &a) != EFI_SUCCESS) return -1;
        pt = (u64 *)(UINTN)a;
        memset(pt, 0, 10 * 4096);
    }
    BS->GetMemoryMap(&sz, 0, &key, &dsz, &ver);
    mmcap = sz + 32 * dsz;
    if (!(mmap = balloc(mmcap + 32))) return -1;
    for (i = 0; ; i++) {
        sz = mmcap;
        if (i == 4 || BS->GetMemoryMap(&sz, mmap + 32, &key, &dsz, &ver) != EFI_SUCCESS) { bfree(mmap, mmcap + 32); return -1; }
        if (BS->ExitBootServices(self, key) == EFI_SUCCESS) break;
    }
    memcpy(mmap, &(u64){ sz }, 8); memcpy(mmap + 8, &(u64){ dsz }, 8); memcpy(mmap + 16, &ver, 4);
    mmcap = sz + 32;
    /* the firmware's runtime half stays where it is */
    {
        UINTN at, n = 0;
        u8 *v = mmap + 32 + sz;
        (void)v;
        for (at = 0; at < sz; at += dsz) {
            EFI_MEMORY_DESCRIPTOR *d = (void *)(mmap + 32 + at);
            if (d->Attribute >> 63) { d->VirtualStart = d->PhysicalStart; n++; }
        }
        if (n) {
            static u8 rt[16384];
            UINTN o = 0;
            for (at = 0; at < sz && o + dsz <= sizeof rt; at += dsz) if (((EFI_MEMORY_DESCRIPTOR *)(mmap + 32 + at))->Attribute >> 63) { memcpy(rt + o, mmap + 32 + at, dsz); o += dsz; }
            ST->RuntimeServices->SetVirtualAddressMap(o, dsz, ver, (void *)rt);
        }
    }
    return 0;
}

static u8 *machine_big(u8 *q, u8 *base) { md_put(&q, 0x8000 | 0x1004, mmap, (u32)mmcap, base); return q; }

static void enter(u64 entry, u64 modulep, u64 kernend)
{
    u64 *sp = tables(pt);
    u8 *code = (u8 *)(pt + 9 * 512);
    sp[0] = entry; sp[1] = modulep << 32; sp[2] = kernend;
    /* cli; mov %rcx,%rsp; mov %rdx,%cr3; ret: from a page both page tables have in the same place */
    memcpy(code, "\xfa\x48\x89\xcc\x0f\x22\xda\xc3", 8);
    ((void (*)(u64 *, u64 *))code)(sp, pt);
    for (;;) {}
}

static void machine_env(void)
{
    static const EFI_GUID a2 = { 0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 } }, a1 = { 0xeb9d2d30, 0x2d88, 0x11d3, { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } },
        s3 = { 0xf2fd1544, 0x9794, 0x4a2c, { 0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94 } }, s2 = { 0xeb9d2d31, 0x2d88, 0x11d3, { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
    const u8 *r = 0, *m3 = 0, *m2 = 0;
    EFI_GRAPHICS_OUTPUT *g;
    UINTN i;
    for (i = 0; i < ST->NumberOfTableEntries; i++) {
        EFI_CONFIGURATION_TABLE *t = &ST->ConfigurationTable[i];
        if (!memcmp(&t->VendorGuid, &a2, 16)) r = t->VendorTable;
        if (!memcmp(&t->VendorGuid, &a1, 16) && !r) r = t->VendorTable;
        if (!memcmp(&t->VendorGuid, &s3, 16)) m3 = t->VendorTable;
        if (!memcmp(&t->VendorGuid, &s2, 16)) m2 = t->VendorTable;
    }
    if (r) acpi(r);
    if (m2) { env_hex("hint.smbios.0.mem", (UINTN)m2); smbios((u8 *)(UINTN)g32(m2 + 0x18), g16(m2 + 0x16), m2[6] << 8 | m2[7]); }
    else if (m3) { env_hex("hint.smbios.0.mem", (UINTN)m3); smbios((u8 *)(UINTN)g64(m3 + 0x10), g32(m3 + 0xc), m3[7] << 8 | m3[8]); }
    env_hex("efi-version", ST->Hdr.Revision);
    if (BS->LocateProtocol(&EFI_GOP_GUID, 0, (void **)&g) != EFI_SUCCESS && !env_get("console")) env_set("console", "comconsole");
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    EFI_LOADED_IMAGE *li;
    ST = st;
    BS = st->BootServices;
    self = image;
    BS->SetWatchdogTimer(0, 0, 0, 0);
    if (BS->HandleProtocol(image, &EFI_LOADED_IMAGE_GUID, (void **)&li) == EFI_SUCCESS) espdev = li->DeviceHandle;
    trace("came up", "");
    find_disks();
    read_cfg();
    run();
    return EFI_SUCCESS;
}
#endif /* MAG_EFI */

#ifdef MAG_BIOS
/* ---- BIOS ----
 *
 * two things in one image: the disk's first sector, which finds the freebsd-boot partition of the GPT and loads it at
 * 0x7c00, and what is in that partition, this program. it runs in 32-bit mode without paging and drops to real mode
 * for each BIOS call. below 1 MB: 0x7000 the real mode stack, 0x7c00 the program, 0x6fff0 its stack, 0x70000 a
 * buffer the BIOS can reach */

__asm__(
".section .mbr,\"awx\"\n.code16\n"
"   cli; xorw %ax,%ax; movw %ax,%ds; movw %ax,%es; movw %ax,%ss; movw $0x7c00,%sp; cld\n"
"   movw $0x7c00,%si; movw $0x600,%di; movw $256,%cx; rep movsw; ljmp $0,$m1\n"
"m1: sti; testb $0x80,%dl; jnz 1f; movb $0x80,%dl\n"
"1:  movb %dl,0x5ff\n"
"   movl $1,%ebx; movw $0x800,%di; call mread\n"            /* the GPT's header */
"   cmpl $0x20494645,0x800; jne mfail\n"                    /* "EFI " */
"   movl 0x848,%ebx; movl 0x850,%ebp\n"                     /* where its entries are, how many */
"2:  movw $0x800,%di; pushw %di; call mread; popw %si; incl %ebx\n"
"3:  cmpl $0x83bd6b9d,(%si); jne 4f; cmpl $0x11dc7f41,4(%si); je mfound\n"
"4:  decl %ebp; jz mfail; addw $128,%si; cmpw $0xa00,%si; jb 3b; jmp 2b\n"
/* the partition has room for two; mslot says which is in use, and with Shift held it is the other one */
"mfound: movb $2,%ah; int $0x16; movl mslot,%ebx; testb $3,%al; jz 9f; xorl $512,%ebx\n"
"9:  addl 32(%si),%ebx; movl 40(%si),%ebp; subl %ebx,%ebp; jnc mread1\n"
"   movl 32(%si),%ebx; movl 40(%si),%ebp; subl %ebx,%ebp\n"
"mread1: incl %ebp\n"
"   cmpl $768,%ebp; jbe 5f; movl $768,%ebp\n"               /* up to 0x67c00 */
"5:  movw $0x7c0,%ax\n"
"6:  movw %ax,%es; pushw %ax; xorw %di,%di; call mreades; popw %ax; addw $32,%ax; incl %ebx; decl %ebp; jnz 6b\n"
"   movb 0x5ff,%dl; ljmp $0,$0x7c00\n"
"mread: pushw %ds; popw %es\n"
"mreades: pushal; pushl $0; pushl %ebx; pushw %es; pushw %di; pushw $1; pushw $16; movw %sp,%si\n"
"   movb $0x42,%ah; movb 0x5ff,%dl; int $0x13; jc mfail; addw $16,%sp; popal; ret\n"
"mfail: movw $mmsg,%si\n"
"7:  lodsb; testb %al,%al; jz 8f; movw $7,%bx; movb $0x0e,%ah; int $0x10; jmp 7b\n"
"8:  hlt; jmp 8b\n"
"mmsg: .asciz \"mag-boot: this disk has no boot partition\"\n"
".org 432\nmslot: .long 0\n"

".section .start,\"awx\"\n.code16\n.globl start16\n"
"start16: cli; xorw %ax,%ax; movw %ax,%ds; movw %ax,%es; movw %ax,%ss; movw $0x7000,%sp; cld\n"
"   movb %dl,b_drive\n"
"   movw $0x2401,%ax; int $0x15; inb $0x92,%al; orb $2,%al; andb $0xfe,%al; outb %al,$0x92\n"
"   cli; lgdt b_gdtr; movl %cr0,%eax; orl $1,%eax; movl %eax,%cr0; ljmpl $8,$1f\n"
".code32\n"
"1:  movw $16,%ax; movw %ax,%ds; movw %ax,%es; movw %ax,%fs; movw %ax,%gs; movw %ax,%ss; movl $0x6fff0,%esp\n"
"   movl $__bss_start,%edi; movl $__bss_end,%ecx; subl %edi,%ecx; xorl %eax,%eax; rep stosb\n"
"   call bios_main\n"
"2:  hlt; jmp 2b\n"
/* a BIOS call: the registers go in and come back in b_reg */
".globl b_int\n"
"b_int: pushal; pushfl; sidt b_idt; movl %esp,b_esp; ljmp $24,$1f\n"
".code16\n"
"1:  movw $32,%ax; movw %ax,%ds; movw %ax,%es; movw %ax,%ss; movl %cr0,%eax; andl $0xfffffffe,%eax; movl %eax,%cr0; ljmp $0,$2f\n"
"2:  xorw %ax,%ax; movw %ax,%ds; movw %ax,%es; movw %ax,%fs; movw %ax,%gs; movw %ax,%ss; movl $0x7000,%esp; lidt b_ivt\n"
"   movb b_num_,%al; movb %al,3f+1\n"
"   movw b_reg+24,%es; movl b_reg+4,%ebx; movl b_reg+8,%ecx; movl b_reg+12,%edx; movl b_reg+16,%esi; movl b_reg+20,%edi; movl b_reg,%eax\n"
"   jmp 4f\n"                   /* the processor has to see the new number */
"4:  sti\n"
"3:  int $0\n"
"   cli; pushfl; pushw %ds; pushw $0; popw %ds; movl %eax,b_reg; movl %ebx,b_reg+4; movl %ecx,b_reg+8; movl %edx,b_reg+12; movl %esi,b_reg+16; movl %edi,b_reg+20\n"
"   movw %es,b_reg+24; popw %ax; popl %eax; movl %eax,b_reg+28; cld\n"
"   lgdt b_gdtr; movl %cr0,%eax; orl $1,%eax; movl %eax,%cr0; ljmpl $8,$5f\n"
".code32\n"
"5:  movw $16,%ax; movw %ax,%ds; movw %ax,%es; movw %ax,%fs; movw %ax,%gs; movw %ax,%ss; movl b_esp,%esp; lidt b_idt; popfl; popal; ret\n"
/* the kernel wants 64-bit mode: b_pt is its first page table, b_sp its first stack */
".globl b_long\n"
"b_long: cli; movl %cr4,%eax; orl $0x20,%eax; movl %eax,%cr4; movl b_pt,%eax; movl %eax,%cr3\n"
"   movl $0xc0000080,%ecx; rdmsr; orl $0x100,%eax; wrmsr; movl %cr0,%eax; orl $0x80000000,%eax; movl %eax,%cr0\n"
"   movl b_sp,%ebx; ljmp $40,$6f\n"
"6:  .byte 0x89,0xdc,0xc3\n"    /* mov %ebx,%esp; ret, in 64-bit mode */
".globl b_drive, b_reg, b_num_, b_pt, b_sp\n"
"b_drive: .byte 0\nb_num_: .byte 0\n.balign 4\nb_reg: .fill 8,4,0\nb_esp: .long 0\nb_pt: .long 0\nb_sp: .long 0\n"
"b_ivt: .word 0x3ff\n.long 0\nb_idt: .word 0\n.long 0\n"
".balign 8\nb_gdt: .quad 0, 0x00cf9a000000ffff, 0x00cf92000000ffff, 0x00009a000000ffff, 0x000092000000ffff, 0x00af9a000000ffff\n"
"b_gdtr: .word 47\n.long b_gdt\n"
".text\n");

extern u8 b_drive, b_num_;
extern u32 b_pt, b_sp;
extern struct { u32 ax, bx, cx, dx, si, di, es, fl; } b_reg;
void b_int(void);
void b_long(void) __attribute__((noreturn));

#define LOW ((u8 *)0x70000)
static int bios(int n) { b_num_ = n; b_int(); return b_reg.fl & 1; }

static int attr = 7;
static void put(const char *s)
{
    for (; *s; s++) {
        if (*s == '\n') { b_reg.ax = 0x0e0d; b_reg.bx = 7; bios(0x10); }
        else if (attr != 7) { b_reg.ax = 0x0900 | (u8)*s; b_reg.bx = attr; b_reg.cx = 1; bios(0x10); }
        b_reg.ax = 0x0e00 | (u8)*s; b_reg.bx = attr & 0xff; bios(0x10);
    }
}
static void color(int sel) { attr = sel ? 0x1f : 7; }
static void trace(const char *s, const char *t) { (void)s; (void)t; }
static void cls(void) { attr = 7; b_reg.ax = 3; bios(0x10); }
static u32 ticks(void) { b_reg.ax = 0; bios(0x1a); return b_reg.cx << 16 | (b_reg.dx & 0xffff); }

static int getkey(long ms)
{
    u32 t0 = ticks();
    for (;;) {
        b_reg.ax = 0x100;
        bios(0x16);
        if (!(b_reg.fl & 0x40)) {
            int c, s;
            b_reg.ax = 0;
            bios(0x16);
            c = b_reg.ax & 0xff; s = b_reg.ax >> 8 & 0xff;
            if (c && c != 0xe0) return c < 128 ? c : '?';
            if (s == 0x48) return K_UP;
            if (s == 0x50) return K_DOWN;
            continue;
        }
        if (ms >= 0) {
            u32 t = ticks();
            if (t < t0) t0 = 0;         /* midnight */
            if ((t - t0) * 55 >= (u32)ms) return 0;
        }
    }
}

static void reboot(int off)
{
    if (off) { b_reg.ax = 0x5301; b_reg.bx = 0; bios(0x15); b_reg.ax = 0x530e; b_reg.bx = 0; b_reg.cx = 0x102; bios(0x15); b_reg.ax = 0x5307; b_reg.bx = 1; b_reg.cx = 3; bios(0x15); }
    *(volatile u16 *)0x472 = 0x1234;
    __asm__ volatile("outb %b0,$0x64" :: "a"(0xfe));
    for (;;) __asm__("hlt");
}

static int disk_io(struct disk *d, u64 lba, u32 n, void *buf)
{
    u8 *b = buf, *p = (u8 *)0x6000;     /* the packet, under the real mode stack */
    while (n) {
        u32 k = 0xf000u >> d->shift, try;
        if (k > n) k = n;
        for (try = 0; ; try++) {
            memset(p, 0, 16);
            p[0] = 16; p[2] = (u8)k; p[6] = 0; p[7] = 0x70; memcpy(p + 8, &lba, 8);
            b_reg.ax = 0x4200; b_reg.dx = (u32)(size_t)d->h; b_reg.si = 0x6000;
            if (!bios(0x13)) break;
            if (try == 3) return -1;
            b_reg.ax = 0; b_reg.dx = (u32)(size_t)d->h; bios(0x13);
        }
        memcpy(b, LOW, k << d->shift);
        b += k << d->shift; lba += k; n -= k;
    }
    return 0;
}

static void find_disks(void)
{
    u8 *p = (u8 *)0x6000;
    int i;
    for (i = 0x80; i < 0x90 && ndisks < B_MAXDISK; i++) {
        struct disk *d = &disks[ndisks];
        u32 ss;
        b_reg.ax = 0x4100; b_reg.bx = 0x55aa; b_reg.dx = i;
        if (bios(0x13) || (b_reg.bx & 0xffff) != 0xaa55) continue;
        memset(p, 0, 80); p[0] = 30;
        b_reg.ax = 0x4800; b_reg.dx = i; b_reg.si = 0x6000;
        if (bios(0x13)) continue;
        ss = g16(p + 24);
        if (ss < 512 || ss > 4096 || ss & (ss - 1)) ss = 512;
        for (d->shift = 9; 1u << d->shift < ss; d->shift++) {}
        d->h = (void *)i; d->n = g64(p + 16); d->unit = i;
        if (!d->n) d->n = (u64)1 << 48;
        d->first = i == b_drive;
        ndisks++;
    }
}

/* memory: the kernel goes up from 2 MB in the piece that starts there, everything else comes down from its end */
static u8 smap[64 * 20];
static u32 nsmap, heap_lo;
static void find_memory(void)
{
    u32 k = 0, i;
    do {
        b_reg.ax = 0xe820; b_reg.bx = k; b_reg.cx = 20; b_reg.dx = 0x534d4150; b_reg.es = 0; b_reg.di = 0x6000;
        if (bios(0x15) || b_reg.ax != 0x534d4150) break;
        memcpy(smap + 20 * nsmap++, (u8 *)0x6000, 20);
        k = b_reg.bx;
    } while (k && nsmap < 64);
    for (i = 0; i < nsmap; i++) {
        u64 at = g64(smap + 20 * i), len = g64(smap + 20 * i + 8);
        if (g32(smap + 20 * i + 16) != 1 || at > X0 || at + len <= X0) continue;
        heap_lo = at + len > 0xfff00000u ? 0xfff00000u : (u32)(at + len) & ~4095u;
    }
}
static u32 stage_hi;
static void *balloc(u64 n)
{
    u32 k = (u32)up(n ? n : 1, n < 4096 ? 16 : 4096), at;
    if (n >> 31 || heap_lo < (stage_hi ? stage_hi : (u32)X0) + k) return 0;
    at = heap_lo - k;
    if (n >= 4096) at &= ~4095u;
    heap_lo = at;
    return memset((void *)at, 0, (size_t)n);
}
static void bfree(void *p, u64 n) { if (p && (u32)p == heap_lo) heap_lo += (u32)up(n ? n : 1, n < 4096 ? 16 : 4096); }

static u64 stage_alloc(u64 n)
{
    if (heap_lo < (u32)X0 + n + 0x100000) return 0;
    stage = (u8 *)(u32)X0;
    stage_hi = (u32)(X0 + n);
    return n;
}

static void logo(void)
{
    static const char *const c[] = { "       ______________", "     /  ____________  \\", "   /  /  __________  \\  \\", "  /  /  /  ______  \\  \\  \\", " |  |  |  /      \\  |  |  |", " |  |  | |        | |  |  |", " |  |  | |        | |  |  |", " |  |  | |        | |  |  |", " |  |  | |        | |  |  |", " |__|__|_|        |_|__|__|" };
    int i;
    for (i = 0; i < 10; i++) { b_reg.ax = 0x200; b_reg.bx = 0; b_reg.dx = (i + 3) << 8 | 48; bios(0x10); put(c[i]); }
    b_reg.ax = 0x200; b_reg.bx = 0; b_reg.dx = 17 << 8; bios(0x10);
}

static void chain(struct bentry *e) { (void)e; }

/* a linear screen through VESA, as big as the monitor likes and at most 1920 wide; without one the kernel has VGA's */
static void screen_md(struct bfile *k)
{
    struct { u64 addr, size; u32 h, w, stride, r, g, b, x, bpp; } fb;
    static u16 modes[256];
    u8 *v = LOW, *m = LOW + 1024;
    u32 i, n, w, h, ww = 1024, wh = 768, best = 0, bw = 0;
    const char *t = env_get("screen.textmode");
    if (t && *t == '1') return;
    memset(v, 0, 512); memcpy(v, "VBE2", 4);
    b_reg.ax = 0x4f00; b_reg.es = 0x7000; b_reg.di = 0; bios(0x10);
    if ((b_reg.ax & 0xffff) != 0x4f || memcmp(v, "VESA", 4) || g16(v + 4) < 0x200) return;
    { u16 *l = (u16 *)((u32)g16(v + 16) * 16 + g16(v + 14)); for (n = 0; n < 256 && l[n] != 0xffff; n++) modes[n] = l[n]; }
    memset(m, 0, 128);
    b_reg.ax = 0x4f15; b_reg.bx = 1; b_reg.cx = b_reg.dx = 0; b_reg.es = 0x7000; b_reg.di = 1024; bios(0x10);
    if ((b_reg.ax & 0xffff) == 0x4f && m[1] == 0xff && m[54]) { ww = m[56] | (m[58] & 0xf0) << 4; wh = m[59] | (m[61] & 0xf0) << 4; }
    if (ww < 640 || ww > 1920) { ww = 1024; wh = 768; }
    for (i = 0; i < n; i++) {
        b_reg.ax = 0x4f01; b_reg.cx = modes[i]; b_reg.es = 0x7000; b_reg.di = 1024; bios(0x10);
        if ((b_reg.ax & 0xffff) != 0x4f || (g16(m) & 0x99) != 0x99 || m[25] != 32 || m[27] != 6) continue;
        w = g16(m + 18); h = g16(m + 20);
        if (w <= ww && h <= wh && w * h > bw) { bw = w * h; best = modes[i]; }
    }
    if (!best) return;
    b_reg.ax = 0x4f01; b_reg.cx = best; b_reg.es = 0x7000; b_reg.di = 1024; bios(0x10);
    memset(&fb, 0, sizeof fb);
    fb.addr = g32(m + 40); fb.w = g16(m + 18); fb.h = g16(m + 20); fb.bpp = 32;
    n = g16(v + 4) >= 0x300 && g16(m + 50) ? g16(m + 50) : g16(m + 16);
    fb.stride = n / 4; fb.size = (u64)n * fb.h;
    fb.r = 0xffu << m[32]; fb.g = 0xffu << m[34]; fb.b = 0xffu << m[36]; fb.x = ~(fb.r | fb.g | fb.b);
    b_reg.ax = 0x4f02; b_reg.bx = best | 0x4000; bios(0x10);
    if ((b_reg.ax & 0xffff) == 0x4f) md_add(k, 0x1007, &fb, sizeof fb);
}

static u64 *pt;
static int machine_md(struct bfile *k)
{
    if (!pt && !(pt = balloc(10 * 4096))) return -1;
    screen_md(k);
    return 0;
}
static u8 *machine_big(u8 *q, u8 *base) { md_put(&q, 0x8000 | 0x1001, smap, nsmap * 20, base); return q; }

static void enter(u64 entry, u64 modulep, u64 kernend)
{
    u64 *sp = tables(pt);
    sp[0] = entry; sp[1] = modulep << 32; sp[2] = kernend;
    b_pt = (u32)pt; b_sp = (u32)sp;
    b_long();
}

static void machine_env(void)
{
    u32 ebda = (u32)*(volatile u16 *)0x40e << 4, a, i;
    u8 s;
    const u8 *r = 0;
    for (a = ebda >= 0x80000 && ebda < 0xa0000 ? ebda : 0xe0000; a < 0x100000 && !r; a += 16) {
        if (a >= ebda + 1024 && a < 0xe0000) a = 0xe0000;
        if (memcmp((u8 *)a, "RSD PTR ", 8)) continue;
        for (s = 0, i = 0; i < 20; i++) s += ((u8 *)a)[i];
        if (!s) r = (u8 *)a;
    }
    if (r) acpi(r);
    for (a = 0xf0000; a < 0x100000; a += 16)
        if (!memcmp((u8 *)a, "_SM_", 4)) { const u8 *m = (u8 *)a; env_hex("hint.smbios.0.mem", a); smbios((u8 *)g32(m + 0x18), g16(m + 0x16), m[6] << 8 | m[7]); return; }
    for (a = 0xf0000; a < 0x100000; a += 16)
        if (!memcmp((u8 *)a, "_SM3_", 5)) { const u8 *m = (u8 *)a; env_hex("hint.smbios.0.mem", a); smbios((u8 *)(u32)g64(m + 0x10), g32(m + 0xc), m[7] << 8 | m[8]); return; }
}

void bios_main(void)
{
    u32 a, b, c, d;
    find_memory();
    __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000000));
    if (a >= 0x80000001) __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0x80000001)); else d = 0;
    if (!(d >> 29 & 1)) { put("mag-boot: this processor is 32-bit, and this Chamesle is for 64-bit ones\n"); for (;;) __asm__("hlt"); }
    if (heap_lo < 0x8000000) { put("mag-boot: not enough memory\n"); for (;;) __asm__("hlt"); }
    find_disks();
    run();
}
#endif /* MAG_BIOS */
#endif /* MAG_BOOT */
