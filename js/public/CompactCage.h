/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef js_CompactCage_h
#define js_CompactCage_h

#include <cstddef>
#include <cstdint>
#include "mozilla/Assertions.h"
#include "jstypes.h"

#ifdef XP_WIN
#  include <windows.h>
#else
#  include <sys/mman.h>
#  include <unistd.h>
#endif

namespace JS {

/**
 * Firefox ULTRA Compact Pointer Cage (Wave G, Point 7).
 *
 * Encodes 8-byte-aligned 64-bit pointers relative to a cage base address as
 * 32-bit shifted offsets, addressing up to 32 GiB per cage while cutting
 * pointer footprint in half (8 B -> 4 B) without altering JS::Value NaN-boxing
 * or Ion/Warp JIT calling conventions.
 */
class CompactCage {
 public:
  static constexpr size_t kAlignmentShift = 3;  // 8-byte alignment
  static constexpr size_t kAlignment = size_t(1) << kAlignmentShift;
  static constexpr uint64_t kMaxSpanBytes = uint64_t(UINT32_MAX)
                                            << kAlignmentShift;  // ~32 GiB

  constexpr explicit CompactCage(uintptr_t aBase = 0) : mBase(aBase) {}

  uintptr_t Base() const { return mBase; }

  uint32_t Compress(const void* aPtr) const {
    if (!aPtr) {
      return 0;
    }
    uintptr_t addr = reinterpret_cast<uintptr_t>(aPtr);
    MOZ_ASSERT(addr > mBase, "Pointer below compact cage base");
    uintptr_t delta = addr - mBase;
    MOZ_ASSERT((delta & (kAlignment - 1)) == 0,
               "CompactPtr32 target must be 8-byte aligned");
    uint64_t shifted = delta >> kAlignmentShift;
    MOZ_ASSERT(shifted <= UINT32_MAX, "Pointer outside 32 GiB compact cage");
    return static_cast<uint32_t>(shifted);
  }

  template <typename T>
  T* Decompress(uint32_t aEncoded) const {
    if (aEncoded == 0) {
      return nullptr;
    }
    uintptr_t addr = mBase + (static_cast<uintptr_t>(aEncoded)
                              << kAlignmentShift);
    return reinterpret_cast<T*>(addr);
  }

 private:
  uintptr_t mBase;
};

template <typename T>
class CompactPtr32 {
 public:
  constexpr CompactPtr32() = default;
  constexpr explicit CompactPtr32(uint32_t aRaw) : mEncoded(aRaw) {}

  void Set(const CompactCage& aCage, T* aPtr) {
    mEncoded = aCage.Compress(aPtr);
  }

  T* Get(const CompactCage& aCage) const {
    return aCage.Decompress<T>(mEncoded);
  }

  bool IsNull() const { return mEncoded == 0; }
  uint32_t Raw() const { return mEncoded; }

  bool operator==(const CompactPtr32& aOther) const {
    return mEncoded == aOther.mEncoded;
  }
  bool operator!=(const CompactPtr32& aOther) const {
    return mEncoded != aOther.mEncoded;
  }

 private:
  uint32_t mEncoded = 0;
};

static_assert(sizeof(CompactPtr32<void>) == 4,
              "CompactPtr32 must remain 4 bytes");

/**
 * 32-bit compact tagged value for cage-resident object graphs and cold slot
 * tables (halves slot footprint from 8 B JS::Value to 4 B).
 *
 * Bit 0 == 0: 31-bit shifted CompactPtr32 (0 = null, addresses 16 GiB at 8 B
 *             alignment: addr = cage.Base() + ((raw >> 1) << 3)).
 * Bit 0 == 1:
 *   Bit 1 == 0: inline 30-bit signed int32 (value = int32_t(raw) >> 2).
 *   Bit 1 == 1: special constants (undefined / false / true / magic).
 */
class CompactTaggedValue32 {
 public:
  static constexpr uint32_t kNullRaw = 0u;
  static constexpr uint32_t kUndefinedRaw = 0x3u;
  static constexpr uint32_t kFalseRaw = 0x7u;
  static constexpr uint32_t kTrueRaw = 0xBu;

  constexpr CompactTaggedValue32() = default;

  static constexpr CompactTaggedValue32 Null() {
    return CompactTaggedValue32(kNullRaw);
  }
  static constexpr CompactTaggedValue32 Undefined() {
    return CompactTaggedValue32(kUndefinedRaw);
  }
  static constexpr CompactTaggedValue32 FromBoolean(bool b) {
    return CompactTaggedValue32(b ? kTrueRaw : kFalseRaw);
  }
  static constexpr bool FitsInt32(int32_t v) {
    return v >= -(1 << 29) && v < (1 << 29);
  }
  static constexpr CompactTaggedValue32 FromInt32(int32_t v) {
    MOZ_ASSERT(FitsInt32(v));
    return CompactTaggedValue32((static_cast<uint32_t>(v) << 2) | 0x1u);
  }
  static CompactTaggedValue32 FromPointer(const CompactCage& aCage,
                                          const void* aPtr) {
    if (!aPtr) {
      return Null();
    }
    uint32_t enc = aCage.Compress(aPtr);
    MOZ_ASSERT((enc & 0x80000000u) == 0, "Pointer exceeds 16 GiB tagged span");
    return CompactTaggedValue32(enc << 1);
  }

