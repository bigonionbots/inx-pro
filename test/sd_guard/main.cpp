#include "SdIoMutex.h"
#include <atomic>
#include <cassert>
#include <thread>

// Exercise the same admission check as the instrumented FsLib calls.
static int calls = 0;
static bool accessCard() {
  SdIoMutex::Lock guard;
  if (SdIoMutex::rawAccess()) return false;
  int previous = calls;
  std::this_thread::yield();
  calls = previous + 1;
  return true;
}

static bool otherCanLock() {
  bool ok = false;
  std::thread probe([&] {
    ok = SdIoMutex::tryLock();
    if (ok) SdIoMutex::unlock();
  });
  probe.join();
  return ok;
}

int main() {
  auto writer = [] { for (int i = 0; i < 10000; ++i) assert(accessCard()); };
  std::thread a(writer), b(writer);
  a.join();
  b.join();
  assert(calls == 20000);
  {
    SdIoMutex::Lock outer;
    {
      SdIoMutex::Lock inner;
      assert(!otherCanLock());
      {
        SdIoMutex::DecoderWait release;
        std::thread worker([] { assert(accessCard()); });
        worker.join();
      }
      assert(!otherCanLock());
    }
    assert(!otherCanLock());
  }
  assert(otherCanLock());

  std::thread queued;
  std::atomic<bool> ready{false};
  {
    SdIoMutex::Lock handoff;
    queued = std::thread([&] {
      ready = true;
      assert(!accessCard());
    });
    while (!ready) std::this_thread::yield();
    assert(accessCard());  // nested filesystem sync before detach
    SdIoMutex::disableFilesystem();
    assert(!accessCard());  // the recursive owner must also be refused
  }
  queued.join();
  assert(!accessCard());
  assert(calls == 20002);
}
