#include <windows.h>
#include <stdio.h>
#include <stdint.h>

static double measure_core_mhz(int core_id) {
    SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)(1ULL << core_id));
    Sleep(20);

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);

    // 100M dependent ADD instructions -> exactly 1.000 cycle/inst on Cortex-A55 and Cortex-A77
    // Unroll 32x per loop iteration so loop branch is fully hidden / amortized
    uint64_t x = 1;
    const uint64_t iters = 3000000; // 3M * 32 = 96M dependent ADDs
    QueryPerformanceCounter(&t0);
    for (uint64_t i = 0; i < iters; i++) {
        __asm__ volatile(
            "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
            "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
            "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
            "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
            "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
            "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
            "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
            "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
            : "+r"(x)
        );
    }
    QueryPerformanceCounter(&t1);
    double sec = (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
    double mhz = (double)(iters * 32ULL) / sec / 1e6;
    if (x == 0) printf("never\n");
    return mhz;
}

int main(void) {
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    printf("Measured exact physical CPU clocks (dependent 1-cycle ADD chain):\n");
    for (int c = 0; c < 8; c++) {
        // Warmup + measure twice
        measure_core_mhz(c);
        double m1 = measure_core_mhz(c);
        double m2 = measure_core_mhz(c);
        printf("  CPU%d: %.1f MHz / %.1f MHz\n", c, m1, m2);
    }
    return 0;
}
