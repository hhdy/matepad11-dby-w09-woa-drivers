#pragma once
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <malloc.h>
#include <string.h>

typedef HANDLE pthread_t;
typedef CRITICAL_SECTION pthread_mutex_t;
typedef CONDITION_VARIABLE pthread_cond_t;

typedef struct {
    void *(*fn)(void *);
    void *arg;
} _win_pt_ctx;

static DWORD WINAPI _win_pt_tramp(LPVOID p) {
    _win_pt_ctx *c = (_win_pt_ctx *)p;
    void *(*fn)(void *) = c->fn;
    void *arg = c->arg;
    HeapFree(GetProcessHeap(), 0, c);
    fn(arg);
    return 0;
}

static inline int pthread_create(pthread_t *t, const void *attr, void *(*fn)(void *), void *arg) {
    (void)attr;
    _win_pt_ctx *c = (_win_pt_ctx *)HeapAlloc(GetProcessHeap(), 0, sizeof(*c));
    if (!c) return -1;
    c->fn = fn;
    c->arg = arg;
    *t = CreateThread(NULL, 0, _win_pt_tramp, c, 0, NULL);
    return (*t != NULL) ? 0 : -1;
}

static inline int pthread_join(pthread_t t, void **ret) {
    (void)ret;
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    return 0;
}

static inline int pthread_mutex_init(pthread_mutex_t *m, const void *a) { (void)a; InitializeCriticalSection(m); return 0; }
static inline int pthread_mutex_lock(pthread_mutex_t *m) { EnterCriticalSection(m); return 0; }
static inline int pthread_mutex_unlock(pthread_mutex_t *m) { LeaveCriticalSection(m); return 0; }
static inline int pthread_cond_init(pthread_cond_t *c, const void *a) { (void)a; InitializeConditionVariable(c); return 0; }
static inline int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) { SleepConditionVariableCS(c, m, INFINITE); return 0; }
static inline int pthread_cond_broadcast(pthread_cond_t *c) { WakeAllConditionVariable(c); return 0; }
static inline void sched_yield(void) { SwitchToThread(); }

static inline void *_win_aligned_alloc(size_t align, size_t size) { return _aligned_malloc(size, align); }
static inline void *_win_malloc(size_t size) { return _aligned_malloc(size ? size : 1, 16); }
static inline void *_win_calloc(size_t n, size_t sz) {
    size_t tot = n * sz;
    void *p = _aligned_malloc(tot ? tot : 1, 16);
    if (p) memset(p, 0, tot);
    return p;
}
static inline void _win_free(void *p) { if (p) _aligned_free(p); }
#define aligned_alloc(a, s) _win_aligned_alloc((a), (s))
#define malloc(s)           _win_malloc((s))
#define calloc(n, s)        _win_calloc((n), (s))
#define free(p)             _win_free((p))
#endif
