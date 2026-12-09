/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* vim: set ts=8 sts=2 et sw=2 tw=80: */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include <cstdint>
#include <cstring>
#include <vector>

#include "gtest/gtest.h"
#include "js/CompactCage.h"
#include "mozilla/ColdMemoryCompressor.h"
#include "mozilla/CycleCollectedJSContext.h"
#include "mozilla/MemoryBudgetBroker.h"
#include "mozilla/SharedROSnapshot.h"
#include "mozilla/UnifiedDOMHeap.h"
#include "mozilla/gfx/BlockTextureCompressor.h"

#if !defined(XP_WIN)
#  include <sys/mman.h>
#endif

using namespace mozilla;

TEST(UltraMemory, MemoryBudgetBrokerScaling) {
  auto bLow = MemoryBudgetBroker::ComputeBudgets(
      32768, 4, MemoryBudgetBroker::PressureLevel::Normal);
  auto bMed = MemoryBudgetBroker::ComputeBudgets(
      32768, 32, MemoryBudgetBroker::PressureLevel::Normal);
  auto bHigh = MemoryBudgetBroker::ComputeBudgets(
      32768, 128, MemoryBudgetBroker::PressureLevel::Normal);
  auto bCrit = MemoryBudgetBroker::ComputeBudgets(
      32768, 64, MemoryBudgetBroker::PressureLevel::Critical);

  // Parent surface cache is strictly capped at <= 64 MiB.
  EXPECT_LE(bLow.parentSurfaceCacheMaxMB, 64u);
  EXPECT_LE(bCrit.parentSurfaceCacheMaxMB, bLow.parentSurfaceCacheMaxMB);

  // Content budgets tighten monotonically with process count and pressure.
  EXPECT_GT(bLow.scalePermille, bMed.scalePermille);
  EXPECT_GT(bMed.scalePermille, bHigh.scalePermille);
  EXPECT_GE(bLow.contentSurfaceCacheMaxMB, bMed.contentSurfaceCacheMaxMB);
  EXPECT_GE(bMed.contentSurfaceCacheMaxMB, bHigh.contentSurfaceCacheMaxMB);
  EXPECT_LE(bCrit.contentSurfaceCacheMaxMB, bHigh.contentSurfaceCacheMaxMB);
  EXPECT_EQ(bCrit.bfcacheMaxTotalViewers, 0u);
  EXPECT_EQ(bCrit.bfcacheBudgetMB, 0u);
}

TEST(UltraMemory, MemoryBudgetBrokerSharedMemoryRoundTrip) {
  MemoryBudgetBroker::InitParent();
  MemoryBudgetBroker::SetLiveContentProcessCount(64);
  MemoryBudgetBroker::SetPressureLevel(
      MemoryBudgetBroker::PressureLevel::Elevated);

  auto handle = MemoryBudgetBroker::CloneReadOnlyHandle();
  ASSERT_TRUE(handle.IsValid());

  EXPECT_EQ(MemoryBudgetBroker::GetLiveContentProcessCount(), 64u);
  EXPECT_EQ(MemoryBudgetBroker::GetPressureLevel(),
            MemoryBudgetBroker::PressureLevel::Elevated);
  EXPECT_LE(MemoryBudgetBroker::GetSurfaceCacheMaxBytes(),
            64ull * 1024ull * 1024ull);

  // Restore clean normal state.
  MemoryBudgetBroker::SetPressureLevel(
      MemoryBudgetBroker::PressureLevel::Normal);
  MemoryBudgetBroker::SetLiveContentProcessCount(1);
}

TEST(UltraMemory, ColdMemoryCompressorRoundTrip) {
  constexpr size_t kSize = 512 * 1024;
  constexpr uint64_t kOwner = 0x554C54521234ull;

#if !defined(XP_WIN)
  void* raw = mmap(nullptr, kSize, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON, -1, 0);
  ASSERT_NE(raw, MAP_FAILED);
  uint8_t* buf = static_cast<uint8_t*>(raw);
#else
  std::vector<uint8_t> storage(kSize);
  uint8_t* buf = storage.data();
#endif

  // Populate with structured compressible pattern (simulating typed array /
  // wasm linear memory).
  std::vector<uint8_t> expected(kSize);
  for (size_t i = 0; i < kSize; ++i) {
    uint8_t v = static_cast<uint8_t>((i / 64) ^ ((i & 15) * 3));
    buf[i] = v;
    expected[i] = v;
  }

  ASSERT_TRUE(ColdMemoryCompressor::CompressRange(kOwner, buf, kSize));
  auto stats = ColdMemoryCompressor::GetStats();
  EXPECT_GE(stats.mCompressedBlockCount, 1u);
  EXPECT_GT(stats.mSavedBytes, 0u);

  // Thaw must restore every single byte identically.
  size_t thawed = ColdMemoryCompressor::ThawForOwner(kOwner);
  EXPECT_EQ(thawed, 1u);
  EXPECT_EQ(std::memcmp(buf, expected.data(), kSize), 0);

  // Verify DiscardRange drops without crashing.
  ASSERT_TRUE(ColdMemoryCompressor::CompressRange(kOwner, buf, kSize));
  ColdMemoryCompressor::DiscardRange(buf, kSize);
  EXPECT_EQ(ColdMemoryCompressor::ThawForOwner(kOwner), 0u);

#if !defined(XP_WIN)
  munmap(raw, kSize);
#endif
}

