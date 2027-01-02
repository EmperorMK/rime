#pragma once

namespace rime {

// Shared scheduler core used by both the C99 backend and the native companion
// runtime. Callers define RIME_SCHED_API before including this text:
//   - C99 backend: #define RIME_SCHED_API static inline RIME_UNUSED
//   - native runtime: #define RIME_SCHED_API
// and provide rime_io_buffers/rime_tls_io plus the platform headers.
inline const char* scheduler_runtime_c_source() {
    return R"RIME_SCHED(/* structured concurrency runtime: opt-in cooperative/worker scheduler */
#define RIME_SCHED_PTHREAD 0
#define RIME_SCHED_COOP 1
#define RIME_SCHED_WORKERS 2
#define RIME_TASK_STACK_SIZE (128u * 1024u)
#define RIME_DEFAULT_WORKERS 2u

typedef struct rime_task rime_task;
typedef struct rime_scope rime_scope;
typedef struct rime_scheduler rime_scheduler;
typedef struct rime_blocking_job rime_blocking_job;
typedef struct rime_waitq { rime_task* head; rime_task* tail; } rime_waitq;
typedef enum {
    RIME_TASK_READY = 0,
    RIME_TASK_RUNNING,
    RIME_TASK_WAIT_SEND,
    RIME_TASK_WAIT_RECV,
    RIME_TASK_WAIT_JOIN,
    RIME_TASK_WAIT_BLOCKING,
    RIME_TASK_DONE
} rime_task_state;

struct rime_blocking_job {
    rime_blocking_job* next;
    void (*fn)(void*);
    void* arg;
    rime_task* waiter;
};

struct rime_scheduler {
    int mode;
    size_t workers;
    uint64_t seed;
    uint64_t rng;
    pthread_mutex_t mu;
    pthread_cond_t ready_cv;
    pthread_cond_t done_cv;
    pthread_mutex_t blocking_mu;
    pthread_cond_t blocking_cv;
    rime_blocking_job* blocking_head;
    rime_blocking_job* blocking_tail;
    int blocking_started;
    rime_task* ready_head;
    rime_task* ready_tail;
    size_t ready_count;
    size_t active_workers;
    rime_task* root;
    int root_done;
    int shutdown;
};

static rime_scheduler g_rime_sched = {
    RIME_SCHED_COOP, 1u, 0ULL, 0ULL,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, PTHREAD_COND_INITIALIZER,
    PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER,
    NULL, NULL, 0,
    NULL, NULL, 0, 0, NULL, 0, 0
};

static __thread rime_task* rime_tls_current = NULL;
static __thread rime_task* rime_tls_start = NULL;
static __thread void* rime_tls_worker_ctx = NULL;

struct rime_task {
    rime_task_state state;          /* 0 */
    int running;                    /* 4 */
    int joined;                     /* 8: also native AArch64 task_join layout */
    int wake_pending;               /* 12 */
    void* ret_ptr;                  /* 16: shared return slot for native trampolines */
    void* argblock;                 /* 24: native AArch64 thread_start layout */
    void* fn_addr;                  /* 32: native AArch64 thread_start layout */
    int ret_kind;                   /* 40: native AArch64 thread_start layout */
    int lazy_pending;               /* 44 */
    int started;                    /* 48: native AArch64 started layout */
    int reserved;                   /* 52 */
    void* ctx;                      /* reserved for replacing ucontext with a stackless context */
#if defined(_WIN32)
    LPVOID fiber;
#else
    ucontext_t uc;
#endif
    char* stack;
    size_t stack_size;
    rime_scope* scope;
    void* (*fn)(void*);
    void* arg;
    size_t ret_size;
    void* entry_result;
    rime_task* wait_next;
    rime_waitq join_waiters;
    rime_io_buffers io;
};

struct rime_scope {
    rime_task** tasks;              /* 0 */
    size_t len;                      /* 8 */
    size_t cap;                      /* 16 */
    int cancelled;                   /* 24 */
};

RIME_SCHED_API void rime_waitq_push(rime_waitq* q, rime_task* t) {
    t->wait_next = NULL;
    if (q->tail) q->tail->wait_next = t;
    else q->head = t;
    q->tail = t;
}

RIME_SCHED_API rime_task* rime_waitq_pop(rime_waitq* q) {
    rime_task* t = q->head;
    if (!t) return NULL;
    q->head = t->wait_next;
    if (!q->head) q->tail = NULL;
    t->wait_next = NULL;
    return t;
}

RIME_SCHED_API void rime_ready_push_locked(rime_task* t) {
    uint64_t x = g_rime_sched.rng;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    g_rime_sched.rng = x;
    int push_front = g_rime_sched.seed != 0ULL && (x & 1ULL) != 0ULL && g_rime_sched.ready_head != NULL;
    t->wait_next = NULL;
    if (push_front) {
        t->wait_next = g_rime_sched.ready_head;
        g_rime_sched.ready_head = t;
        if (!g_rime_sched.ready_tail) g_rime_sched.ready_tail = t;
    } else {
        if (g_rime_sched.ready_tail) g_rime_sched.ready_tail->wait_next = t;
        else g_rime_sched.ready_head = t;
        g_rime_sched.ready_tail = t;
    }
    g_rime_sched.ready_count++;
    pthread_cond_signal(&g_rime_sched.ready_cv);
}

RIME_SCHED_API rime_task* rime_ready_pop_locked(void) {
    rime_task* t = g_rime_sched.ready_head;
    if (!t) return NULL;
    g_rime_sched.ready_head = t->wait_next;
    if (!g_rime_sched.ready_head) g_rime_sched.ready_tail = NULL;
    t->wait_next = NULL;
    g_rime_sched.ready_count--;
    return t;
}

RIME_SCHED_API void rime_wake_task_locked(rime_task* t) {
    if (!t || t->state == RIME_TASK_DONE) return;
    if (t->running) {
        t->wake_pending = 1;
    } else {
        t->state = RIME_TASK_READY;
        rime_ready_push_locked(t);
    }
}

RIME_SCHED_API void rime_wake_task(rime_task* t) {
    if (!t) return;
    pthread_mutex_lock(&g_rime_sched.mu);
    rime_wake_task_locked(t);
    pthread_mutex_unlock(&g_rime_sched.mu);
}

RIME_SCHED_API void rime_task_suspend(void) {
    rime_task* t = rime_tls_current;
    if (!t || !rime_tls_worker_ctx) abort();
#if defined(_WIN32)
    SwitchToFiber(rime_tls_worker_ctx);
#else
    swapcontext(&t->uc, (ucontext_t*)rime_tls_worker_ctx);
#endif
}

static void rime_task_entry(void) {
    rime_task* t = rime_tls_start;
    rime_tls_start = NULL;
    if (!t || !t->fn) abort();
    t->entry_result = t->fn(t->arg);
    pthread_mutex_lock(&g_rime_sched.mu);
    t->state = RIME_TASK_DONE;
    pthread_mutex_unlock(&g_rime_sched.mu);
#if defined(_WIN32)
    SwitchToFiber(rime_tls_worker_ctx);
#else
    swapcontext(&t->uc, (ucontext_t*)rime_tls_worker_ctx);
#endif
    abort();
}

#if defined(_WIN32)
static VOID WINAPI rime_task_fiber_proc(LPVOID param) {
    rime_tls_start = (rime_task*)param;
    rime_task_entry();
}
#endif

RIME_SCHED_API void rime_task_prepare(rime_task* t) {
    t->stack_size = RIME_TASK_STACK_SIZE;
#if defined(_WIN32)
    t->fiber = CreateFiber(t->stack_size, rime_task_fiber_proc, t);
    if (!t->fiber) abort();
#else
    t->stack = (char*)malloc(t->stack_size);
    if (!t->stack) abort();
    if (getcontext(&t->uc) != 0) abort();
    t->uc.uc_stack.ss_sp = t->stack;
    t->uc.uc_stack.ss_size = t->stack_size;
    t->uc.uc_link = NULL;
    makecontext(&t->uc, rime_task_entry, 0);
#endif
}

RIME_SCHED_API void rime_task_run(rime_task* t, void* worker_ctx) {
    rime_io_buffers prev_io = rime_tls_io;
    rime_tls_io = t->io;
    rime_tls_worker_ctx = worker_ctx;
    rime_tls_start = t;
    rime_tls_current = t;
#if defined(_WIN32)
    SwitchToFiber(t->fiber);
#else
    swapcontext((ucontext_t*)worker_ctx, &t->uc);
#endif
    t->io = rime_tls_io;
    rime_tls_io = prev_io;
    rime_tls_current = NULL;
    pthread_mutex_lock(&g_rime_sched.mu);
    t->running = 0;
    if (t->state == RIME_TASK_DONE) {
        rime_task* w;
        while ((w = rime_waitq_pop(&t->join_waiters)) != NULL) {
            rime_wake_task_locked(w);
        }
        if (t == g_rime_sched.root) {
            g_rime_sched.root_done = 1;
            pthread_cond_broadcast(&g_rime_sched.done_cv);
        }
    } else if (t->wake_pending) {
        t->wake_pending = 0;
        t->state = RIME_TASK_READY;
        rime_ready_push_locked(t);
    }
    pthread_mutex_unlock(&g_rime_sched.mu);
}

static void* rime_worker_main(void* unused) {
#if defined(_WIN32)
    void* worker_ctx = ConvertThreadToFiber(NULL);
    if (!worker_ctx) abort();
#else
    ucontext_t worker_uc;
    void* worker_ctx = &worker_uc;
#endif
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&g_rime_sched.mu);
        while (g_rime_sched.ready_count == 0 && !g_rime_sched.shutdown) {
            pthread_cond_wait(&g_rime_sched.ready_cv, &g_rime_sched.mu);
        }
        if (g_rime_sched.ready_count == 0 && g_rime_sched.shutdown) {
            pthread_mutex_unlock(&g_rime_sched.mu);
            break;
        }
        rime_task* t = rime_ready_pop_locked();
        t->running = 1;
        t->state = RIME_TASK_RUNNING;
        g_rime_sched.active_workers++;
        pthread_mutex_unlock(&g_rime_sched.mu);
        rime_task_run(t, worker_ctx);
        pthread_mutex_lock(&g_rime_sched.mu);
        g_rime_sched.active_workers--;
        pthread_cond_broadcast(&g_rime_sched.done_cv);
        pthread_mutex_unlock(&g_rime_sched.mu);
    }
#if defined(_WIN32)
    ConvertFiberToThread();
#endif
    return NULL;
}

