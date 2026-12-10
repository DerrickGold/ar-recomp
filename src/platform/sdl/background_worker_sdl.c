#include "host/background_worker.h"

#include <SDL3/SDL.h>
#include <stdlib.h>

struct HostBackgroundWorker {
  SDL_Thread *thread;
  SDL_Mutex *lock;
  SDL_Semaphore *work;
  HostBackgroundWorkerMain main;
  void *context;
  uint64_t work_ns;
};

static int SDLCALL RunWorker(void *context) {
  HostBackgroundWorker *worker = context;
  for (;;) {
    SDL_WaitSemaphore(worker->work);
    const uint64_t start = SDL_GetTicksNS();
    if (!worker->main(worker, worker->context)) return 0;
    worker->work_ns += SDL_GetTicksNS() - start;
  }
}

HostBackgroundWorker *HostBackgroundWorker_Start(const char *name,
    HostBackgroundWorkerMain main, void *context) {
  HostBackgroundWorker *worker = calloc(1, sizeof(*worker));
  if (!worker) return NULL;
  worker->main = main;
  worker->context = context;
  worker->lock = SDL_CreateMutex();
  worker->work = SDL_CreateSemaphore(0);
  if (worker->lock && worker->work)
    worker->thread = SDL_CreateThread(RunWorker, name, worker);
  if (worker->thread) return worker;
  HostBackgroundWorker_Join(worker);
  return NULL;
}

uint64_t HostBackgroundWorker_Join(HostBackgroundWorker *worker) {
  if (worker->thread) SDL_WaitThread(worker->thread, NULL);
  SDL_DestroySemaphore(worker->work);
  SDL_DestroyMutex(worker->lock);
  const uint64_t work_ns = worker->work_ns;
  free(worker);
  return work_ns;
}

void HostBackgroundWorker_Lock(HostBackgroundWorker *worker) {
  SDL_LockMutex(worker->lock);
}

bool HostBackgroundWorker_TryLock(HostBackgroundWorker *worker) {
  return SDL_TryLockMutex(worker->lock);
}

void HostBackgroundWorker_Unlock(HostBackgroundWorker *worker) {
  SDL_UnlockMutex(worker->lock);
}

void HostBackgroundWorker_Wake(HostBackgroundWorker *worker) {
  SDL_SignalSemaphore(worker->work);
}