  constexpr bool IsNull() const { return mRaw == kNullRaw; }
  constexpr bool IsUndefined() const { return mRaw == kUndefinedRaw; }
  constexpr bool IsBoolean() const {
    return mRaw == kFalseRaw || mRaw == kTrueRaw;
  }
  constexpr bool ToBoolean() const {
    MOZ_ASSERT(IsBoolean());
    return mRaw == kTrueRaw;
  }
  constexpr bool IsInt32() const { return (mRaw & 0x3u) == 0x1u; }
  constexpr int32_t ToInt32() const {
    MOZ_ASSERT(IsInt32());
    return static_cast<int32_t>(mRaw) >> 2;
  }
  constexpr bool IsPointer() const { return (mRaw & 0x1u) == 0u && mRaw != 0u; }
  template <typename T>
  T* ToPointer(const CompactCage& aCage) const {
    MOZ_ASSERT((mRaw & 0x1u) == 0u);
    return aCage.Decompress<T>(mRaw >> 1);
  }

  constexpr uint32_t Raw() const { return mRaw; }

 private:
  constexpr explicit CompactTaggedValue32(uint32_t aRaw) : mRaw(aRaw) {}
  uint32_t mRaw = kUndefinedRaw;
};

static_assert(sizeof(CompactTaggedValue32) == 4,
              "CompactTaggedValue32 must remain 4 bytes");

/**
 * OS-backed virtual address cage allocator (default 4 GiB PROT_NONE
 * reservation, zero physical RAM until pages are committed on demand).
 */
class CompactCageAllocator {
 public:
  static constexpr size_t kDefaultReserveBytes = size_t(4) << 30;  // 4 GiB
  static constexpr size_t kCommitGranularity = 64 * 1024;          // 64 KiB

  CompactCageAllocator() = default;
  ~CompactCageAllocator() { Shutdown(); }

  CompactCageAllocator(const CompactCageAllocator&) = delete;
  CompactCageAllocator& operator=(const CompactCageAllocator&) = delete;

  bool Init(size_t aReserveBytes = kDefaultReserveBytes) {
    if (mBase) {
      return true;
    }
#ifdef XP_WIN
    void* mem = VirtualAlloc(nullptr, aReserveBytes, MEM_RESERVE, PAGE_NOACCESS);
    if (!mem) {
      return false;
    }
#else
    void* mem = mmap(nullptr, aReserveBytes, PROT_NONE,
                     MAP_PRIVATE | MAP_ANON, -1, 0);
    if (mem == MAP_FAILED) {
      return false;
    }
#endif
    mBase = reinterpret_cast<uintptr_t>(mem);
    mReservedBytes = aReserveBytes;
    // Leave first 8 bytes unused so encoded offset 0 is strictly nullptr.
    mCursor = CompactCage::kAlignment;
    mCommittedBytes = 0;
    return true;
  }

  void Shutdown() {
    if (!mBase) {
      return;
    }
#ifdef XP_WIN
    VirtualFree(reinterpret_cast<void*>(mBase), 0, MEM_RELEASE);
#else
    munmap(reinterpret_cast<void*>(mBase), mReservedBytes);
#endif
    mBase = 0;
    mReservedBytes = 0;
    mCursor = 0;
    mCommittedBytes = 0;
  }

  CompactCage Cage() const { return CompactCage(mBase); }
  bool IsInitialized() const { return mBase != 0; }
  size_t ReservedBytes() const { return mReservedBytes; }
  size_t CommittedBytes() const { return mCommittedBytes; }
  size_t UsedBytes() const { return mCursor; }

  void* Allocate(size_t aBytes) {
    if (!mBase || aBytes == 0) {
      return nullptr;
    }
    size_t aligned = (aBytes + CompactCage::kAlignment - 1) &
                     ~(CompactCage::kAlignment - 1);
    if (mCursor + aligned > mReservedBytes) {
      return nullptr;
    }
    size_t neededCommit =
        ((mCursor + aligned) + kCommitGranularity - 1) &
        ~(kCommitGranularity - 1);
    if (neededCommit > mReservedBytes) {
      neededCommit = mReservedBytes;
    }
    if (neededCommit > mCommittedBytes) {
      void* commitStart = reinterpret_cast<void*>(mBase + mCommittedBytes);
      size_t delta = neededCommit - mCommittedBytes;
#ifdef XP_WIN
      if (!VirtualAlloc(commitStart, delta, MEM_COMMIT, PAGE_READWRITE)) {
        return nullptr;
      }
#else
      if (mprotect(commitStart, delta, PROT_READ | PROT_WRITE) != 0) {
        return nullptr;
      }
#endif
      mCommittedBytes = neededCommit;
    }
    void* ptr = reinterpret_cast<void*>(mBase + mCursor);
    mCursor += aligned;
    return ptr;
  }

  void ResetAndDecommit() {
    if (!mBase || mCommittedBytes == 0) {
      return;
    }
#ifdef XP_WIN
    VirtualFree(reinterpret_cast<void*>(mBase), mCommittedBytes, MEM_DECOMMIT);
#elif defined(XP_DARWIN)
    madvise(reinterpret_cast<void*>(mBase), mCommittedBytes,
            MADV_FREE_REUSABLE);
    mprotect(reinterpret_cast<void*>(mBase), mCommittedBytes, PROT_NONE);
#else
    madvise(reinterpret_cast<void*>(mBase), mCommittedBytes, MADV_DONTNEED);
    mprotect(reinterpret_cast<void*>(mBase), mCommittedBytes, PROT_NONE);
#endif
    mCursor = CompactCage::kAlignment;
    mCommittedBytes = 0;
  }

 private:
  uintptr_t mBase = 0;
  size_t mReservedBytes = 0;
  size_t mCursor = 0;
  size_t mCommittedBytes = 0;
};

struct BufferCompactionStats {
  uint64_t mCompactionsRun = 0;
  uint64_t mBuffersRelocated = 0;
  uint64_t mBytesRelocated = 0;
  uint64_t mSmallRegionsEvacuated = 0;
};

extern JS_PUBLIC_API BufferCompactionStats GetBufferCompactionStats();

}  // namespace JS

#endif  // js_CompactCage_h
