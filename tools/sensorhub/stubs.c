// SPDX-License-Identifier: GPL-2.0
/*
 * Stand-ins for the two Android libraries Samsung's lhd needs beyond
 * bionic, so it runs in a bare chroot: AOSP's libhardware_legacy takes
 * wakelocks through the binder suspend HAL (no servicemanager here), and
 * libutils drags in binder too. Build twice, see build-stubs.sh.
 */
#include <stdint.h>

#ifdef HARDWARE_LEGACY
int acquire_wake_lock(int lock, const char *id) { (void)lock; (void)id; return 0; }
int release_wake_lock(const char *id) { (void)id; return 0; }
#endif

#ifdef UTILS
struct ts { long sec; long nsec; };

static long sys_clock_gettime(int clk, struct ts *t)
{
	register long x8 __asm__("x8") = 113;	/* clock_gettime */
	register long x0 __asm__("x0") = clk;
	register long x1 __asm__("x1") = (long)t;

	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x8) : "memory");
	return x0;
}

/* int64_t android::elapsedRealtime(): ms since boot, suspend included */
int64_t _ZN7android15elapsedRealtimeEv(void)
{
	struct ts t;

	sys_clock_gettime(7 /* CLOCK_BOOTTIME */, &t);
	return (int64_t)t.sec * 1000 + t.nsec / 1000000;
}
#endif
