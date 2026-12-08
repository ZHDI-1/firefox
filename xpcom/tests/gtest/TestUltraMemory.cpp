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
#include "mozilla/MemoryBudgetBroker.h"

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
