/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_MemoryBudgetBroker_h
#define mozilla_MemoryBudgetBroker_h

#include <cstdint>
#include "mozilla/Atomics.h"
#include "mozilla/ipc/SharedMemoryHandle.h"

namespace mozilla {

/**
 * Global cross-process dynamic memory budget coordinator (Firefox ULTRA).
 *
 * The parent process owns a single 4 KiB shared memory page containing
 * lock-free atomic budget parameters recalculated whenever content processes
 * spawn/exit or OS memory pressure changes. Every child process maps this
 * page read-only via PContent::AttachMemoryBudgetBroker and reads live budget
 * caps in ~1 ns with zero IPC overhead.
 */
struct SharedMemoryBudgetBlock {
  static constexpr uint32_t kMagic = 0x554C5452;  // 'ULTR'
  static constexpr uint32_t kVersion = 1;

  Atomic<uint32_t, Relaxed> mMagic;
  Atomic<uint32_t, Relaxed> mVersion;
  Atomic<uint32_t, ReleaseAcquire> mGeneration;

  // Global fleet state published by parent process.
  Atomic<uint32_t, Relaxed> mLiveContentProcesses;
  // 0 = Normal, 1 = Elevated, 2 = High, 3 = Critical
  Atomic<uint32_t, Relaxed> mPressureLevel;
  // Scale factor in [100, 1000] (1000 = 100% baseline budget).
  Atomic<uint32_t, Relaxed> mScalePermille;

  // Dynamic per-process caps (in MiB, except BFCache viewers).
  Atomic<uint32_t, Relaxed> mParentSurfaceCacheMaxMB;
  Atomic<uint32_t, Relaxed> mContentSurfaceCacheMaxMB;
  Atomic<uint32_t, Relaxed> mContentImgCacheMaxMB;
  Atomic<uint32_t, Relaxed> mContentMediaCacheMaxMB;
  Atomic<uint32_t, Relaxed> mContentJSAllocThresholdMB;
  Atomic<uint32_t, Relaxed> mBFCacheMaxTotalViewers;
  Atomic<uint32_t, Relaxed> mBFCacheBudgetMB;
  Atomic<uint32_t, Relaxed> mTotalSystemRAMMB;
};

class MemoryBudgetBroker {
 public:
  enum class PressureLevel : uint32_t {
    Normal = 0,
    Elevated = 1,
    High = 2,
    Critical = 3,
  };

  // Initialize parent-side shared memory block (safe to call multiple times).
  static void InitParent();
  static void Shutdown();

  // Clone a read-only handle to pass to a newly launched child process.
  static ::mozilla::ipc::ReadOnlySharedMemoryHandle CloneReadOnlyHandle();

  // Child-side attachment of the parent's read-only budget page.
  static void AttachChildMapping(
      ::mozilla::ipc::ReadOnlySharedMemoryHandle&& aHandle);

  // Parent-side updates triggered by process lifecycle & memory pressure.
  static void NoteContentProcessStarted();
  static void NoteContentProcessEnded();
  static void SetLiveContentProcessCount(uint32_t aCount);
  static void SetPressureLevel(PressureLevel aLevel);

  // Pure calculation helper (also exposed for gtests).
  struct ComputedBudgets {
    uint32_t scalePermille = 1000;
    uint32_t parentSurfaceCacheMaxMB = 64;
    uint32_t contentSurfaceCacheMaxMB = 192;
    uint32_t contentImgCacheMaxMB = 32;
    uint32_t contentMediaCacheMaxMB = 48;
    uint32_t contentJSAllocThresholdMB = 16;
    uint32_t bfcacheMaxTotalViewers = 4;
    uint32_t bfcacheBudgetMB = 256;
  };
  static ComputedBudgets ComputeBudgets(uint32_t aTotalRAMMB,
                                        uint32_t aLiveContentProcs,
                                        PressureLevel aPressure);

  // Lock-free readers usable from any process/thread.
  static uint32_t GetGeneration();
  static uint32_t GetLiveContentProcessCount();
  static PressureLevel GetPressureLevel();
  static uint32_t GetScalePermille();

  static uint64_t GetSurfaceCacheMaxBytes();
  static uint32_t GetImgCacheMaxBytes();
  static uint64_t GetMediaCacheMaxBytes();
  static uint32_t GetJSAllocThresholdMB();
  static uint32_t GetBFCacheMaxTotalViewers();
  static uint64_t GetBFCacheBudgetBytes();
};

}  // namespace mozilla

#endif  // mozilla_MemoryBudgetBroker_h
