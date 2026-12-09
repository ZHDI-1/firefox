/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/ColdMemoryCompressor.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "js/GCAPI.h"
#include "mozilla/Atomics.h"
#include "zlib.h"
// Guard against zlib's `#define compress MOZ_Z_compress` in unified builds.
#ifdef compress
#  undef compress
#endif
#include "mozilla/Compression.h"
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

enum class BlockState : uint8_t {
  Free = 0,
  Active = 1,
  ThawedByFault = 2,
};

enum class Codec : uint8_t {
  LZ4 = 0,
  Zlib = 1,
};

struct ColdBlock {
  BlockState mState = BlockState::Free;
  Codec mCodec = Codec::LZ4;
  bool mProtected = false;
  uint64_t mOwnerId = 0;
  uintptr_t mAlignedStart = 0;
  size_t mAlignedLen = 0;
  uint8_t* mCompressedPtr = nullptr;
  size_t mCompressedLen = 0;
};

constexpr size_t kSlabCapacity = 256;

struct ColdBlockSlab {
  ColdBlock mBlocks[kSlabCapacity];
  ColdBlockSlab* mNext = nullptr;
};

struct ThawedRange {
  uintptr_t mStart = 0;
  uintptr_t mEnd = 0;
};

// Pure atomic spinlock: NEVER hold across malloc/free so TryHandlePageFault
// (invoked from Mach exception thread, Linux SIGSEGV, or Windows VEH) is 100%
// async-signal-safe and deadlock-free against allocator locks.
static Atomic<uint32_t, SequentiallyConsistent> sColdSpinLock(0);

class AutoColdSpinLock {
 public:
  AutoColdSpinLock() {
    while (sColdSpinLock.exchange(1) != 0) {
      while (sColdSpinLock.load() != 0) {
#if defined(__aarch64__) || defined(__arm__)
        __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(__i386__)
        __asm__ __volatile__("pause");
#endif
      }
    }
  }
  ~AutoColdSpinLock() { sColdSpinLock = 0; }
};

static ColdBlockSlab* sSlabHead = nullptr;
static ThawedRange sRecentlyThawed[64];
static uint32_t sRecentlyThawedIdx = 0;

static Atomic<uint32_t, Relaxed> sColdBlockCount(0);
static Atomic<uint32_t, Relaxed> sProtectedBlockCount(0);
static Atomic<uint64_t, Relaxed> sTotalOriginalBytes(0);
static Atomic<uint64_t, Relaxed> sTotalCompressedBytes(0);
static Atomic<uint64_t, Relaxed> sFaultDecompressCount(0);
static Atomic<bool, Relaxed> sInitialized(false);
static Atomic<bool, Relaxed> sFaultHandlerReady(false);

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

