#ifndef WINLATOR_TIME_UTILS_H
#define WINLATOR_TIME_UTILS_H

#include <sys/time.h>

#define NSEC_PER_SEC 1000000000ULL

static inline uint64_t nanoTime(void) {
    struct timespec time;
    clock_gettime(CLOCK_REALTIME, &time);
    return (uint64_t)time.tv_sec * NSEC_PER_SEC + (uint64_t)time.tv_nsec;
}

static inline uint64_t currentTimeMillis(void) {
    return nanoTime() / 1000000ULL;
}

static inline void timespecFromNanos(uint64_t ns, struct timespec* ts) {
    ts->tv_sec = (time_t)(ns / NSEC_PER_SEC);
    ts->tv_nsec = (long)(ns % NSEC_PER_SEC);
}

static inline uint64_t timespecToMillis(struct timespec* ts) {
    return ((uint64_t)ts->tv_sec * NSEC_PER_SEC + (uint64_t)ts->tv_nsec) / 1000000ULL;
}

static inline void msleep(uint64_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000ULL);
    ts.tv_nsec = (long)((ms % 1000ULL) * 1000000ULL);
    nanosleep(&ts, NULL);
}

#endif
