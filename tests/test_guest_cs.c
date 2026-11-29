/*
 * Win32 critical sections on guest memory (runtime/guest_sync.c guest_cs_*()):
 *   - mutual exclusion under contention, recursion, lazy init on first Enter;
 *   - objects freed without DeleteCriticalSection (leaked slots) grow the pool past the
 *     old fixed 1023-slot limit instead of turning Enter/Leave into silent no-ops;
 *   - deleted slots are reused; exhausting the hard cap does not crash.
 */
#include "cpu.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

uint8_t *g_mem;

#define MEM_SIZE   (4u << 20)
#define CS_SIZE    24u          /* sizeof(CRITICAL_SECTION) on Win32 */
#define CS_VA(i)   (0x1000u + (uint32_t)(i) * CS_SIZE)
#define THREADS    8
#define ITERS      20000

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { fprintf(stderr, "FAIL: " __VA_ARGS__); fputc('\n', stderr); g_fail++; } } while (0)

static volatile uint32_t g_shared;
static int g_in_cs, g_violations;

static void *contend(void *arg) {
    uint32_t cs = (uint32_t)(uintptr_t)arg;
    for (int i = 0; i < ITERS; i++) {
        guest_cs_enter(cs);
        guest_cs_enter(cs); /* recursive, like nested EnterCriticalSection */
        if (__atomic_add_fetch(&g_in_cs, 1, __ATOMIC_SEQ_CST) != 1)
            __atomic_add_fetch(&g_violations, 1, __ATOMIC_RELAXED);
        g_shared = g_shared + 1;
        __atomic_sub_fetch(&g_in_cs, 1, __ATOMIC_SEQ_CST);
        guest_cs_leave(cs);
        guest_cs_leave(cs);
    }
    return NULL;
}

/* 1 if another thread's Enter blocks while this thread holds cs and gets in after Leave. */
static uint32_t g_probe_cs;
static int g_probe_entered;
static void *probe(void *arg) {
    (void)arg;
    guest_cs_enter(g_probe_cs);
    __atomic_store_n(&g_probe_entered, 1, __ATOMIC_SEQ_CST);
    guest_cs_leave(g_probe_cs);
    return NULL;
}

static int locks_against_other_thread(uint32_t cs) {
    g_probe_cs = cs;
    g_probe_entered = 0;
    guest_cs_enter(cs);
    pthread_t t;
    pthread_create(&t, NULL, probe, NULL);
    usleep(20000);
    int blocked = !__atomic_load_n(&g_probe_entered, __ATOMIC_SEQ_CST);
    guest_cs_leave(cs);
    pthread_join(t, NULL);
    return blocked && g_probe_entered;
}

int main(void) {
    g_mem = (uint8_t *)calloc(1, MEM_SIZE);
    if (!g_mem) return 1;

    /* 1) Contention + recursion; the CS is never Initialize'd (lazy init on Enter) */
    pthread_t th[THREADS];
    for (int i = 0; i < THREADS; i++) pthread_create(&th[i], NULL, contend, (void *)(uintptr_t)CS_VA(0));
    for (int i = 0; i < THREADS; i++) pthread_join(th[i], NULL);
    CHECK(g_violations == 0, "%d mutual exclusion violations", g_violations);
    CHECK(g_shared == (uint32_t)THREADS * ITERS, "lost updates: %u of %u", g_shared, THREADS * ITERS);
    guest_cs_delete(CS_VA(0));
    CHECK(mem_r32(CS_VA(0)) == 0, "DeleteCriticalSection must clear the slot id");

    /* 2) 5000 critical sections that are never deleted (the old pool stopped at 1023) */
    enum { LEAKED = 5000 };
    for (int i = 0; i < LEAKED; i++) guest_cs_init(CS_VA(i));
    CHECK(guest_cs_capacity() >= LEAKED, "capacity %u after %d live sections", guest_cs_capacity(), LEAKED);
    uint8_t *seen = (uint8_t *)calloc(guest_cs_capacity(), 1);
    for (int i = 0; i < LEAKED; i++) {
        uint32_t id = mem_r32(CS_VA(i));
        CHECK(id != 0 && id < guest_cs_capacity() && !seen[id], "section %d got invalid/duplicate id %u", i, id);
        if (id && id < guest_cs_capacity()) seen[id] = 1;
    }
    free(seen);
    CHECK(locks_against_other_thread(CS_VA(LEAKED - 1)), "section beyond 1023 does not lock");

    /* 3) Deleted slots are reused before the pool grows again */
    uint32_t cap = guest_cs_capacity();
    for (int i = 0; i < LEAKED; i++) guest_cs_delete(CS_VA(i));
    for (int i = 0; i < LEAKED; i++) guest_cs_init(CS_VA(i));
    CHECK(guest_cs_capacity() == cap, "pool grew from %u to %u despite free slots", cap, guest_cs_capacity());
    for (int i = 0; i < LEAKED; i++) guest_cs_delete(CS_VA(i));

    /* 4) Hard cap: no crash, and sections allocated before exhaustion keep working */
    enum { MANY = 70000 };
    for (int i = 0; i < MANY; i++) guest_cs_init(CS_VA(i));
    CHECK(mem_r32(CS_VA(MANY - 1)) == 0, "section past the hard cap must stay uninitialized");
    guest_cs_enter(CS_VA(MANY - 1)); /* no-op + one warning, must not crash */
    guest_cs_leave(CS_VA(MANY - 1));
    CHECK(locks_against_other_thread(CS_VA(60000)), "section 60000 does not lock");

    if (g_fail) {
        fprintf(stderr, "test_guest_cs: %d failure(s)\n", g_fail);
        return 1;
    }
    printf("test_guest_cs: OK (%d threads x %d recursive enters, %d leaked sections, cap %u)\n",
           THREADS, ITERS, LEAKED, guest_cs_capacity());
    return 0;
}
