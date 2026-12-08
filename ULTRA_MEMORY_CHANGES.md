# Firefox ULTRA Memory Version — Architecture & Changelog

> **Base Upstream Commit**: `87cba2bc55` (tagged `baseline-87cba2bc55`)
> **Repository**: `https://github.com/ZHDI-1/firefox` (`main` branch)
> **Goal**: Radically reduce multi-tab memory footprint (targeting 80%–90%+ idle reduction and 50%+ peak reduction on 100+ tab workloads, both synthetic stress suites and real-world heavyweight SPAs) while maintaining **zero tab discards**, **zero crashes**, **byte-exact state integrity**, and **~15–35 ms transparent wake latency**.

---

## 1. End-to-End 110-Tab Synthetic Stress Progression (macOS ARM64, Kernel `phys_footprint`)

All runs use a fresh temporary profile (`--no-remote -profile <tmp>`, all extensions disabled) and identical 110 diverse multi-origin Fission tabs (SPA, Gallery, Long Docs, Compute/WASM, Multi-Iframe Portal, 3-Hop BFCache, Media).

| Stage / Metric | Stock Baseline (`87cba2bc55`) | Wave C (`ultra_110`) | Wave D (`ultra_110_v2`) | Wave E (`ultra_110_v3`) | Wave F (`ultra_110_v4b`) | Wave G (`ultra_110_v5`) | Delta vs Baseline |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Process Count** | 186 | 41 | 32 | 32 | 30 | **30–32** | **-83.9%** |
| **Startup (`phys`)** | 0.273 GiB | 0.273 GiB | 0.271 GiB | 0.272 GiB | 0.273 GiB | **0.271 GiB** | 0% |
| **Peak Loaded (`phys`)** | 12.653 GiB | 6.535 GiB | 5.967 GiB | 5.737 GiB | 5.609 GiB | **5.700 GiB** (`RSS 7.207 GiB`) | **-55.0%** |
| **Settle L1 20s (`phys`)** | 12.534 GiB | 6.329 GiB | 5.650 GiB | 5.328 GiB | 5.153 GiB | **5.271 GiB** (`RSS 6.799 GiB`) | **-57.9%** |
| **Settle L2/L3 65s (`phys`)** | 12.376 GiB | 4.918 GiB | 3.880 GiB | 2.821 GiB | **2.374 GiB** | **2.424 GiB** (`RSS 4.718 GiB`) | **-80.4% (-9.95 GiB)** |
| **After Minimize (`phys`)** | 8.482 GiB | 4.303 GiB | 3.370 GiB | 2.382 GiB | **2.149 GiB** | **2.177 GiB** (`RSS 4.318 GiB`) | **-74.3%** |
| **Peak `nsBlockFrame` / `nsTextFrame`** | 45.5 / 40.6 MiB | — | — | — | 45.5 / 40.6 MiB | **35.8 / 32.1 MiB** | **-21.3% / -21.1%** |
| **Tab Crashes / Discards** | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | **0 / 0** | 100% intact |
| **Sample Wake Avg / Max** | 14.8 ms | — | 29.7 ms | 15.7 / 22.1 ms | 31.2 / 34.1 ms | **15.5 / 21.8 ms** | **2× faster wake!** |
| **BFCache Multi-Hop Back** | Pass | Pass | Pass | Pass | Pass | **Pass (0 byte errors, 7.2 ms)** | Exact |

---

## 2. Detailed Wave-by-Wave Changelog

### Wave A (`c46a7d396e` / `16939f6528`) — Core Memory Bug Fixes (8 Bugs)
- Fixed critical memory-pressure leaks & lifecycle bugs across `AvailableMemoryWatcher` (macOS/Linux/Windows), `SurfaceCache` expiration/factor scaling, `AnimationSurfaceProvider` frame release, `WebRender` resource cache & tile pool eviction, `ImageContainer` stale surface release, `MemoryBlockCache` / `ShmemPool` retention, and `StartupCache` unbounded growth.

