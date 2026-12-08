/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_SharedROSnapshot_h
#define mozilla_SharedROSnapshot_h

#include <cstddef>
#include <cstdint>
#include "mozilla/Span.h"
#include "mozilla/ipc/SharedMemoryHandle.h"

namespace mozilla {

/**
 * Firefox ULTRA Cross-Process Read-Only Base Image (Wave H, Point 9).
 *
 * Packs immutable browser-wide baseline tables (UA CascadeData blobs, static
 * atom metadata, system module stencil index, static font/locale descriptors)
 * into a single sealed, checksummed, strictly PROT_READ / FILE_MAP_READ shared
 * memory snapshot mapped across parent and content processes with zero CoW
 * private dirty page splitting.
 */
class SharedROSnapshot {
 public:
  static constexpr uint32_t kMagic = 0x55524F53u;  // 'UROS'
  static constexpr uint32_t kVersion = 1;
  static constexpr uint32_t kMaxEntries = 64;

  enum class SectionKind : uint32_t {
    UACascadeData = 1,
    StaticAtomDirectory = 2,
    SystemModuleStencilIndex = 3,
    StaticFontMetadata = 4,
    Custom = 100,
  };

  struct EntryDesc {
    uint32_t mKind = 0;
    uint32_t mOffset = 0;
    uint32_t mLength = 0;
    uint32_t mReserved = 0;
    uint64_t mHash64 = 0;
  };

  struct Header {
    uint32_t mMagic = kMagic;
    uint32_t mVersion = kVersion;
    uint32_t mEntryCount = 0;
    uint32_t mTotalBytes = 0;
    uint64_t mSnapshotChecksum = 0;
    EntryDesc mEntries[kMaxEntries];
  };

  struct SectionInput {
    SectionKind mKind;
    Span<const uint8_t> mBytes;
  };

  struct Stats {
    size_t mMappedBytes = 0;
    uint32_t mEntryCount = 0;
    bool mIsSealedReadOnly = false;
    bool mChecksumValid = false;
  };

  // Build, seal read-only, and publish the process-wide base snapshot in the
  // parent process (safe to call multiple times; returns true if active).
  static bool BuildAndSealParent(Span<const SectionInput> aSections);

  // Build default baseline snapshot (static atom / UA / stencil descriptors).
  static bool EnsureParentInitialized();

  // Clone a strictly read-only shared memory handle for a child process.
  static ::mozilla::ipc::ReadOnlySharedMemoryHandle CloneReadOnlyHandle();

  // Attach the parent's sealed read-only snapshot in a child process.
  static bool AttachChildMapping(
      ::mozilla::ipc::ReadOnlySharedMemoryHandle&& aHandle);

  // Zero-copy read-only lookup of a sealed section.
  static Span<const uint8_t> LookupSection(SectionKind aKind);

  static bool VerifyIntegrity();
  static Stats GetStats();
  static void Shutdown();

  static uint64_t ComputeFNV1a64(Span<const uint8_t> aBytes);
};

}  // namespace mozilla

#endif  // mozilla_SharedROSnapshot_h