static bool DiscardPhysicalPages(void* aAlignedStart, size_t aAlignedLen,
                                 bool aProtectNone) {
#if defined(XP_DARWIN)
  int prot = aProtectNone ? PROT_NONE : (PROT_READ | PROT_WRITE);
  void* res = mmap(aAlignedStart, aAlignedLen, prot,
                   MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
  return res == aAlignedStart;
#elif defined(XP_UNIX)
  if (madvise(aAlignedStart, aAlignedLen, MADV_DONTNEED) != 0) {
    return false;
  }
  if (aProtectNone) {
    return mprotect(aAlignedStart, aAlignedLen, PROT_NONE) == 0;
  }
  return true;
#elif defined(XP_WIN)
  if (VirtualAlloc(aAlignedStart, aAlignedLen, MEM_RESET, PAGE_READWRITE) ==
      nullptr) {
    return false;
  }
  if (aProtectNone) {
    DWORD oldProt = 0;
    return VirtualProtect(aAlignedStart, aAlignedLen, PAGE_NOACCESS,
                          &oldProt) != 0;
  }
  return true;
#else
  return false;
#endif
}

static bool ProtectReadWrite(void* aAlignedStart, size_t aAlignedLen) {
#if defined(XP_WIN)
  DWORD oldProt = 0;
  return VirtualProtect(aAlignedStart, aAlignedLen, PAGE_READWRITE, &oldProt) !=
         0;
#else
  return mprotect(aAlignedStart, aAlignedLen, PROT_READ | PROT_WRITE) == 0;
#endif
}

// Allocation-free static bump arena for raw-deflate inflate inside fault
// handlers (always serialized under AutoColdSpinLock; raw inflate requires
// ~40 KiB total for inflate_state + 32 KiB window).
struct StaticInflateArena {
  alignas(16) uint8_t mBuf[96 * 1024];
  size_t mOffset = 0;
};
static StaticInflateArena sInflateArena;

static voidpf ZlibArenaAlloc(voidpf aOpaque, uInt aItems, uInt aSize) {
  auto* arena = static_cast<StaticInflateArena*>(aOpaque);
  size_t bytes = size_t(aItems) * size_t(aSize);
  bytes = (bytes + 15u) & ~size_t(15u);
  if (bytes == 0 || arena->mOffset + bytes > sizeof(arena->mBuf)) {
    return Z_NULL;
  }
  void* ptr = arena->mBuf + arena->mOffset;
  arena->mOffset += bytes;
  return ptr;
}

static void ZlibArenaFree(voidpf /*aOpaque*/, voidpf /*aAddr*/) {}

static bool DecompressRawDeflateNoAlloc(const uint8_t* aSrc, size_t aSrcLen,
                                        uint8_t* aDst, size_t aDstLen) {
  sInflateArena.mOffset = 0;
  z_stream zs{};
  zs.zalloc = &ZlibArenaAlloc;
  zs.zfree = &ZlibArenaFree;
  zs.opaque = &sInflateArena;
  zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(aSrc));
  zs.avail_in = static_cast<uInt>(aSrcLen);
  zs.next_out = reinterpret_cast<Bytef*>(aDst);
  zs.avail_out = static_cast<uInt>(aDstLen);
  if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
    return false;
  }
  int ret = inflate(&zs, Z_FINISH);
  size_t produced = zs.total_out;
  inflateEnd(&zs);
  return ret == Z_STREAM_END && produced == aDstLen;
}

static size_t CompressRawDeflate(const uint8_t* aSrc, size_t aSrcLen,
                                 uint8_t* aDst, size_t aDstCap) {
  z_stream zs{};
  if (deflateInit2(&zs, 3, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) !=
      Z_OK) {
    return 0;
  }
  zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(aSrc));
  zs.avail_in = static_cast<uInt>(aSrcLen);
  zs.next_out = reinterpret_cast<Bytef*>(aDst);
  zs.avail_out = static_cast<uInt>(aDstCap);
  int ret = deflate(&zs, Z_FINISH);
  size_t outLen = zs.total_out;
  deflateEnd(&zs);
  return (ret == Z_STREAM_END && outLen > 0) ? outLen : 0;
}

static void DecompressBlockInPlace(const ColdBlock& aBlock) {
  if (aBlock.mProtected) {
    bool okProt = ProtectReadWrite(
        reinterpret_cast<void*>(aBlock.mAlignedStart), aBlock.mAlignedLen);
    MOZ_RELEASE_ASSERT(okProt, "ColdMemoryCompressor mprotect RW failed");
  }
  if (aBlock.mCodec == Codec::Zlib) {
    bool ok = DecompressRawDeflateNoAlloc(
        aBlock.mCompressedPtr, aBlock.mCompressedLen,
        reinterpret_cast<uint8_t*>(aBlock.mAlignedStart), aBlock.mAlignedLen);
    MOZ_RELEASE_ASSERT(ok, "ColdMemoryCompressor zlib decompression failed");
    return;
  }
  size_t outSize = 0;
  bool ok = Compression::LZ4::decompress(
      reinterpret_cast<const char*>(aBlock.mCompressedPtr),
      aBlock.mCompressedLen, reinterpret_cast<char*>(aBlock.mAlignedStart),
      aBlock.mAlignedLen, &outSize);
  MOZ_RELEASE_ASSERT(ok && outSize == aBlock.mAlignedLen,
                     "ColdMemoryCompressor LZ4 decompression failed");
}

static void RecordRecentlyThawedLocked(uintptr_t aStart, uintptr_t aEnd) {
  uint32_t idx = sRecentlyThawedIdx++ & 63u;
  sRecentlyThawed[idx].mStart = aStart;
  sRecentlyThawed[idx].mEnd = aEnd;
}

