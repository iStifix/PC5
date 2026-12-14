# PS5 rendering and persistent caches

## Failure evidence

Three captures from the previous driver show an issued graphics submission whose start timestamp was visible. Its bottom-of-pipe timestamp never appeared during ten seconds of waiting. Two captures showed the previous render release value while the next parser wait was pending. In the third the last observed checkpoint was a draw sample. None reported a direct-memory allocation failure during the stall. These observations localize a failure to in-flight graphics work. They cannot identify the offending primitive, shader, or packet. The driver still requires an actual hardware completion before retiring resources.

The application also reported failures opening its shader and pipeline databases. Each data file remained at 8 KiB. This is a separate issue from the GPU timeout. The Windows implementation in [LMDB](https://github.com/LMDB/lmdb/blob/mdb.master/libraries/liblmdb/mdb.c) creates a writable reserved section with an initial size derived from the file. Its read-only view can exceed the initial size. It commits new pages incrementally, with data written through the file handle. The previous Wine client rejected oversized views and the server discarded the file's reservation flag. Wine translates that size error to access denied.

## Implementation

* Wine carries the original reserve and write permissions through section creation. The PS5 adapter keeps the file open by descriptor, uses shared mappings and maintains a fixed table of 2,048 host pages of 16 KiB each. A miss checks up to eight slots. No heap allocation is needed in the page fault path. Explicit writes and mapped reads share the kernel's file pages. A view still needs a descriptor and a small bookkeeping allocation when created. Four adjacent 4 KiB Windows pages share one host protection unit.
* The separate immutable-file pager keeps a ring of resident blocks and a free list. It increases the 384 MiB budget in 8 MiB increments after repeated refaults with at least 2,056 MiB free, up to 512 MiB. Below 1,536 MiB of free direct memory it gradually returns borrowed capacity. The thresholds are engineering choices to validate on hardware. The use of refaults as a reuse signal follows the analysis in [Jiang, Chen and Zhang, CLOCK-Pro, USENIX 2005](https://www.usenix.org/legacy/publications/library/proceedings/usenix05/tech/general/full_papers/jiang/jiang_html/index.html).
* [MihawkOS cache setup](https://github.com/mihawk-99/PS5_MihawkOS/blob/d95a9e7a224e0ea1bd75070cecbcf6b751a56491/src/pw_shader_cache.c) distinguishes native POSIX paths from Windows DLL paths. PC5 keeps its existing RADV path and assigns the variables consumed by the pinned DLLs, DXVK_STATE_CACHE_PATH and VKD3D_SHADER_CACHE_PATH. Explicit game environment overrides win. One inaccessible directory does not prevent use of the others.
* Mesa's exclusive database remembers absent parts, coalesces recency updates, validates the index against the data file at open and retains a structurally valid prefix after an interrupted append. Payload CRC checks remain on read. The serializer transfers ownership of its buffer to the worker and writes compressed bytes directly into the final record. Mesa's build ID changes with the driver revision. Expect cold shader compilations after a driver update.
* The PS5 winsys retains its GFX10.3 instruction target. It takes the zero-output NGG restriction, zero-sized index fetch and four-sample depth/stencil restrictions from Mesa's GC 10.1.3 model. The [Mesa 26.3 culling change](https://github.com/chaotic-cx/mesa-mirror/blob/mesa-26.3.0/src/amd/common/nir/ac_nir_lower_ngg.c#L873-L889) uses an LDS atomic OR for primitives accepting the same vertex. PC5 selects it via the geometry restriction because the shader ISA alone does not identify the console's fixed-function blocks. Applicability to the observed hangs remains a hardware hypothesis. See also [AMD's description of NGG export and allocation](https://gpuopen.com/learn/mesh_shaders/mesh_shaders-optimization_and_best_practices/).
* Completed sequences avoid redundant marker reads. New waits spin briefly then back off within the remaining deadline. Multi-line writeback uses Mesa's CPU feature dispatch, including CLFLUSHOPT where supported. Both ordering fences remain. Resolution, shader precision, rendering options and the ten-second loss watchdog are unchanged.

## Follow-up after R7

On the next launches the two LMDB environments opened with 100 GiB maximum sizes. The shader database was reopened at 2.5 MiB and later 2.6 MiB. The pipeline environment still reported only 4 KiB of contents. A successful open alone does not establish reuse of pipeline binaries.

Two guest exceptions occurred during scene loading. One was a near-null read. Another was a write into the 2 GiB tail left by rounding two 100 GiB views up to 101 GiB each. The old high-area allocator could publish that tail to ordinary allocations even though the virtual-only area had no kernel backing and extended into RADV's arena. R8 keeps ordinary growth below 256 GiB, leaves the 256–512 GiB interval to RADV, and places large virtual-only ranges above it at host-page granularity. This prevents that overlap. The exception records cannot establish which component last mapped an individual page.

The later GPU hang reproduced after loading completed. At the stalled release the geometry engine and primitive assembly were idle, with pixel interpolation, rasterization, shader export and color processing busy. The application reported TransferFlush after the driver's initial timeout. The recorded command processor marker did not prove the preceding draw had completed.

R8 initializes the winsys SPI mask to the same unrestricted value as Mesa's ordinary hardware query. Previously, the custom initializer left a zero mask for the final AND in ac_apply_cu_en. A separate geometry scheduling trait uses the GFX10 late-allocation cap of 64 wave64 equivalents and reserves CU2 and CU3 for pixel progress. The GFX10.3 ISA remains selected. Register tests verify the generated field values, the scratch and low-CU cases, and the unchanged non-hybrid paths. Whether these changes prevent the hang requires console validation.

Wine also fills PrivateUsage for both pointer widths when the extended process memory counters fit. VirtualSize still includes reservations. PagefileUsage and WorkingSetSize account for backing independently.

## Follow-up after R8

The next two reports contain unhandled CPU read faults about 0.65 and 1.99 seconds after scene selection. Neither reached the end of loading. Both reservations were exactly 100 GiB, and the application reopened its shader database at 6.4 MiB. The earlier GPU timeout occurs later in gameplay. The new reports cannot establish whether the scheduling change prevented it.

R9 keeps the R8 graphics driver and changes the native Wine memory subsystem. A reset can discard only the full 16 KiB pages entirely inside the Windows range. Decommit prepares both partial edges before zeroing any guest bytes, and checks the interior remap before marking pages uncommitted. The immutable pager bounds every refill to the file payload, zeroes padding-only blocks and verifies subsecond file modification times on reopen. Private process commitment excludes shared sections. The first eight sampled VM counter reports provide the values used by Wine. Compare those with the application's own accounting.

The page model covers 272 reset and decommit intervals and injected remap and protection failures. The pager tests cover an EOF in the preceding block, a same-second file change and stale descriptor rejection. The observed bad pointers have not been traced to a specific writer. These tests establish the memory contracts but cannot prove that loading and gameplay now succeed.

## R9 GPU timeout and R10 changes

The scene loaded on R9. About 262 seconds later, submission 43334 reached checkpoint 572 in stream 4. The event 20 render release following indexed draws had not advanced from 3370000 to 3370001 at either one or ten seconds. The two subsequent events were 41 and 60 packets apart, matching R7. There were no missing earlier markers. The last direct memory sample showed 2662 MiB free. Shader database counters were unchanged immediately before the stall. This identifies a repeated sequence, without establishing which draw or instruction failed.

R10 adapts [Mihawk's buffer lifetime rule](https://github.com/mihawk-99/PS5_Mesa/commit/f5610fe27090acd2509e5ce807140676f0b04473) using an intrusive FIFO on the process queue. Existing BOs own their links until a real hardware marker permits release. The physical byte count includes pending frees. Imported buffers stay caller-owned. A failed allocation can wait for one snapshot of pending memory and retry once. Device loss cannot authorize reuse.

The compiler uses separate instruction encoding and dependency profiles. PS5 keeps GFX10.3 encodings and selects the GFX10.1 dependency rules used for GFX1013 in [LLVM](https://github.com/llvm/llvm-project/blob/main/llvm/lib/Target/AMDGPU/GCNFeatures.td). This is a hardware hypothesis. It changes the shader cache key. An unused fragment output is rejected before reading the packed color type. [Mihawk's pipeline cache fix](https://github.com/mihawk-99/PS5_Mesa/commit/7bd4aac55d8c235626028b08b2c76509098f2be7) is extended with record size, stage and ownership checks.

The existing optional checkpoint walk snapshots nine register fields with a validity mask into a fixed 1.75 MiB of extra host storage at initialization. A timeout can report the last unconditional draw before a pending release. No additional GPU packets are inserted for this snapshot. A zero value is meaningful only when its validity bit is set. Checkpoints remain observations of command processor progress.

## R10 map transitions and R11 reuse

A 200-second capture contained 1,332 samples of driver counters. While the map remained open for 147 seconds, the driver created 24 buffer objects. Across 17.925 seconds of rapid scene changes it created 6,376. In one 1.278-second interval the object counter advanced by 480, every queue sample showed zero pending submissions, and the submitted sequence and GPU busy time stayed constant. No changes to the disk shader counters occurred during the switch series. The HUD log rotated during the capture and lacks about nine seconds of samples. These measurements identify an allocation burst but do not time individual allocation calls.

R11 stores completed, eligible buffers in exact page-count bins through 1 MiB. A hit keeps the physical pages and virtual address, clears the object metadata, assigns a fresh ID, and applies the original initialization rules. The process-wide queue owns the idle list. A 96 MiB cap leaves one third available for single-page objects. Below 1 GiB of available contiguous memory, or on allocation pressure, cached mappings can be released. Sparse ranges, imported host pointers, fixed/replay addresses and shader-window allocations follow their existing paths. The 4,800-create repeated host workload used 800 backing allocations across six cycles, including a retirement check before each reuse.

For immutable file views, Wine now tracks how many blocks have been evicted between an eviction and a subsequent refault. With enough short-distance reuse and direct memory headroom, the pager may grow from its earlier 512 MiB limit to 640 MiB, in 8 MiB increments. A full scan of a 560 MiB synthetic working set repeated four times needed 2,464 fills compared with 8,960 in the prior implementation. These counts are from a host workload. Measure frame times separately on the console, with the same checkpoint configuration for both builds.

## R11 scene changes and R12 window memory

The R11 capture contained 2,098 driver samples and 18 changes to the map scene, each followed by a return. The median interval between the two scene markers was 2.766 s. The markers do not measure input-to-display latency. During 178.38 s of switching, the driver created 46,149 BOs. Intervals with no new submission, no increase in GPU busy time and an empty queue at both samples totalled 50.34 s. The worst gap between displayed frames was 3.298 s. In the following 121.39 s of stable gameplay the largest gap was 36.43 ms.

One 2.29 s interval included 652 new BO IDs, zero submissions, no pool lookups and a net increase of exactly 652 hardware pages. R11 did not record individual flags. RADV command uploads request 16 KiB with a 4 KiB alignment and a 32-bit shader address. Such requests bypassed all R11 bins.

R12 follows the [Vulkan memory allocation guidance](https://docs.vulkan.org/guide/latest/memory_allocation.html) and the pressure-sensitive object caching in [Bonwick, USENIX 1994](https://www.usenix.org/conference/usenix-summer-1994-technical-conference/slab-allocator-object-caching-kernel). Private, single-page uploads and descriptors share a mapping in the shader address window. A 64-bit bitmap tracks free pages per mapping. A second level selects partially used blocks first. A page becomes free only when its retirement sequence completes. Required zeroing and CPU cache flushes still run. A full block consumes 1 MiB, allocated on demand with a 64-block limit. Up to 16 idle blocks share the original 96 MiB cache budget. Allocation failure, excess alignment and special mappings keep the dedicated allocation path. The host fixture uses 11 mappings for six bursts of 652 allocations and one extra in-flight probe per burst.

The existing one-second HUD record carries optional cumulative counters. `tools/pc5-perf.py` computes `bo_created_delta`, `win_pages_delta`, `win_maps_delta`, `win_fallback_delta`, `win_other_delta` and `submits_delta`. Compare page grants with successful new block mappings, then compare frame gaps at similar creation counts and sample durations. Fallbacks count eligible requests sent to the ordinary path. Other window requests include larger buffers, over-aligned allocations and replay requests. Samples are independent atomic reads, so counts can cross a sample boundary. No PM4 checkpoints are required.

## R12 Wine correctness

The repeated guest read at 0x130 during character loading has no confirmed cause. Separate host regressions reproduced a reset racing a pending signal transfer, tagged event handles missing local state and a wrapping semaphore limit check. Wine now transfers a pending signal before publishing the change of ownership. Private fixed mappings of direct-memory sections also used to alias the shared pages. They now take an eager private copy, which can cost memory and time proportional to the mapped range. Shared views continue to alias the original physical pages.

## R12 hardware observations and R13 changes

The first R12 visit to camp completed in 23.646 s. Both application databases opened. The following captures differ in duration, scene count and cache activity. A scene marker identifies an engine transition and does not timestamp the user's input or the first complete map frame.

| Measurement | R11 | R12 |
| --- | ---: | ---: |
| Map entries | 18 | 29 |
| Median time between scene markers | 2.7665 s | 1.878 s |
| Maximum interval between frames | 3298.072 ms | 1329.725 ms |
| HUD reports at 0 or 1 FPS | 31 of 174 | 17 of 238 |
| Frames over 50 ms | 264 | 613 |
| File cache reads | 4653 | 67168 |

The R12 counter reached 64 mappings before the first transition. During the series 56,066 of 64,812 eligible window requests took the dedicated allocation path. All 17 HUD intervals at 0 or 1 FPS recorded zero slab grants. R13 uses intrusive lists for partial and idle blocks. Full blocks remain owned by their pages until retirement. The idle list can hold up to one third of the existing cache budget, at most 32 MiB. With 4,096 live pages, the host fixture mapped 40 more blocks for eight bursts of 2,112 requests, with zero dedicated allocations. The fixture measures allocation counts only.

The later R12 crash was an in-page error. The same thread reported too many open files 87 microseconds before Wine reported the exception. The exception log lacks the failing system call's errno. The fixed-size pager ring could fail an open when its next slot was empty even if other slots held idle files. R13 reclaims idle descriptors on EMFILE or ENFILE, inspecting at most one ring. Views of one immutable archive transfer ownership of an already open descriptor under the VM lock. Positional reads use each view's own offset. Device, inode, length and modification time checks remain in place. The pressure test checks data at multiple offsets, genuine exhaustion and successful recovery once a descriptor is available.

## File slots and shader cache ownership

After the read-only files in Wine became reclaimable, the R15 log still recorded EMFILE with 16 open server descriptors and 10 pins. The console had 50 application cache parts and 8 built-in shader parts. Each part could occupy four kernel opens, two working streams and two lock files. R16 ties the locks to the two working streams. Before compaction it prepares replacement streams on duplicate descriptors so the lock remains held across the stdio refresh. No file is reopened by path to reacquire a lock. The host test with all 58 parts and a 128-descriptor limit measured 119 descriptors including standard streams on both the initial pass and reopen.

## Reading a trace

Use `bash tools/build.sh pair` to produce `PPSA11018-Debug.zip` and `PPSA11018-Release.zip` with matching SHA-256 files. Both use optimized builds. Debug defaults to GPU checkpoints every 16 eligible packets. Release omits checkpoint activation and the periodic frame, submit and pager reports. The on-screen FPS display and failure reporting remain available. The two variants have different overhead and may warm different shader caches.

Run `python3 tools/pc5-perf.py session.log --csv seconds.csv` or pass a PC5 report ZIP. Each input starts its own counter history. A blank delta is an absent counter, the initial reading or a reset. Use the interval column for each group. Counters reported in the same whole second can cover different time ranges.

For a short startup log, compare the requested Direct system calls setting with the SUD result that Wine recorded. A nonzero return code means activation failed. Some games still run in that state. The highest reported `shown` and `vk_shown` counters show how far drawing progressed at the recorded samples. Missing counters remain unknown. These observations appear only in the summary and leave the CSV time origin unchanged.

* `submit_deps_us_delta` covers waiting for prerequisite submissions. `submit_lock_us_delta` covers the queue mutex. `submit_plan_us_delta` includes ring configuration, sizing and checkpoint planning. `submit_claim_us_delta` covers buffer reservation, completed work and any wait to reuse ring space. `submit_assemble_us_delta` includes command assembly, stamps and audit data. `submit_agc_us_delta` covers the platform submit calls. Only successful, nonempty submissions contribute.
* `submit_gap_us` is the maximum gap from the end of one platform submission to the start of the next, sampled when the next submission succeeds. The GPU can execute earlier work during that gap. Compare it with GPU busy time and the flip interval. The gap can overlap the other counters.
* `pager_open_us_delta` includes descriptor lookup, reopening and validation. `pager_prepare_us_delta` includes eviction, memory allocation and writable mapping. `pager_read_us_delta` covers the read loop. `pager_publish_us_delta` covers tail clearing, remapping read-only and installing the page. The byte count is the amount returned by pread. It does not measure physical SSD traffic. Initial block loads are included, and the older fault timer overlaps these stages. Never add it to the stage totals.
* `backing_us_delta` and `clear_us_delta` measure host work for buffer creation and initialization. Thread totals can overlap. Use the same build and repeat comparable cold and warm scenes before interpreting changes.

## Validation

The Linux host suite exercises the production database and queue logic, plus file-backed aliases, sparse commits, failure paths, and page eviction. The database workload measured 50,000 versus zero stat calls for 1,000 repeated misses across 50 absent parts. For 512 hits the number of index fwrite calls including close fell from 512 to four. The warmed pager reused 92 full blocks without physical allocations or releases. These are operation counts on the host.

For hardware validation, compare the same scene and camera under the same display and diagnostic settings. Use the monotonic timestamp for the end of loading and exclude the first partial second. Record the last full second before the first stalled submission separately from the subsequent timeout. Count GPU losses even if they occur outside the frame sample. Include both cold and warm launches and repeated inventory transitions. Compare mean and fifth-percentile one-second FPS, the fraction at 60 FPS, worst flip, flips over 50 ms per minute, CPU time, GPU busy fraction and refaults.

With RADV_PS5_CHECKPOINTS enabled, `python3 tools/pc5-perf.py session.log --csv seconds.csv` reports deltas of successful decoded disk reads, misses, accepted writes and rejected writes (including duplicates). This covers RADV's application and built-in databases across devices. It does not measure an application's own database. Verify the latter independently on restart. Checkpoint tracing incurs extra CPU and GPU work and should be identical on both sides of a comparison.