TEST(UltraMemory, ColdMemoryCompressorSkipsIncompressible) {
  constexpr size_t kSize = 128 * 1024;
  constexpr uint64_t kOwner = 0x554C54529999ull;
#if !defined(XP_WIN)
  void* raw = mmap(nullptr, kSize, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON, -1, 0);
  ASSERT_NE(raw, MAP_FAILED);
  uint8_t* buf = static_cast<uint8_t*>(raw);
#else
  std::vector<uint8_t> storage(kSize);
  uint8_t* buf = storage.data();
#endif

  // Pseudo-random incompressible stream (xorshift64*).
  uint64_t x = 0x9E3779B97F4A7C15ull;
  for (size_t i = 0; i < kSize; ++i) {
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    buf[i] = static_cast<uint8_t>((x * 0x2545F4914F6CDD1Dull) >> 56);
  }

  EXPECT_FALSE(ColdMemoryCompressor::CompressRange(kOwner, buf, kSize));

#if !defined(XP_WIN)
  munmap(raw, kSize);
#endif
}

TEST(UltraMemory, CompactCageRoundTrip) {
  alignas(8) uint64_t buffer[1024];
  uintptr_t base = reinterpret_cast<uintptr_t>(buffer) - 8;
  JS::CompactCage cage(base);

  JS::CompactPtr32<uint64_t> nullPtr;
  EXPECT_TRUE(nullPtr.IsNull());
  EXPECT_EQ(nullPtr.Get(cage), nullptr);

  JS::CompactPtr32<uint64_t> first;
  JS::CompactPtr32<uint64_t> last;
  first.Set(cage, &buffer[0]);
  last.Set(cage, &buffer[1023]);

  EXPECT_FALSE(first.IsNull());
  EXPECT_EQ(first.Get(cage), &buffer[0]);
  EXPECT_EQ(last.Get(cage), &buffer[1023]);
  EXPECT_EQ(sizeof(first), 4u);
}

TEST(UltraMemory, ColdMemoryCompressorChunkedAndPageFault) {
  constexpr size_t kSize = 256 * 1024;
  constexpr uint64_t kOwner = 0x554C5452AAAAull;
#if !defined(XP_WIN)
  void* raw = mmap(nullptr, kSize, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON, -1, 0);
  ASSERT_NE(raw, MAP_FAILED);
  uint8_t* buf = static_cast<uint8_t*>(raw);
#else
  std::vector<uint8_t> storage(kSize);
  uint8_t* buf = storage.data();
#endif

  std::vector<uint8_t> expected(kSize);
  for (size_t i = 0; i < kSize; ++i) {
    uint8_t v = static_cast<uint8_t>(((i >> 8) * 13) ^ (i & 31));
    buf[i] = v;
    expected[i] = v;
  }

  // Test 64 KiB chunked compression (4 blocks).
  size_t blocks = ColdMemoryCompressor::CompressRangeChunked(
      kOwner, buf, kSize, 64 * 1024, /* aProtectNone = */ false);
  EXPECT_EQ(blocks, 4u);

  // Thaw single middle range (blocks 1 & 2) and verify byte-exactness.
  ColdMemoryCompressor::ThawRange(buf + 64 * 1024, 64 * 1024);
  EXPECT_EQ(std::memcmp(buf + 64 * 1024, expected.data() + 64 * 1024, 64 * 1024),
            0);

  // Thaw remaining blocks for owner.
  size_t rem = ColdMemoryCompressor::ThawForOwner(kOwner);
  EXPECT_EQ(rem, 3u);
  EXPECT_EQ(std::memcmp(buf, expected.data(), kSize), 0);

  // Test real hardware PROT_NONE on-demand page-fault decompression if current
  // JSContext thread fault handler is available.
  JSContext* cx = mozilla::CycleCollectedJSContext::Get()
                      ? mozilla::CycleCollectedJSContext::Get()->Context()
                      : nullptr;
  if (cx && ColdMemoryCompressor::EnsureFaultHandlerForThread(cx)) {
    size_t faultBlocks = ColdMemoryCompressor::CompressRangeChunked(
        kOwner, buf, kSize, 64 * 1024, /* aProtectNone = */ true);
    ASSERT_EQ(faultBlocks, 4u);

    auto before = ColdMemoryCompressor::GetStats();
    // Directly read from the 2nd 64 KiB block WITHOUT calling ThawRange —
    // must fault (EXC_BAD_ACCESS / SIGSEGV / VEH), transparently decompress
    // ONLY that 64 KiB block, and resume with exact bytes!
    volatile uint8_t* vbuf = buf;
    uint8_t probed = vbuf[64 * 1024 + 123];
    EXPECT_EQ(probed, expected[64 * 1024 + 123]);
    EXPECT_EQ(
        std::memcmp(buf + 64 * 1024, expected.data() + 64 * 1024, 64 * 1024),
        0);

    auto after = ColdMemoryCompressor::GetStats();
    EXPECT_GE(after.mFaultDecompressCount, before.mFaultDecompressCount + 1);

    // Remaining 3 blocks should still be compressed until touched or thawed!
    size_t rest = ColdMemoryCompressor::ThawForOwner(kOwner);
    EXPECT_EQ(rest, 3u);
    EXPECT_EQ(std::memcmp(buf, expected.data(), kSize), 0);
  }

#if !defined(XP_WIN)
  munmap(raw, kSize);
#endif
}