static bool IsRecentlyThawedLocked(uintptr_t aAddr) {
  for (const ThawedRange& r : sRecentlyThawed) {
    if (aAddr >= r.mStart && aAddr < r.mEnd) {
      return true;
    }
  }
  return false;
}

// Reclaim compressed heap buffers left behind by fault-thawed blocks.
// Must ONLY be called outside the fault handler and outside sColdSpinLock.
static void ReclaimDeferredCompressedBuffers() {
  uint8_t* batch[128];
  for (;;) {
    size_t count = 0;
    {
      AutoColdSpinLock lock;
      for (ColdBlockSlab* slab = sSlabHead; slab && count < std::size(batch);
           slab = slab->mNext) {
        for (ColdBlock& b : slab->mBlocks) {
          if (b.mState == BlockState::ThawedByFault) {
            if (b.mCompressedPtr) {
              batch[count++] = b.mCompressedPtr;
            }
            b = ColdBlock{};
            if (count == std::size(batch)) {
              break;
            }
          }
        }
      }
    }
    for (size_t i = 0; i < count; ++i) {
      std::free(batch[i]);
    }
    if (count < std::size(batch)) {
      break;
    }
  }
}

static bool HasOverlapLocked(uintptr_t aStart, uintptr_t aEnd) {
  for (ColdBlockSlab* slab = sSlabHead; slab; slab = slab->mNext) {
    for (const ColdBlock& b : slab->mBlocks) {
      if (b.mState == BlockState::Active) {
        uintptr_t bEnd = b.mAlignedStart + b.mAlignedLen;
        if (aStart < bEnd && b.mAlignedStart < aEnd) {
          return true;
        }
      }
    }
  }
  return false;
}

static ColdBlock* FindFreeSlotLocked() {
  for (ColdBlockSlab* slab = sSlabHead; slab; slab = slab->mNext) {
    for (ColdBlock& b : slab->mBlocks) {
      if (b.mState == BlockState::Free) {
        return &b;
      }
    }
  }
  return nullptr;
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
        "LZ4-compressed backing storage for hibernated cold buffers and "
        "frozen JS/DOM chunks.");
    MOZ_COLLECT_REPORT(
        "cold-memory-original-bytes", KIND_OTHER, UNITS_BYTES,
        int64_t(stats.mOriginalBytes),
        "Total original uncompressed bytes currently held in cold storage.");
    MOZ_COLLECT_REPORT(
        "cold-memory-saved-bytes", KIND_OTHER, UNITS_BYTES,
        int64_t(stats.mSavedBytes),
        "Net physical memory saved by in-app LZ4 cold memory compression.");
    MOZ_COLLECT_REPORT(
        "cold-memory-fault-decompress-count", KIND_OTHER, UNITS_COUNT,
        int64_t(stats.mFaultDecompressCount),
        "Number of on-demand page-fault decompressions served transparently.");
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

static void OnJSZoneThawRequested(uint64_t aZoneKey) {
  ColdMemoryCompressor::ThawForOwner(ColdMemoryCompressor::kZoneOwnerTag |
                                     aZoneKey);
}

static bool OnJSZoneFrozenQuery(uint64_t aZoneKey) {
  return ColdMemoryCompressor::HasColdBlocksForOwner(
      ColdMemoryCompressor::kZoneOwnerTag | aZoneKey);
}

}  // namespace

/* static */
void ColdMemoryCompressor::EnsureInitialized() {
  if (sInitialized.exchange(true)) {
    return;
  }
  JS::SetColdBufferReleaseCallback(&OnJSBufferReleased);
  JS::SetColdBufferTouchCallback(&OnJSBufferTouched);
  JS::SetColdPageFaultHandler(&ColdMemoryCompressor::TryHandlePageFault);
  JS::SetColdZoneThawCallback(&OnJSZoneThawRequested);
  JS::SetColdZoneFrozenQueryCallback(&OnJSZoneFrozenQuery);
  if (NS_IsMainThread()) {
    sReporter = new ColdMemoryReporter();
    RegisterWeakMemoryReporter(sReporter);
  }
}

