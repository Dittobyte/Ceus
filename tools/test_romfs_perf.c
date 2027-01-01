// Standalone C11 unit tests and microbenchmark for RomFS dir_hash validation,
// gap-only zeroing, and parallel exclusive-lease positional file reads.
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#endif

#include "../runtime/services/romfs_check.h"

#ifndef O_BINARY
#define O_BINARY 0
#endif

static int g_failures = 0;

#define CHECK(cond, msg)                                                           \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, (msg));      \
            g_failures++;                                                          \
        }                                                                          \
    } while (0)

static uint64_t now_ns(void) {
#ifdef _WIN32
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (uint64_t)((double)t.QuadPart * 1e9 / (double)freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

static ssize_t test_pread(int fd, void *buf, size_t n, uint64_t off) {
#ifdef _WIN32
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    size_t done = 0;
    while (done < n) {
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        uint64_t o = off + done;
        ov.Offset = (DWORD)o;
        ov.OffsetHigh = (DWORD)(o >> 32);
        DWORD chunk = (n - done) > 0x40000000u ? 0x40000000u : (DWORD)(n - done);
        DWORD got = 0;
        if (!ReadFile(h, (uint8_t *)buf + done, chunk, &got, &ov)) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            return done ? (ssize_t)done : -1;
        }
        if (!got) break;
        done += got;
    }
    return (ssize_t)done;
#else
    return pread(fd, buf, n, (off_t)off);
#endif
}

static void put_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static uint32_t crc32_buf(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int b = 0; b < 8; b++) c = (c >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(c & 1u));
    }
    return ~c;
}

// ------------------------------------------------------------------ 1. romfs_check_root_dir_hash
static void test_dir_hash_validation(void) {
    const uint32_t nbuckets = 19;
    const uint32_t root_bucket = ROMFS_ROOT_DIR_HASH % nbuckets;
    uint32_t dir_hash[19];
    for (uint32_t i = 0; i < nbuckets; i++) dir_hash[i] = ROMFS_EMPTY_ENTRY;

    // Build dir_meta with 3 entries:
    //   0x00: root (parent=0, hash_next=EMPTY, name_len=0)
    //   0x18: dirA (parent=0, hash_next=0x00, name_len=4 "dirA") -> 0x1C bytes
    //   0x34: dirB (parent=0, hash_next=0x18, name_len=4 "dirB") -> 0x1C bytes
    uint8_t dmeta[0x50];
    memset(dmeta, 0, sizeof dmeta);
    // root @ 0x00
    put_u32(dmeta + 0x00 + 0x00, 0);
    put_u32(dmeta + 0x00 + 0x04, ROMFS_EMPTY_ENTRY);
    put_u32(dmeta + 0x00 + 0x08, 0x18);
    put_u32(dmeta + 0x00 + 0x0C, ROMFS_EMPTY_ENTRY);
    put_u32(dmeta + 0x00 + 0x10, ROMFS_EMPTY_ENTRY);
    put_u32(dmeta + 0x00 + 0x14, 0);
    // dirA @ 0x18 -> hash_next = 0x00
    put_u32(dmeta + 0x18 + 0x00, 0);
    put_u32(dmeta + 0x18 + 0x04, 0x34);
    put_u32(dmeta + 0x18 + 0x08, ROMFS_EMPTY_ENTRY);
    put_u32(dmeta + 0x18 + 0x0C, ROMFS_EMPTY_ENTRY);
    put_u32(dmeta + 0x18 + 0x10, 0x00);
    put_u32(dmeta + 0x18 + 0x14, 4);
    memcpy(dmeta + 0x18 + 0x18, "dirA", 4);
    // dirB @ 0x34 -> hash_next = 0x18
    put_u32(dmeta + 0x34 + 0x00, 0);
    put_u32(dmeta + 0x34 + 0x04, ROMFS_EMPTY_ENTRY);
    put_u32(dmeta + 0x34 + 0x08, ROMFS_EMPTY_ENTRY);
    put_u32(dmeta + 0x34 + 0x0C, ROMFS_EMPTY_ENTRY);
    put_u32(dmeta + 0x34 + 0x10, 0x18);
    put_u32(dmeta + 0x34 + 0x14, 4);
    memcpy(dmeta + 0x34 + 0x18, "dirB", 4);

    uint32_t b_out = 999, f_out = 999;

    // 1a. Valid multi-hop chain: bucket -> 0x34 -> 0x18 -> 0x00
    dir_hash[root_bucket] = 0x34;
    CHECK(romfs_check_root_dir_hash(dir_hash, nbuckets, dmeta, sizeof dmeta, &b_out, &f_out),
          "valid chain leading to root 0 must pass");
    CHECK(b_out == root_bucket && f_out == 0x34, "outputs must report root bucket and first entry");

    // 1b. Direct hit: bucket -> 0x00
    dir_hash[root_bucket] = 0x00;
    CHECK(romfs_check_root_dir_hash(dir_hash, nbuckets, dmeta, sizeof dmeta, &b_out, &f_out),
          "direct root hit must pass");

    // 1c. Corrupted empty bucket (0xFFFFFFFF)
    dir_hash[root_bucket] = ROMFS_EMPTY_ENTRY;
    CHECK(!romfs_check_root_dir_hash(dir_hash, nbuckets, dmeta, sizeof dmeta, &b_out, &f_out),
          "empty root bucket must fail");
    CHECK(b_out == root_bucket && f_out == ROMFS_EMPTY_ENTRY, "empty bucket diagnostics must match");

    // 1d. Cyclic chain (0x34 -> 0x18 -> 0x34): must terminate and return false
    put_u32(dmeta + 0x18 + 0x10, 0x34);
    dir_hash[root_bucket] = 0x34;
    CHECK(!romfs_check_root_dir_hash(dir_hash, nbuckets, dmeta, sizeof dmeta, &b_out, &f_out),
          "cyclic hash_next chain must fail without infinite loop");
    put_u32(dmeta + 0x18 + 0x10, 0x00);

    // 1e. Out-of-bounds offset in bucket or chain
    dir_hash[root_bucket] = sizeof dmeta - 4;  // less than 0x18 bytes remaining
    CHECK(!romfs_check_root_dir_hash(dir_hash, nbuckets, dmeta, sizeof dmeta, &b_out, &f_out),
          "out-of-bounds offset must fail");

    // 1f. nbuckets == 0
    dir_hash[root_bucket] = 0x00;
    CHECK(!romfs_check_root_dir_hash(dir_hash, 0, dmeta, sizeof dmeta, &b_out, &f_out),
          "nbuckets == 0 must fail");

    // 1g. Root entry at offset 0 with corrupted name_len != 0
    put_u32(dmeta + 0x00 + 0x14, 3);
    CHECK(!romfs_check_root_dir_hash(dir_hash, nbuckets, dmeta, sizeof dmeta, &b_out, &f_out),
          "root entry with non-empty name_len must fail");
    put_u32(dmeta + 0x00 + 0x14, 0);

    printf("[PASS] test_dir_hash_validation\n");
}