static void* rime_blocking_worker(void* unused) {
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&g_rime_sched.blocking_mu);
        while (!g_rime_sched.blocking_head) {
            pthread_cond_wait(&g_rime_sched.blocking_cv, &g_rime_sched.blocking_mu);
        }
        rime_blocking_job* job = g_rime_sched.blocking_head;
        g_rime_sched.blocking_head = job->next;
        if (!g_rime_sched.blocking_head) g_rime_sched.blocking_tail = NULL;
        pthread_mutex_unlock(&g_rime_sched.blocking_mu);
        rime_io_buffers prev_io = rime_tls_io;
        if (job->waiter) rime_tls_io = job->waiter->io;
        job->fn(job->arg);
        if (job->waiter) job->waiter->io = rime_tls_io;
        rime_tls_io = prev_io;
        rime_wake_task(job->waiter);
        free(job);
    }
    return NULL;
}

RIME_SCHED_API void rime_blocking_run(void (*fn)(void*), void* arg) {
    if (g_rime_sched.mode == RIME_SCHED_PTHREAD) {
        fn(arg);
        return;
    }
    rime_task* self = rime_tls_current;
    if (!self) {
        fn(arg);
        return;
    }
    rime_blocking_job* job = (rime_blocking_job*)calloc(1, sizeof(rime_blocking_job));
    if (!job) abort();
    job->fn = fn;
    job->arg = arg;
    job->waiter = self;
    pthread_mutex_lock(&g_rime_sched.blocking_mu);
    if (!g_rime_sched.blocking_started) {
        g_rime_sched.blocking_started = 1;
        for (int bi = 0; bi < 4; ++bi) {
            pthread_t th;
            if (pthread_create(&th, NULL, rime_blocking_worker, NULL) != 0) abort();
            pthread_detach(th);
        }
    }
    if (g_rime_sched.blocking_tail) g_rime_sched.blocking_tail->next = job;
    else g_rime_sched.blocking_head = job;
    g_rime_sched.blocking_tail = job;
    pthread_cond_broadcast(&g_rime_sched.blocking_cv);
    pthread_mutex_unlock(&g_rime_sched.blocking_mu);
    pthread_mutex_lock(&g_rime_sched.mu);
    self->state = RIME_TASK_WAIT_BLOCKING;
    pthread_mutex_unlock(&g_rime_sched.mu);
    rime_task_suspend();
}

