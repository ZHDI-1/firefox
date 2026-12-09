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
class Zone;
}  // namespace JS

namespace mozilla {

/**
 * User-space in-app cold memory compressor (Firefox ULTRA — Idea 8 + Wave F
 * Point 6).
 *
 * Uses in-tree LZ4 (~4 GiB/s decompress) to compress interior OS-page-aligned
 * slices of:
 *   - Cold background ArrayBuffers, Wasm linear memory, unbuffered
 *     FixedLengthTypedArrayObjects, BFCache windows, large unique JS strings,
 *     and large DOM CharacterDataBuffer text buffers;
 *   - Whole quiescent L3 JS Zone ArenaChunks & BufferChunks in 64 KiB blocks.
 *
 * Immediately returns physical backing pages to the OS and protects them with
 * PROT_NONE / PAGE_NOACCESS whenever the per-thread fault handler (macOS Mach
 * exception port, Linux SIGSEGV/SIGBUS SA_SIGINFO, Windows VEH) is active.
 * Any unexpected read/write transparently faults and LZ4-decompresses in place
 * with zero heap allocations inside the fault handler.
 */
class ColdMemoryCompressor {
 public:
  struct Stats {
    size_t mCompressedBlockCount = 0;
    uint64_t mOriginalBytes = 0;
    uint64_t mCompressedBytes = 0;
    uint64_t mSavedBytes = 0;
    uint64_t mFaultDecompressCount = 0;
  };

  // Owner-ID high-bit namespace tags to avoid collisions between TabIds,
  // BFCache WindowIDs, and JS::Zone pointers.
  static constexpr uint64_t kBFCacheOwnerTag = (uint64_t(1) << 62);
  static constexpr uint64_t kZoneOwnerTag = (uint64_t(1) << 61);
  static constexpr uint64_t kRuntimeOwnerTag = (uint64_t(1) << 60);
  static constexpr uint64_t kWorkerOwnerTag = (uint64_t(1) << 59);

  // Register SpiderMonkey release/touch/fault/zone-thaw hooks & about:memory
  // reporter once.
  static void EnsureInitialized();
  static void Shutdown();

  // Ensure the on-demand page-fault decompression handler is active on the
  // current JS thread so PROT_NONE cold protection is safe.
  static bool EnsureFaultHandlerForThread(JSContext* aCx);

  // Zero-allocation fault handler invoked by Mach / VEH / SA_SIGINFO trap
  // dispatchers. Returns true if aFaultAddr fell inside a cold-compressed block
  // and was transparently restored to PROT_READ|PROT_WRITE in place.
  static bool TryHandlePageFault(void* aFaultAddr);

  // Compress the strictly interior OS-page-aligned span of [aPtr, aPtr+aLen).
  // When aProtectNone is true and the fault handler is ready, pages are
  // protected PROT_NONE for transparent on-demand decompression.
  static bool CompressRange(uint64_t aOwnerId, void* aPtr, size_t aLen,
                            bool aProtectNone = false);

  // Compress [aPtr, aPtr+aLen) in OS-page-aligned chunks of aBlockSize bytes
  // (default 64 KiB) so partial faults only decompress the touched 64 KiB slice.
  static size_t CompressRangeChunked(uint64_t aOwnerId, void* aPtr, size_t aLen,
                                     size_t aBlockSize = 64 * 1024,
                                     bool aProtectNone = true);

  // Decompress and restore all cold blocks owned by aOwnerId.
  static size_t ThawForOwner(uint64_t aOwnerId);

  // Decompress and restore any cold block overlapping [aPtr, aPtr+aLen).
  static void ThawRange(void* aPtr, size_t aLen);

  // Drop (without decompressing) any cold block overlapping [aPtr, aPtr+aLen)
  // because the underlying allocation is being freed/destroyed. Always restores
  // PROT_READ|PROT_WRITE permissions so the allocator can reuse the pages.
  static void DiscardRange(void* aPtr, size_t aLen);

  // Decompress all cold blocks in this process.
  static size_t ThawAll();

  // Compress all eligible cold JS ArrayBuffers, TypedArrays, Wasm memories, and
  // large unique strings >= aMinBytes in aRealm under aOwnerId.
  static size_t CompressRealmBuffers(JSContext* aCx, JS::Realm* aRealm,
                                     uint64_t aOwnerId,
                                     size_t aMinBytes = 64 * 1024);

  // Freeze quiescent JS Zone ArenaChunks & BufferChunks in 64 KiB PROT_NONE
  // blocks with on-demand page-fault decompression. Set aAllowMultiRealm=true
  // only when all tabs in the content process are hidden/suspended.
  static size_t CompressZoneChunks(JSContext* aCx, JS::Zone* aZone,
                                   bool aAllowMultiRealm = false);

  // Freeze all non-system content Zones in a completely hidden/L3 content
  // process (including multi-realm zones with helper iframes).
  static size_t CompressAllProcessZones(JSContext* aCx);

  // Cold-compress large read-only JSRuntime script-data (bytecode) and
  // SharedImmutableStringsCache source buffers (>= aMinBytes) in quiescent
  // hidden processes.
  static size_t CompressRuntimeBuffers(JSContext* aCx,
                                       size_t aMinBytes = 32 * 1024);

  // Thaw any frozen chunks associated with aZone.
  static size_t ThawZoneChunks(JS::Zone* aZone);

  // Query whether any active cold blocks exist for aOwnerId.
  static bool HasColdBlocksForOwner(uint64_t aOwnerId);

  static Stats GetStats();
  static bool HasCompressedBlocks();
};

}  // namespace mozilla

#endif  // mozilla_ColdMemoryCompressor_h
