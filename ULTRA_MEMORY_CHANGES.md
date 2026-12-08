# Firefox ULTRA Memory Version — Architecture & Changelog

> **Base Upstream Commit**: `87cba2bc55` (tagged `baseline-87cba2bc55`)
> **Repository**: `https://github.com/ZHDI-1/firefox` (`main` branch)
> **Goal**: Radically reduce multi-tab memory footprint (targeting 80%–90%+ idle reduction and 50%+ peak reduction on 100+ tab workloads, both synthetic stress suites and real-world heavyweight SPAs) while maintaining **zero tab discards**, **zero crashes**, **byte-exact state integrity**, and **~15–35 ms transparent wake latency**.

---

## 1. End-to-End 110-Tab Synthetic Stress Progression (macOS ARM64, Kernel `phys_footprint`)

All runs use a fresh temporary profile (`--no-remote -profile <tmp>`, all extensions disabled) and identical 110 diverse multi-origin Fission tabs (SPA, Gallery, Long Docs, Compute/WASM, Multi-Iframe Portal, 3-Hop BFCache, Media).

| Stage / Metric | Stock Baseline (`87cba2bc55`) | Wave C (`ultra_110`) | Wave D (`ultra_110_v2`) | Wave E (`ultra_110_v3`) | Wave F (`ultra_110_v4b`) | Wave G (`ultra_110_v5`) | Wave H (`ultra_110_v6`) | Delta vs Baseline |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Process Count** | 186 | 41 | 32 | 32 | 30 | 30–32 | **20 (18 min)** | **-89.2%** |
| **Startup (`phys`)** | 0.318 GiB | 0.273 GiB | 0.271 GiB | 0.272 GiB | 0.273 GiB | 0.271 GiB | **0.270 GiB** | **-15.1%** |
| **Peak Loaded (`phys`)** | 12.653 GiB | 6.535 GiB | 5.967 GiB | 5.737 GiB | 5.609 GiB | 5.700 GiB | **5.353 GiB** (`RSS 6.907 GiB`) | **-57.7% (-7.30 GiB)** |
| **Settle L1 20s (`phys`)** | 12.534 GiB | 6.329 GiB | 5.650 GiB | 5.328 GiB | 5.153 GiB | 5.271 GiB | **5.016 GiB** (`RSS 6.618 GiB`) | **-60.0% (-7.52 GiB)** |
| **Settle L2/L3 65s (`phys`)** | 12.376 GiB | 4.918 GiB | 3.880 GiB | 2.821 GiB | 2.374 GiB | 2.424 GiB | **2.323 GiB** (`RSS 4.006 GiB`) | **-81.2% (-10.05 GiB)** |
| **After Minimize (`phys`)** | 8.482 GiB | 4.303 GiB | 3.370 GiB | 2.382 GiB | 2.149 GiB | 2.177 GiB | **1.921 GiB** (`RSS 3.553 GiB`) | **-77.4% (-6.56 GiB)** |
| **Peak `nsBlockFrame` / `nsTextFrame`** | 45.5 / 40.6 MiB | — | — | — | 45.5 / 40.6 MiB | 35.8 / 32.1 MiB | **35.8 / 32.1 MiB** (`L2 layout 22.2 MiB`) | **-21.3% / -21.1%** |
| **Tab Crashes / Discards** | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | 0 / 0 | **0 / 0** | 100% intact |
| **Sample Wake Avg / Max** | 14.8 / 17.3 ms | — | 29.7 ms | 15.7 / 22.1 ms | 31.2 / 34.1 ms | 15.5 / 21.8 ms | **15.9 / 20.6 ms** | Near-stock latency |
| **BFCache Multi-Hop Back** | Pass | Pass | Pass | Pass | Pass | Pass | **Pass (0 byte errors, 8.9 ms)** | Exact |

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

### Wave H — Tier 3 Process Density, Shared RO Image, GPU Block Compression, Parent Slimming & Unified Tracing GC (Points 9–10)
- **Point 9a (Adaptive Anonymous Process Isolation Tightening)**:
  - Tightened `fission.ultra.maxIsolatedProcesses` from `24 -> 10` (`modules/libpref/init/StaticPrefList.yaml`, `dom/ipc/ProcessIsolation.cpp`), dynamically stepping down to `8` when `MemoryBudgetBroker::GetPressureLevel() >= Elevated`, while strictly preserving full dedicated isolation for authenticated/high-value/COOP-COEP sites.
- **Point 9b (Cross-Process Sealed Read-Only Baseline Image — `SharedROSnapshot`)**:
  - Added `xpcom/base/SharedROSnapshot.{h,cpp}` producing a kernel-sealed read-only `FreezableHandle::Freeze()` (`PROT_READ`) snapshot with FNV-1a 64-bit checksums, zero refcount CoW false-sharing, and `explicit/shared-ro-snapshot` memory reporter, automatically distributed to every content process via `PContent::AttachSharedROSnapshot` (`dom/ipc/ContentParent.cpp`, `ContentChild.{h,cpp}`).
