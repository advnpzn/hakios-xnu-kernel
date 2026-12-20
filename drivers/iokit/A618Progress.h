/* The startup diagnostic observes the existing queue and framebuffer.
 * Vsync counts are timer callbacks, never an estimate from elapsed time. */
#ifndef HAKIOS_A618_PROGRESS_H
#define HAKIOS_A618_PROGRESS_H

struct A618Progress {
	uint64_t started;
	uint64_t callbacks;
	uint64_t swaps;
};

static inline bool
a618ProgressEnabled(const struct A618Progress *p)
{
	return __atomic_load_n(&p->started, __ATOMIC_ACQUIRE) != 0;
}

/* Called under the framebuffer queue lock. Count attempts, even if the
 * queue or GPU times out. The presenter keeps a copy when freeing the slot. */
struct A618SwapTrace {
	uint64_t offered;
	uint64_t queued;
	unsigned attempt;
};

static inline struct A618SwapTrace
a618ProgressOffer(const struct A618Progress *p, unsigned *attempts, uint64_t now)
{
	struct A618SwapTrace t = { 0, 0, 0 };
	if (*attempts < 64 && a618ProgressEnabled(p)) {
		t.offered = now;
		t.attempt = ++*attempts;
	}
	return t;
}

/* Absolute deadlines avoid carrying the previous callback's lateness forward. */
static inline uint64_t
a618ProgressDeadline(uint64_t started, unsigned seconds)
{
	uint64_t ticks;
	nanoseconds_to_absolutetime((uint64_t)seconds * NSEC_PER_SEC, &ticks);
	return started + ticks;
}

static inline bool
a618ProgressVSync(struct A618Progress *p, uint64_t clientTick)
{
	if (!a618ProgressEnabled(p)) return false;
	__atomic_add_fetch(&p->callbacks, 1, __ATOMIC_RELAXED);
	return clientTick != 0 && clientTick % 60 == 0;
}

static inline void
a618ProgressSwap(struct A618Progress *p)
{
	if (a618ProgressEnabled(p)) __atomic_add_fetch(&p->swaps, 1, __ATOMIC_RELAXED);
}

#endif