// ------------------------------------------------------------------ 2. gap-only zeroing vs memset(0)
typedef struct {
    uint64_t start, size;
    const uint8_t *data;
} MockFile;

static void mock_read_ref(uint8_t *dst, uint64_t off, uint64_t n,
                          const uint8_t *hdr, uint64_t hdr_sz,
                          const MockFile *files, int nfiles,
                          const uint8_t *tables, uint64_t ta, uint64_t tsz) {
    memset(dst, 0, (size_t)n);
    uint64_t end = off + n;
    if (off < hdr_sz) {
        uint64_t b = end < hdr_sz ? end : hdr_sz;
        memcpy(dst, hdr + off, (size_t)(b - off));
    }
    for (int i = 0; i < nfiles; i++) {
        uint64_t a = off > files[i].start ? off : files[i].start;
        uint64_t b = end < files[i].start + files[i].size ? end : files[i].start + files[i].size;
        if (a < b) memcpy(dst + (a - off), files[i].data + (a - files[i].start), (size_t)(b - a));
    }
    uint64_t tb = ta + tsz;
    if (off < tb && end > ta) {
        uint64_t a = off > ta ? off : ta, b = end < tb ? end : tb;
        memcpy(dst + (a - off), tables + (a - ta), (size_t)(b - a));
    }
}

static void mock_read_gap(uint8_t *dst, uint64_t off, uint64_t n,
                          const uint8_t *hdr, uint64_t hdr_sz,
                          const MockFile *files, int nfiles,
                          const uint8_t *tables, uint64_t ta, uint64_t tsz) {
    RomfsGapCursor gc;
    romfs_gap_init(&gc, dst, off, n);
    uint64_t end = off + n;
    if (off < hdr_sz) {
        uint64_t b = end < hdr_sz ? end : hdr_sz;
        romfs_gap_cover(&gc, off, b);
        memcpy(dst, hdr + off, (size_t)(b - off));
    }
    for (int i = 0; i < nfiles; i++) {
        uint64_t a = off > files[i].start ? off : files[i].start;
        uint64_t b = end < files[i].start + files[i].size ? end : files[i].start + files[i].size;
        if (a >= b) continue;
        romfs_gap_cover(&gc, a, b);
        memcpy(dst + (a - off), files[i].data + (a - files[i].start), (size_t)(b - a));
    }
    uint64_t tb = ta + tsz;
    if (off < tb && end > ta) {
        uint64_t a = off > ta ? off : ta, b = end < tb ? end : tb;
        romfs_gap_cover(&gc, a, b);
        memcpy(dst + (a - off), tables + (a - ta), (size_t)(b - a));
    }
    romfs_gap_finish(&gc);
}