- **Point 10a (WebRender Cross-Window Cache Sharing & Hardware Block Texture Compression)**:
  - Coordinated global `ACTIVE_GLYPH_CACHES` and `ACTIVE_TEXTURE_CACHES` budgets across WebRender windows (`gfx/wr/webrender/src/glyph_cache.rs`, `texture_cache.rs`) so multi-window sessions share budget instead of multiplying GPU/unified-memory caches linearly.
  - Added `gfx/2d/BlockTextureCompressor.{h,cpp}` implementing fast BC1 (0.5 B/px, 8×) and BC3 (1.0 B/px, 4×) hardware block texture compression/decompression with >35 dB PSNR verification.
- **Point 10b (Parent Process Tab Bar Virtualization & Unloadable Module Sandbox)**:
  - Added automatic Tab Bar DOM virtualization (`content-visibility: auto; contain-intrinsic-size: auto 36px; contain: layout style paint;`) in `browser/themes/shared/tabbrowser/tabs.css` activated by `TabHibernationManager.sys.mjs` once `>= 24` tabs are open.
  - Added `toolkit/modules/UnloadableModuleSandbox.sys.mjs` enabling transient chrome feature realms (PDF/DevTools/Print/Screenshot) to load outside the immortal Shared JSM Global and automatically unload via `Cu.nukeSandbox()` after 60s idle during `_trimParentProcess()`.
- **Point 10c (Gecko-Oilpan Single-Pass Unified Tracing GC — `UnifiedDOMHeap`)**:
  - Added `xpcom/base/UnifiedDOMHeap.{h,cpp}` wired live into `CycleCollectedJSRuntime::TraceBlackJS` and `CycleCollectedJSRuntime::OnGC` (`JSGC_BEGIN` / `JSGC_END`) with full-mark gating (`mTracedThisGC`), cycle-safe aux tracing for minor GCs, and incremental-GC `AddRoot` write barriers — collecting unreachable cyclic graphs in ONE SpiderMonkey GC pass with zero refcounts, zero Gray-bit, and zero Cycle Collector runs.
- **Wave G Polish (`PresShell` Split Cold Tables)**:
  - Split `PresShell::mFrameColdData` (`layout/base/PresShell.{h,cpp}`, `layout/generic/nsIFrame.cpp`) into value-stored `mFrameDisplayItems` (0 per-frame malloc) + sparse `UniquePtr<FrameProperties>` `mFrameProperties`, reclaiming ~11 MiB of peak heap overhead while keeping pointer stability during `RemoveAllProperties()`.
- **Verification (`ultra_110_v6` + `verify_l3_integrity.py` + 36/36 GTests)**:
  - Process count dropped **`186 -> 20`** (**-89.2%**); `peak_loaded` dropped to **`5.353 GiB`** (**-57.7% / -7.30 GiB**); `settle_l2` dropped to **`2.323 GiB`** (**-81.2% / -10.05 GiB**, `cold_saved = 2,712.5 MiB`, `layout = 22.2 MiB`); **`after_minimize` broke the 2.0 GiB barrier at `1.921 GiB`** (**-77.4%** vs baseline, 0 crashes, 0 discards, wake avg `15.9 ms`).
  - `SharedROSnapshot` verified mapped across all 17 child processes; all 36/36 GTests (`Jemalloc.*`, `UltraMemory.*`, `PHC.*`) and L3 byte-integrity checks (`Compute 10.4ms`, `Portal+4 iframes 8.9ms`, `BFCache 8.9ms`, 0 byte errors) passed.

---

## 3. Upcoming Waves (In Progress)
- **Real-World Large SPA Suite**: Ephemeral APFS-cloned Dev Edition cookie/session harness (`bench/realworld_harness.py`, all extensions stripped) testing 70+ interactive real-world SPAs (Google Workspace, Gemini, Gmail, Docs, Sheets, Calendar, Maps, ChatGPT, YouTube, Bilibili, GitHub, Photopea, Grafana, Desmos, Excalidraw, X, Reddit, Xiaohongshu, Zhihu Explore, Yahoo Finance, Wikipedia mega-DOM, Apple, WebGL maps, ArXiv/PDF.js), Baseline 15–20 GiB vs ULTRA.
- **Wave I**: Multi-round deep profiling, optimization & ablation sweeps (across BOTH synthetic 110-tab AND real-world SPA suites) until 2–3 consecutive rounds show no major memory breakthrough.
- **Wave J**: Independent white-box audit & bug-fixing assisted by **Codex Astra 6.2 XHigh** + expanded GTests + extreme long-stability chaos stress testing.