/* static */
void ColdMemoryCompressor::Shutdown() {
  JS::SetColdBufferReleaseCallback(nullptr);
  JS::SetColdBufferTouchCallback(nullptr);
  JS::SetColdPageFaultHandler(nullptr);
  JS::SetColdZoneThawCallback(nullptr);
  JS::SetColdZoneFrozenQueryCallback(nullptr);
  if (NS_IsMainThread() && sReporter) {
    UnregisterWeakMemoryReporter(sReporter);
    sReporter = nullptr;
  }
  ColdBlockSlab* head = nullptr;
  {
    AutoColdSpinLock lock;
    head = sSlabHead;
    sSlabHead = nullptr;
    sColdBlockCount = 0;
    sProtectedBlockCount = 0;
    sTotalOriginalBytes = 0;
    sTotalCompressedBytes = 0;
    sFaultDecompressCount = 0;
    sFaultHandlerReady = false;
    std::memset(sRecentlyThawed, 0, sizeof(sRecentlyThawed));
    sRecentlyThawedIdx = 0;
  }
  while (head) {
    ColdBlockSlab* next = head->mNext;
    for (ColdBlock& b : head->mBlocks) {
      if (b.mState == BlockState::Active && b.mProtected) {
        (void)ProtectReadWrite(reinterpret_cast<void*>(b.mAlignedStart),
                               b.mAlignedLen);
      }
      if (b.mCompressedPtr) {
        std::free(b.mCompressedPtr);
      }
    }
    delete head;
    head = next;
  }
  sInitialized = false;
}

/* static */
bool ColdMemoryCompressor::EnsureFaultHandlerForThread(JSContext* aCx) {
  EnsureInitialized();
  if (!aCx) {
    return sFaultHandlerReady.load();
  }
  bool ok = JS::EnsureColdPageFaultHandlerOnCurrentThread(aCx);
  if (ok) {
    sFaultHandlerReady = true;
  }
  return ok;
}

/* static */
bool ColdMemoryCompressor::TryHandlePageFault(void* aFaultAddr) {
  if (!aFaultAddr || sProtectedBlockCount.load() == 0) {
    // Still check recently thawed ring in case a racing thread faulted just as
    // the last protected block was thawed.
    if (!aFaultAddr) {
      return false;
    }
    AutoColdSpinLock lock;
    return IsRecentlyThawedLocked(reinterpret_cast<uintptr_t>(aFaultAddr));
  }

  uintptr_t addr = reinterpret_cast<uintptr_t>(aFaultAddr);
  AutoColdSpinLock lock;

  for (ColdBlockSlab* slab = sSlabHead; slab; slab = slab->mNext) {
    for (ColdBlock& b : slab->mBlocks) {
      if (b.mState == BlockState::Active && addr >= b.mAlignedStart &&
          addr < b.mAlignedStart + b.mAlignedLen) {
        // Zero-allocation in-place restore under spinlock.
        DecompressBlockInPlace(b);
        RecordRecentlyThawedLocked(b.mAlignedStart,
                                   b.mAlignedStart + b.mAlignedLen);
        b.mState = BlockState::ThawedByFault;
        if (b.mProtected) {
          --sProtectedBlockCount;
        }
        --sColdBlockCount;
        sTotalOriginalBytes -= b.mAlignedLen;
        sTotalCompressedBytes -= b.mCompressedLen;
        ++sFaultDecompressCount;
        return true;
      }
    }
  }

  return IsRecentlyThawedLocked(addr);
}

/* static */
bool ColdMemoryCompressor::HasCompressedBlocks() {
  return sColdBlockCount != 0;
}