RIME_SCHED_API void rime_scheduler_init(int mode, size_t workers, uint64_t seed) {
    g_rime_sched.mode = mode;
    g_rime_sched.workers = mode == RIME_SCHED_COOP ? 1u : (workers == 0 ? RIME_DEFAULT_WORKERS : workers);
    g_rime_sched.seed = seed;
    g_rime_sched.rng = seed == 0ULL ? 1ULL : seed;
    g_rime_sched.root_done = 0;
    g_rime_sched.shutdown = 0;
}

RIME_SCHED_API void* rime_scheduler_run(void* (*root_fn)(void*), void* root_arg) {
    rime_task* root = (rime_task*)calloc(1, sizeof(rime_task));
    if (!root) abort();
    root->fn = root_fn;
    root->arg = root_arg;
    rime_task_prepare(root);
    g_rime_sched.root = root;
    g_rime_sched.root_done = 0;
    pthread_mutex_lock(&g_rime_sched.mu);
    root->started = 1;
    root->state = RIME_TASK_READY;
    rime_ready_push_locked(root);
    pthread_mutex_unlock(&g_rime_sched.mu);

    if (g_rime_sched.mode == RIME_SCHED_COOP) {
#if defined(_WIN32)
        void* worker_ctx = ConvertThreadToFiber(NULL);
        if (!worker_ctx) abort();
#else
        ucontext_t worker_uc;
        void* worker_ctx = &worker_uc;
#endif
        for (;;) {
            pthread_mutex_lock(&g_rime_sched.mu);
            rime_task* t = rime_ready_pop_locked();
            while (!t && !(g_rime_sched.root_done && g_rime_sched.ready_count == 0)) {
                pthread_cond_wait(&g_rime_sched.ready_cv, &g_rime_sched.mu);
                t = rime_ready_pop_locked();
            }
            if (!t) {
                pthread_mutex_unlock(&g_rime_sched.mu);
                break;
            }
            t->running = 1;
            t->state = RIME_TASK_RUNNING;
            pthread_mutex_unlock(&g_rime_sched.mu);
            rime_task_run(t, worker_ctx);
            pthread_mutex_lock(&g_rime_sched.mu);
            int done = g_rime_sched.root_done && g_rime_sched.ready_count == 0;
            pthread_mutex_unlock(&g_rime_sched.mu);
            if (done) break;
        }
#if defined(_WIN32)
        ConvertFiberToThread();
#endif
    } else {
        size_t n = g_rime_sched.workers;
        pthread_t* threads = (pthread_t*)calloc(n, sizeof(pthread_t));
        if (!threads) abort();
        for (size_t i = 0; i < n; i++) {
            if (pthread_create(&threads[i], NULL, rime_worker_main, NULL) != 0) abort();
        }
        pthread_mutex_lock(&g_rime_sched.mu);
        while (!g_rime_sched.root_done) {
            pthread_cond_wait(&g_rime_sched.done_cv, &g_rime_sched.mu);
        }
        while (g_rime_sched.ready_count != 0 || g_rime_sched.active_workers != 0) {
            pthread_cond_wait(&g_rime_sched.done_cv, &g_rime_sched.mu);
        }
        g_rime_sched.shutdown = 1;
        pthread_cond_broadcast(&g_rime_sched.ready_cv);
        pthread_mutex_unlock(&g_rime_sched.mu);
        for (size_t i = 0; i < n; i++) pthread_join(threads[i], NULL);
        free(threads);
    }
    void* root_result = root->entry_result;
    free(root->stack);
#if defined(_WIN32)
    if (root->fiber) DeleteFiber(root->fiber);
#endif
    free(root);
    g_rime_sched.root = NULL;
    return root_result;
}

