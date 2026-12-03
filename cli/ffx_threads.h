/* Minimal portable thread wrapper (pthreads / Win32). */
#ifndef FFX_THREADS_H
#define FFX_THREADS_H

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef HANDLE ffx_thread;
typedef struct { void *(*fn)(void *); void *arg; } ffx_thread_start;
static DWORD WINAPI ffx_thread_tramp(LPVOID p) {
    ffx_thread_start s = *(ffx_thread_start *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}
static int ffx_thread_create(ffx_thread *t, void *(*fn)(void *), void *arg) {
    ffx_thread_start *s = (ffx_thread_start *)malloc(sizeof *s);
    if (!s) return -1;
    s->fn = fn; s->arg = arg;
    *t = CreateThread(NULL, 0, ffx_thread_tramp, s, 0, NULL);
    if (!*t) { free(s); return -1; }
    return 0;
}
static void ffx_thread_join(ffx_thread t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
static int ffx_cpu_count(void) { SYSTEM_INFO si; GetSystemInfo(&si); return (int)si.dwNumberOfProcessors; }
#else
#include <pthread.h>
#include <unistd.h>
typedef pthread_t ffx_thread;
static int ffx_thread_create(ffx_thread *t, void *(*fn)(void *), void *arg) { return pthread_create(t, NULL, fn, arg) ? -1 : 0; }
static void ffx_thread_join(ffx_thread t) { pthread_join(t, NULL); }
static int ffx_cpu_count(void) { long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int)n : 1; }
#endif

#endif