/* static */
bool ColdMemoryCompressor::CompressRange(uint64_t aOwnerId, void* aPtr,
                                         size_t aLen, bool aProtectNone) {
  EnsureInitialized();
  ReclaimDeferredCompressedBuffers();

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

  // Quick overlap check under spinlock.
  {
    AutoColdSpinLock lock;
    if (HasOverlapLocked(alignedStart, alignedEnd)) {
      return false;
    }
  }

  // Allocate & compress strictly OUTSIDE spinlock.
  // Hybrid codec (Wave I Round 2): Always try LZ4 first (~4 GiB/s decompress).
  // When LZ4 output >= 20% of original size (dense JS heap / bytecode / text),
  // try raw-deflate level 3 and adopt it if it saves >= 15% more RAM.
  size_t maxOut = Compression::LZ4::maxCompressedSize(alignedLen);
  uint8_t* scratch = static_cast<uint8_t*>(std::malloc(maxOut));
  if (!scratch) {
    return false;
  }

  Codec chosenCodec = Codec::LZ4;
  size_t compressedLen = Compression::LZ4::compress(
      reinterpret_cast<const char*>(alignedStart), alignedLen,
      reinterpret_cast<char*>(scratch));
  if (compressedLen == 0) {
    std::free(scratch);
    return false;
  }

  if (compressedLen >= (alignedLen * 20u) / 100u && alignedLen <= 256 * 1024) {
    uint8_t* zScratch = static_cast<uint8_t*>(std::malloc(compressedLen));
    if (zScratch) {
      size_t zLen = CompressRawDeflate(
          reinterpret_cast<const uint8_t*>(alignedStart), alignedLen, zScratch,
          compressedLen);
      if (zLen > 0 && zLen < (compressedLen * 85u) / 100u) {
        std::free(scratch);
        scratch = zScratch;
        compressedLen = zLen;
        chosenCodec = Codec::Zlib;
      } else {
        std::free(zScratch);
      }
    }
  }

  if (compressedLen >= (alignedLen * 85u) / 100u) {
    std::free(scratch);
    return false;
  }

  uint8_t* compactBuf = static_cast<uint8_t*>(std::malloc(compressedLen));
  if (!compactBuf) {
    std::free(scratch);
    return false;
  }
  std::memcpy(compactBuf, scratch, compressedLen);
  std::free(scratch);

  const bool useProtNone = aProtectNone && sFaultHandlerReady.load();

  // Ensure a free slab slot exists (allocate new slab outside spinlock if
  // needed; never call malloc/free while holding AutoColdSpinLock).
  bool overlap = false;
  bool discardFailed = false;
  {
    AutoColdSpinLock lock;
    if (HasOverlapLocked(alignedStart, alignedEnd)) {
      overlap = true;
    } else if (ColdBlock* slot = FindFreeSlotLocked()) {
      if (!DiscardPhysicalPages(reinterpret_cast<void*>(alignedStart),
                                alignedLen, useProtNone)) {
        discardFailed = true;
      } else {
        slot->mState = BlockState::Active;
        slot->mCodec = chosenCodec;
        slot->mProtected = useProtNone;
        slot->mOwnerId = aOwnerId;
        slot->mAlignedStart = alignedStart;
        slot->mAlignedLen = alignedLen;
        slot->mCompressedPtr = compactBuf;
        slot->mCompressedLen = compressedLen;
        ++sColdBlockCount;
        if (useProtNone) {
          ++sProtectedBlockCount;
        }
        sTotalOriginalBytes += alignedLen;
        sTotalCompressedBytes += compressedLen;
        return true;
      }
    }
  }
  if (overlap || discardFailed) {
    std::free(compactBuf);
    return false;
  }

  ColdBlockSlab* extraSlab = new (std::nothrow) ColdBlockSlab();
  if (!extraSlab) {
    std::free(compactBuf);
    return false;
  }
  bool committed = false;
  {
    AutoColdSpinLock lock;
    extraSlab->mNext = sSlabHead;
    sSlabHead = extraSlab;
    if (!HasOverlapLocked(alignedStart, alignedEnd)) {
      if (ColdBlock* slot = FindFreeSlotLocked()) {
        if (DiscardPhysicalPages(reinterpret_cast<void*>(alignedStart),
                                 alignedLen, useProtNone)) {
          slot->mState = BlockState::Active;
          slot->mCodec = chosenCodec;
          slot->mProtected = useProtNone;
          slot->mOwnerId = aOwnerId;
          slot->mAlignedStart = alignedStart;
          slot->mAlignedLen = alignedLen;
          slot->mCompressedPtr = compactBuf;
          slot->mCompressedLen = compressedLen;
          ++sColdBlockCount;
          if (useProtNone) {
            ++sProtectedBlockCount;
          }
          sTotalOriginalBytes += alignedLen;
          sTotalCompressedBytes += compressedLen;
          committed = true;
        }
      }
    }
  }
  if (!committed) {
    std::free(compactBuf);
    return false;
  }
  return true;
}