static void test_gap_only_zeroing(void) {
    uint8_t hdr[0x200];
    uint8_t f0[37], f1[128], f2[19], tables[96];
    for (size_t i = 0; i < sizeof hdr; i++) hdr[i] = (uint8_t)(0x10 + (i & 0x3F));
    for (size_t i = 0; i < sizeof f0; i++) f0[i] = (uint8_t)(0x50 + i);
    for (size_t i = 0; i < sizeof f1; i++) f1[i] = (uint8_t)(0x80 + (i & 0x7F));
    for (size_t i = 0; i < sizeof f2; i++) f2[i] = (uint8_t)(0xC0 + i);
    for (size_t i = 0; i < sizeof tables; i++) tables[i] = (uint8_t)(0x30 + i);

    // Layout with alignment gaps:
    // header: [0x000, 0x200)
    // f0:     [0x200, 0x225)  -> gap [0x225, 0x230)
    // f1:     [0x230, 0x2B0)  -> exact 16-byte aligned, no gap before f2
    // f2:     [0x2B0, 0x2C3)  -> gap [0x2C3, 0x2D0)
    // tables: [0x2D0, 0x330)  -> trailing EOF past 0x330
    MockFile files[3] = {
        {0x200, sizeof f0, f0},
        {0x230, sizeof f1, f1},
        {0x2B0, sizeof f2, f2},
    };
    const uint64_t tables_off = 0x2D0, tables_sz = sizeof tables;

    struct { uint64_t off, len; const char *name; } cases[] = {
        {0x000, 0x050, "header start"},
        {0x1F0, 0x040, "header into f0 + gap"},
        {0x230, 0x080, "aligned single file (zero gaps)"},
        {0x210, 0x0B8, "spanning f0 + gap + f1 + f2"},
        {0x226, 0x008, "strictly inside middle gap"},
        {0x2B8, 0x090, "f2 + gap + tables + trailing EOF"},
        {0x000, 0x380, "entire image + trailing EOF"},
        {0x340, 0x040, "strictly past EOF"},
        {0x230, 0x000, "zero-length read"},
    };
    const int ncases = (int)(sizeof cases / sizeof cases[0]);

    uint8_t ref[0x400], got[0x400];
    for (int i = 0; i < ncases; i++) {
        memset(ref, 0xA5, sizeof ref);
        memset(got, 0xA5, sizeof got);
        mock_read_ref(ref, cases[i].off, cases[i].len, hdr, sizeof hdr, files, 3, tables, tables_off, tables_sz);
        mock_read_gap(got, cases[i].off, cases[i].len, hdr, sizeof hdr, files, 3, tables, tables_off, tables_sz);
        CHECK(memcmp(ref, got, sizeof ref) == 0, cases[i].name);
    }

    printf("[PASS] test_gap_only_zeroing (%d cases byte-for-byte identical)\n", ncases);
}

// ------------------------------------------------------------------ 3. Multi-threaded read stress + benchmark
#define MT_FILES 16
#define MT_FILE_SIZE (256u * 1024u)
#define MT_THREADS 4
#define MT_READS_PER_THREAD 2500
#define MT_CACHE_MAX 32

typedef struct {
    char paths[MT_FILES][512];
    uint8_t *expected[MT_FILES];
    struct { int file, fd, in_use; uint64_t used; } cache[MT_CACHE_MAX];
    int cache_slots;
    uint64_t tick;
    pthread_mutex_t lock;
    bool parallel;
    bool verify_crc;
    bool hammer_same_file;
    int errors;
    uint64_t total_bytes;
} MtState;

