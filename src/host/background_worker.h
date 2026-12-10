#ifndef AR_BACKGROUND_WORKER_H
#define AR_BACKGROUND_WORKER_H

/* A dedicated worker with a mailbox lock and a wake signal. */
#include <stdbool.h>
#include <stdint.h>

typedef struct HostBackgroundWorker HostBackgroundWorker;
/* Process one signal. Return false to exit the thread. */
typedef bool (*HostBackgroundWorkerMain)(HostBackgroundWorker *worker, void *context);

HostBackgroundWorker *HostBackgroundWorker_Start(const char *name,
    HostBackgroundWorkerMain main, void *context);
/* The caller must signal its worker to exit before joining it. */
uint64_t HostBackgroundWorker_Join(HostBackgroundWorker *worker);
void HostBackgroundWorker_Lock(HostBackgroundWorker *worker);
bool HostBackgroundWorker_TryLock(HostBackgroundWorker *worker);
void HostBackgroundWorker_Unlock(HostBackgroundWorker *worker);
void HostBackgroundWorker_Wake(HostBackgroundWorker *worker);

#endif /* AR_BACKGROUND_WORKER_H */