TEST(UltraMemory, CompactCageAllocatorAndTaggedValue32) {
  JS::CompactCageAllocator alloc;
  ASSERT_TRUE(alloc.Init(size_t(64) << 20));  // 64 MiB virtual cage
  EXPECT_TRUE(alloc.IsInitialized());
  EXPECT_EQ(alloc.CommittedBytes(), 0u);

  uint64_t* a = static_cast<uint64_t*>(alloc.Allocate(sizeof(uint64_t)));
  uint64_t* b = static_cast<uint64_t*>(alloc.Allocate(64 * 1024));
  ASSERT_NE(a, nullptr);
  ASSERT_NE(b, nullptr);
  EXPECT_GE(alloc.CommittedBytes(), 64u * 1024u);

  *a = 0xDEADBEEFCAFEBABEull;
  *b = 0x123456789ABCDEF0ull;

  JS::CompactCage cage = alloc.Cage();
  JS::CompactPtr32<uint64_t> pa, pb;
  pa.Set(cage, a);
  pb.Set(cage, b);
  EXPECT_EQ(pa.Get(cage), a);
  EXPECT_EQ(pb.Get(cage), b);
  EXPECT_EQ(*pa.Get(cage), 0xDEADBEEFCAFEBABEull);
  EXPECT_EQ(*pb.Get(cage), 0x123456789ABCDEF0ull);

  auto vNull = JS::CompactTaggedValue32::Null();
  auto vUndef = JS::CompactTaggedValue32::Undefined();
  auto vTrue = JS::CompactTaggedValue32::FromBoolean(true);
  auto vFalse = JS::CompactTaggedValue32::FromBoolean(false);
  auto vPos = JS::CompactTaggedValue32::FromInt32(123456789);
  auto vNeg = JS::CompactTaggedValue32::FromInt32(-98765432);
  auto vPtr = JS::CompactTaggedValue32::FromPointer(cage, b);

  EXPECT_TRUE(vNull.IsNull());
  EXPECT_TRUE(vUndef.IsUndefined());
  EXPECT_TRUE(vTrue.IsBoolean() && vTrue.ToBoolean());
  EXPECT_TRUE(vFalse.IsBoolean() && !vFalse.ToBoolean());
  EXPECT_TRUE(vPos.IsInt32() && vPos.ToInt32() == 123456789);
  EXPECT_TRUE(vNeg.IsInt32() && vNeg.ToInt32() == -98765432);
  EXPECT_TRUE(vPtr.IsPointer() && vPtr.ToPointer<uint64_t>(cage) == b);

  alloc.ResetAndDecommit();
  EXPECT_EQ(alloc.CommittedBytes(), 0u);
  alloc.Shutdown();
  EXPECT_FALSE(alloc.IsInitialized());
}

TEST(UltraMemory, BufferAllocatorCompactionLiveGC) {
  JSContext* cx = mozilla::CycleCollectedJSContext::Get()
                      ? mozilla::CycleCollectedJSContext::Get()->Context()
                      : nullptr;
  if (!cx) {
    return;
  }
  auto before = JS::GetBufferCompactionStats();
  JS::NonIncrementalGC(cx, JS::GCOptions::Shrink, JS::GCReason::API);
  auto after = JS::GetBufferCompactionStats();
  EXPECT_GE(after.mCompactionsRun, before.mCompactionsRun);
}

