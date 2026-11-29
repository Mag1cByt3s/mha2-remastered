/*
 * Atomic replacements for the original game's hand-rolled guest spinlocks.
 *
 * The 2005 binary guards all ObjMutex state with an InterlockedIncrement-style
 * spinlock counter (-1 = free, 0 = held) plus an owner-TID word, implemented with
 * NON-atomic `mov/inc/mov` sequences and a forced lock-steal after 200 Sleep(1)
 * retries. recomp/lift.py (ATOMIC_COUNTER_GLOBALS) lifts every inline inc/dec as an
 * atomic RMW and every forced steal as guest_spin_acquire(); the native patches in
 * runtime/game_patches.c use guest_owner_lock_enter()/leave() with the identical
 * protocol, so lifted and native paths interoperate.
 *
 * Also hosts the Win32 critical sections (guest_cs_*()).
 *
 * Kept free of SDL/runtime dependencies so tests/ can link it directly.
 */
#include "cpu.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static uint32_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

void guest_spin_acquire(uint32_t counter_va) {
    uint32_t *cnt = (uint32_t *)(g_mem + counter_va);
    uint32_t start = 0;
    int warned = 0;
    for (uint32_t spins = 0;; spins++) {
        if (__atomic_add_fetch(cnt, 1u, __ATOMIC_SEQ_CST) == 0u) return;
        __atomic_sub_fetch(cnt, 1u, __ATOMIC_SEQ_CST);
        if (spins == 0) {
            start = monotonic_ms();
        } else if (!warned && (uint32_t)(monotonic_ms() - start) > 5000u) {
            fprintf(stderr, "[sync] WARNING: guest spinlock 0x%08x still contended after 5s (counter=%d)\n",
                    counter_va, (int32_t)__atomic_load_n(cnt, __ATOMIC_RELAXED));
            warned = 1;
        }
        usleep(spins < 32u ? 100u : 1000u);
    }
}

int guest_owner_lock_enter(uint32_t counter_va, uint32_t owner_va, uint32_t tid) {
    uint32_t *owner = (uint32_t *)(g_mem + owner_va);
    if (__atomic_load_n(owner, __ATOMIC_ACQUIRE) == tid) return 0;
    guest_spin_acquire(counter_va);
    __atomic_store_n(owner, tid, __ATOMIC_RELEASE);
    return 1;
}

void guest_owner_lock_leave(uint32_t counter_va, uint32_t owner_va, int held) {
    if (!held) return;
    __atomic_store_n((uint32_t *)(g_mem + owner_va), 0u, __ATOMIC_RELEASE);
    __atomic_sub_fetch((uint32_t *)(g_mem + counter_va), 1u, __ATOMIC_SEQ_CST);
}

/* ---- Critical Sections ----
 * The first dword of the guest CRITICAL_SECTION (DebugInfo) holds our slot id (0 = none).
 * Slots live in chunks allocated on demand: objects freed without DeleteCriticalSection
 * leak their slot, and a fixed pool would eventually run out and silently turn
 * Enter/Leave into no-ops. */
#define CS_CHUNK_BITS 10
#define CS_CHUNK      (1u << CS_CHUNK_BITS)
#define CS_MAX_CHUNKS 64u /* 65535 critical sections */
typedef struct CsSlot {
    pthread_mutex_t m;
    int used;
} CsSlot;
static CsSlot *g_cs_chunk[CS_MAX_CHUNKS];
static uint32_t g_cs_nchunks = 0;
static uint32_t g_cs_free_hint = 1; /* no free slot below this id */
static pthread_mutex_t g_cs_alloc_mtx = PTHREAD_MUTEX_INITIALIZER;

static CsSlot *cs_slot(uint32_t id) {
    if (id == 0 || id >= CS_CHUNK * CS_MAX_CHUNKS) return NULL;
    CsSlot *chunk = __atomic_load_n(&g_cs_chunk[id >> CS_CHUNK_BITS], __ATOMIC_ACQUIRE);
    return chunk ? &chunk[id & (CS_CHUNK - 1u)] : NULL;
}