RIME_SCHED_API void rime_scheduler_shutdown(void) {
    pthread_mutex_lock(&g_rime_sched.mu);
    pthread_cond_broadcast(&g_rime_sched.ready_cv);
    pthread_mutex_unlock(&g_rime_sched.mu);
}

RIME_SCHED_API rime_scope rime_scope_new(void) {
    rime_scope s = {NULL, 0, 0, 0};
    return s;
}

RIME_SCHED_API void rime_scope_cancel(rime_scope* s) {
    __atomic_store_n(&s->cancelled, 1, __ATOMIC_RELEASE);
}

RIME_SCHED_API bool rime_scope_is_cancelled(const rime_scope* s) {
    return __atomic_load_n(&s->cancelled, __ATOMIC_ACQUIRE) != 0;
}

RIME_SCHED_API rime_task* rime_scope_register(rime_scope* s, size_t ret_size) {
    rime_task* t = (rime_task*)calloc(1, sizeof(rime_task));
    if (!t) abort();
    t->scope = s;
    t->ret_size = ret_size;
    if (ret_size > 0) {
        t->ret_ptr = calloc(1, ret_size);
        if (!t->ret_ptr) abort();
    }
    if (s->len == s->cap) {
        size_t ncap = s->cap ? s->cap * 2u : 4u;
        rime_task** nt = (rime_task**)realloc(s->tasks, ncap * sizeof(rime_task*));
        if (!nt) abort();
        s->tasks = nt;
        s->cap = ncap;
    }
    s->tasks[s->len++] = t;
    return t;
}