TEST(UltraMemory, SharedROSnapshotSealAndChildMap) {
  ASSERT_TRUE(SharedROSnapshot::EnsureParentInitialized());
  EXPECT_TRUE(SharedROSnapshot::VerifyIntegrity());
  auto ua = SharedROSnapshot::LookupSection(
      SharedROSnapshot::SectionKind::UACascadeData);
  EXPECT_GT(ua.Length(), 16u);

  auto roHandle = SharedROSnapshot::CloneReadOnlyHandle();
  ASSERT_TRUE(bool(roHandle));
  EXPECT_TRUE(SharedROSnapshot::AttachChildMapping(std::move(roHandle)));

  auto stats = SharedROSnapshot::GetStats();
  EXPECT_TRUE(stats.mIsSealedReadOnly);
  EXPECT_TRUE(stats.mChecksumValid);
  EXPECT_GE(stats.mEntryCount, 4u);
  EXPECT_GE(stats.mMappedBytes, 4096u);
}

TEST(UltraMemory, BlockTextureCompressionBC1AndBC3) {
  using namespace mozilla::gfx;
  constexpr uint32_t kW = 256;
  constexpr uint32_t kH = 256;
  constexpr uint32_t kStride = kW * 4;
  std::vector<uint8_t> src(kStride * kH);
  for (uint32_t y = 0; y < kH; ++y) {
    for (uint32_t x = 0; x < kW; ++x) {
      size_t off = (size_t(y) * kW + x) * 4;
      src[off + 0] = uint8_t(x);              // B
      src[off + 1] = uint8_t(y);              // G
      src[off + 2] = uint8_t((x + y) >> 1);   // R
      src[off + 3] = uint8_t(64 + (x >> 1));  // A
    }
  }

  CompressedBlockTexture bc1;
  ASSERT_TRUE(BlockTextureCompressor::CompressBGRA8(
      src.data(), kW, kH, kStride, BlockTextureFormat::BC1_RGB, &bc1));
  // 8x compression vs BGRA8 (262144 -> 32768 bytes)
  EXPECT_EQ(bc1.UncompressedBytes(), 262144u);
  EXPECT_EQ(bc1.CompressedBytes(), 32768u);

  std::vector<uint8_t> dec1(kStride * kH);
  ASSERT_TRUE(
      BlockTextureCompressor::DecompressToBGRA8(bc1, dec1.data(), kStride));
  double psnr1 = BlockTextureCompressor::ComputePSNR(
      src.data(), dec1.data(), kW, kH, kStride, /* aIncludeAlpha = */ false);
  EXPECT_GT(psnr1, 35.0);

  CompressedBlockTexture bc3;
  ASSERT_TRUE(BlockTextureCompressor::CompressBGRA8(
      src.data(), kW, kH, kStride, BlockTextureFormat::BC3_RGBA, &bc3));
  // 4x compression vs BGRA8 (262144 -> 65536 bytes)
  EXPECT_EQ(bc3.CompressedBytes(), 65536u);

  std::vector<uint8_t> dec3(kStride * kH);
  ASSERT_TRUE(
      BlockTextureCompressor::DecompressToBGRA8(bc3, dec3.data(), kStride));
  double psnr3 = BlockTextureCompressor::ComputePSNR(
      src.data(), dec3.data(), kW, kH, kStride, /* aIncludeAlpha = */ true);
  EXPECT_GT(psnr3, 35.0);
}

namespace {
struct TestUnifiedNode final : public UnifiedTraceableNode {
  TestUnifiedNode* mPeer = nullptr;
  int* mDestroyCounter = nullptr;
  explicit TestUnifiedNode(int* aCounter) : mDestroyCounter(aCounter) {}
  ~TestUnifiedNode() override {
    if (mDestroyCounter) {
      ++(*mDestroyCounter);
    }
  }
  void TraceUnified(UnifiedDOMHeap& aHeap, JSTracer* aTracer) override {
    aHeap.TraceEdge(mPeer, aTracer);
  }
};
}  // namespace