static pthread_mutex_t *cs_lookup(uint32_t id) {
    CsSlot *slot = cs_slot(id);
    return (slot && __atomic_load_n(&slot->used, __ATOMIC_ACQUIRE)) ? &slot->m : NULL;
}

/* Caller holds g_cs_alloc_mtx. Returns 0 if all CS_MAX_CHUNKS are full. */
static uint32_t cs_alloc_locked(void) {
    for (uint32_t id = g_cs_free_hint; id < g_cs_nchunks * CS_CHUNK; id++) {
        CsSlot *slot = cs_slot(id);
        if (!slot->used) {
            g_cs_free_hint = id + 1u;
            return id;
        }
    }
    if (g_cs_nchunks >= CS_MAX_CHUNKS) return 0;
    CsSlot *chunk = (CsSlot *)calloc(CS_CHUNK, sizeof(CsSlot));
    if (!chunk) return 0;
    uint32_t id = g_cs_nchunks * CS_CHUNK;
    if (id == 0) id = 1; /* id 0 means "not initialized" */
    __atomic_store_n(&g_cs_chunk[g_cs_nchunks], chunk, __ATOMIC_RELEASE);
    g_cs_nchunks++;
    if (g_cs_nchunks > 1 && (g_cs_nchunks & (g_cs_nchunks - 1u)) == 0) { /* log on doubling */
        fprintf(stderr, "[KERNEL] Critical-section pool grown to %u slots (leaked by the game?)\n",
                g_cs_nchunks * CS_CHUNK);
    }
    g_cs_free_hint = id + 1u;
    return id;
}

static pthread_mutex_t *get_or_init_cs(uint32_t cs_va) {
    pthread_mutex_t *m = cs_lookup(mem_r32(cs_va));
    if (m) return m;
    pthread_mutex_lock(&g_cs_alloc_mtx);
    m = cs_lookup(mem_r32(cs_va));
    if (!m) {
        uint32_t id = cs_alloc_locked();
        if (id) {
            CsSlot *slot = cs_slot(id);
            pthread_mutexattr_t attr;
            pthread_mutexattr_init(&attr);
            pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
            pthread_mutex_init(&slot->m, &attr);
            pthread_mutexattr_destroy(&attr);
            __atomic_store_n(&slot->used, 1, __ATOMIC_RELEASE);
            mem_w32(cs_va, id);
            m = &slot->m;
        } else {
            static int warned = 0;
            if (!warned) {
                warned = 1;
                fprintf(stderr, "[KERNEL] ERROR: critical-section pool exhausted (%u slots); "
                                "EnterCriticalSection no longer locks\n", CS_MAX_CHUNKS * CS_CHUNK - 1u);
            }
        }
    }
    pthread_mutex_unlock(&g_cs_alloc_mtx);
    return m;
}

void guest_cs_delete(uint32_t cs_va) {
    pthread_mutex_lock(&g_cs_alloc_mtx);
    uint32_t id = mem_r32(cs_va);
    CsSlot *slot = cs_slot(id);
    if (slot && slot->used) {
        __atomic_store_n(&slot->used, 0, __ATOMIC_RELEASE);
        pthread_mutex_destroy(&slot->m);
        mem_w32(cs_va, 0);
        if (id < g_cs_free_hint) g_cs_free_hint = id;
    }
    pthread_mutex_unlock(&g_cs_alloc_mtx);
}

void guest_cs_init(uint32_t cs_va) {
    mem_w32(cs_va, 0);
    get_or_init_cs(cs_va);
}

void guest_cs_enter(uint32_t cs_va) {
    pthread_mutex_t *m = get_or_init_cs(cs_va);
    if (m) pthread_mutex_lock(m);
}

void guest_cs_leave(uint32_t cs_va) {
    pthread_mutex_t *m = get_or_init_cs(cs_va);
    if (m) pthread_mutex_unlock(m);
}

uint32_t guest_cs_capacity(void) {
    pthread_mutex_lock(&g_cs_alloc_mtx);
    uint32_t n = g_cs_nchunks * CS_CHUNK;
    pthread_mutex_unlock(&g_cs_alloc_mtx);
    return n;
}