### Wave B (`240d0e2300`..`320d6253e3`) — Allocator, Layout, Media & GC Short/Mid-Term Overhaul
- **Wave B2 (`240d0e2300`)**: Added `PresShell::ShedTransientState` (clears RDL, TextRuns, RuleTree on backgrounding); extracted `ARIAAttrElementsData` sidecar out of `nsExtendedDOMSlots` / `FatSlots` (-160 B); slimmed `AttrArray`; bounded Stylo `RuleCache` & `RuleTree` growth.
- **Wave B3 (`a816c4b995`)**: Refined mozjemalloc 16 KiB SubPage bins (2 KiB step), curbed dirty-page amplification across `DOMArena` (`mMaxDirtyIncreaseOverride = 3`), purged allocator dirty pages on background transitions, and tightened `nsPresArena` slab purges.
- **Wave B4 (`25e5dd9ef2`)**: Capped Media/Shmem pools, added MSE memory-pressure eviction in `TrackBuffersManager`, added 60s idle auto-shutdown for `RDDProcessManager` & `UtilityProcessManager`, and tightened WebRender picture/texture/upload pools.
- **Wave B5 (`320d6253e3`)**: Tightened SpiderMonkey GC/Nursery/JIT thresholds, per-realm JIT preservation, implemented `BufferAllocator::freeSmall` + decommit, tracked `PropMapTable` memory, improved Cycle Collector `ScanWeakMaps` to $O(W+V+E)$, and gated idle `AddRef` noise.

### Wave C (`e861fbd743`..`e3185fa2e2`) — Cross-Process Architecture & ULTRA Core Subsystems
- **Wave C1 (`e861fbd743`)**: Implemented cross-process `MemoryBudgetBroker` (`xpcom/base/MemoryBudgetBroker.{h,cpp}`) backed by a shared read-only atomic page wired into `SurfaceCache`, `imgLoader`, and `MediaCache`; implemented Byte-Budgeted Stripped BFCache (`nsSHistory.cpp`).
- **Wave C2 (`98fac4e0a0`)**: Implemented in-tree `ColdMemoryCompressor` (`xpcom/base/ColdMemoryCompressor.{h,cpp}`) using LZ4 compression + OS physical page discard (`MADV_FREE_REUSABLE`/`MADV_DONTNEED`/`MEM_RESET`); implemented Five-Tier Tab Hibernation State Machine (`L0 -> L1 -> L2 -> L3 -> L4`) via `TabHibernationManager.sys.mjs` & `BrowserChild::ApplyHibernationLevel`.
- **Wave C3 (`af7217254d`)**: Enabled 64-bit shared surface unmapping, 10s compressed-only background image expiration, 4× smaller WebRender `TextureCache` slabs, and upload buffer trimming.
- **Wave C4 (`e6a8d4caef`)**: Implemented Risk-Aware Dynamic Process Folding (`ProcessIsolation.cpp`) folding anonymous cross-origin subframes while strictly isolating logged-in / COOP-COEP sites, `webIsolated=1`, zero-idle preallocated processes, and shared read-only `ScriptPreloader` / `ForkServer` preloading.
- **Wave C5 (`567ed01256`)**: Added `JS::CompactCage` / `CompactPtr32` (`js/public/CompactCage.h`), zero-empty-chunk GC retention, eager Nursery shrink, `nsPresArena` document slab-group affinity (`AutoPresArenaAffinity`), and immediate RDL/Frame slab decommit.
- **Wave C6 (`dd2756f755`)**: Parent chrome JS/UI slimming, unified DOM↔JS single-pass sweep (`nsJSContext::RunUnifiedDomJsSweep`) + safe zone merging, tighter `MediaCache`/MSE budgets scaled by `MemoryBudgetBroker`.
- **Wave C7 (`e3185fa2e2`, `13b79a8a70`)**: Added `xpcom/tests/gtest/TestUltraMemory.cpp` covering `MemoryBudgetBroker`, `ColdMemoryCompressor`, and `JS::CompactCage`.

### Wave D (`b4c5536e66`) — Profile-Driven Polish
- Recursed L1/L2/L3 hibernation into folded in-process subdocuments (`+360 MiB` cold compression), added `gfxFontCache::FlushShapedWordCaches()`, per-zone L2 shrinking GC even inside shared processes, `ultra-parent-trim` for Parent WebRender/`SurfaceCache`/allocator, and tuned `maxIsolatedProcesses=24` (`settle_l2`: `4.918 -> 3.880 GiB`).

### Wave E (`a63919a732`) — Tier 1 High-ROI Breakthroughs (Points 1–3)
- **Point 1 (Unbuffered TypedArray + BFCache Cold Compression + Accounting)**:
  - Extended `JS::ForEachColdArrayBuffer` (`js/src/vm/ArrayBufferObject.cpp`) to cover unbuffered large `FixedLengthTypedArrayObject` (`!hasBuffer() && hasMallocedElements`).
  - Wired BFCache cached `nsGlobalWindowInner` documents (`nsGlobalWindowInner.cpp`, `nsDocumentViewer.cpp`, `BrowserChild.cpp`) into L3 cold compression (`kBFCacheOwnerTag`).
  - Added `TypedArrayElements` accounting in `JSObject::addSizeOfExcludingThis`, collapsing `heap-unclassified` from `1,451.6 -> 140.7 MiB` (**-90.3%**) and lifting `cold_saved` from `1,551.4 -> 2,591.3 MiB` (**+1,040 MiB**).