RIME_SCHED_API void rime_scope_spawn(rime_scope* s, rime_task* t, void* (*fn)(void*), void* arg) {
    (void)s;
    t->fn = fn;
    t->arg = arg;
    t->lazy_pending = 0;
    rime_task_prepare(t);
    pthread_mutex_lock(&g_rime_sched.mu);
    t->started = 1;
    t->state = RIME_TASK_READY;
    rime_ready_push_locked(t);
    pthread_mutex_unlock(&g_rime_sched.mu);
}

RIME_SCHED_API void rime_scope_defer(rime_task* t, void* (*fn)(void*), void* arg) {
    t->fn = fn;
    t->arg = arg;
    t->lazy_pending = 1;
}

RIME_SCHED_API void* rime_task_join(rime_task* t) {
    if (!t) return NULL;
    for (;;) {
        pthread_mutex_lock(&g_rime_sched.mu);
        if (t->lazy_pending && !t->started) {
            t->lazy_pending = 0;
            void* (*fn)(void*) = t->fn;
            void* arg = t->arg;
            pthread_mutex_unlock(&g_rime_sched.mu);
            rime_scope_spawn(t->scope, t, fn, arg);
            continue;
        }
        if (t->state == RIME_TASK_DONE && !t->running) {
            t->joined = 1;
            void* ret = t->ret_ptr;
            pthread_mutex_unlock(&g_rime_sched.mu);
            return ret;
        }
        if (!t->started) {
            void* ret = t->ret_ptr;
            pthread_mutex_unlock(&g_rime_sched.mu);
            return ret;
        }
        rime_task* self = rime_tls_current;
        if (!self) {
            void* ret = t->ret_ptr;
            pthread_mutex_unlock(&g_rime_sched.mu);
            return ret;
        }
        self->state = RIME_TASK_WAIT_JOIN;
        rime_waitq_push(&t->join_waiters, self);
        pthread_mutex_unlock(&g_rime_sched.mu);
        rime_task_suspend();
    }
}

