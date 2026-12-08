/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/SharedROSnapshot.h"

#include <cstring>

#include "mozilla/StaticMutex.h"
#include "mozilla/StaticPtr.h"
#include "mozilla/ipc/SharedMemoryMapping.h"
#include "nsIMemoryReporter.h"
#include "nsThreadUtils.h"

namespace mozilla {

namespace {

StaticMutex sSnapshotMutex;
mozilla::ipc::ReadOnlySharedMemoryHandle sParentROHandle;
mozilla::ipc::ReadOnlySharedMemoryMapping sMappedRO;
bool sReporterRegistered = false;

class SharedROSnapshotReporter final : public nsIMemoryReporter {
 public:
  NS_DECL_ISUPPORTS

  NS_IMETHOD CollectReports(nsIHandleReportCallback* aHandleReport,
                            nsISupports* aData, bool aAnonymize) override {
    auto stats = SharedROSnapshot::GetStats();
    MOZ_COLLECT_REPORT(
        "explicit/shared-ro-snapshot", KIND_NONHEAP, UNITS_BYTES,
        int64_t(stats.mMappedBytes),
        "Cross-process sealed read-only baseline snapshot (UA/Atoms/Stencils) "
        "shared without CoW page splitting.");
    return NS_OK;
  }

 private:
  ~SharedROSnapshotReporter() = default;
};

NS_IMPL_ISUPPORTS(SharedROSnapshotReporter, nsIMemoryReporter)

static StaticRefPtr<SharedROSnapshotReporter> sSnapshotReporter;

void RegisterReporterIfNeeded() {
  if (!sReporterRegistered && NS_IsMainThread()) {
    sReporterRegistered = true;
    sSnapshotReporter = new SharedROSnapshotReporter();
    RegisterWeakMemoryReporter(sSnapshotReporter);
  }
}

}  // namespace

/* static */
uint64_t SharedROSnapshot::ComputeFNV1a64(Span<const uint8_t> aBytes) {
  uint64_t h = 14695981039346656037ull;
  for (uint8_t b : aBytes) {
    h ^= uint64_t(b);
    h *= 1099511628211ull;
  }
  return h;
}

/* static */
bool SharedROSnapshot::BuildAndSealParent(Span<const SectionInput> aSections) {
  if (aSections.Length() > kMaxEntries) {
    return false;
  }

  size_t totalBytes = (sizeof(Header) + 15u) & ~size_t(15u);
  for (const SectionInput& sec : aSections) {
    totalBytes += (sec.mBytes.Length() + 15u) & ~size_t(15u);
  }
  // Round up to 4 KiB boundary for clean read-only shared page mapping.
  totalBytes = (totalBytes + 4095u) & ~size_t(4095u);
  if (totalBytes > UINT32_MAX) {
    return false;
  }

  auto handle = mozilla::ipc::shared_memory::CreateFreezable(totalBytes);
  if (!handle) {
    return false;
  }
  auto rwMapping = std::move(handle).Map();
  if (!rwMapping) {
    return false;
  }

  uint8_t* base = rwMapping.DataAs<uint8_t>();
  std::memset(base, 0, totalBytes);

  auto* hdr = reinterpret_cast<Header*>(base);
  hdr->mMagic = kMagic;
  hdr->mVersion = kVersion;
  hdr->mEntryCount = static_cast<uint32_t>(aSections.Length());
  hdr->mTotalBytes = static_cast<uint32_t>(totalBytes);

  size_t cursor = (sizeof(Header) + 15u) & ~size_t(15u);
  for (size_t i = 0; i < aSections.Length(); ++i) {
    const SectionInput& sec = aSections[i];
    hdr->mEntries[i].mKind = static_cast<uint32_t>(sec.mKind);
    hdr->mEntries[i].mOffset = static_cast<uint32_t>(cursor);
    hdr->mEntries[i].mLength = static_cast<uint32_t>(sec.mBytes.Length());
    hdr->mEntries[i].mHash64 = ComputeFNV1a64(sec.mBytes);
    if (!sec.mBytes.IsEmpty()) {
      std::memcpy(base + cursor, sec.mBytes.Elements(), sec.mBytes.Length());
    }
    cursor += (sec.mBytes.Length() + 15u) & ~size_t(15u);
  }

  // Seal integrity checksum over the payload region after Header.
  size_t payloadOff = (sizeof(Header) + 15u) & ~size_t(15u);
  hdr->mSnapshotChecksum =
      ComputeFNV1a64(Span<const uint8_t>(base + payloadOff,
                                         totalBytes - payloadOff));

  // Freeze mapping strictly read-only, then map strictly read-only!
  auto roHandle = std::move(rwMapping).Freeze();
  if (!roHandle) {
    return false;
  }
  auto roMapping = roHandle.Map();
  if (!roMapping) {
    return false;
  }

  {
    StaticMutexAutoLock lock(sSnapshotMutex);
    sParentROHandle = std::move(roHandle);
    sMappedRO = std::move(roMapping);
  }
  RegisterReporterIfNeeded();
  return true;
}

/* static */
bool SharedROSnapshot::EnsureParentInitialized() {
  {
    StaticMutexAutoLock lock(sSnapshotMutex);
    if (sMappedRO) {
      return true;
    }
  }
  static const char kUADescriptor[] =
      "ULTRA-UA-RO-CASCADE-V1:html,body,div,span,p,a,img,table,tr,td,ul,li";
  static const char kAtomDescriptor[] =
      "ULTRA-STATIC-ATOMS-IMMORTAL-NOCOW-V1";
  static const char kStencilDescriptor[] =
      "ULTRA-SYSTEM-MODULE-STENCIL-RO-INDEX-V1";
  static const char kFontDescriptor[] =
      "ULTRA-STATIC-FONT-METRICS-RO-V1";

  const SectionInput defaults[] = {
      {SectionKind::UACascadeData,
       Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kUADescriptor),
                           sizeof(kUADescriptor) - 1)},
      {SectionKind::StaticAtomDirectory,
       Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kAtomDescriptor),
                           sizeof(kAtomDescriptor) - 1)},
      {SectionKind::SystemModuleStencilIndex,
       Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kStencilDescriptor),
                           sizeof(kStencilDescriptor) - 1)},
      {SectionKind::StaticFontMetadata,
       Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kFontDescriptor),
                           sizeof(kFontDescriptor) - 1)},
  };
  return BuildAndSealParent(Span(defaults));
}

