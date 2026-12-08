/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/MemoryBudgetBroker.h"

#include <algorithm>
#include "mozilla/ClearOnShutdown.h"
#include "mozilla/StaticMutex.h"
#include "mozilla/StaticPtr.h"
#include "mozilla/ipc/SharedMemoryMapping.h"
#include "nsIMemoryReporter.h"
#include "nsXULAppAPI.h"
#include "prsystem.h"

namespace mozilla {

namespace {

struct BrokerMappings {
  ipc::MutableSharedMemoryHandle mParentHandle;
  ipc::shared_memory::MutableMapping mParentMapping;
  ipc::shared_memory::ReadOnlyMapping mChildMapping;
};

static StaticMutex sBrokerMutex;
static StaticAutoPtr<BrokerMappings> sMappings;
static Atomic<const SharedMemoryBudgetBlock*, ReleaseAcquire> sReadBlock(
    nullptr);
static Atomic<uint32_t, Relaxed> sParentProcCount(0);
static Atomic<uint32_t, Relaxed> sParentPressure(0);
static bool sParentInitialized = false;

static BrokerMappings* EnsureMappingsLocked() {
  if (!sMappings) {
    sMappings = new BrokerMappings();
  }
  return sMappings.get();
}

static uint32_t GetTotalRAMMB() {
  uint64_t bytes = PR_GetPhysicalMemorySize();
  if (bytes == 0) {
    return 4096;
  }
  uint64_t mb = bytes / (1024 * 1024);
  return static_cast<uint32_t>(std::min<uint64_t>(mb, UINT32_MAX));
}

static void PublishLocked(uint32_t aLiveProcs,
                          MemoryBudgetBroker::PressureLevel aPressure) {
  if (!sMappings || !sMappings->mParentMapping.IsValid()) {
    return;
  }
  auto* block = static_cast<SharedMemoryBudgetBlock*>(
      sMappings->mParentMapping.Address());
  uint32_t totalMB = GetTotalRAMMB();
  auto budgets =
      MemoryBudgetBroker::ComputeBudgets(totalMB, aLiveProcs, aPressure);

  block->mLiveContentProcesses = aLiveProcs;
  block->mPressureLevel = static_cast<uint32_t>(aPressure);
  block->mScalePermille = budgets.scalePermille;
  block->mParentSurfaceCacheMaxMB = budgets.parentSurfaceCacheMaxMB;
  block->mContentSurfaceCacheMaxMB = budgets.contentSurfaceCacheMaxMB;
  block->mContentImgCacheMaxMB = budgets.contentImgCacheMaxMB;
  block->mContentMediaCacheMaxMB = budgets.contentMediaCacheMaxMB;
  block->mContentJSAllocThresholdMB = budgets.contentJSAllocThresholdMB;
  block->mBFCacheMaxTotalViewers = budgets.bfcacheMaxTotalViewers;
  block->mBFCacheBudgetMB = budgets.bfcacheBudgetMB;
  block->mTotalSystemRAMMB = totalMB;
  block->mGeneration = block->mGeneration + 1;
}

}  // namespace

/* static */
MemoryBudgetBroker::ComputedBudgets MemoryBudgetBroker::ComputeBudgets(
    uint32_t aTotalRAMMB, uint32_t aLiveContentProcs,
    PressureLevel aPressure) {
  ComputedBudgets out;

  // Base process-count scaling: full budget up to 8 content processes, then
  // smoothly inversely proportional down to 12.5% (125 permille) at 64+ procs.
  uint32_t effectiveProcs = std::max<uint32_t>(aLiveContentProcs, 8u);
  uint32_t procScale = std::clamp<uint32_t>((8u * 1000u) / effectiveProcs,
                                            125u, 1000u);

  // Pressure multiplier.
  uint32_t pressureScale = 1000;
  switch (aPressure) {
    case PressureLevel::Normal:
      pressureScale = 1000;
      break;
    case PressureLevel::Elevated:
      pressureScale = 650;
      break;
    case PressureLevel::High:
      pressureScale = 350;
      break;
    case PressureLevel::Critical:
      pressureScale = 150;
      break;
  }

  // RAM class factor (clamped to [500, 1000] for <= 8 GiB -> 16+ GiB).
  uint32_t ramScale =
      std::clamp<uint32_t>((aTotalRAMMB * 1000u) / 16384u, 350u, 1000u);

  uint32_t combined = (procScale * pressureScale) / 1000u;
  combined = (combined * ramScale) / 1000u;
  out.scalePermille = std::clamp<uint32_t>(combined, 100u, 1000u);

  // Parent process SurfaceCache is strictly capped at 64 MiB (down from 1.98
  // GiB!), tightening to 24 MiB under critical pressure.
  out.parentSurfaceCacheMaxMB =
      std::clamp<uint32_t>((64u * pressureScale) / 1000u, 16u, 64u);

  // Content SurfaceCache: scales from 192 MiB (few tabs) down to 20 MiB per
  // process under heavy multi-tab / pressure workloads so N processes cannot
  // collectively allocate gigabytes of decoded images.
  out.contentSurfaceCacheMaxMB =
      std::clamp<uint32_t>((192u * out.scalePermille) / 1000u, 16u, 192u);

  // Compressed image cache (imgLoader): 32 MiB down to 8 MiB per process.
  out.contentImgCacheMaxMB =
      std::clamp<uint32_t>((32u * out.scalePermille) / 1000u, 8u, 32u);

  // Media MemoryBlockCache combined limit: 64 MiB down to 8 MiB per process.
  out.contentMediaCacheMaxMB =
      std::clamp<uint32_t>((64u * out.scalePermille) / 1000u, 8u, 64u);

  // SpiderMonkey GC allocation threshold: 16 MiB down to 6 MiB under load.
  out.contentJSAllocThresholdMB =
      std::clamp<uint32_t>((16u * out.scalePermille) / 1000u, 6u, 16u);

  // Global byte-budgeted BFCache limits.
  if (aPressure == PressureLevel::Critical) {
    out.bfcacheMaxTotalViewers = 0;
    out.bfcacheBudgetMB = 0;
  } else if (aPressure == PressureLevel::High || aLiveContentProcs >= 50) {
    out.bfcacheMaxTotalViewers = 2;
    out.bfcacheBudgetMB = 96;
  } else if (aPressure == PressureLevel::Elevated || aLiveContentProcs >= 20) {
    out.bfcacheMaxTotalViewers = 3;
    out.bfcacheBudgetMB = 160;
  } else {
    out.bfcacheMaxTotalViewers = 4;
    out.bfcacheBudgetMB =
        std::clamp<uint32_t>(aTotalRAMMB / 32u, 64u, 256u);
  }

  return out;
}

/* static */
void MemoryBudgetBroker::InitParent() {
  StaticMutexAutoLock lock(sBrokerMutex);
  if (sParentInitialized) {
    return;
  }
  sParentInitialized = true;

  auto handle = ipc::shared_memory::Create(4096);
  if (!handle) {
    return;
  }
  auto mapping = handle.Map();
  if (!mapping) {
    return;
  }

  auto* block = static_cast<SharedMemoryBudgetBlock*>(mapping.Address());
  new (block) SharedMemoryBudgetBlock();
  block->mMagic = SharedMemoryBudgetBlock::kMagic;
  block->mVersion = SharedMemoryBudgetBlock::kVersion;
  block->mGeneration = 0;

  BrokerMappings* m = EnsureMappingsLocked();
  m->mParentHandle = std::move(handle);
  m->mParentMapping = std::move(mapping);
  sReadBlock = block;

  PublishLocked(sParentProcCount,
                static_cast<PressureLevel>(uint32_t(sParentPressure)));
}

/* static */
void MemoryBudgetBroker::Shutdown() {
  StaticMutexAutoLock lock(sBrokerMutex);
  sReadBlock = nullptr;
  sMappings = nullptr;
  sParentInitialized = false;
}

/* static */
ipc::ReadOnlySharedMemoryHandle MemoryBudgetBroker::CloneReadOnlyHandle() {
  InitParent();
  StaticMutexAutoLock lock(sBrokerMutex);
  if (!sMappings || !sMappings->mParentHandle) {
    return nullptr;
  }
  return sMappings->mParentHandle.Clone().ToReadOnly();
}

/* static */
void MemoryBudgetBroker::AttachChildMapping(
    ipc::ReadOnlySharedMemoryHandle&& aHandle) {
  if (!aHandle) {
    return;
  }
  auto mapping = aHandle.Map();
  if (!mapping || mapping.Size() < sizeof(SharedMemoryBudgetBlock)) {
    return;
  }
  const auto* block =
      static_cast<const SharedMemoryBudgetBlock*>(mapping.Address());
  if (block->mMagic != SharedMemoryBudgetBlock::kMagic ||
      block->mVersion != SharedMemoryBudgetBlock::kVersion) {
    return;
  }
  StaticMutexAutoLock lock(sBrokerMutex);
  BrokerMappings* m = EnsureMappingsLocked();
  m->mChildMapping = std::move(mapping);
  sReadBlock = block;
}

/* static */
void MemoryBudgetBroker::NoteContentProcessStarted() {
  uint32_t count = ++sParentProcCount;
  SetLiveContentProcessCount(count);
}

/* static */
void MemoryBudgetBroker::NoteContentProcessEnded() {
  uint32_t prev = sParentProcCount;
  while (prev > 0 && !sParentProcCount.compareExchange(prev, prev - 1)) {
    prev = sParentProcCount;
  }
  SetLiveContentProcessCount(sParentProcCount);
}

/* static */
void MemoryBudgetBroker::SetLiveContentProcessCount(uint32_t aCount) {
  sParentProcCount = aCount;
  InitParent();
  StaticMutexAutoLock lock(sBrokerMutex);
  PublishLocked(aCount,
                static_cast<PressureLevel>(uint32_t(sParentPressure)));
}

/* static */
void MemoryBudgetBroker::SetPressureLevel(PressureLevel aLevel) {
  sParentPressure = static_cast<uint32_t>(aLevel);
  InitParent();
  StaticMutexAutoLock lock(sBrokerMutex);
  PublishLocked(sParentProcCount, aLevel);
}

/* static */
uint32_t MemoryBudgetBroker::GetGeneration() {
  const SharedMemoryBudgetBlock* block = sReadBlock;
  return block ? uint32_t(block->mGeneration) : 0u;
}

/* static */
uint32_t MemoryBudgetBroker::GetLiveContentProcessCount() {
  const SharedMemoryBudgetBlock* block = sReadBlock;
  return block ? uint32_t(block->mLiveContentProcesses) : 1u;
}

/* static */
MemoryBudgetBroker::PressureLevel MemoryBudgetBroker::GetPressureLevel() {
  const SharedMemoryBudgetBlock* block = sReadBlock;
  return block ? static_cast<PressureLevel>(uint32_t(block->mPressureLevel))
               : PressureLevel::Normal;
}

/* static */
uint32_t MemoryBudgetBroker::GetScalePermille() {
  const SharedMemoryBudgetBlock* block = sReadBlock;
  return block ? uint32_t(block->mScalePermille) : 1000u;
}

/* static */
uint64_t MemoryBudgetBroker::GetSurfaceCacheMaxBytes() {
  const SharedMemoryBudgetBlock* block = sReadBlock;
  if (XRE_IsParentProcess()) {
    uint32_t mb = block ? uint32_t(block->mParentSurfaceCacheMaxMB) : 64u;
    return uint64_t(mb) * 1024u * 1024u;
  }
  uint32_t mb = block ? uint32_t(block->mContentSurfaceCacheMaxMB) : 128u;
  return uint64_t(mb) * 1024u * 1024u;
}

/* static */
uint32_t MemoryBudgetBroker::GetImgCacheMaxBytes() {
  const SharedMemoryBudgetBlock* block = sReadBlock;
  uint32_t mb = block ? uint32_t(block->mContentImgCacheMaxMB) : 32u;
  return mb * 1024u * 1024u;
}

/* static */
uint64_t MemoryBudgetBroker::GetMediaCacheMaxBytes() {
  const SharedMemoryBudgetBlock* block = sReadBlock;
  uint32_t mb = block ? uint32_t(block->mContentMediaCacheMaxMB) : 48u;
  return uint64_t(mb) * 1024u * 1024u;
}

/* static */
uint32_t MemoryBudgetBroker::GetJSAllocThresholdMB() {
  const SharedMemoryBudgetBlock* block = sReadBlock;
  if (XRE_IsParentProcess()) {
    return 8u;
  }
  return block ? uint32_t(block->mContentJSAllocThresholdMB) : 16u;
}

/* static */
uint32_t MemoryBudgetBroker::GetBFCacheMaxTotalViewers() {
  const SharedMemoryBudgetBlock* block = sReadBlock;
  return block ? uint32_t(block->mBFCacheMaxTotalViewers) : 4u;
}

/* static */
uint64_t MemoryBudgetBroker::GetBFCacheBudgetBytes() {
  const SharedMemoryBudgetBlock* block = sReadBlock;
  uint32_t mb = block ? uint32_t(block->mBFCacheBudgetMB) : 192u;
  return uint64_t(mb) * 1024u * 1024u;
}

}  // namespace mozilla
