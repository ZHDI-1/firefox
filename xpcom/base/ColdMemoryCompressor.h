/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_ColdMemoryCompressor_h
#define mozilla_ColdMemoryCompressor_h

#include <cstddef>
#include <cstdint>

struct JSContext;
namespace JS {
class Realm;
}

namespace mozilla {

/**
 * User-space in-app cold memory compressor (Firefox ULTRA — Idea 8).
 *
 * Uses in-tree LZ4 (~4 GiB/s decompress) to compress interior OS-page-aligned
 * slices of cold background ArrayBuffers, Wasm linear memory, and MediaCache
 * buffers during L3 tab hibernation, immediately returning physical backing
 * pages to the OS via MAP_FIXED zero-fill replacement (macOS), MADV_DONTNEED
 * (Linux), or VirtualAlloc(MEM_RESET) (Windows).
 *
 * All compressed blocks are transparently restored byte-for-byte on tab wake
 * (L3 -> L0), window resume, or buffer access/steal, and discarded immediately
 * if the owning buffer is finalized/freed while hibernated.
 */
class ColdMemoryCompressor {
 public:
  struct Stats {
    size_t mCompressedBlockCount = 0;
    uint64_t mOriginalBytes = 0;
    uint64_t mCompressedBytes = 0;
    uint64_t mSavedBytes = 0;
  };

  // Register SpiderMonkey release/touch hooks & about:memory reporter once.
  static void EnsureInitialized();
  static void Shutdown();

  // Compress the strictly interior OS-page-aligned span of [aPtr, aPtr+aLen).
  // Returns true if compressed and physical pages were released to the OS.
  static bool CompressRange(uint64_t aOwnerId, void* aPtr, size_t aLen);

  // Decompress and restore all cold blocks owned by aOwnerId.
  // Returns number of blocks restored.
  static size_t ThawForOwner(uint64_t aOwnerId);

  // Decompress and restore any cold block overlapping [aPtr, aPtr+aLen).
  static void ThawRange(void* aPtr, size_t aLen);

  // Drop (without decompressing) any cold block overlapping [aPtr, aPtr+aLen)
  // because the underlying allocation is being freed/destroyed.
  static void DiscardRange(void* aPtr, size_t aLen);

  // Decompress all cold blocks in this process.
  static size_t ThawAll();

  // Compress all eligible cold JS ArrayBuffers & Wasm memories >= aMinBytes in
  // aRealm (or all non-system realms if aRealm == nullptr) under aOwnerId.
  static size_t CompressRealmBuffers(JSContext* aCx, JS::Realm* aRealm,
                                     uint64_t aOwnerId,
                                     size_t aMinBytes = 64 * 1024);

  static Stats GetStats();
  static bool HasCompressedBlocks();
};

}  // namespace mozilla

#endif  // mozilla_ColdMemoryCompressor_h