/* static */
size_t ColdMemoryCompressor::CompressRangeChunked(uint64_t aOwnerId, void* aPtr,
                                                  size_t aLen,
                                                  size_t aBlockSize,
                                                  bool aProtectNone) {
  if (!aPtr || aLen < 32 * 1024) {
    return 0;
  }
  const size_t pageSize = GetOSPageSize();
  size_t step = std::max(aBlockSize, pageSize);
  step = (step + pageSize - 1) & ~(pageSize - 1);

  uintptr_t cur = (reinterpret_cast<uintptr_t>(aPtr) + pageSize - 1) &
                  ~(pageSize - 1);
  uintptr_t end = (reinterpret_cast<uintptr_t>(aPtr) + aLen) & ~(pageSize - 1);
  size_t count = 0;
  while (cur + 32 * 1024 <= end) {
    size_t chunkLen = std::min(step, size_t(end - cur));
    if (CompressRange(aOwnerId, reinterpret_cast<void*>(cur), chunkLen,
                      aProtectNone)) {
      ++count;
    }
    cur += chunkLen;
  }
  return count;
}

/* static */
size_t ColdMemoryCompressor::ThawForOwner(uint64_t aOwnerId) {
  if (sColdBlockCount.load() == 0) {
    return 0;
  }
  ReclaimDeferredCompressedBuffers();

  uint8_t* batch[128];
  size_t restored = 0;
  for (;;) {
    size_t count = 0;
    {
      AutoColdSpinLock lock;
      for (ColdBlockSlab* slab = sSlabHead; slab && count < std::size(batch);
           slab = slab->mNext) {
        for (ColdBlock& b : slab->mBlocks) {
          if (b.mState == BlockState::Active && b.mOwnerId == aOwnerId) {
            DecompressBlockInPlace(b);
            RecordRecentlyThawedLocked(b.mAlignedStart,
                                       b.mAlignedStart + b.mAlignedLen);
            if (b.mProtected) {
              --sProtectedBlockCount;
            }
            --sColdBlockCount;
            sTotalOriginalBytes -= b.mAlignedLen;
            sTotalCompressedBytes -= b.mCompressedLen;
            if (b.mCompressedPtr) {
              batch[count++] = b.mCompressedPtr;
            }
            b = ColdBlock{};
            ++restored;
            if (count == std::size(batch)) {
              break;
            }
          }
        }
      }
    }
    for (size_t i = 0; i < count; ++i) {
      std::free(batch[i]);
    }
    if (count < std::size(batch)) {
      break;
    }
  }
  return restored;
}

/* static */
void ColdMemoryCompressor::ThawRange(void* aPtr, size_t aLen) {
  if (!aPtr || aLen == 0 || sColdBlockCount.load() == 0) {
    return;
  }
  uintptr_t qStart = reinterpret_cast<uintptr_t>(aPtr);
  uintptr_t qEnd = qStart + aLen;

  uint8_t* batch[128];
  for (;;) {
    size_t count = 0;
    {
      AutoColdSpinLock lock;
      for (ColdBlockSlab* slab = sSlabHead; slab && count < std::size(batch);
           slab = slab->mNext) {
        for (ColdBlock& b : slab->mBlocks) {
          if (b.mState == BlockState::Active) {
            uintptr_t bEnd = b.mAlignedStart + b.mAlignedLen;
            if (qStart < bEnd && b.mAlignedStart < qEnd) {
              DecompressBlockInPlace(b);
              RecordRecentlyThawedLocked(b.mAlignedStart, bEnd);
              if (b.mProtected) {
                --sProtectedBlockCount;
              }
              --sColdBlockCount;
              sTotalOriginalBytes -= b.mAlignedLen;
              sTotalCompressedBytes -= b.mCompressedLen;
              if (b.mCompressedPtr) {
                batch[count++] = b.mCompressedPtr;
              }
              b = ColdBlock{};
              if (count == std::size(batch)) {
                break;
              }
            }
          }
        }
      }
    }
    for (size_t i = 0; i < count; ++i) {
      std::free(batch[i]);
    }
    if (count < std::size(batch)) {
      break;
    }
  }
}