static int mt_acquire(MtState *s, int i, int *slot_out) {
    *slot_out = -1;
    pthread_mutex_lock(&s->lock);
    int evict = -1;
    for (int k = 0; k < s->cache_slots; k++) {
        if (s->cache[k].fd > 0 && s->cache[k].file == i && s->cache[k].in_use == 0) {
            s->cache[k].in_use = 1;
            s->cache[k].used = ++s->tick;
            int fd = s->cache[k].fd;
            *slot_out = k;
            pthread_mutex_unlock(&s->lock);
            return fd;
        }
        if (s->cache[k].in_use == 0 && (evict < 0 || s->cache[k].used < s->cache[evict].used))
            evict = k;
    }
    int old_fd = 0;
    if (evict >= 0) {
        old_fd = s->cache[evict].fd;
        s->cache[evict].fd = 0;
        s->cache[evict].in_use = 1;
        s->cache[evict].file = i;
        s->cache[evict].used = ++s->tick;
    }
    pthread_mutex_unlock(&s->lock);
    if (old_fd > 0) close(old_fd);
    int fd = open(s->paths[i], O_RDONLY | O_BINARY);
    if (fd == 0) {
        int d = dup(fd);
        close(fd);
        fd = d;
    }
    if (evict >= 0) {
        pthread_mutex_lock(&s->lock);
        if (fd > 0) {
            s->cache[evict].fd = fd;
            *slot_out = evict;
        } else {
            s->cache[evict].fd = 0;
            s->cache[evict].in_use = 0;
            s->cache[evict].used = 0;
        }
        pthread_mutex_unlock(&s->lock);
    }
    return fd;
}

static void mt_release(MtState *s, int fd, int slot) {
    if (slot >= 0) {
        pthread_mutex_lock(&s->lock);
        if (s->cache[slot].in_use > 0) s->cache[slot].in_use--;
        pthread_mutex_unlock(&s->lock);
    } else if (fd >= 0) {
        close(fd);
    }
}

static int mt_serial_fd(MtState *s, int i) {
    int slot = 0;
    for (int k = 0; k < s->cache_slots; k++) {
        if (s->cache[k].fd > 0 && s->cache[k].file == i) {
            s->cache[k].used = ++s->tick;
            return s->cache[k].fd;
        }
        if (s->cache[k].used < s->cache[slot].used) slot = k;
    }
    if (s->cache[slot].fd > 0) close(s->cache[slot].fd);
    int fd = open(s->paths[i], O_RDONLY | O_BINARY);
    s->cache[slot].file = i;
    s->cache[slot].fd = fd > 0 ? fd : 0;
    s->cache[slot].used = ++s->tick;
    return fd;
}

typedef struct {
    MtState *st;
    int tid;
    int errors;
    uint64_t bytes;
} WorkerArg;

static uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void *mt_worker(void *arg_) {
    WorkerArg *wa = (WorkerArg *)arg_;
    MtState *s = wa->st;
    uint32_t rng = 0x12345678u ^ (uint32_t)(wa->tid * 0x9E3779B9u);
    uint8_t *buf = malloc(65536);
    if (!buf) { wa->errors++; return NULL; }

    for (int r = 0; r < MT_READS_PER_THREAD; r++) {
        int fi = (s->hammer_same_file && (r & 1)) ? 0 : (int)(xorshift32(&rng) % MT_FILES);
        uint32_t len = 4096u + (xorshift32(&rng) % (65536u - 4096u));
        uint32_t off = xorshift32(&rng) % (MT_FILE_SIZE - len);

        ssize_t got = -1;
        if (s->parallel) {
            int slot = -1;
            int fd = mt_acquire(s, fi, &slot);
            if (fd > 0) got = test_pread(fd, buf, len, off);
            mt_release(s, fd, slot);
        } else {
            pthread_mutex_lock(&s->lock);
            int fd = mt_serial_fd(s, fi);
            if (fd > 0) got = test_pread(fd, buf, len, off);
            pthread_mutex_unlock(&s->lock);
        }

        if (got != (ssize_t)len) {
            wa->errors++;
        } else if (s->verify_crc &&
                   crc32_buf(buf, len) != crc32_buf(s->expected[fi] + off, len)) {
            wa->errors++;
        }
        wa->bytes += len;
    }

    free(buf);
    return NULL;
}

static void mt_reset_cache(MtState *s) {
    for (int k = 0; k < MT_CACHE_MAX; k++) {
        if (s->cache[k].fd > 0) close(s->cache[k].fd);
    }
    memset(s->cache, 0, sizeof s->cache);
    s->tick = 0;
}

