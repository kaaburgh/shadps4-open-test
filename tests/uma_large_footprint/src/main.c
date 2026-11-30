/*
 * uma_large_footprint: CPU and GPU share a guest memory footprint of about
 * 1 GiB, made of several direct-memory allocations, over several rounds.
 *
 * Each round r = 1..ROUNDS:
 *   1. cpu_write   the CPU writes every word of every region:
 *                  region[i][w] = cpu_value(i, w, r)
 *   2. transform   one dispatch per region rewrites it in place on the GPU:
 *                  region[i][w] = transform(region[i][w], w, i, r)
 *                  All regions are dispatched in one DCB, then one EOP wait.
 *   3. mix         one dispatch per region reads the first half of region i
 *                  and writes the second half of region (i + 1) % N:
 *                  dst[w] = src[w] ^ mix_key(w, i, r)
 *                  So one dispatch reads one allocation and writes another.
 *   4. cpu_verify  the CPU checks every word of every region against the model
 *                  (no host copy of the pool: the model is a function).
 *
 * The test reports, per round and phase, the guest process time in
 * microseconds ("timing round=.. phase=.. us=.."), so the cost of moving
 * about 1 GiB between CPU and GPU can be compared between emulator memory
 * backends. With readbacks off, a backend that keeps a GPU-side copy of guest
 * memory (the mirror) is expected to fail step 4; it is not diagnostic there.
 *
 * Sizes: /app0/uma_large_footprint.cfg may hold "pool_mib=N region_mib=M
 * rounds=R" (any subset). Defaults: 1024 MiB in 64 MiB regions, 3 rounds.
 * pool_mib is rounded down to whole regions.
 */

#define SHADTEST_NAME "uma_large_footprint"
#include "shadtest_guest.h"

#include <stdlib.h>

enum {
    DEFAULT_POOL_MIB = 1024,
    DEFAULT_REGION_MIB = 64,
    DEFAULT_ROUNDS = 3,
    MAX_REGIONS = 512,
    PARAMS_WORDS = 3,
    TRANSFORM_BINDINGS = 2,
    MIX_BINDINGS = 3,
    ARENA_BYTES = 2 * 1024 * 1024,
};

typedef struct {
    off_t direct_memory;
    volatile uint32_t *base;
} Region;

static uint32_t mix32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

static uint32_t cpu_value(uint32_t region, uint32_t w, uint32_t round) {
    return mix32(w ^ (region << 24) ^ (round * 0x3C6EF372u));
}

/* Must match transform.comp. */
static uint32_t transform(uint32_t v, uint32_t w, uint32_t region,
                          uint32_t round) {
    uint32_t x =
        v ^ (w * 0x9E3779B1u + region * 0x85EBCA6Bu + round * 0xC2B2AE35u);
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    return x;
}

/* Must match mix.comp. */
static uint32_t mix_key(uint32_t w, uint32_t region, uint32_t round) {
    uint32_t k = w * 0x27D4EB2Fu + region * 0x165667B1u + round;
    k ^= k >> 15;
    k *= 0x846CA68Bu;
    return k;
}

static uint32_t groups_for(uint32_t invocations) {
    return (invocations + ST_LOCAL_SIZE_X - 1) / ST_LOCAL_SIZE_X;
}

static void read_config(uint32_t *pool_mib, uint32_t *region_mib,
                        uint32_t *rounds) {
    uint8_t *data = NULL;
    size_t size = 0;
    if (!st_read_file("/app0/uma_large_footprint.cfg", &data, &size)) {
        return;
    }
    char text[256] = {0};
    memcpy(text, data, size < sizeof(text) - 1 ? size : sizeof(text) - 1);
    free(data);
    for (char *tok = strtok(text, " \t\r\n"); tok;
         tok = strtok(NULL, " \t\r\n")) {
        unsigned value = 0;
        if (sscanf(tok, "pool_mib=%u", &value) == 1 && value > 0) {
            *pool_mib = value;
        } else if (sscanf(tok, "region_mib=%u", &value) == 1 && value > 0) {
            *region_mib = value;
        } else if (sscanf(tok, "rounds=%u", &value) == 1 && value > 0) {
            *rounds = value;
        }
    }
}

static uint64_t now_us(void) { return sceKernelGetProcessTime(); }

