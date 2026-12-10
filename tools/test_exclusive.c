// The exclusive monitor (runtime/cpu.h) against the ABA case of a lock-free free list, as Unity's allocator pops one:
// LDXR head, read head->next, STXR next. Threads pop, hold, and push back nodes; some pause between the load and the
// store, as a thread does when it is preempted there. A node popped by two threads at once (the store succeeding
// after head went A -> B -> A) fails the test. Build: cc -O2 -Iruntime tools/test_exclusive.c -lpthread
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "cpu.h"

RtExclStripe rt_excl_stripes[EXCL_STRIPES];

enum { NODES = 8, THREADS = 6, ITERS = 200000 };
typedef struct Node { uint64_t next; int owner; } Node;
static Node nodes[NODES];
static uint64_t head;
static int twice;

static void pause_ns(long ns) { struct timespec t = {0, ns}; nanosleep(&t, NULL); }

static Node *pop(Cpu *c, unsigned *rng) {
    for (;;) {
        uint64_t h = ldx64(c, (uint64_t)(uintptr_t)&head);
        if (!h) return NULL;
        uint64_t next = ((Node *)(uintptr_t)h)->next;
        *rng = *rng * 1103515245 + 12345;
        if ((*rng >> 16) % 64 == 0) pause_ns(200000);  // (held between the load and the store)
        if (!stx64(c, (uint64_t)(uintptr_t)&head, next)) return (Node *)(uintptr_t)h;
    }
}

static void push(Cpu *c, Node *n) {
    for (;;) {
        uint64_t h = ldx64(c, (uint64_t)(uintptr_t)&head);
        n->next = h;
        if (!stx64(c, (uint64_t)(uintptr_t)&head, (uint64_t)(uintptr_t)n)) return;
    }
}

static void *worker(void *arg) {
    Cpu *c = calloc(1, sizeof *c);
    c->excl_addr = ~0ull;
    unsigned rng = (unsigned)(uintptr_t)arg * 7919u + 1;
    for (int i = 0; i < ITERS; i++) {
        Node *n = pop(c, &rng);
        if (!n) continue;
        if (__atomic_exchange_n(&n->owner, 1, __ATOMIC_SEQ_CST)) __atomic_add_fetch(&twice, 1, __ATOMIC_SEQ_CST);
        n->next = 0xDEAD0000DEAD0000ull;  // (in use: its first word is the user's)
        __atomic_store_n(&n->owner, 0, __ATOMIC_SEQ_CST);
        push(c, n);
    }
    free(c);
    return NULL;
}

int main(void) {
    for (int i = 0; i < NODES; i++) push(&(Cpu){.excl_addr = ~0ull}, &nodes[i]);
    pthread_t t[THREADS];
    for (int i = 0; i < THREADS; i++) pthread_create(&t[i], NULL, worker, (void *)(uintptr_t)i);
    for (int i = 0; i < THREADS; i++) pthread_join(t[i], NULL);
    int left = 0;
    for (uint64_t h = head; h && left <= NODES; h = ((Node *)(uintptr_t)h)->next) left++;
    printf("exclusive monitor: %d nodes popped twice, %d of %d on the list after%s\n", twice, left, NODES,
           twice || left != NODES ? " - FAILED" : " - passed");
    return twice || left != NODES;
}