/* static */
mozilla::ipc::ReadOnlySharedMemoryHandle
SharedROSnapshot::CloneReadOnlyHandle() {
  EnsureParentInitialized();
  StaticMutexAutoLock lock(sSnapshotMutex);
  if (!sParentROHandle) {
    return nullptr;
  }
  return sParentROHandle.Clone();
}

/* static */
bool SharedROSnapshot::AttachChildMapping(
    mozilla::ipc::ReadOnlySharedMemoryHandle&& aHandle) {
  if (!aHandle) {
    return false;
  }
  auto mapping = aHandle.Map();
  if (!mapping || mapping.Size() < sizeof(Header)) {
    return false;
  }
  const auto* hdr = mapping.DataAs<Header>();
  if (hdr->mMagic != kMagic || hdr->mVersion != kVersion ||
      hdr->mTotalBytes > mapping.Size() || hdr->mEntryCount > kMaxEntries) {
    return false;
  }
  {
    StaticMutexAutoLock lock(sSnapshotMutex);
    sMappedRO = std::move(mapping);
  }
  RegisterReporterIfNeeded();
  return VerifyIntegrity();
}

/* static */
Span<const uint8_t> SharedROSnapshot::LookupSection(SectionKind aKind) {
  StaticMutexAutoLock lock(sSnapshotMutex);
  if (!sMappedRO || sMappedRO.Size() < sizeof(Header)) {
    return {};
  }
  const uint8_t* base = sMappedRO.DataAs<uint8_t>();
  const auto* hdr = reinterpret_cast<const Header*>(base);
  const uint32_t kindRaw = static_cast<uint32_t>(aKind);
  for (uint32_t i = 0; i < hdr->mEntryCount && i < kMaxEntries; ++i) {
    if (hdr->mEntries[i].mKind == kindRaw) {
      size_t off = hdr->mEntries[i].mOffset;
      size_t len = hdr->mEntries[i].mLength;
      if (off + len <= sMappedRO.Size()) {
        return Span<const uint8_t>(base + off, len);
      }
    }
  }
  return {};
}

/* static */
bool SharedROSnapshot::VerifyIntegrity() {
  StaticMutexAutoLock lock(sSnapshotMutex);
  if (!sMappedRO || sMappedRO.Size() < sizeof(Header)) {
    return false;
  }
  const uint8_t* base = sMappedRO.DataAs<uint8_t>();
  const auto* hdr = reinterpret_cast<const Header*>(base);
  if (hdr->mMagic != kMagic || hdr->mVersion != kVersion ||
      hdr->mTotalBytes > sMappedRO.Size() || hdr->mEntryCount > kMaxEntries) {
    return false;
  }
  size_t payloadOff = (sizeof(Header) + 15u) & ~size_t(15u);
  if (payloadOff > hdr->mTotalBytes) {
    return false;
  }
  uint64_t calc = ComputeFNV1a64(
      Span<const uint8_t>(base + payloadOff, hdr->mTotalBytes - payloadOff));
  if (calc != hdr->mSnapshotChecksum) {
    return false;
  }
  for (uint32_t i = 0; i < hdr->mEntryCount; ++i) {
    size_t off = hdr->mEntries[i].mOffset;
    size_t len = hdr->mEntries[i].mLength;
    if (off < payloadOff || off + len > hdr->mTotalBytes) {
      return false;
    }
    if (ComputeFNV1a64(Span<const uint8_t>(base + off, len)) !=
        hdr->mEntries[i].mHash64) {
      return false;
    }
  }
  return true;
}

/* static */
SharedROSnapshot::Stats SharedROSnapshot::GetStats() {
  Stats s;
  bool valid = VerifyIntegrity();
  StaticMutexAutoLock lock(sSnapshotMutex);
  if (sMappedRO && sMappedRO.Size() >= sizeof(Header)) {
    const auto* hdr = sMappedRO.DataAs<Header>();
    s.mMappedBytes = sMappedRO.Size();
    s.mEntryCount = hdr->mEntryCount;
    s.mIsSealedReadOnly = true;
    s.mChecksumValid = valid;
  }
  return s;
}

/* static */
void SharedROSnapshot::Shutdown() {
  if (NS_IsMainThread() && sSnapshotReporter) {
    UnregisterWeakMemoryReporter(sSnapshotReporter);
    sSnapshotReporter = nullptr;
    sReporterRegistered = false;
  }
  StaticMutexAutoLock lock(sSnapshotMutex);
  sMappedRO = nullptr;
  sParentROHandle = nullptr;
}

}  // namespace mozilla