int main(void) {
    st_begin();

    uint32_t pool_mib = DEFAULT_POOL_MIB;
    uint32_t region_mib = DEFAULT_REGION_MIB;
    uint32_t rounds = DEFAULT_ROUNDS;
    read_config(&pool_mib, &region_mib, &rounds);
    if (region_mib % 2 != 0 || region_mib > 1024) {
        return st_fail("reason=config region_mib=%u", region_mib);
    }
    uint32_t regions = pool_mib / region_mib;
    if (regions < 2 || regions > MAX_REGIONS) {
        return st_fail("reason=config pool_mib=%u region_mib=%u", pool_mib,
                       region_mib);
    }
    const size_t region_bytes = (size_t)region_mib * 1024 * 1024;
    const uint32_t region_words = (uint32_t)(region_bytes / sizeof(uint32_t));
    const uint32_t half_words = region_words / 2;
    printf("config pool_mib=%u region_mib=%u regions=%u rounds=%u\n",
           regions * region_mib, region_mib, regions, rounds);

    StArena arena;
    if (!st_arena_init(&arena, ARENA_BYTES)) {
        return st_fail("reason=direct_memory");
    }
    StQueue queue;
    if (!st_queue_init(&arena, &queue)) {
        return st_fail("reason=command_memory");
    }
    StComputeShader transform_cs;
    StComputeShader mix_cs;
    if (!st_load_compute_shader(&arena, "/app0/assets/transform.comp.sb",
                                &transform_cs) ||
        !st_load_compute_shader(&arena, "/app0/assets/mix.comp.sb", &mix_cs)) {
        return st_fail("reason=shader_load");
    }

    static Region region[MAX_REGIONS];
    const uint64_t t_alloc = now_us();
    for (uint32_t i = 0; i < regions; ++i) {
        region[i].direct_memory = -1;
        if (!st_dmem_alloc_in(0, (off_t)sceKernelGetDirectMemorySize(),
                              region_bytes, ST_DIRECT_MEMORY_ALIGNMENT,
                              &region[i].direct_memory)) {
            return st_fail("reason=pool_memory region=%u", i);
        }
        void *addr = NULL;
        if (!st_dmem_map(&addr, region_bytes, region[i].direct_memory, false)) {
            return st_fail("reason=pool_map region=%u", i);
        }
        region[i].base = (volatile uint32_t *)addr;
    }
    printf("timing round=0 phase=alloc_map us=%llu\n",
           (unsigned long long)(now_us() - t_alloc));

    /* Per region: transform params + table, mix params + table. */
    volatile uint32_t *params = (volatile uint32_t *)st_arena_alloc(
        &arena, (size_t)regions * 2 * PARAMS_WORDS * sizeof(uint32_t),
        ST_PAGE_BYTES);
    GnmBuffer *tables = (GnmBuffer *)st_arena_alloc(
        &arena,
        (size_t)regions * (TRANSFORM_BINDINGS + MIX_BINDINGS) *
            sizeof(GnmBuffer),
        ST_PAGE_BYTES);
    if (!params || !tables) {
        return st_fail("reason=memory");
    }
    for (uint32_t i = 0; i < regions; ++i) {
        volatile uint32_t *tp = params + (size_t)i * 2 * PARAMS_WORDS;
        volatile uint32_t *mp = tp + PARAMS_WORDS;
        GnmBuffer *tt =
            tables + (size_t)i * (TRANSFORM_BINDINGS + MIX_BINDINGS);
        GnmBuffer *mt = tt + TRANSFORM_BINDINGS;
        const uint32_t next = (i + 1) % regions;
        tt[0] = st_raw_buffer(region[i].base, (uint32_t)region_bytes);
        tt[1] = st_raw_buffer(tp, PARAMS_WORDS * sizeof(uint32_t));
        mt[0] = st_raw_buffer(region[i].base, half_words * sizeof(uint32_t));
        mt[1] = st_raw_buffer(region[next].base + half_words,
                              half_words * sizeof(uint32_t));
        mt[2] = st_raw_buffer(mp, PARAMS_WORDS * sizeof(uint32_t));
        tp[0] = region_words;
        tp[1] = i;
        mp[0] = half_words;
        mp[1] = i;
    }

    uint64_t totals[4] = {0};
    static const char *phase_names[4] = {"cpu_write", "transform", "mix",
                                         "cpu_verify"};
    uint64_t mismatches = 0;
    uint32_t first_region = 0, first_word = 0, first_expected = 0,
             first_got = 0;
    uint32_t failed_rounds = 0;

    for (uint32_t r = 1; r <= rounds; ++r) {
        uint64_t t = now_us();
        for (uint32_t i = 0; i < regions; ++i) {
            volatile uint32_t *p = region[i].base;
            for (uint32_t w = 0; w < region_words; ++w) {
                p[w] = cpu_value(i, w, r);
            }
        }
        uint64_t phase_us[4];
        phase_us[0] = now_us() - t;

        t = now_us();
        {
            StDcb dcb;
            st_dcb_begin(&dcb, &queue);
            for (uint32_t i = 0; i < regions; ++i) {
                volatile uint32_t *tp = params + (size_t)i * 2 * PARAMS_WORDS;
                tp[2] = r;
                GnmBuffer *tt =
                    tables + (size_t)i * (TRANSFORM_BINDINGS + MIX_BINDINGS);
                st_dcb_dispatch(&dcb, &transform_cs, tt,
                                groups_for(region_words));
            }
            if (!st_dcb_submit_and_wait(&dcb)) {
                return st_fail("reason=transform_submit round=%u", r);
            }
        }
        phase_us[1] = now_us() - t;

        t = now_us();
        {
            StDcb dcb;
            st_dcb_begin(&dcb, &queue);
            for (uint32_t i = 0; i < regions; ++i) {
                volatile uint32_t *mp =
                    params + (size_t)i * 2 * PARAMS_WORDS + PARAMS_WORDS;
                mp[2] = r;
                GnmBuffer *mt =
                    tables + (size_t)i * (TRANSFORM_BINDINGS + MIX_BINDINGS) +
                    TRANSFORM_BINDINGS;
                st_dcb_dispatch(&dcb, &mix_cs, mt, groups_for(half_words));
            }
            if (!st_dcb_submit_and_wait(&dcb)) {
                return st_fail("reason=mix_submit round=%u", r);
            }
        }
        phase_us[2] = now_us() - t;

        t = now_us();
        uint64_t round_bad = 0;
        for (uint32_t j = 0; j < regions; ++j) {
            const uint32_t src = (j + regions - 1) % regions;
            volatile uint32_t *p = region[j].base;
            for (uint32_t w = 0; w < region_words; ++w) {
                uint32_t want;
                if (w < half_words) {
                    want = transform(cpu_value(j, w, r), w, j, r);
                } else {
                    const uint32_t sw = w - half_words;
                    want = transform(cpu_value(src, sw, r), sw, src, r) ^
                           mix_key(sw, src, r);
                }
                const uint32_t got = p[w];
                if (got != want) {
                    if (mismatches == 0) {
                        first_region = j;
                        first_word = w;
                        first_expected = want;
                        first_got = got;
                    }
                    ++mismatches;
                    ++round_bad;
                }
            }
        }
        phase_us[3] = now_us() - t;
        failed_rounds += round_bad != 0;

        for (int k = 0; k < 4; ++k) {
            totals[k] += phase_us[k];
            printf("timing round=%u phase=%s us=%llu\n", r, phase_names[k],
                   (unsigned long long)phase_us[k]);
        }
        printf("round %u: %s bad_words=%llu\n", r, round_bad ? "FAIL" : "ok",
               (unsigned long long)round_bad);
    }

    char detail[256];
    snprintf(
        detail, sizeof(detail),
        "pool_mib=%u regions=%u rounds=%u cpu_write_us=%llu transform_us=%llu "
        "mix_us=%llu cpu_verify_us=%llu",
        regions * region_mib, regions, rounds, (unsigned long long)totals[0],
        (unsigned long long)totals[1], (unsigned long long)totals[2],
        (unsigned long long)totals[3]);
    if (mismatches) {
        return st_fail(
            "reason=mismatch region=%u index=%u expected=%08x got=%08x "
            "bad_words=%llu failed_rounds=%u %s",
            first_region, first_word, first_expected, first_got,
            (unsigned long long)mismatches, failed_rounds, detail);
    }
    st_emit_marker("PASS", "%s", detail);
    return 0;
}