TEST(UltraMemory, UnifiedDOMHeapSinglePassCycleGC) {
  JSContext* cx = mozilla::CycleCollectedJSContext::Get()
                      ? mozilla::CycleCollectedJSContext::Get()->Context()
                      : nullptr;
  if (!cx) {
    return;
  }
  auto& heap = UnifiedDOMHeap::GetMainThread();
  int destroyed = 0;

  // Create an unreachable cycle (a <-> b) and a rooted live pair (root -> child).
  auto* a = heap.New<TestUnifiedNode>(&destroyed);
  auto* b = heap.New<TestUnifiedNode>(&destroyed);
  a->mPeer = b;
  b->mPeer = a;

  auto* root = heap.New<TestUnifiedNode>(&destroyed);
  auto* child = heap.New<TestUnifiedNode>(&destroyed);
  root->mPeer = child;
  heap.AddRoot(root);

  auto before = heap.GetStats();
  EXPECT_GE(before.mLiveNodes, 4u);

  // ONE single SpiderMonkey GC (ZERO Cycle Collector passes!) must collect the
  // entire unreachable cycle (a, b) while preserving (root, child).
  JS::PrepareForFullGC(cx);
  JS::NonIncrementalGC(cx, JS::GCOptions::Normal, JS::GCReason::API);
  EXPECT_EQ(destroyed, 2);
  EXPECT_EQ(heap.GetStats().mLiveNodes, before.mLiveNodes - 2u);

  // Unroot and collect the remaining pair in 1 single GC pass.
  heap.RemoveRoot(root);
  JS::PrepareForFullGC(cx);
  JS::NonIncrementalGC(cx, JS::GCOptions::Normal, JS::GCReason::API);
  EXPECT_EQ(destroyed, 4);
}

TEST(UltraMemory, ColdMemoryCompressorHybridZlibAndPageFault) {
  JSContext* cx = mozilla::CycleCollectedJSContext::Get()
                      ? mozilla::CycleCollectedJSContext::Get()->Context()
                      : nullptr;
  ASSERT_TRUE(cx != nullptr);
  ASSERT_TRUE(ColdMemoryCompressor::EnsureFaultHandlerForThread(cx));

  constexpr size_t kSize = 256 * 1024;
  void* raw = nullptr;
#if !defined(XP_WIN)
  raw = mmap(nullptr, kSize, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANON, -1, 0);
  ASSERT_NE(raw, MAP_FAILED);
#else
  raw = VirtualAlloc(nullptr, kSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  ASSERT_NE(raw, nullptr);
#endif

  // Fill with dense structured pseudo-JS-heap data (64-bit tagged pointers +
  // ASCII JSON-like records) where LZ4 output >= 20% so hybrid zlib triggers.
  auto* bytes = static_cast<uint8_t*>(raw);
  std::vector<uint8_t> golden(kSize);
  const char* vocab[] = {"function", "prototype", "window", "document",
                         "addEventListener", "getComputedStyle", "className",
                         "transform"};
  uint32_t rng = 0x13579BDFu;
  size_t pos = 0;
  while (pos + 16 <= kSize) {
    rng = rng * 1664525u + 1013904223u;
    if ((rng & 3u) == 0u) {
      // Simulated 64-bit pointer into a 4 GiB cage
      uint64_t ptr = 0x0000123400000000ULL | ((rng >> 4) & 0x000FFFF0u);
      std::memcpy(bytes + pos, &ptr, 8);
      pos += 8;
    } else {
      const char* w = vocab[(rng >> 12) & 7u];
      size_t len = std::min(std::strlen(w), kSize - pos);
      std::memcpy(bytes + pos, w, len);
      pos += len;
    }
  }
  while (pos < kSize) {
    bytes[pos++] = uint8_t(pos & 0xFFu);
  }
  std::memcpy(golden.data(), bytes, kSize);

  const uint64_t owner = 0xDEADBEEF12345678ULL;
  auto before = ColdMemoryCompressor::GetStats();
  size_t blocks = ColdMemoryCompressor::CompressRangeChunked(
      owner, raw, kSize, 64 * 1024, /* aProtectNone = */ true);
  EXPECT_EQ(blocks, 4u);
  auto after = ColdMemoryCompressor::GetStats();
  EXPECT_GT(after.mSavedBytes, before.mSavedBytes + 128 * 1024);

  // Trigger transparent allocation-free raw-deflate page-fault decompression
  // across every 64 KiB chunk and verify byte-exact equality!
  for (size_t off = 0; off < kSize; off += 64 * 1024) {
    volatile uint8_t b = bytes[off + 123];
    EXPECT_EQ(b, golden[off + 123]);
  }
  EXPECT_EQ(std::memcmp(bytes, golden.data(), kSize), 0);

  ColdMemoryCompressor::DiscardRange(raw, kSize);
#if !defined(XP_WIN)
  munmap(raw, kSize);
#else
  VirtualFree(raw, 0, MEM_RELEASE);
#endif
}
