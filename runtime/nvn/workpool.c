// Helper threads: see workpool.h.
#include "workpool.h"

#include <pthread.h>
#include <stdbool.h>

#include "../platform.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER, caller = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t go = PTHREAD_COND_INITIALIZER, finished = PTHREAD_COND_INITIALIZER;
static void (*job_fn)(void *, int);
static void *job_arg;
static int job_n, job_next, job_left;  // pieces in all, the next one to take, those not done yet
static unsigned job_gen;               // (a new job: the helpers wake for it)
static int helpers = -1;

// Takes pieces of the current job until none are left (lock held on entry and on return).
static void take_pieces(void) {
    while (job_next < job_n) {
        int i = job_next++;
        void (*fn)(void *, int) = job_fn;
        void *arg = job_arg;
        pthread_mutex_unlock(&lock);
        fn(arg, i);
        pthread_mutex_lock(&lock);
        if (--job_left == 0) pthread_cond_signal(&finished);
    }
}

static void *helper(void *unused) {
    (void)unused;
    unsigned seen = 0;
    pthread_mutex_lock(&lock);
    for (;;) {
        while (job_gen == seen) pthread_cond_wait(&go, &lock);
        seen = job_gen;
        take_pieces();
    }
    return NULL;
}

void wp_parallel(int n, void (*fn)(void *arg, int i), void *arg) {
    if (n <= 1 || helpers == 0 || pthread_mutex_trylock(&caller) != 0) {
        for (int i = 0; i < n; i++) fn(arg, i);
        return;
    }
    if (helpers < 0) {
        // most of the CPU (the shader compiler's workers, exec.c, are idle once an area's pipelines are built), but
        // never all of it: the game thread keeps running while a texture decodes
        int c = plat_cpu_count();
        helpers = (c > 0 ? c : 4) - 2;
        if (helpers > 8) helpers = 8;
        if (helpers < 0) helpers = 0;
        for (int i = 0; i < helpers; i++) {
            pthread_t t;
            if (pthread_create(&t, NULL, helper, NULL) == 0) pthread_detach(t);
        }
    }
    pthread_mutex_lock(&lock);
    job_fn = fn, job_arg = arg, job_n = n, job_next = 0, job_left = n;
    job_gen++;
    pthread_cond_broadcast(&go);
    take_pieces();
    while (job_left > 0) pthread_cond_wait(&finished, &lock);
    pthread_mutex_unlock(&lock);
    pthread_mutex_unlock(&caller);
}
