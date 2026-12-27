/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 The Chamesle Project */
/* mag-boot's file systems, on a disk image: cc -o boot tests/boot.c; ./boot IMAGE [PATH...]
 * finds Chamesle's partition as the loader does, and writes each PATH to standard output, or lists it */
#define MAG_BOOTTEST
#include "../mag.c"
#include <fcntl.h>
#include <sys/stat.h>
ssize_t pread(int, void *, size_t, off_t);

static int fd;
static void put(const char *s) { fputs(s, stderr); }
static int getkey(long ms) { (void)ms; return 0; }
static int disk_io(struct disk *d, u64 lba, u32 n, void *b) { return pread(fd, b, (size_t)n << d->shift, lba << d->shift) == (ssize_t)n << d->shift ? 0 : -1; }
static void *balloc(u64 n) { void *p = aligned_alloc(4096, up(n ? n : 1, 4096)); return p ? memset(p, 0, n) : 0; }
static void bfree(void *p, u64 n) { (void)n; free(p); }
static void cls(void) {}
static void color(int s) { (void)s; }
static void chain(struct bentry *e) { (void)e; }
static void machine_env(void) {}
static void reboot(int o) { exit(o); }
static void logo(void) {}
static void trace(const char *s, const char *t) { (void)s; (void)t; }
static u64 stage_alloc(u64 n) { stage = aligned_alloc(0x200000, up(n, 0x200000)); return n; }
static int machine_md(struct bfile *k) { (void)k; return 0; }
static u8 *machine_big(u8 *q, u8 *b) { (void)b; return q; }
static void enter(u64 e, u64 m, u64 k) { printf("entry %llx modulep %llx kernend %llx\n", (unsigned long long)e, (unsigned long long)m, (unsigned long long)k); exit(0); }

static int show(void *a, const char *n, int l, u64 i) { (void)a; (void)i; printf("%.*s\n", l, n); return 0; }

int main(int c, char **v)
{
    struct stat st;
    struct node n;
    int i;
    (void)run;
    if (c < 2 || (fd = open(v[1], O_RDONLY)) < 0 || fstat(fd, &st)) return 2;
    disks[0] = (struct disk){ 0, 9, st.st_size >> 9, 0, 1 };
    ndisks = 1;
    if (find_root()) { fputs("no root\n", stderr); return 1; }
    fprintf(stderr, "partition %d, kind %d, label %s, %s\n", root_part->num, root.kind, root.label, root.mountfrom);
    if (c == 2) { read_conf(); for (i = 0; i < nenv; i++) fprintf(stderr, "%s\n", env[i]); for (i = 0; i < nmods; i++) if (mods[i].load) fprintf(stderr, "load %s %s %s\n", mods[i].name, mods[i].path, mods[i].type); start(); }
    for (i = 2; i < c; i++) {
        u64 len;
        u8 *b;
        if (fs_walk(&root, v[i], &n)) { fprintf(stderr, "%s: not there\n", v[i]); return 1; }
        if ((n.mode & N_FMT) == N_DIR) fs_dir(&root, &n, show, 0);
        else if ((b = fs_slurp(&root, v[i], &len))) fwrite(b, 1, len, stdout);
        else { fprintf(stderr, "%s: cannot read\n", v[i]); return 1; }
    }
    return 0;
}