RIME_SCHED_API void rime_scope_free(rime_scope* s) {
    if (!s) return;
    for (size_t i = 0; i < s->len; i++) {
        rime_task* t = s->tasks[i];
        if (!t) continue;
        if (t->lazy_pending && !t->started) {
            if (t->argblock) {
                free(t->argblock);
                t->argblock = NULL;
            }
            if (t->arg && t->arg != (void*)t) {
                free(t->arg);
                t->arg = NULL;
            }
            t->lazy_pending = 0;
        } else {
            rime_task_join(t);
        }
        if (t->argblock) {
            free(t->argblock);
            t->argblock = NULL;
        }
        free(t->ret_ptr);
#if defined(_WIN32)
        if (t->fiber) DeleteFiber(t->fiber);
#else
        free(t->stack);
#endif
        for (size_t j = 0; j < 7; j++) free(t->io.buf[j]);
        free(t);
    }
    free(s->tasks);
    s->tasks = NULL;
    s->len = 0;
    s->cap = 0;
}

typedef struct {
    unsigned char* buf;
    size_t elem_size;
    size_t cap;
    size_t head;
    size_t tail;
    size_t count;
    int closed;
    pthread_mutex_t mu;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
    rime_waitq send_waiters;
    rime_waitq recv_waiters;
} rime_chan;

RIME_SCHED_API rime_chan* rime_chan_new(size_t elem_size, size_t cap) {
    if (cap == 0) cap = 1;
    if (elem_size == 0) elem_size = 1;
    rime_chan* c = (rime_chan*)calloc(1, sizeof(rime_chan));
    if (!c) abort();
    c->buf = (unsigned char*)calloc(cap, elem_size);
    if (!c->buf) abort();
    c->elem_size = elem_size;
    c->cap = cap;
    pthread_mutex_init(&c->mu, NULL);
    pthread_cond_init(&c->not_empty, NULL);
    pthread_cond_init(&c->not_full, NULL);
    return c;
}

RIME_SCHED_API void rime_chan_set_wait_state(rime_task_state st) {
    rime_task* self = rime_tls_current;
    if (!self) return;
    pthread_mutex_lock(&g_rime_sched.mu);
    self->state = st;
    pthread_mutex_unlock(&g_rime_sched.mu);
}

RIME_SCHED_API bool rime_chan_send(rime_chan* c, const void* val) {
    pthread_mutex_lock(&c->mu);
    for (;;) {
        if (c->closed) {
            pthread_mutex_unlock(&c->mu);
            return false;
        }
        if (c->count < c->cap) {
            memcpy(c->buf + c->tail * c->elem_size, val, c->elem_size);
            c->tail = (c->tail + 1u) % c->cap;
            c->count++;
            rime_task* w = rime_waitq_pop(&c->recv_waiters);
            if (w) rime_wake_task(w);
            pthread_mutex_unlock(&c->mu);
            return true;
        }
        rime_task* self = rime_tls_current;
        if (!self) {
            pthread_mutex_unlock(&c->mu);
            return false;
        }
        rime_waitq_push(&c->send_waiters, self);
        rime_chan_set_wait_state(RIME_TASK_WAIT_SEND);
        pthread_mutex_unlock(&c->mu);
        rime_task_suspend();
        pthread_mutex_lock(&c->mu);
    }
}