/* static */
void ColdMemoryCompressor::DiscardRange(void* aPtr, size_t aLen) {
  if (!aPtr || aLen == 0 || sColdBlockCount.load() == 0) {
    return;
  }
  uintptr_t qStart = reinterpret_cast<uintptr_t>(aPtr);
  uintptr_t qEnd = qStart + aLen;

  uint8_t* batch[128];
  for (;;) {
    size_t count = 0;
    {
      AutoColdSpinLock lock;
      for (ColdBlockSlab* slab = sSlabHead; slab && count < std::size(batch);
           slab = slab->mNext) {
        for (ColdBlock& b : slab->mBlocks) {
          if (b.mState == BlockState::Active) {
            uintptr_t bEnd = b.mAlignedStart + b.mAlignedLen;
            if (qStart < bEnd && b.mAlignedStart < qEnd) {
              // CRITICAL: Always restore RW page permissions before the
              // allocator frees and potentially reuses this virtual page range!
              if (b.mProtected) {
                (void)ProtectReadWrite(
                    reinterpret_cast<void*>(b.mAlignedStart), b.mAlignedLen);
                --sProtectedBlockCount;
              }
              --sColdBlockCount;
              sTotalOriginalBytes -= b.mAlignedLen;
              sTotalCompressedBytes -= b.mCompressedLen;
              if (b.mCompressedPtr) {
                batch[count++] = b.mCompressedPtr;
              }
              b = ColdBlock{};
              if (count == std::size(batch)) {
                break;
              }
            }
          }
        }
      }
    }
    for (size_t i = 0; i < count; ++i) {
      std::free(batch[i]);
    }
    if (count < std::size(batch)) {
      break;
    }
  }
}

/* static */
size_t ColdMemoryCompressor::ThawAll() {
  if (sColdBlockCount.load() == 0) {
    return 0;
  }
  uint8_t* batch[128];
  size_t restored = 0;
  for (;;) {
    size_t count = 0;
    {
      AutoColdSpinLock lock;
      for (ColdBlockSlab* slab = sSlabHead; slab && count < std::size(batch);
           slab = slab->mNext) {
        for (ColdBlock& b : slab->mBlocks) {
          if (b.mState == BlockState::Active) {
            DecompressBlockInPlace(b);
            RecordRecentlyThawedLocked(b.mAlignedStart,
                                       b.mAlignedStart + b.mAlignedLen);
            if (b.mProtected) {
              --sProtectedBlockCount;
            }
            --sColdBlockCount;
            sTotalOriginalBytes -= b.mAlignedLen;
            sTotalCompressedBytes -= b.mCompressedLen;
            if (b.mCompressedPtr) {
              batch[count++] = b.mCompressedPtr;
            }
            b = ColdBlock{};
            ++restored;
            if (count == std::size(batch)) {
              break;
            }
          } else if (b.mState == BlockState::ThawedByFault) {
            if (b.mCompressedPtr) {
              batch[count++] = b.mCompressedPtr;
            }
            b = ColdBlock{};
            if (count == std::size(batch)) {
              break;
            }
          }
        }
      }
    }
    for (size_t i = 0; i < count; ++i) {
      std::free(batch[i]);
    }
    if (count < std::size(batch)) {
      break;
    }
  }
  return restored;
}

/* static */
size_t ColdMemoryCompressor::CompressRealmBuffers(JSContext* aCx,
                                                  JS::Realm* aRealm,
                                                  uint64_t aOwnerId,
                                                  size_t aMinBytes) {
  EnsureInitialized();
  if (!aCx) {
    return 0;
  }
  const bool protectNone = EnsureFaultHandlerForThread(aCx);

  struct VisitorCtx {
    uint64_t mOwnerId;
    bool mProtectNone;
    size_t mCompressedCount = 0;
  };
  VisitorCtx ctx{aOwnerId, protectNone, 0};

  JS::ForEachColdArrayBuffer(
      aCx, aRealm, aMinBytes,
      [](void* aData, size_t aByteLength, void* aClosure) {
        auto* c = static_cast<VisitorCtx*>(aClosure);
        if (ColdMemoryCompressor::CompressRange(c->mOwnerId, aData, aByteLength,
                                                c->mProtectNone)) {
          ++c->mCompressedCount;
        }
      },
      &ctx);
  return ctx.mCompressedCount;
}

