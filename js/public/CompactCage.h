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

namespace JS {

/**
 * Firefox ULTRA Compact Pointer Cage (Idea 5).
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

}  // namespace JS

#endif  // js_CompactCage_h
