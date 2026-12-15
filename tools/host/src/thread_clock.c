// The calling thread's own CPU time in µs: host.c's draw timing and sem.c's bookkeeping, which host.c takes out of it.
// Both read this one clock, so the subtraction is of like from like.
// macOS and Linux: CLOCK_THREAD_CPUTIME_ID. Windows: MinGW's CLOCK_THREAD_CPUTIME_ID comes from GetThreadTimes, which
// moves in scheduler ticks (15.6 ms): a frame read as 0 or as one tick, and one tick × the profile's draw_scale is a
// 900 ms "stall". QueryThreadCycleTime counts the cycles the thread itself ran, finely; they're turned into µs with the
// cycle rate measured once against the wall clock.
#ifdef _WIN32
#include <windows.h>

static double cycles_per_us;

static void calibrate(void)
{
    LARGE_INTEGER f, a, b;
    ULONG64 c0, c1;
    QueryPerformanceFrequency(&f);
    HANDLE t = GetCurrentThread();
    QueryPerformanceCounter(&a);
    QueryThreadCycleTime(t, &c0);
    do QueryPerformanceCounter(&b); while ((double)(b.QuadPart - a.QuadPart) / (double)f.QuadPart < 0.02);   // 20 ms busy
    QueryThreadCycleTime(t, &c1);
    double us = (double)(b.QuadPart - a.QuadPart) * 1e6 / (double)f.QuadPart;
    cycles_per_us = us > 0 && c1 > c0 ? (double)(c1 - c0) / us : 1000;
}

double host_thread_us(void)
{
    if (cycles_per_us == 0) calibrate();
    ULONG64 c;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return (double)c / cycles_per_us;
}
#else
#include <time.h>

double host_thread_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}
#endif