/* static */
size_t ColdMemoryCompressor::CompressZoneChunks(JSContext* aCx,
                                                JS::Zone* aZone,
                                                bool aAllowMultiRealm) {
  EnsureInitialized();
  if (!aCx || !aZone) {
    return 0;
  }
  const uint64_t zoneOwnerId = kZoneOwnerTag | uint64_t(uintptr_t(aZone));
  // CRITICAL (Wave I Round 2): Never walk ArenaIter on a Zone that already has
  // frozen PROT_NONE chunks — doing so would fault-decompress every ArenaChunk
  // just to re-compress it!
  if (HasColdBlocksForOwner(zoneOwnerId)) {
    return 0;
  }
  // Whole-zone chunk freezing REQUIRES an active page-fault handler so any
  // unexpected JS/DOM/runtime access faults and restores transparently.
  if (!EnsureFaultHandlerForThread(aCx)) {
    return 0;
  }

  struct VisitorCtx {
    uint64_t mOwnerId;
    size_t mCompressedCount = 0;
  };
  VisitorCtx ctx{zoneOwnerId, 0};

  JS::ForEachColdZoneChunk(
      aCx, aZone,
      [](void* aData, size_t aByteLength, void* aClosure) {
        auto* c = static_cast<VisitorCtx*>(aClosure);
        c->mCompressedCount += ColdMemoryCompressor::CompressRangeChunked(
            c->mOwnerId, aData, aByteLength, 64 * 1024,
            /* aProtectNone = */ true);
      },
      &ctx, aAllowMultiRealm);
  return ctx.mCompressedCount;
}

/* static */
size_t ColdMemoryCompressor::CompressAllProcessZones(JSContext* aCx) {
  EnsureInitialized();
  if (!aCx || !EnsureFaultHandlerForThread(aCx)) {
    return 0;
  }
  struct ProcessCtx {
    JSContext* mCx;
    size_t mTotalBlocks = 0;
  };
  ProcessCtx pctx{aCx, 0};
  JS::ForEachColdProcessZone(
      aCx,
      [](JS::Zone* aZone, void* aClosure) {
        auto* p = static_cast<ProcessCtx*>(aClosure);
        p->mTotalBlocks += ColdMemoryCompressor::CompressZoneChunks(
            p->mCx, aZone, /* aAllowMultiRealm = */ true);
      },
      &pctx);
  return pctx.mTotalBlocks;
}

/* static */
size_t ColdMemoryCompressor::CompressRuntimeBuffers(JSContext* aCx,
                                                    size_t aMinBytes) {
  EnsureInitialized();
  if (!aCx || !EnsureFaultHandlerForThread(aCx)) {
    return 0;
  }
  struct RuntimeCtx {
    uint64_t mOwnerId;
    size_t mCompressedCount = 0;
  };
  RuntimeCtx rctx{kRuntimeOwnerTag | uint64_t(uintptr_t(aCx)), 0};
  JS::ForEachColdRuntimeBuffers(
      aCx, aMinBytes,
      [](void* aData, size_t aByteLength, void* aClosure) {
        auto* c = static_cast<RuntimeCtx*>(aClosure);
        c->mCompressedCount += ColdMemoryCompressor::CompressRangeChunked(
            c->mOwnerId, aData, aByteLength, 64 * 1024,
            /* aProtectNone = */ true);
      },
      &rctx);
  return rctx.mCompressedCount;
}

/* static */
size_t ColdMemoryCompressor::ThawZoneChunks(JS::Zone* aZone) {
  if (!aZone) {
    return 0;
  }
  return ThawForOwner(kZoneOwnerTag | uint64_t(uintptr_t(aZone)));
}

/* static */
bool ColdMemoryCompressor::HasColdBlocksForOwner(uint64_t aOwnerId) {
  if (sColdBlockCount.load() == 0) {
    return false;
  }
  AutoColdSpinLock lock;
  for (ColdBlockSlab* slab = sSlabHead; slab; slab = slab->mNext) {
    for (const ColdBlock& b : slab->mBlocks) {
      if (b.mState == BlockState::Active && b.mOwnerId == aOwnerId) {
        return true;
      }
    }
  }
  return false;
}

/* static */
ColdMemoryCompressor::Stats ColdMemoryCompressor::GetStats() {
  Stats s;
  s.mCompressedBlockCount = sColdBlockCount;
  s.mOriginalBytes = sTotalOriginalBytes;
  s.mCompressedBytes = sTotalCompressedBytes;
  s.mSavedBytes = s.mOriginalBytes > s.mCompressedBytes
                      ? (s.mOriginalBytes - s.mCompressedBytes)
                      : 0;
  s.mFaultDecompressCount = sFaultDecompressCount;
  return s;
}

}  // namespace mozilla