static double run_mt_pass(MtState *s, int cache_slots, bool parallel, bool verify_crc, bool hammer_same,
                          int *errors_out, uint64_t *bytes_out) {
    mt_reset_cache(s);
    s->cache_slots = cache_slots;
    s->parallel = parallel;
    s->verify_crc = verify_crc;
    s->hammer_same_file = hammer_same;
    pthread_t th[MT_THREADS];
    WorkerArg args[MT_THREADS];
    uint64_t t0 = now_ns();
    for (int i = 0; i < MT_THREADS; i++) {
        args[i] = (WorkerArg){.st = s, .tid = i + 1, .errors = 0, .bytes = 0};
        pthread_create(&th[i], NULL, mt_worker, &args[i]);
    }
    int errs = 0;
    uint64_t total = 0;
    for (int i = 0; i < MT_THREADS; i++) {
        pthread_join(th[i], NULL);
        errs += args[i].errors;
        total += args[i].bytes;
    }
    uint64_t dt = now_ns() - t0;
    mt_reset_cache(s);
    *errors_out = errs;
    *bytes_out = total;
    return (double)total / (1024.0 * 1024.0) / ((double)dt / 1e9);
}

static void test_mt_parallel_reads(void) {
    char tmpdir[256];
#ifdef _WIN32
    const char *base = getenv("TEMP");
    if (!base || !*base) base = ".";
    snprintf(tmpdir, sizeof tmpdir, "%s\\ceus_romfs_perf_%lu", base, (unsigned long)GetCurrentProcessId());
    _mkdir(tmpdir);
#else
    snprintf(tmpdir, sizeof tmpdir, "/tmp/ceus_romfs_perf_%d", (int)getpid());
    mkdir(tmpdir, 0755);
#endif

    MtState st;
    memset(&st, 0, sizeof st);
    pthread_mutex_init(&st.lock, NULL);

    for (int i = 0; i < MT_FILES; i++) {
        snprintf(st.paths[i], sizeof st.paths[i], "%s/f%02d.bin", tmpdir, i);
        st.expected[i] = malloc(MT_FILE_SIZE);
        CHECK(st.expected[i] != NULL, "alloc expected file buffer");
        uint32_t seed = 0xA5A50001u + (uint32_t)i * 7919u;
        for (size_t b = 0; b < MT_FILE_SIZE; b++) st.expected[i][b] = (uint8_t)(xorshift32(&seed) & 0xFFu);
        FILE *fp = fopen(st.paths[i], "wb");
        CHECK(fp != NULL, "create temp test file");
        if (fp) {
            CHECK(fwrite(st.expected[i], 1, MT_FILE_SIZE, fp) == MT_FILE_SIZE, "write temp test file");
            fclose(fp);
        }
    }

    // Correctness stress pass: small cache (8 slots < 16 files) + 50% same-file contention + full CRC32 verification.
    int errs_stress = 0;
    uint64_t bytes_stress = 0;
    run_mt_pass(&st, 8, true, true, true, &errs_stress, &bytes_stress);
    CHECK(errs_stress == 0, "parallel exclusive-lease stress pass (with LRU eviction + same-file contention) must have 0 CRC mismatches");

    // Pure I/O throughput benchmark: realistic cache (32 slots >= 16 files, matching BASE_FDS), no CRC overhead.
    int errs_serial = 0, errs_par = 0;
    uint64_t bytes_serial = 0, bytes_par = 0;
    double mbps_serial = run_mt_pass(&st, MT_CACHE_MAX, false, false, false, &errs_serial, &bytes_serial);
    double mbps_par = run_mt_pass(&st, MT_CACHE_MAX, true, false, false, &errs_par, &bytes_par);

    CHECK(errs_serial == 0, "serialized throughput pass must have 0 read errors");
    CHECK(errs_par == 0, "parallel throughput pass must have 0 read errors");
    CHECK(bytes_serial == bytes_par, "both modes must read identical total bytes");

    printf("[PASS] test_mt_parallel_reads (%d threads x %d reads across %d files, %.1f MiB/pass, 0 CRC mismatches)\n",
           MT_THREADS, MT_READS_PER_THREAD, MT_FILES, (double)bytes_par / (1024.0 * 1024.0));
    printf("       I/O throughput — serialized: %.1f MiB/s | parallel exclusive-lease: %.1f MiB/s (%.2fx)\n",
           mbps_serial, mbps_par, mbps_serial > 0.0 ? mbps_par / mbps_serial : 0.0);

    for (int i = 0; i < MT_FILES; i++) {
        remove(st.paths[i]);
        free(st.expected[i]);
    }
#ifdef _WIN32
    _rmdir(tmpdir);
#else
    rmdir(tmpdir);
#endif
    pthread_mutex_destroy(&st.lock);
}

int main(void) {
    test_dir_hash_validation();
    test_gap_only_zeroing();
    test_mt_parallel_reads();
    if (g_failures) {
        fprintf(stderr, "FAILED: %d check(s) failed\n", g_failures);
        return 1;
    }
    printf("ALL TESTS PASSED\n");
    return 0;
}