RIME_SCHED_API bool rime_chan_recv(rime_chan* c, void* out) {
    pthread_mutex_lock(&c->mu);
    for (;;) {
        if (c->count > 0) {
            memcpy(out, c->buf + c->head * c->elem_size, c->elem_size);
            c->head = (c->head + 1u) % c->cap;
            c->count--;
            rime_task* w = rime_waitq_pop(&c->send_waiters);
            if (w) rime_wake_task(w);
            pthread_mutex_unlock(&c->mu);
            return true;
        }
        if (c->closed) {
            pthread_mutex_unlock(&c->mu);
            return false;
        }
        rime_task* self = rime_tls_current;
        if (!self) {
            pthread_mutex_unlock(&c->mu);
            return false;
        }
        rime_waitq_push(&c->recv_waiters, self);
        rime_chan_set_wait_state(RIME_TASK_WAIT_RECV);
        pthread_mutex_unlock(&c->mu);
        rime_task_suspend();
        pthread_mutex_lock(&c->mu);
    }
}

RIME_SCHED_API void rime_chan_close(rime_chan* c) {
    pthread_mutex_lock(&c->mu);
    c->closed = 1;
    rime_task* t;
    while ((t = rime_waitq_pop(&c->recv_waiters)) != NULL) rime_wake_task(t);
    while ((t = rime_waitq_pop(&c->send_waiters)) != NULL) rime_wake_task(t);
    pthread_cond_broadcast(&c->not_empty);
    pthread_cond_broadcast(&c->not_full);
    pthread_mutex_unlock(&c->mu);
}

RIME_SCHED_API void rime_chan_free(rime_chan* c) {
    if (!c) return;
    pthread_cond_destroy(&c->not_full);
    pthread_cond_destroy(&c->not_empty);
    pthread_mutex_destroy(&c->mu);
    free(c->buf);
    free(c);
}

typedef struct { int64_t val; } rime_atomic_i64;
RIME_SCHED_API rime_atomic_i64* rime_atomic_i64_new(int64_t init) {
    rime_atomic_i64* a = (rime_atomic_i64*)malloc(sizeof(rime_atomic_i64));
    if (!a) abort();
    a->val = init;
    return a;
}
RIME_SCHED_API int64_t rime_atomic_i64_load(const rime_atomic_i64* a) {
    return __atomic_load_n(&a->val, __ATOMIC_SEQ_CST);
}
RIME_SCHED_API void rime_atomic_i64_store(rime_atomic_i64* a, int64_t v) {
    __atomic_store_n(&a->val, v, __ATOMIC_SEQ_CST);
}
RIME_SCHED_API int64_t rime_atomic_i64_add(rime_atomic_i64* a, int64_t d) {
    return __atomic_add_fetch(&a->val, d, __ATOMIC_SEQ_CST);
}
RIME_SCHED_API void rime_atomic_i64_free(rime_atomic_i64* a) {
    free(a);
}

RIME_SCHED_API void rime_sched_init(int mode, size_t workers, uint64_t seed) {
    rime_scheduler_init(mode, workers, seed);
}

RIME_SCHED_API intptr_t rime_sched_run(void* (*root_fn)(void*)) {
    return (intptr_t)rime_scheduler_run(root_fn, NULL);
}

RIME_SCHED_API void rime_sched_start(rime_task* t, void* (*fn)(void*), void* arg) {
    rime_scope_spawn(t->scope, t, fn, arg);
}

RIME_SCHED_API void rime_sched_aarch64_task(rime_task* t, int lazy, void* (*thread_start)(void*)) {
    t->fn = thread_start;
    t->arg = (void*)t;
    if (lazy) {
        t->lazy_pending = 1;
    } else {
        rime_scope_spawn(t->scope, t, thread_start, t);
    }
}
)RIME_SCHED";
}

} // namespace rime
