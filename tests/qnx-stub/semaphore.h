/* Stub for compile checks only: adds the QNX-specific monotonic wait to the host header. */
#include_next <semaphore.h>
#include <time.h>
int sem_timedwait_monotonic(sem_t *sem, const struct timespec *abs_timeout);