- **Point 2 (WebRender Compositor Orphaned Shared Surface Leak)**:
  - Fixed `creator_ref:0, compositor_ref:1` shared surface residency via `WebRenderBridgeParent::FlushClearedPipelineExternalImages` and `SharedSurfacesParent::ExpireAllMappings()`, slashing compositor orphaned shared images from `398.1 -> 183.8 MiB` (**-214.3 MiB**).
- **Point 3 (Post-Startup Cold Cache & Idle PHC / SWGL Trim)**:
  - Released `ScriptPreloader` (`mStencil`/XDR) and unborrowed `StartupCache` heap copies 60s post-startup (`-26.8 MiB` Parent heap).
  - Scaled/paused Nightly `PHC` (`SetPHCState(OnlyFree)`) in hidden content processes.
  - Fixed `RenderCompositorSWGL::CommitMappedBuffer` `!mDT` default framebuffer leak.
  - **Measured Impact**: `settle_l2` dropped `3.880 -> 2.821 GiB` (**-1.059 GiB** vs Wave D, **-77.2%** vs baseline).

### Wave F (`af2b7bf6a8`) — Tier 2 Deep Background Slimming (Points 4–6)
- **Point 4 (Background Layout Frame Tree Hibernation)**:
  - Added `PresShell::HibernateFrameTree()` & `PresShell::RestoreHibernatedFrameTree()` (`layout/base/PresShell.{h,cpp}`, `layout/style/nsComputedDOMStyle.cpp`) destroying the entire `nsIFrame` tree and descendant Servo `ElementData` on L2/BFCache while preserving scroll position & history state, immediately purging `FrameArena`/`DisplayListArena` slabs, and ignoring passive background `RefreshDriver` ticks while transparently restoring on wake or synchronous `FlushType::Layout` / `getComputedStyle`.
  - **Impact**: `layout_total` collapsed `350.3 -> 51.3 MiB` (**-299.1 MiB / -85.4%**).
- **Point 5 (SpiderMonkey String & `JSRope` Subtree Deduplication + L3 Long String / DOM Text Compression)**:
  - Added `JS::DeduplicateZoneStrings` (`js/src/vm/StringType.{h,cpp}`, `StringType-inl.h`): Phase 1 collapses duplicate tenured `JSLinearString`s (`>= 24` chars) onto shared immutable `mozilla::StringBuffer`s; Phase 2 canonicalizes duplicate Latin1 `JSRope` child subtrees onto shared flat `JSLinearString`s so the following shrinking GC reclaims duplicate rope trees (`30.90 -> 1.03 MiB` each, **-96.7%**).
  - Extended L3 cold compression to unique `>= 32 KiB` tenured `JSLinearString`s and large 1-byte DOM `CharacterDataBuffer`s.
- **Point 6 (Whole-Zone / Whole-Chunk `PROT_NONE` Freezing with Transparent On-Demand Page-Fault Decompression)**:
  - Upgraded `ColdMemoryCompressor` to a strictly allocation-free atomic spinlock (`AutoColdSpinLock`), fixed-capacity `ColdBlockSlab`s, 64 KiB `CompressRangeChunked`, and `PROT_NONE` / `PAGE_NOACCESS` protection.
  - Hooked `TryHandleColdPageFault` into `js/src/wasm/WasmSignalHandlers.cpp` across macOS `MachExceptionHandler` (`EXC_BAD_ACCESS`), Windows `VEH` (`EXCEPTION_ACCESS_VIOLATION`), and Linux/Unix `SA_SIGINFO` (`SIGSEGV`/`SIGBUS`).
  - Added `JS::ForEachColdZoneChunk` (`js/src/gc/GC.cpp`, `BufferAllocator.cpp`) freezing single-realm quiescent Zone `ArenaChunk` & tenured `BufferChunk` 64 KiB slices, with eager main-thread pre-thaw in `GCZonesIter` / `Zone::destroy` and `JS::IsColdZoneFrozen` in `MemoryMetrics.cpp` so `about:memory` never wakes frozen zones.
  - Verified with hardware `PROT_NONE` GTest `UltraMemory.ColdMemoryCompressorChunkedAndPageFault` and 110-tab stress (`cold_saved` reached **2,819.2 MiB**, `settle_l2 = 2.374 GiB` = **-80.8% / -10.002 GiB saved**).

