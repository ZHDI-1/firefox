/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/ColdMemoryCompressor.h"

#include <algorithm>
#include <cstring>

#include "js/GCAPI.h"
#include "mozilla/Atomics.h"
// Guard against zlib's `#define compress MOZ_Z_compress` in unified builds.
#ifdef compress
#  undef compress
#endif
#include "mozilla/Compression.h"
#include "mozilla/StaticMutex.h"
#include "mozilla/StaticPtr.h"
#include "nsIMemoryReporter.h"
#include "nsTArray.h"
#include "nsThreadUtils.h"

#if defined(XP_WIN)
#  include <windows.h>
#else
#  include <sys/mman.h>
#  include <unistd.h>
#endif

namespace mozilla {

namespace {

struct ColdBlock {
  uint64_t mOwnerId = 0;
  uintptr_t mAlignedStart = 0;
  size_t mAlignedLen = 0;
  nsTArray<uint8_t> mCompressedData;
};

static StaticMutex sColdMutex;
static StaticAutoPtr<nsTArray<ColdBlock>> sColdBlocks;
static Atomic<uint32_t, Relaxed> sColdBlockCount(0);
static Atomic<uint64_t, Relaxed> sTotalOriginalBytes(0);
static Atomic<uint64_t, Relaxed> sTotalCompressedBytes(0);
static Atomic<bool, Relaxed> sInitialized(false);

static size_t GetOSPageSize() {
#if defined(XP_WIN)
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  return si.dwPageSize ? size_t(si.dwPageSize) : 4096u;
#else
  static size_t sPageSize = []() {
    long ps = sysconf(_SC_PAGESIZE);
    return ps > 0 ? size_t(ps) : 4096u;
  }();
  return sPageSize;
#endif
}

static bool DiscardPhysicalPages(void* aAlignedStart, size_t aAlignedLen) {
#if defined(XP_DARWIN)
  // On macOS, madvise(MADV_DONTNEED) does not reduce phys_footprint.
  // Replacing the interior anonymous pages with a fresh zero-fill private
  // mapping via MAP_FIXED synchronously drops physical pages to 0 bytes while
  // preserving PROT_READ|PROT_WRITE and munmap compatibility.
  void* res = mmap(aAlignedStart, aAlignedLen, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
  return res == aAlignedStart;
#elif defined(XP_UNIX)
  return madvise(aAlignedStart, aAlignedLen, MADV_DONTNEED) == 0;
#elif defined(XP_WIN)
  return VirtualAlloc(aAlignedStart, aAlignedLen, MEM_RESET, PAGE_READWRITE) !=
         nullptr;
#else
  return false;
#endif
}

static void DecompressBlockInPlace(const ColdBlock& aBlock) {
  size_t outSize = 0;
  bool ok = Compression::LZ4::decompress(
      reinterpret_cast<const char*>(aBlock.mCompressedData.Elements()),
      aBlock.mCompressedData.Length(),
      reinterpret_cast<char*>(aBlock.mAlignedStart), aBlock.mAlignedLen,
      &outSize);
  MOZ_RELEASE_ASSERT(ok && outSize == aBlock.mAlignedLen,
                     "ColdMemoryCompressor LZ4 decompression failed");
}

class ColdMemoryReporter final : public nsIMemoryReporter {
 public:
  NS_DECL_ISUPPORTS

  NS_IMETHOD CollectReports(nsIHandleReportCallback* aHandleReport,
                            nsISupports* aData, bool aAnonymize) override {
    auto stats = ColdMemoryCompressor::GetStats();
    MOZ_COLLECT_REPORT(
        "explicit/cold-memory/compressed-storage", KIND_HEAP, UNITS_BYTES,
        int64_t(stats.mCompressedBytes),
        "LZ4-compressed backing storage for hibernated cold buffers.");
    MOZ_COLLECT_REPORT(
        "cold-memory-original-bytes", KIND_OTHER, UNITS_BYTES,
        int64_t(stats.mOriginalBytes),
        "Total original uncompressed bytes currently held in cold storage.");
    MOZ_COLLECT_REPORT(
        "cold-memory-saved-bytes", KIND_OTHER, UNITS_BYTES,
        int64_t(stats.mSavedBytes),
        "Net physical memory saved by in-app LZ4 cold memory compression.");
    return NS_OK;
  }

 private:
  ~ColdMemoryReporter() = default;
};

NS_IMPL_ISUPPORTS(ColdMemoryReporter, nsIMemoryReporter)

static StaticRefPtr<ColdMemoryReporter> sReporter;

static void OnJSBufferReleased(void* aPtr, size_t aLen) {
  ColdMemoryCompressor::DiscardRange(aPtr, aLen);
}

static void OnJSBufferTouched(void* aPtr, size_t aLen) {
  ColdMemoryCompressor::ThawRange(aPtr, aLen);
}

}  // namespace

/* static */
void ColdMemoryCompressor::EnsureInitialized() {
  if (sInitialized.exchange(true)) {
    return;
  }
  JS::SetColdBufferReleaseCallback(&OnJSBufferReleased);
  JS::SetColdBufferTouchCallback(&OnJSBufferTouched);
  if (NS_IsMainThread()) {
    sReporter = new ColdMemoryReporter();
    RegisterWeakMemoryReporter(sReporter);
  }
}

/* static */
void ColdMemoryCompressor::Shutdown() {
  JS::SetColdBufferReleaseCallback(nullptr);
  JS::SetColdBufferTouchCallback(nullptr);
  if (NS_IsMainThread() && sReporter) {
    UnregisterWeakMemoryReporter(sReporter);
    sReporter = nullptr;
  }
  StaticMutexAutoLock lock(sColdMutex);
  sColdBlocks = nullptr;
  sColdBlockCount = 0;
  sTotalOriginalBytes = 0;
  sTotalCompressedBytes = 0;
  sInitialized = false;
}

/* static */
bool ColdMemoryCompressor::HasCompressedBlocks() {
  return sColdBlockCount != 0;
}

/* static */
bool ColdMemoryCompressor::CompressRange(uint64_t aOwnerId, void* aPtr,
                                         size_t aLen) {
  EnsureInitialized();
  if (!aPtr || aLen < 32 * 1024) {
    return false;
  }

  const size_t pageSize = GetOSPageSize();
  uintptr_t rawStart = reinterpret_cast<uintptr_t>(aPtr);
  uintptr_t rawEnd = rawStart + aLen;
  if (rawEnd < rawStart) {
    return false;
  }

  // Strictly interior OS-page-aligned slice so we never touch neighboring
  // allocator metadata or adjacent allocations.
  uintptr_t alignedStart = (rawStart + pageSize - 1) & ~(pageSize - 1);
  uintptr_t alignedEnd = rawEnd & ~(pageSize - 1);
  if (alignedEnd <= alignedStart) {
    return false;
  }
  size_t alignedLen = alignedEnd - alignedStart;
  if (alignedLen < 32 * 1024 || alignedLen > size_t(INT32_MAX / 2)) {
    return false;
  }

  // Quick check under lock that this range is not already compressed.
  {
    StaticMutexAutoLock lock(sColdMutex);
    if (sColdBlocks) {
      for (const ColdBlock& b : *sColdBlocks) {
        uintptr_t bEnd = b.mAlignedStart + b.mAlignedLen;
        if (alignedStart < bEnd && b.mAlignedStart < alignedEnd) {
          return false;
        }
      }
    }
  }

  // Compress outside the lock.
  size_t maxOut = Compression::LZ4::maxCompressedSize(alignedLen);
  nsTArray<uint8_t> compressed;
  if (!compressed.SetLength(maxOut, fallible)) {
    return false;
  }

  size_t compressedLen = Compression::LZ4::compress(
      reinterpret_cast<const char*>(alignedStart), alignedLen,
      reinterpret_cast<char*>(compressed.Elements()));
  if (compressedLen == 0) {
    return false;
  }

  // Require at least 15% savings so we skip random/incompressible buffers.
  if (compressedLen >= (alignedLen * 85u) / 100u) {
    return false;
  }

  compressed.TruncateLength(compressedLen);
  compressed.Compact();

  StaticMutexAutoLock lock(sColdMutex);
  if (!sColdBlocks) {
    sColdBlocks = new nsTArray<ColdBlock>();
  }
  // Re-check overlap under lock.
  for (const ColdBlock& b : *sColdBlocks) {
    uintptr_t bEnd = b.mAlignedStart + b.mAlignedLen;
    if (alignedStart < bEnd && b.mAlignedStart < alignedEnd) {
      return false;
    }
  }

  if (!DiscardPhysicalPages(reinterpret_cast<void*>(alignedStart),
                            alignedLen)) {
    return false;
  }

  ColdBlock block;
  block.mOwnerId = aOwnerId;
  block.mAlignedStart = alignedStart;
  block.mAlignedLen = alignedLen;
  block.mCompressedData = std::move(compressed);

  sColdBlocks->AppendElement(std::move(block));
  ++sColdBlockCount;
  sTotalOriginalBytes += alignedLen;
  sTotalCompressedBytes += compressedLen;
  return true;
}

/* static */
size_t ColdMemoryCompressor::ThawForOwner(uint64_t aOwnerId) {
  if (!HasCompressedBlocks()) {
    return 0;
  }
  nsTArray<ColdBlock> toThaw;
  {
    StaticMutexAutoLock lock(sColdMutex);
    if (!sColdBlocks) {
      return 0;
    }
    for (size_t i = sColdBlocks->Length(); i > 0; --i) {
      ColdBlock& b = (*sColdBlocks)[i - 1];
      if (b.mOwnerId == aOwnerId) {
        sTotalOriginalBytes -= b.mAlignedLen;
        sTotalCompressedBytes -= b.mCompressedData.Length();
        --sColdBlockCount;
        toThaw.AppendElement(std::move(b));
        sColdBlocks->RemoveElementAt(i - 1);
      }
    }
  }
  for (const ColdBlock& b : toThaw) {
    DecompressBlockInPlace(b);
  }
  return toThaw.Length();
}

/* static */
void ColdMemoryCompressor::ThawRange(void* aPtr, size_t aLen) {
  if (!HasCompressedBlocks() || !aPtr || aLen == 0) {
    return;
  }
  uintptr_t start = reinterpret_cast<uintptr_t>(aPtr);
  uintptr_t end = start + aLen;
  nsTArray<ColdBlock> toThaw;
  {
    StaticMutexAutoLock lock(sColdMutex);
    if (!sColdBlocks) {
      return;
    }
    for (size_t i = sColdBlocks->Length(); i > 0; --i) {
      ColdBlock& b = (*sColdBlocks)[i - 1];
      uintptr_t bEnd = b.mAlignedStart + b.mAlignedLen;
      if (start < bEnd && b.mAlignedStart < end) {
        sTotalOriginalBytes -= b.mAlignedLen;
        sTotalCompressedBytes -= b.mCompressedData.Length();
        --sColdBlockCount;
        toThaw.AppendElement(std::move(b));
        sColdBlocks->RemoveElementAt(i - 1);
      }
    }
  }
  for (const ColdBlock& b : toThaw) {
    DecompressBlockInPlace(b);
  }
}

/* static */
void ColdMemoryCompressor::DiscardRange(void* aPtr, size_t aLen) {
  if (!HasCompressedBlocks() || !aPtr || aLen == 0) {
    return;
  }
  uintptr_t start = reinterpret_cast<uintptr_t>(aPtr);
  uintptr_t end = start + aLen;
  StaticMutexAutoLock lock(sColdMutex);
  if (!sColdBlocks) {
    return;
  }
  for (size_t i = sColdBlocks->Length(); i > 0; --i) {
    ColdBlock& b = (*sColdBlocks)[i - 1];
    uintptr_t bEnd = b.mAlignedStart + b.mAlignedLen;
    if (start < bEnd && b.mAlignedStart < end) {
      sTotalOriginalBytes -= b.mAlignedLen;
      sTotalCompressedBytes -= b.mCompressedData.Length();
      --sColdBlockCount;
      sColdBlocks->RemoveElementAt(i - 1);
    }
  }
}

/* static */
size_t ColdMemoryCompressor::ThawAll() {
  if (!HasCompressedBlocks()) {
    return 0;
  }
  nsTArray<ColdBlock> toThaw;
  {
    StaticMutexAutoLock lock(sColdMutex);
    if (!sColdBlocks || sColdBlocks->IsEmpty()) {
      return 0;
    }
    toThaw = std::move(*sColdBlocks);
    sColdBlockCount = 0;
    sTotalOriginalBytes = 0;
    sTotalCompressedBytes = 0;
  }
  for (const ColdBlock& b : toThaw) {
    DecompressBlockInPlace(b);
  }
  return toThaw.Length();
}

/* static */
size_t ColdMemoryCompressor::CompressRealmBuffers(JSContext* aCx,
                                                  JS::Realm* aRealm,
                                                  uint64_t aOwnerId,
                                                  size_t aMinBytes) {
  if (!aCx) {
    return 0;
  }
  EnsureInitialized();

  struct Closure {
    uint64_t mOwnerId;
    size_t mCompressedCount = 0;
  } closure{aOwnerId, 0};

  JS::ForEachColdArrayBuffer(
      aCx, aRealm, aMinBytes,
      [](void* aData, size_t aByteLength, void* aClosure) {
        auto* c = static_cast<Closure*>(aClosure);
        if (ColdMemoryCompressor::CompressRange(c->mOwnerId, aData,
                                                aByteLength)) {
          c->mCompressedCount++;
        }
      },
      &closure);

  return closure.mCompressedCount;
}

/* static */
ColdMemoryCompressor::Stats ColdMemoryCompressor::GetStats() {
  Stats s;
  s.mCompressedBlockCount = sColdBlockCount;
  s.mOriginalBytes = sTotalOriginalBytes;
  s.mCompressedBytes = sTotalCompressedBytes;
  s.mSavedBytes =
      s.mOriginalBytes > s.mCompressedBytes ? s.mOriginalBytes - s.mCompressedBytes : 0;
  return s;
}

}  // namespace mozilla