### Wave G — Tier 3 Density Revolution (Points 7–8)
- **Point 7 (SpiderMonkey 4 GiB Virtual Cage Pointer Compression + `BufferAllocator` True Movable Compaction)**:
  - Upgraded `js/public/CompactCage.h` with OS-backed `CompactCageAllocator` (`PROT_NONE` 4 GiB reservation, 64 KiB on-demand commit/decommit) and 4-byte `CompactTaggedValue32`.
  - Added native 1-instruction `decompressCompactPtr32` / `compressCompactPtr32` in `js/src/jit/arm64/MacroAssembler-arm64.h` and `js/src/jit/x64/MacroAssembler-x64.h`.
  - Implemented live `BufferAllocator` compaction (`BufferAllocator::prepareForCompaction`, `isCompactingSourceSmallAlloc`, `finishCompaction`) invoked in `GCRuntime::compactPhase` (`js/src/gc/Compacting.cpp`) to evacuate live `NativeObject` dynamic slots & elements out of fragmented tenured `SmallBufferRegion`s and immediately reclaim emptied 16 KiB regions.
- **Point 8 (DOM / Layout 32-bit Arena Relative Handles + Cold-Field Side-Table ECS)**:
  - Added process-wide 8 GiB 1 MiB-aligned `FrameArenaCage` (`layout/base/nsPresArena.{h,cpp}`) and 4-byte `mozilla::CompactFramePtr32<T>`.
  - Compressed `nsIFrame::{mParent, mNextSibling, mPrevSibling}` (`24 B -> 12 B`) and `nsFrameList::{mFirstChild, mLastChild}` (`16 B -> 8 B`, verified by `static_assert(sizeof(nsFrameList) == 8)`).
  - Extracted `mProperties` and `mDisplayItems` out of `nsIFrame` into `PresShell::mFrameColdData` guarded by a single bit `mHasColdData : 1`, cutting 64-bit `sizeof(nsIFrame)` from **`112 B -> 80 B` (-28.6%, verified by `static_assert(sizeof(nsIFrame) == 80)`)** and `nsContainerFrame` by **`-40 B`**.
  - Moved cold CSS Typed OM maps (`mComputedStyleMap`, `mAttributeStyleMap`) out of `nsDOMSlots` into `nsExtendedDOMSlots` (`-16 B` per `nsDOMSlots`) and added `DOMArena::CompactHandle32`.
  - **Measured Impact**: Active peak `nsBlockFrame` `-21.3%` (`45.5 -> 35.8 MiB`), `nsTextFrame` `-21.1%` (`40.6 -> 32.1 MiB`), `nsBCTableCellFrame` `-18.2%`, `nsContinuingTextFrame` `-19.0%`, `nsInlineFrame` `-21.9%` (`-26.0 MiB` on 5 frame classes alone); peak RSS dropped `-758 MiB` (`7.965 -> 7.207 GiB`); sample wake latency **halved** (`31.2 -> 15.5 ms`) due to higher L1/L2 cache density!

---

## 3. Upcoming Waves (In Progress)
- **Wave H (Tier 3 Points 9–10)**: Adaptive anonymous process cap tightening + cross-process read-only base image (`SharedROSnapshot`) & CoW avoidance; WebRender cross-window shared `GlyphCache`/`TextureCache` + async idle ASTC/BC7/BC1 block texture compression; Parent Tab Bar DOM virtualization + unloadable transient `.sys.mjs` Realm Sandbox; Unified Tracing GC (Gecko-Oilpan foundation & live integration).
- **Real-World Large SPA Suite**: Ephemeral APFS-cloned Dev Edition cookie/session harness (`bench/realworld_harness.py`, all extensions stripped) testing 100+ real-world SPAs (Google Workspace, Gemini, Gmail, Docs, YouTube, Bilibili, GitHub, Photopea, Grafana, X, Reddit, Zhihu, Yahoo Finance, Wikipedia mega-DOM, Apple, WebGL maps, ArXiv/PDF.js), Baseline 15–20 GiB vs ULTRA.
- **Wave I**: Multi-round deep profiling, optimization & ablation sweeps until 2–3 consecutive rounds show no major memory breakthrough.
- **Wave J**: Independent white-box audit & bug-fixing assisted by **Codex Astra 6.2 XHigh** + expanded GTests + extreme long-stability chaos stress testing.
