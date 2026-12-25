# REDGraph integration

[STATUS.md](../STATUS.md) tracks feature readiness and next steps. Paths under
`reports/` refer to the local experiment archive.

## Historical upstream base and pinning

Since collector 0.5.0, one package has included the collector and our REDGraph host
build. Collector 0.24.2 creates a D32S8 scratch buffer and a pool of pixel/NPC
entries that the GPU compares with scene depth to obtain an instance mask. It
retains the original VS/PS, the native mask, and its post-DLSS reprojection. This
stage used JSON28, mask API 6, and skinning API 9. Material coverage was partial,
with detailed PSO records for skips. The visible-NPC mask stage was accepted for
the PoC on 2026-11-09 after an in-game test.

`mod/third_party/REDGraph/UPSTREAM.json` is the authoritative dependency manifest.

- Upstream [dimkatet/REDGraph](https://github.com/dimkatet/REDGraph.git)
- Upstream version `0.6.0`
- Upstream commit `29b7799e434101d5d6341eec4a609093bdd76e2a`
- Integrated build `0.6.0+cvdc.24`
- Build identification ABI 2, instance-owner API 1, mask API **6**, and skinning API 7
- Shared RED4ext.SDK commit `671b27661ad58c3d86cd8b3d1760fdb227c47f28`

The sources are tracked directly in the repository. The import copied all 102
tracked files at the upstream pin and retained the MIT license, documentation,
and upstream materials. The combined build disables the upstream examples and
self-test plugins and omits them from the package. This stage added no Python
project. A clean CMake configuration fetches only the pinned RED4ext.SDK and uses
the in-tree REDGraph sources.

## Changes to Upstream — Revision cvdc.1

1. Added UPSTREAM.json manifesto.
2. include/rg_host.h and src/core/host.cpp: separate export `rg_cvdc_get_build(abi)`. Returns
   a record with a fixed C-system with size, ABI, build_id, commit, revision and version of
   the API masks. Rekord/napisy are read-only and live as long as the module. The rg_host or
   the V1 API used by other fashions has not been changed.
3. src/plugin.cpp: our build identification log.
4. CMakeLists.txt: copying license and manifesto next to DLL at a common build.

There were no changes to the hooks, proxy register, game shaders, limits or rendering. This is
a preparation of maintenance and distribution, not an instance mapping solution.

Collector checks a separate export, ABI, record size, exact build_id, commit, revision and API
version of masks before registering capture. Replacing the official host DLL or incompatible
release disables capture with the `Capture disabled: incompatible REDGraph build`
message. We do not guess the compatibility by filename or 0.6.0 number itself. `capture.json`
saves verified host identity. This checks the conformity of the declared contract, not
cryptographic DLL signature.

## Visual Studio and terminal

Open `mod/CyberpunkVisionDataCollector.slnx`. There are two projects:

- REDGraph.vcxproj — host sources from third_party/REDGraph;
- CyberpunkVisionDataCollector.vcxproj — collector, dependent on the REDGraph project.

Both projects delegate compilation to one CMake/Ninja Multi-Config in `mod/build/windows-x64`.
We do not generate additional salts in build/. Full build of Debug's solution builds both
DLLs; Release builds both and creates ZIP. Building the project itself REDGraph builds host
rather than full package. The main edition is built by a solo or target/preset Release
collector.

From **Developer PowerShell for VS, x64** terminal, in mod directory:

```powershell
cmake --preset windows-x64
cmake --build --preset debug
cmake --build --preset release
```

CMake is a common configuration. Targets: redgraph, CyberpunkVisionDataCollector, cvdc_build
(both DLL), cvdc_release (both DLL and ZIP). CPACK uses explicit rules install; it does not
archive any content of the build directory. cvdc_release run in Release configuration. Build
Debug is not a package for installation.

Results:

```text
mod/build/windows-x64/bin/
    CyberpunkVisionDataCollector-0.24.2.zip
    Release/
        red4ext/plugins/
            CyberpunkVisionDataCollector/
                CyberpunkVisionDataCollector.dll
                RED4ext.SDK.LICENSE.md
                REDGraph.API.LICENSE.md
            REDGraph/
                REDGraph.dll
                LICENSE
                UPSTREAM.json
```

Symbols and import libraries lie outside the Release tree. The compilation tools, examples,
self-test DLL, game data and local settings do not enter the ZIP. CET UI upstream is not
required by the collector and is not packaged at this stage; existing UI files and user
settings remain intact.

## Installation and verification

A RED4ext is required. You do not need to install REDGraph separately: the required host is
located in the same package as the collector.

With the closed game, install the entire ZIP via Vortex and perform the Deploy or extract its
contents into the game directory. Do not copy only the collector's DLL. In the process, one
REDGraph.dll can work: our package replaces the host in
`red4ext/plugins/REDGraph/REDGraph.dll`. If the official REDGraph is a separate modem in
Vortex, set the conflict of this file in favor of the collector's package. After turning it
off, restore the official host for the remaining mods if they need it. Do not install the
second host under the changed name or in the second directory.

The package does not contain REDGraph.ini and does not overwrite the existing settings. The
host itself can save the settings in the course of the upstream behavior. The public API
behavior does not replace the attempt to work with other mods.

After launch, we expect:

- log REDGraph: `CVDC host build=0.6.0+cvdc.9`, commit and `mask_api=6`;
- collector log: `REDGraph build verified: 0.6.0+cvdc.9`;
- after F8: `RGB/depth capture saved` and four markers GPUs;
- capture.json: 18 diagram, redgraph object with correct commit, 6 revision,
  instance_owner_api_version=1, mask_api_version=4 and runtime_identity_verified=true.

The location of the data still results from Windows LocalAppData. The installation of the game
or user data is not changed by build. New host must be checked in the game; export control and
compilation do not confirm the correct runtime.

## Update and maintenance

Do not change the upstream database on the occasion of another task. First, agree on the
change, compare the new commit with the fastened base and move only the consciously accepted
changes. Update the snapshot, manifest, description of the differences and version of
kolektora/paczki. The CVDC revision identifies the released changes to the host. The change of
the build-info record layout requires a new ABI; the API version of the masks will only
increase with actual implementation.

After the update, check both builds, exports, package content, version recognition and
capture in the game. When changing the renderer also masks and materials and other
host-dependent fashions. We do not add new automated tests without agreement. Remove your own
replaced ZIPs and remnants of the previous dependencies path; do not remove user captures
or unrelated local files.

## Verification of the prepared layout — 8 November 2026

Both projects were built in Debug and Release by the versioned MSBuild. After removing the old
downloaded dependency, the configuration and preset Release was re-established directly with
Developer PowerShell. The package was created automatically by CPack. It contains exactly two
DLL and four licencyjne/proweniencji files; the payload corresponds to the Release tree,
without PDB, INI, sample and test DLL.

Compared 102 snapshot files with a clean button checkout before removing it. The differences
apply only to the four files described above; an additional file is a manifest. The host DLL
has been loaded in a separate control process and the build-info export has been called: ABI 1
returns the correct build/commit/rewizja and mask_api=0 and the unknown ABI is discarded. The
RED4ext Main and the game have not been started. Exports of both DLL have been verified.

Two existing std::filesystem::u8path calls in the upstream code (shader_reload.cpp and
readback.cpp) generate C4996/STL4021 warnings in C++20; they have not been changed or hidden
warnings in this task. No automatic tests have been added. A package test in the game is still
required: host recognition, F8 and collaboration with used mods.

## Instance owners — review cvdc.2 / collector 0.6.0

### Implementing flow

1. During the existing setup/ctor proxy we save the kinned proxy binding → component → entity,
   with its own 64-bit owner_generation. A separate dynamic map does not depend on the filling
   of the 4096 slots of the public proxy subscription. Dtor removes the entry before releasing
   the proxy. The limit of the old table has not been increased.
2. The new hook app reads the owner of the current geometry record before calling the
   original. Checks the proxy index in the record and in the batch +0x50 entry. This is a
   binding of one app rather than assigning the entire batch to the last proxy.
3. After the application, we check the actual increment of the buffer counter. We maintain
   separate ranges for the transformation of 48 B and extended data 64 B, along with the
   engine frame, host frame and batch generation. The reallocation of the array does not
   change logical indices. Incoherent growth invalidates mapping.
4. Hooks DrawMesh48/64 set only the CPU context of the current batch. DrawSingle sets the
   direct owner from the current record, without guessing the content of the non-existent
   batch. After the actual GpuApi draw, with the omitted PSO, passes.cpp makes the owner's map
   available through the new callback. We verify the number of instances, actuality and
   generation of the owner; we add the actual draw. start_instance to range indices. Changing
   GPU state, shaders and original arguments is not part of the stage.
5. After Flush we delete the batch data; the new use of the zero range gets a new generation.
   Data does not pass between frames. The entry is partially unknown — we do not assign it to
   the neighbouring owner.

New sources: src/core/instance_owners.cpp/.hpp and engine_250.hppPoints 2.5: Append 0x335544
(call 0x335324), flush 0x3353d8, DrawMesh48 0x335900, DrawMesh64 0x333c80, DrawSingle
0x3335d8The local EP has been verified (TimeDateStamp 0x6ad55daf, SizeOfImage 0x581b000Append
has batch in the fifth stack argument; Draw48 has five arguments, Draw64 four, DrawSingle
Five, flush one. Hooks are only assumed after PE control, 20-byte signatures and direct call
sites. Incompatibility or hook conflict disables this function; partial installation of new
hooks is withdrawn. engine_231.hpp keeps upstream; new fixed and signatures belong to
engine_250.hpp.

Other host changes: mesh_proxy.cpp (lifetime of owners), passes.cpp (actual scratches),
rg_host.h/host.cpp/internal.hpp (added API and lifecycle), render_flow.cpp (reading verified
context of the Process thread) and gpu_assets.cpp (the same host counter reading without
costly vram_stats for each app). CMake adds a new module; the VS REDGraph project shows it
through the existing wildcard.

### API and uncertainty

Three features have been added at the end of rg_host, without changing the rg_draw_info or
previous fields: instance_owner_subscribe, instance_owner_window and instance_owner_status.
The prototype supports one subscriber, with the control of the owner module. The window starts
with the next host frame. Besides it, hooks do not collect instances ranges. The callback
receives rg_owned_draw and the borrowed rg_instance_owner array is valid only when calling.
Addresses are the keys of a temporary connection, not permanent ID.

Flags rg_owned_draw.flags:

| Bit | Meaning |
| ---: | --- |
| 1 | no recognized party context |
| 2 | non-compliant number or range of instances |
| 4 | at least part of the owners not known |
| 8 | Unset view; view=null in JSON |
| 16 | batch data from another frame |
| 32 | Overshoot of the safeguard budget of the scopes |
| 64 | unrecognized draw indirect schedule |
| 128 | metadata reading error |
| 256 | data collection/source error |
| 512 | hooki not available (status of the entire window) |

view/node comes from the context of the current Process. When the draft comes exclusively from
the inherited job context, we do not guess the view=null and flag 8. The public ownership map
can be complete for a particular drag, but full coverage of all NPC paths is not declared.
Morph heads, distant crowd, unrecognized indirect draw remain unconfirmed. DrawSingle uses the
record directly, with the control of the number of instances, frames and generation of the
owner. Also, the draw in the shade is not a proof of visibility in RGB. mask_api_version still
stands at 0.

The range metadata is set to the protective budget of 8 MiB for the active host thread and 8
MiB for the ranges in the collector, with a separate reduction in the number of saved
drawings. These CPU budgets for a single window, not the maximum number of NPCs. The crossing
is explicitly reported; the result does not then become complete.

### Link to our capture

The F8 on the game's theme does snapshot session ID NPC and keeps strong agency handles so
that the address is not used at this time for another character. Callback rendering does not
dereference the entity or components. Maps the keys to the prepared ID. The newly appearing
entity without the ID from this snapshot remains unattached. The handle releases the game
thread again, after closing the window or cancelling.

The capture waits for the first full frame after F8. Callback RGB selects frame, and the
closing of the window and snapshot of the drawings occurs only after confirmation of the Fence
and four GPU copies. The collector only stops the data from the selected frame; other frames
are not added to it. Host frame and engine frame are different counters. No drawings of the
selected frame or inaccessible hooks are reported in metadata; they do not block the existing
RGB/depth. record

capture.json has a diagram 7 and object instance_owners: status, flags, completeness, frame,
statistics and drawings with ranges. The scope includes absolute first_instance,
instance_count, owner_generation, optional public proxy_handle, mesh_hash and npc_id (null, if
NPC is not assigned). CPU addresses are not saved. proxy_handle may be 0 despite the correct
owner_generation, if the public proxy table is full. unknown does not mean obscure.
visibility_evaluated=false and coverage_complete=false remain explicitThe sum of the number of
draws is not the number of visible NPCs, and unique_npc_count includes associated draws
also other streaks.

Collector code: game_collector.cpp/.hpp (ID and handles), render_collector.cpp/.hpp (callback
and snapshot), frame_readback.cpp/.hpp (frame selection and GPU closure), capture.cpp
(JSON/log and exact metadata size when checking disk), plugin.cpp (handhold release on game
thread). No classes or separate tools were added.

### Game Test

Install the entire ZIP ZIP 0.6.0, containing the host 0.6.0+cvdc.2. After loading the game
check the log host: Instance owners: 2.5 append/flush/draw-48/draw-64/draw-single hooks
attached. When signatures or required hooks are unavailable, expect explicit information
instead of a false connection.

In a regular scene with two NPCs, press F8, then repeat during the animation of the character
and after leaving/returning. If you can choose two characters with a similar appearance, check
the separation of different npc_id at the same mesh_hash. It is not required that the engine
actually connects them into one draw; if it does, the ranges must have separate owners and
separate indices.

In the collector log is Draw-owner capture; in capture.json check:

- redgraph.build_id=0.6.0+cvdc.2, instance_owner_api_version=1, mask_api_version=0;
- available=true, observed_host_frame compatible with host_frame captures;
- truncated=false and status_flags=0;
- non-zero npc_range_count and unique_npc_count, meaningful generations and ranges;
- flags=0 only with complete connection and fixed view; unknown remains explicit. The ranges
  must be within the draw range.start_instance to draw.start_instance+instance_count.

Upload host and collector logs and capture.json. This build does not draw masks or visibility
frames. Completed compilation does not yet confirm the correct connection in the game; we do
not close this condition with address counters alone.

### 0.6.0 release verification

Debug and Release were compiled by a two-project solution. Exports of both DLL, build-info
record cvdc.2, rejection of unknown ABI identification and compatibility of six ZIP files with
Release tree. Signatures and call sites in local EXE 2.5 have been tested; no native hooks
have been run outside the game. Two upstream warnings about u8path remain; new sources compile
without warnings. No automatic tests or work scripts have been added to the repository. After
confirmation of the new package, the previous ZIP 0.5.0 and its CPack stagnation have been
removed. The installation of the game and user data remain intact.

## Result of the sample of instance owners — 8 November 2026, session 22:20:40

Both session logs and captures were read with 22:25:13, 22:25:18 and 22:25:21 (the last
two sent by the user, the first ones indicated in the log and metadata). Host cvdc.2 passed
version control, all five new hooks were established, were setup skinned and ctor/dtor proxy.
Three captures were published with confirmation of four GPU copies and without error of
the owner API.

| Time | Frame host | Draws | NPC ranges | NPC Session ID |
| --- | ---: | ---: | ---: | --- |
| 22:25:13 | 86325 | 1106 | 99 | 499, 501, 511 |
| 22:25:18 | 86742 | 1114 | 113 | 499, 501, 511 |
| 22:25:21 | 87003 | 1139 | 101 | 499, 501, 511 |

In all attempts: available=true, truncated=false, status_flags=0. Irrespectively checked order
and separation of ranges, their boundaries with respect to start_instance/instance_count and
the sum of mapped_owner_instances. No violations were found. All ranges assigned to NPC have
flags=0, view=0 and host_frame according to capture. In this session they also correspond
to compatible engine_frame meters; we do not generally identify the domains of both meters.

The owner's generation does not change the assigned NPC ID between attempts. The
mesh_hash=742673908825229339 grid is present for NPC 501 and 511 with separate owners. This
proves that the assignment is not performed on the grid itself. Multi-instantaneous drains
separated into several owners were also observed, but multi_npc_draw_count=0: two different
NPCs in one batch were not observed and we do not consider this particular case to be
verified.

Numerous flags=4/5 refer to drafts without known skinned owner or without supported batch.
This is an expected incomplete range of this stage, not proof that the NPC is obscured. In the
second sent sample the 63 drafts have a view=null; none of them contain assigned NPCs. All
three known IDs come from drawings with a fixed view. Different renderer streaks, including
potentially shadow, are counted; 3 ID does not mean 3 visible characters in RGB.

Rating: the first stage of body mapping/dressing skinned runs in a proven session and provides
the actual ranges for the next NPC mask test stage. Full coverage of the morph heads and crowds, a
mixed batch of multiple NPCs, a change of appearance, streaming/reuse and the correctness of
the pixel mask has not yet been confirmed. coverage_complete=false and
visibility_evaluated=false remain valid. The check included the user data and logs; the agent
did not run the game. No code, build or intercept data was changed, no tests or scripts were
added.


## Test mask of one NPC — collector 0.7.0 / cvdc.3

User-approved range: one partial mask of opaque materials, together with both pairs RGB/depth
with the same frame, omissions explicitly in JSON. New contract mask_api_version=1 is added at
the end of rg_host, without moving existing fields. Build ID: 0.6.0+cvdc.3; upstream and SDK
database unchanged.

### Files and Passage

- `src/core/instance_mask.cpp/.hpp` sources in REDGraph: audited Shader Lists, own resources
  R32_UINT/D32_FLOAT, replay and state restoration, omissions.
- `pso_patch.cpp`: transfer of the PSO descriptor; deep copy of VS/layout/root signature only
  for allowed states. The clone is only created for the selected NPC.
- `passes.cpp`, `instance_owners.cpp`: actual drawing context and existing, verified instances
  ranges. Only RenderElements, view 0, sure owner, ordinary wood indexed. Shadows and
  MarkTransparentReflection do not create a mask.
- `host.cpp`, `include/rg_host.h`: enable/arm/begin/seal/snapshot/cancel and added ABI.
- Collector `game_collector.cpp`: selection of NPC according to the center of the projection
  reference bounces. Bounds serve only the choice. The choice can hit a veiled person — then
  the mask should be empty. The entries are attached with strong handles of existing
  capture.
- `frame_readback.cpp`: clear after StartRender, replay before native capture, seal next to
  RGB/depth before upscaling; two additional readbacks and six markers.
- `capture.cpp`: `npc_mask.dds`, `npc_mask` object, atomic recording and cleaning list.
- Common CMake: compilation of built-in PS by DXC at host build stage. No compiler or
  gameshader is distributed.

We repeat the original NPC reels with their VS, animation, VB/IB, root arguments, viewport and
scissor. We only change PSO and OM targets; both return to the previous values after each
draw. We follow OMSetRenderTargets, RSSetViewports, Reset, ClearState and GPU query ranges.
Unknown targets, different viewport than full native resolution or active query cause explicit
omission. The first unrecognized draw never guess the state.

The label buffer is cleaned to 0, a reverse-Z NPC to 0, in a separate node after StartRender,
before groups of scenes. Resolution comes from cb12 row 27 and must agree with the actual
native depths at the seal. frame/rozmiar/bA row of resources rejects the entire capture.
No target or supported drawings can give an empty mask, but JSON distinguishes these cases.
explicitly Skipped.

After Fence and all six worker markers, the worker compares its NPC depths to
`pre_dlss/depth.dds` pixel in pixel. It retains the 1 label only for positive, finite values
in (0,1] meeting `abs(npc_depth-scene_depth) <= max(4*ULP(scene_depth), 1e-8)`. This is the
initial numerical tolerance requiring edge validation; it is not the earlier diagnostic
threshold of 1% and does not set distances in meters.

### Materials and restrictions

Analyzed offline DXC -dumpbin all 91 PS and 69 VS of RenderElements in the provided graph-003,
in both local cache game 2.5. 31 PS without discard/demote, SV_Depth, SV_Coverage,
SV_StencilRef neither the UAV records were allowed; 60 Refused. 69 VS has been checked for UAV
records. We keep only HASH IDs, without copied bytecode game. Nowe/modowane/nierozpoznane
hashe remains omitted. No PS is allowed as trodh-only without cutting pixels, as long as VS
and condition meet the other conditions. PSO requires, among others, no
blendingu/alpha-to-coverage, MSAA, depth bias, stencil test limiting coverage, tessellation
and GS.

Skipping metadata: draw_id, mesh_hash, ps_hash, vs_hash, instances, reason and
material_name=null. We do not know the name of the template or material slot and we do not
guess. The reasons distinguish, among others, the alpha/depth, unknown shader, PSO state,
uncertain owner, untraceable cele/viewport, queer, late recording and PSO error.

Morphed heads, crowds and owners outside the current mapping are not covered. Hair,
alpha-test, dissolve and transparency are not played. `coverage_complete=false` and
`ground_truth_validated=false` remain mandatory. No omissions on the list are not proof of
full body shape. This is not yet a filter for all NPCs or a mask in resolution after DLSS. The
mask is for pre_dlss; both pairs of images still come from the same host frame.

Prototype limits: 64 MiB copy descriptors, 4096 clones PSO, 32768 identification entries, 4096
record omissions (overflow explicit), 128 MiB own texture and common limit of six readbacks
512 MiB. We do not change the limit of the upstream. The first use of the PSO can temporarily
cut the game while compiling the clone.

### Installation and test in the game

With the game disabled, install the entire ZIP 0.7.0 from both DLLs. In Vortex, settle the
REDGraph conflict in favor of this package. Do not mix host cvdc.2 with collector 0.7.0.

1. Set one NPC close to the center of the frame, press F8. Check that RGB/depth are still
   enrolling and that it is `npc_mask.dds` next to `capture.json`.
2. Compare the mask with `pre_dlss/rgb.dds`, then partially obscure this NPC with a
   wall/object and make a new F8. In the area of the mask obstacle is to be 0.
3. Test while moving NPC/kamery. DLSS, motion blur and FG can be switched on.

The mask is DDS R32_UINT: 0=background, 1=NPC; npc_id in JSON is the session identifier of the
selected NPC. In the texture viewer, select the R channel as an integer with the range of 0–1;
normalization with respect to the full range of uint32 can show almost black image. We do not
match masks after DLSS by guessed scaling.

In JSON, check npc_mask: status, npc_id, replayed_ranges, skipped_ranges, candidate_pixels,
visible_pixels, depth_disagreement_pixels and omissions. Collector log contains one `NPC
mask:` summary line; no files means you need to check the error of the entire capture in
this log.

### Verification of this issue

Release and Debug's music build passed. The identity of the ready-to-use DLL was verified
0.6.0+cvdc.3 by export build-info (including rejection of ABI aliens) and CRC and
compatibility of all six ZIP files with Release tree. Host API correctly remains unavailable
outside RED4ext Load; play was not performed outside the game. Removed ZIP 0.6.0 and temporary
Shader audit files. No attempt was made in the game; pixel compatibility, full behavior with
the modified materials and edges of the curtains remain to be checked by the user.


## Synchronization of GPU and mask after DLSS — 0.8.0 / cvdc.4

Replaces the closing mechanism and the recording path of the masks described for 0.7.0 above.
User test with 8 November 23:45:19 included only 15 positive pixels, 2 recreated ranges, 19
omissions after CPU seal and 7 omissions of alpha/depth. pre-cuts according to CPU time was a
collector error.

### Order of implementation

`graph_probe.cpp` uses an existing, verified engine graph view. At the input to execute the
target frame checks its **type 1** edges: submission list string. The 0 type is a CPU task
dependencies; it is not used as a GPU order, and the summation of both types does not create
the correct DAG.

Unique CVDC_BeginNpcMask and CVDC_PostUpscalingCapture nodes are required in different groups
of the same chain. Only specific, non-repeatable RenderElements objects are accepted in groups
between them, the view 0. We do not guess the order from the indexes in the array or the
classes themselves. No path, branching/incorrect uchwyty/cykl of the studied chain rejects the
capture. Forward_NoTXAA, located after the capture point, is not part of the mask.

`instance_mask.cpp` creates resources during the arm, before the future full graph starts. If
the allocation crosses the frame boundary, it returns a new target frame by snapshot; the
collector accepts it as the lower limit of capture/owners. Clear is recorded after
StartRender, and reads the mask together with RGB/upscaled kreph after ApplyTXAA in
TXAA_Blurs. Graf sets the order of execution of these lists on the GPU. Draw before the copy
in the chain is also allowed when the CPU recorded it after callback copy. There is no longer
a rejection of `draw_recorded_after_mask_seal`.

Snapshot executes RT/DS -> COPY_SOURCE barriers, two copies and restores states. Each stage of
the mask requires a DIRECT list. After completing the N+1 Fence and six collector markers, the
collector checks frame, graph signature, clear/copy and only then retrieves metadata, compare
depth, and publishes the directory.

Hook ExecuteParallel is common for graph diagnostic and mask validation; `prof.cpp` does not
assume a second hook to the same address. This does not require the inclusion of dumps/census
or REDGraph.ini. The inclusion of the mask itself does not generate dumps.

Files included in integration: existing instance_mask.cpp/.hpp, graph_probe.cpp, prof.cpp,
host.cpp, rg_host.h and collector frame_readback, render_collector, capture and plugin. No
further module/project, libraries or suite test has been added. Host 0.6.0+cvdc.4 has **2 API
mask** (extended rg_mask_info); old fields rg_host and upstream API v1 retain their offsets.
Collector and host still have to come from one package; upstream and SDK base remain attached
unchanged.

### Two masks and depth control

The current result saves:

```
pre_dlss/rgb.dds
pre_dlss/depth.dds
pre_dlss/npc_mask.dds
post_dlss/rgb.dds
post_dlss/depth.dds
post_dlss/npc_mask.dds
capture.json
```

Both masks are R32_UINT (0=background, 1=chosen NPC). The mask is no longer created in the
root of the new capture. Older user data remains intact; cleanup broken records
recognizes both versions of the system. The masks enter the atomic recording and calculation
of the required space together with the rest of the data.

The native mask compares the actual depth of replayed geometry with the recorded
native scene depth. The output mask samples a label at
`src = floor(integer_output_pixel * native_size/output_size)` clamped to the image.
A positive label is retained only when the sample's native depth agrees with the
captured output depth. Both comparisons use an initial tolerance of
`max(4*ULP(reference_depth),1e-8)` and require finite, positive depth <=1. Labels
use point sampling, and mismatched or uncertain edges remain unfilled.

This mapping was checked on user files from 23:45:19: 100% positive, finite pixels post kreph
was consistent with point mapping in this tolerance. The mapping by pixel means gave approx.
57%. The offline Shader InitUpscaledDepth PS e26a1b0e887a05b9d4e4ca2d831bf2f6: point-load
branch uses the total output pixel and floor after scaling. Shader also has a filtered
variant; we do not assume its compatibility, positive pixels with incompatible depth are
rejected, and comparisons and compatibility numbers go to JSON/logu.

This is not the exact segmentation of the temporal reconstruction of DLSS. We do not play its
story or promise identical coverage on edges. `exact_dlss_segmentation=false`,
`coverage_complete=false` and `ground_truth_validated=false` remain explicit. The range of
opaque materials, omissions of alpha/dissolve, lack of full morph/crowd and one person remain
unchanged.

JSON schema 9: npc_mask.path indicates post_dlss/npc_mask.dds; native_mask describes the
original, post_dlss_mask provides mapping and depth_compared/matched_pixels. Synchronization
contains graph_signature, graph_validated, allowed_nodes, clear_recorded and copy_recorded.
The omissions have a separate cause of `pass_outside_gpu_snapshot_interval`, instead of mixing
them with CPU seal time.

### User Test

Install the entire 0.8.0 package with both DLLs when the game is disabled. After F8 check the
mask in each subdirectory together with the corresponding RGB. Channel R, insert, range 0–1.
Make a visible NPC in the middle of the frame, partial cover and movement. Skipped hair/alpha
will not be full-figure. In the NPC logo, we expect native_visible/post_visible and depth
compatibility; in the absence of files, a specific capture error, and an undetected frame
replacement.

Verification includes build and analysis of saved data; the new course of the game requires
user testing. We do not present the analysis of the older depths as a test of the new replay
code on the GPU.

Issue 0.8.0: Release and Debug solo compilations have been successful. Exported build-info
ready-to-use DLL (cvdc.4 / API mask 2, unknown ABI rejected) and CRC and the compatibility of
all six ZIP files with Release. There are two earlier upstream warnings about
filesystem::u8pathOld ZIP removed 0.7.0; the shader audit files did not remain in the
repository. No attempt was made on the new build in the game.


## Original shaders and depth-only — 0.9.0 / cvdc.5

The approved stage replaces the PS and the colour label buffer of the previous mask. It still
applies to one selected NPC; it does not yet introduce rules for covering semi-transparent
materials or new mapping of owners of morph/crowd.

### Run and safety

The PSO clone retains the bytecode of the original VS and PS, root signature, parameters,
textures and geometry inputs. NumRenderTargets=0; the only output is its own D32_FLOAT DSV.
The original disccard rejects the fragment, and SV_Depth retains the depth calculated
material. Without the PS still works geometrical depth-only. The own DSV has reversed-Z clear
0 and the recording of the nearest depth; we perform a screen-back control after reading. We
restore the PSO and all original OM targets after drawing. We do not touch text descriptors,
root arguments or game buffers.

The audit included hadhe earlier census and omissions from the three latest captures. The 87
PS: 52 containing discard and 8 with the output of shader trodh (categories may overlap), and
76 VS without registration to resources. Five PS with records to UAV remain unapproved. Also,
the shader flags have been checked; the allowed PS do not force the ForceEarlyDepthStencil.
The lists are closed; the unknown shaders are not automatically considered as safe. No color
targets block UAV entries. We do not remove instructions from the original shaders and we do
not guess the text values.

The two observed renderstage_hair_alpha_accum hairshaders perform atomic records to u1 and use
their results. Their re-execution could change the game buffers, therefore they remain
omitted. Later, verified hair_gbuffer_velbuff_solid blades can be played with original inputs.
This is not a promise to fully cover the semi-transparent hair tips. hair_basecolor_blend
Shaders undergo an additional blending goal that still rejects semi-transparent materials.
Other geometry goals, stentcil, rasterization, viewport, ovals, active queers and submission
order remain.

VS/PS copies are shared between PSO descriptors. The key includes HASH, container checksum and
size; including the descriptors, the existing 64 MiB limit applies. This prevents reproduction
of a large PS for each state permutation. We do not pack bytecode games or compiler running in
the game.

### Reading and metadata

The reading of the GPU now includes five images: two pairs of RGB/depth and their own NPC
depths. All five markers and Fence N+1 are mandatory. The reading of the NPC depth is still
after upscaling, in the same frame pair and in the post_dlss pair list. We pass only DS ->
COPY_SOURCE -> DS. The reading of the own R32_UINT rendering target, RTV heat, its clear,
readback and barriers, fixed PS and generating it by CMake. The DXC remains needed when
building the existing diagnostic cover.

On the positive worker, the finished values of the own depth in (0,1) create candidates. After
compatibility with the native step scene, they receive the label 1; the rest has 0. Further
mapping after DLSS retains the existing point mapping and control of depth. The paths of
both masks remain pre_dlss/npc_mask.dds and post_dlss/npc_mask.dds, R32_UINT. The cutting of
the mask in the CPU and the recording are covered by the nuclear capture.

JSON schema 10 saves the method=original_vs_ps_depth_only, original_ps_unmodified,
color_targets_bound=0 and the meters original_ps_ranges, no_ps_ranges, discard_ranges and
shader_depth_ranges. The last two indicate the ranges of drafts with the corresponding shader
features, not the number of pixels actually rejected. The reasons for omissions distinguish
unknown shader, UAV records, early depth, blending and other state limitations. For masks
still coverage_complete=false, ground_truth_validated=false and exact_dlss_segmentation=false.

The 3 API changes rg_mask_info: removes labels, adds run counters. The rg_host table retains
the current offsets and function signatures; the size of mask_info and build-info protect
against mixing different releases. The upstream and RED4ext SDK database are unchanged; one
0.9.0 package with both DLL.

### Review and test in the game

A one-off screen course of D3D12 was performed on WARP. PS wrote color and SV_Depth=0.25,
geometry had depth=0.75, and the left half of 4x4 was rejected by a disc. Without any RTV
pipeline was created and executed: 8 pixels remained clear=0, 8 had exactly a depth depth=0.25
after readback. This confirms the mechanism of depth-only/PS/wycinania, not the action of the
gameshader on NVIDIA. The maintained suite test has not been added; the one-time trial files
are removed after work.

In the game you should install a full ZIP, set NPC with visible hair and clothing, perform F8
and partial blinding and movement. Compare both masks with a corresponding RGB; in JSON we
expect positive discard_ranges and, with hair, shader_depth_ranges. Remain possible explicit
omissions blendingu/UAV/nieznanychshaders and geometry.

0.9.0 edition: Release and Debug solution compiled correctly; the above WARP test was done and
build-info cvdc.5 / API mask 3 (other ABI discarded). CRC ZIP-a and compatibility of six files
with Release are correct. The remaining two previous upgrade warnings filesystem::u8path. The
old ZIP 0.8.0, the old instance_mask.hlsl/instance_mask_shader.hpp and the one-off directory
were removed. No tests were added to the repository and no new mod attempts were made in
the game.


## Masks of all candidates — 0.10.0 / cvdc.6

It replaces the selection of one NPC from previous releases. SelectMaskCandidates in the
collector stops all potentially present in the frame and uncertain (no kamery/mesha/bounds).
It rejects only cases with a set of proven reference scores outside of the frame. The choice
uses observations on the arm, not yet an accurate animated geometry synchronized with the
image. Session IDs are sorted and received labels 1..N. Strong handles and the owner's map
remain attached to one capture.

### Layers and connection to GPU

instance_mask.cpp creates R32_TYPELESS Texture2Darray, a separate D32_FLOAT DSV per person.
Original draw ranges go to the owner's layer. Insecure owners/abnormal ranges are omitted;
unknown owners of other ranges of the same batcha do not invalidate the correctly identified
range of NPC. Root arguments, original VS/PS, discard and SV_Depth remain preserved.

After upscaling, the shader compute compares each layer with the native depth of the scene.
Exactly one compatible owner gives the label=layer+1, the lack of a compatible gives 0.
Several compatible gives UINT_MAX, which the worker converts to 0 and counts as ambiguity. We
do not arbitrarily select one of the overlapping IDs. Tolerance remains max(4
ULP(scene),1e-8), finished depth in (0,1].

The native depth is copied to the private GPU resource at the pre pair reading, from the same
source in COPY_SOURCE. The copy goes to NON_PIXEL_SHADER_RESOURCE and is a reference resolve
after DLSS. Later change or aliasing the source does not affect the comparison. We do not
extend the life of the original depth to a post. The GPU resolve has its own root signature,
compute PSO and shader-visible heat. The callback returns RG_PASS_TOUCHED_STATE, so the host
restores the state of the game; it also concerns errors. The layers return to DEPTH_WRITE
before the resolve ends, and the resulting mask passes UAV -> COPY_SOURCE. There are five
readbacks: four images and one integrated mask. Full layers per NPC do not copy on the CPU.

The 1 type submission certificate, clear before drawing and resolve/copy after them, the same
frame/view and five markers and Fence N+1 are maintained. The later CPU order still does not
reject the drawings belonging to the earlier GPU lists. Shader-visible head and resources are
released by retire, also after cancellation.

The payload limit of your own texture is now 256 MiB (layers + labels + copies of native
depth) to handle many people with native resolution of the current profile. This is the budget
of PoC, not the maximum number of NPCs in the game. Additionally, there is a limit on the
number of D3D12_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION slices. No space discards the whole with
the log number of targets/ error code; it never cuts the list. There are limits for
descriptors, PSOs and readbacks of previous stages. No candidates give the background mask.

### Labels, visibility and materials

Both masks are still R32_UINT: pre_dlss/npc_mask.dds and post_dlss/npc_mask.dds. Tracing after
DLSS carries any label 1.N, instead of only the values 1, with the depth control so far. Table
npc_mask.targets contains the label, npc_id, native_pixels, post_pixels and visible.
visible_npc_ids distinguishes this from the proven full cover of the DLSS mask. Partially
obscured NPC is with its visible part. A person without pixel does not get to the visible
list; the status of occluded_or_unresolved distinguishes this from the proven full cover while
still partially covering the material.

In JSON 11, single npc_id/npc_label and choice by frame center were removed. Added targets,
visible_npc_ids, layer_bytes and ambiguous_native_pixels. Native statistics candidate_pixels
means pixels matching at least one layer (including ambiguous ones). We do not measure the
number of rejected fragments of all layers; native depth_disagreement_pixels has null.

Each omission has npc_label and pso_state: depth enable/function, stencil front/back function,
sample count/mask, alpha-to-coverage, fill mode, forced samples, conservative raster,
depth/slope bias, blending and logic op. This will allow you to establish a specific blocking
gate hair_gbuffer. It has not been disabled and we do not yet declare a repaired hair cover.
UAV/blending, unverified shaders and other restrictions remain explicit.

The changes are included in the agreed existing collector and host modules.CS is built into
instance_mask.cpp, compiled by the common CMake to the header in build/. Without runtime
compiler and new projects. Host cvdc.6 uses the 4 API mask (target table, private copy of the
depth scenes and GPU resolve); the collector requires the entire package. Upstream and SDK
database is unchanged.

### Verification

A one-time attempt by D3D12/WARP launched the actual CS generated by the build. On three
synthetic layers and stage 4x2 labels were expected [1,1,2,0;1,2,0,UINT_MAX]. Readback was
exactly compatible: two visible persons, a third completely obscured, background and conflict
equal depth. This is not an integration test or confirmation of material status on NVIDIA. The
temporary helper does not constitute a maintained suite test and is removed before the end of
the stage.

User test: install full ZIP ZIP 0.10.0 and perform F8 at several NPCs, with mutual and partial
curtain and against the wall. Check both masks, labels/ID, visible_npc_ids and PSO hair
states. The R integer preview should cover the range of 0...largest label (autofit), not limit
0..1. coverage_complete and ground_truth_validated still false.

Review of 0.10.0 release and Debug compiled; build-info cvdc.6 / API mask 4, foreign ABI
rejected. ZIP has six compatible files and correct CRC. The WARP trial also included a private
copy of R32G8X24 native depth and read SRV R32_FLOAT_X8X24. The actual function of MaskJson on
the fisture was tested: correct JSON, visible_npc_ids resulting from the number of pixels and
exact PSO values of omissions. The catalog of both one-off attempts and old ZIP 0.9.0 removed.
There are two earlier upstream warnings about filesystem::u8path. No attempts were made to
re-run in the game or fix a specific condition of PSO hair — another capture will provide
the necessary details.


## Hair with stencil — 0.11.0 / cvdc.7

This stage extends the masks of all NPCs with 0.10.0. It does not change synchronization,
visibility rules, RGB/depth pairs or image mask after DLSS. API masks 5, JSON 12; the
collector requires exactly cvdc.7 host from the package.

Analysis of three captures with 2026-11-09 09:34 confirmed 3, 5 and 2 visible ID and DDS
compatibility. Unblended hair_gbuffer_velbuff_solidshaders were rejected by StencilEnable=1
and front/back EQUAL (3), despite the correct remaining states. Some of the drawings were
rejected earlier by the VS list.

In instance_mask.cpp, two VS were added after the local audit shader_final.cache:
08c74c6dfac58beee1303bc21246ea4b and 42fc0fe886055225c25bcdaf0f0e3a30. These are skinned VS
6.0 with SRV/CBV readings and stage outputs, without UAV, atoms and resource entries. The
original bytecode is still downloaded from the PSO of the game, without its modification and
without distribution of the game's shader files.

Exception stencil applies only to PS 476a23ff00ebac8fdb2db7ce1d155e6c and
585859169ff0ed523277312dce1decad (hair GBuffer solid). It requires EQUAL on both sides and the
original lack of stencil changes (write mask 0 or all KEEP operations). Other Shaders and
states limitations still apply. Blended hair_basecolor_blend runs and accumulation with UAV
records remain omitted. This is not a full coverage of translucent bellies.

The NPC layers now have R32G8X24_TYPELESS with DSV D32_FLOAT_S8X24_UINT, SRV planes 0 has
R32_FLOAT_X8X24_TYPELESS. Before each authorized hair drawing we copy only the stencil from
the current original DSV to the correct NPC layer. The former private body depth is preserved.
PSO masks retain the original stencil read mask, EQUAL features and current OMSetStencilRef;
blocks the stencil recording. Original VS/PS, discard and SV_Depth remain unchanged. After
replay we restore PSO and the game objectives.

The DSV handles are mapped by observing the CreateDepthStencilView and both CopyDescriptors
methods. The map has the limit of the 65536 entries; it does not store a reference that keeps
the game's texture alive. We use only the resource currently properly associated by the game.
It is accepted explicit DSV 2D mip 0, D32S8, one layer, mip, and sample, native size (also 2Darray
with one layer of 0 on such a resource). Nieznany/defaultowy descriptor is omitted from
original_stencil_descriptor_or_format_not_tracked.

The source states are tracked by ResourceBarrier only within the same command list from
Reset/ClearState, without requesting from the order of other workers. The tracking works only
during the capture. Each weapon has a separate era number; knowledge before the tracking
break cannot be reused. Split begin and aliasing invalidate the knowledge. The stencil status
must be the known state of DEPTH_READ or DEPTH_WRITE, possibly with additional SRV flags. No
such condition is original_stencil_state_not_known_on_recording_list. We do not guess
DEPTH_READ on the basis of the read-only DSV flag itself. The copy temporarily unwinds the OM,
switches only the source stencil plane to COPY_SOURCE and private to COPY_DEST, and then
restores the exact states. It does not change the game tracker, shader-visible heats, root
args, or StencilRef. Hooki are removed.

D32S8 occupies 8 instead of 4 bytes on a layer pixel. The payload limit of its own texture has
increased from 256 to 512 MiB to maintain trial support with 40 candidates at 1485x835. Still
exceeding the limit rejects all capture. This is the payload limit, not measuring the
total driver allocation.

capture.json contains stencil_copied_ranges and hair_stencil_policy; NPC logo mask contains
stencil_copied. The positive value confirms the recording of the copy and replay of the
supported course, not the number of visible hair pixels. Visibility is still due to the final
mask after depth comparison. The cover remains partial.

To try in the game: install the entire package of 0.11.0, make F8 on several people with hair
and compare both masks with RGB. Check stencil_copied_ranges and new reasons for omissions.
The behavior of descriptors and engine barriers requires this attempt; the compilation itself
does not confirm the completeness of the hair.


Verification 0.11.0: both Release and Debug projects built by VS solo. GPU test on WARP
compiled a real copy functionStencil and an observer of barriers from instance_mask.cpp For
single-use use build/. Stencil [0,3,3,5] copied to the second layer of the NPC passed at
EQUAL(ref=3) pixels only 1 i 2: Depth [0.5,0.75,0.75,0.5The depth of the first
layer.0.125,...] and sources [0.25,...] remained unchanged. Rejection of unknown state and
restoration of source DEPTH_READ|PIXEL_SHADER_RESOURCE|NON_PIXEL_SHADER_RESOURCE. The debug
D3D12 layer did not report errors; the only warnings of the sample concerned intentionally
other than the optimal clear value values used for depth control. The program and artifacts of
this attempt were removed, without adding a set of tests to the repository. cvdc.7/API 5,
rejection of a foreign ABI and compatibility of six ZIP files with Release. No attempt has yet
been made on this version in the game.


## Game startup repair — 0.11.1 / cvdc.8

Version 0.11.0 is defective: in deviceHooks omitted CreateSampler (slot) 22) between
CreateDepthStencilView (21) a CopyDescriptors (23Hook). CopyDescriptors He went to the slot
CreateSampler, a CopyDescriptorsSimple ed CopyDescriptorsInvoking samplers gave arguments with
the wrong function signature. User test logs 2026-11-09 10:32 i 10:33 show access vibration at
startup in nvwgf2umx.dll, before weaponizing F8. Installed DLL has a hash in accordance with
the released 0.11.0; the reason lies in our hookup.

Fixed only the indexes for installing and unhooking hooks in instance_mask.cpp: DSV 21, copy
ranges 23, copy simple 24. CreateSampler 22 remains unchanged. Named constants also describe
the range VirtualProtect now including four slots 21..24, with the omission of the sampler at
the switch. Logic of hair masks, stencil, shaders, memory and synchronization remains as in
0.11.0Host cvdc.8 keeps the API mask 5 and JSON 12We're installing the collector 0.11.1 and
REDGraph cvdc.8 from one ZIP; collector rejects previous host.

Checked the positions of all device hooks and command lists by offsetof C-vtable structures
from the used Windows SDK 10.0.26100. The actual deviceHooks, callbacks and unhooking code was
compiled for a single test. On WARP and local GPU with the debug D3D12 layer turned on they
passed: establishing idmpotent, CreateSampler, CreateDepthStencilView, both methods
CopyDescriptors for DSV and samplers and two cycles odpinania/ponownego establishing. The
correct DSV resource map, the unchanged sampler slot and the restoration of all original
method addresses have been confirmed. The debug layer has not reported errors. ComparisonFunc
in an incomparable sampler. Previous attempt to copy stencil from 0.11.0 did not include
hook-up and could not detect this regression.

The new version requires confirmation of the start of the game and then F8 in the game. We do
not treat an isolated device as proof of the compatibility of all user fashions.

Release and Debug 0.11.1 built by VS. ZIP solution contains six files compatible with Release;
DLL export confirms cvdc.8 / API mask 5 and the rejection of a foreign ABI. Faulty ZIP 0.11.0
and one-time verification programs were removed from the build directory. The installation of
the game and user data were not changed.


## Acceptance of NPC visible mask stage — 2026-11-09

The user confirmed the correct start of the game with the 0.11.1 package and visually correct
hair capture in new masks. On this basis it was agreed to complete the current stage of PoC.
No subsequent changes to the code or build were made.

Five captures from redgraph-2026-11-09-10-46-28.log and
cyberpunkvisiondatacollector-2026-11-09-10-46-28.log sessions were checked:

| Capture Time | Candidates | Visible ID | Runs with stencil copy |
| --- | ---: | ---: | ---: |
| 2026-11-09 10:49:22 | 5 | 2 | 9 |
| 2026-11-09 10:49:29 | 44 | 4 | 7 |
| 2026-11-09 10:49:42 | 15 | 6 | 10 |
| 2026-11-09 10:49:51 | 30 | 10 | 0 |
| 2026-11-09 10:50:01 | 36 | 10 | 8 |

They all have complete=true, the 0.11.1 collector and the correct cvdc.8/API 5 host. In each
GPU order certificate is correct, the mask has the same frame as the RGB/depth collector,
there are no ambiguous pixels of the owner or unmasks when comparing depth after DLSS. The
directly read labels and number of pixels of both DDS files agree with the JSON tables. There
are no error/warning/crash entries found in both logs of this session. The visual evaluation
of the hair comes from the user; this analysis does not constitute a separate, comprehensive
visual audit of all individuals.

Accepted range: the instances masks of all candidates with the identification of visible IDs
from the final pixels, the handling of the verified non-blended hair pattern from the
stentcil, the native version and the reproduction after DLSS with depth control. They remain
explicit limitations: blending, unverified shaders and unrelated geometry, including the part
of morph/crowd. No pixel is still not proof of full veiling, and the reproduction after DLSS
is not an exact segmentation of temporal reconstruction. coverage_complete=false and
ground_truth_validated=false remain valid markings. The extension or validation requires
separate arrangement; it does not block the closure of the accepted stage of PoC.


## Components and static rigs — collector 0.12.0

The host remains cvdc.8 / API mask 5, unchanged sources and DLL. The common 0.12.0 package
contains a new collector and the same REDGraph. capture.json has a 13 diagram: visible NPC in
nexs[] connect npc_id/mask_label to components and their rig_id/rig_ref. Definitions are in
rigs/rig_<numer>.json in capture. The read only static, on the game thread before arming
the mask, without Load/Fetch and without dynamic bone transformation. This does not change the
certificate of image synchronization and mask. The binding of the component with a specific
draw is not yet separately verified. Details and procedure are in the 35 section of the
executive specification.


## Rig readback after the mask — collector 0.12.1

Host and API mask unchanged. Collector requires rig reading on the game thread only after
reading the GPU and identifying visible ID from the post-mask (postPixels>0). It does not read
rigs for other candidates. It retains handles and frame control until the end of the data
transfer. JSON 14 contains the reading phase, collection_status and read_npc_count. Details in
the 36 specification section. Limit of 512 MiB GPU layers has not been changed and can still
reject the attempt before reading the rigs.


## Working buffer and pot of covered pixels — 0.13.0 / cvdc.9

The 6 API mask replaces a full-image array of layers of one D32S8 scratch, lists per pixel/NPC
in the 128 MiB pool and the final resolve. Original VS/PS, the resources of the shaders, the
hair stencil, the nearest depth for each NPC and synchronization remain preserved. The status
of the GPU (the overflow/mistake list) is verified by the collector before the entire
capture is published. JSON 15 and log Sparse mask provide memory, entries used and the
number of merge dispatches. Details in the 37 section of the specification. The common package
contains a compatible collector 0.13.0 and host cvdc.9; the older host is rejected by identity
control.


First attempt of 0.13.0 game with 2026-11-10 11:25:52: 43 candidates, 28 visible NPC, 28976
sparse entries (flags=0), 31 common static rigs and 94 recall components. DDS and
JSON-compatible connections; all definitions available, and reconstruction of reference local
transformation -> model consistent numerically. Details, validation limits and log status are
recorded in section 38 of the specification.

## Root observation — 0.14.0 / cvdc.10

The common engine_250.hpp has been supplemented by a clearly marked candidate
animAnimNode_Output layout. It is used only by the collector's observer rather than the host
mask. The distribution revision has been increased to cvdc.10; the API mask remains 6, the
owner's API 1 and the public ABI host remain compatible.

The collector recognizes the method through RTTI and checks PE/prolog before the hook. Reads
by original, without changing the graph and game data. We do not export the new REDGraph
animation API. We bind the samples after the actual component and resource; the wear by the
renderer remains unverified. Scope, files, limitations and test instructions are included in
the 39 section of the executive specification.

## Full post stack and metadata — 0.15.0 / cvdc.11

engine_250.hpp contains statically recognized fields of stack counters and metadata of the
animation context. It uses them only a passive collector with the existing hooku Output
Sample; no pile expansion hooks have been added. The revision of the package grows to cvdc.11,
the mask API 6 and ABI public features remain unchanged. Shaders, stencil hair, sparse mask
and GPU synchronization are not changed.

Static identification in the EP 2.5: Name animAnimNode_StackTransformsExtender RVA 0x3276ae0 →
Registration 0x1614407 → vtable RTTI class 0x35a2c80 → ConstructCls 0xd5e3c4 → vtable instance
0x30fac58 → Sample 0x3b04b4. Sample triggers 0x328bc8: reads old total (+0x24), increases the
number of extensions (+0x1c), counts the new total as [+0]+[+8]+[+0x1c] and saves QsTransforms
under Index stary_total+i, with step 0x30Names go to metadata. 0x328dc4 save
nazwy/rodzicreferences and references, a resolver 0x3b0860 reads names from metadata+0x30 for
total metadata[+8]+[+0x10]+[+0x20This confirms the expansion mechanism in the game file, but
does not identify two specific NPC entries 380Their content and stability of the system
require runtime.

The scope of writing, mapping and sample describes section 40 of the specification. One
package still installs both compatible DLL; the user configuration is not included.

## Partial skeletons — collector 0.16.0

The mapping of partial skeletons changes only the collector and JSON18. Host remains cvdc.11,
the 6 API, unchanged API, hooks, shaders and masks. One pack contains new DLL collector and
the same attached host. The missing bones have null/status; we do not supplement their
reference data. Scope and sample: section 43 of the executive specification.

## Skinning observation — 0.17.0 / cvdc.12

Added skinning API 1 at the end of the rg_host table: skinning_watch and skinning_snapshot.
The existing fields and structures of owner/mask retain the layout, the instance owners' API
remains 1, the API mask 6. The ABI build identification of 2 adds skinning_api_version; the
collector requires an accurate host. Sources and SDK remain attached to the same base.

engine_250.hpp describes the candidates UpdateSkinning 0x2983c8 and Map 0x298860, call site
0x325706 and vtable 0x305ca08. instance_owners.cpp watches these functions only for indicated,
fastened NPCs. It retains the resultant CPU palette and named model inputs; mapping to CMesh
requires the same inverse-bind array. Snapshot at append is its own copy carried by batch to
the draw. Query is only legal in callback owners, and the client copies the result before its
end. The memory is limited to 64 MiB and when overflowing the intercept is rejected. Stopping
the observation precedes the release of NPC holders on the game thread.

The cover compares positions with RGB and DLSS mask. The graph stack and orange fallback
remain a comparative basis for validation of the new reading, explicitly distinguished from
the cyan skinner skeleton. The position conflict is a lack, not a reason to choose one sample
or averaging. The white contour is a mask after DLSS.

The proof of a specific version of the palette used by GPU has not yet been implemented: a
common object and a snapshot CPU at the application do not provide it.
gpu_palette_consumption_verified and root_skin_source_verified remain false. The layout and
new hooks require a try in the game; compilation does not replace it. Details of the data and
sample: section of 47 specification. The release is one package of
CyberpunkVisionDataCollector-0.17.0.zip with both DLL, without INI/log/PDB.

## Origin of binding — 0.18.0 / cvdc.13

Skinning API 2 extends the sample with binding_reason, binding_checks and source counters and
copied mats. Prefix of host table, owner API 1, mask API 6 and build-info ABI 2 have been
preserved. Collector requires a compatible host from one package.

instance_owners.cpp replaces the incorrect array address test by checking the usual path
SkinnedMesh (+2a0=0x716888, +2c0=0x325ed4It requires the current binding of the component,
consistent. weak/strong CMesh references and controller, pairs markers binding+48/pose+30 i
binding+50/holder+10. FNV-1a is played after full names, inverse-bind, epsilonas and
lodBoneMask, in the order of the engine. Each runtime matrix byte must correspond to the
source CMesh array, without establishing equal indicators. markers, headers and all four
payloads; it also re-comparates a copy of the runtime matrix. 64 MiB.

The boards for 2048 are supported each. This is a protective readout limit, not a maximum
number of engine bones. The crossing gives explicit unsupported. Another constructor or
override variant is not interpreted as a normal CMesh. The reasons include
unsupported_binding_creator_or_matrix_override, no source, no incompatible resource reference,
stale_binding_source_or_pose_token, unsupported counters, fingerprint mismatch, matrix copy
mismatch and change of source during. Further mapping, pose and palette controls remain active.
reason describes the origin of the binding, validation_stage also indicates a possible later
error. The control pass does not confirm the version of the palette used by GPU.

Package: mod/build/windows-x64/bin/CyberpunkVisionDataCollector-0.18.0.zip. Verification:
Release and Debug compilation and ZIP content control. The test in the game remains to be
performed: several more F8, NPC immobilized and in motion, a copy of samples and cyan
skeletons reading on pose_check.dds after DLSS.

## GPU palette, body and head — 0.19.0 / cvdc.14

Skinning API 3: source component and attached rig in the sample, full source QS of each
available bone and skinning_sources and skinning_gpu at the end of the table. Owner API 1,
mask API 6, build ABI 2 remain compatible. JSON21. One package of both DLL. No new source
files or dependencies have been added. Small CS is embedded in instance_mask.cpp and compiled
by the existing Windows SDK DXC to build/. does not require installing a Shaders compiler in
the game.

### Source identity and morph support

Static string 2.5: ISkinableComponent dispatch 0x325580 iterates bindings (+120/+12c); slot e0
binding 0x3255c4 fastens the target skin target (+40/+48) and calls 0x325648. This one
transmits the unchanged descriptor to UpdateSkinning. Hook source-dispatch has PE, prologue
and callsite 0x4e4b4c control. TLS is nested. Identification is not based on the name
root/face_rig. On the game thread we fasten the loaded AnimatedComponent and their stock of
rigs.

Morph: verified methods +2a0=0xee139c and +2c0=0xc0a030, vtable=0x30495b8. Holder is derived
from the loaded MorphTargetMesh (+208), its baseMesh token +68, resource/control +28/+30. We
do not call Get/Fetch/Load on the worker. Override matrix +2f8/count+304 replaces the base
array both when playing fingerprint and comparisons. All other checks have been kept. Direct
renderingProxy +1e8 gets the owner only after correct observation; tracked destroyer of the
proxy base ends its identity. Other variants are omitted.

### GPU palette proof

67 hash VS from local shader_final.cache and observed graph census have been checked in DXIL:
current INSTANCE_SKINNING_DATA.xy addresses raw t10 as base + boneIndex*stride. Hashy does not
replace a similar shader; we do not distribute bytecode games. A separate CS reads t10 by
actual GPU descriptor table draw. ISetVertexBuffers (Slot 44 Windows SDK) tracks all 32 slots;
reset, ClearState and Bundle invalidate knowledge. Layout must have three float4
INSTANCE_TRANSFORM and unint4 INSTANCE_SKINNING_DATA under offset48,stride64, PER_INSTANCE,
step1. The first stage supports a range of one occurrence on the NPC.

The IA resource is recognized after a live engine buffer and VA range, with size control and
touchdown ID3D12Resource. UPLOAD/GPU_UPLOAD allows GENERIC_READ; DEFAULT requires the observed
NPSR on this list. We do not guess or change the status of the game buffers. CS reads the
actual offset, stride and instance transformation, checks the limits of the descriptor, copy
the entire palette and saves the marker. Then the UAV's own barrier→COPY_SOURCE and copy to
readback. The original shaders are not changed. We restore both engine roots by native
RestoreState and then specific graphics root/heaps/tabele/PSO for further callbacks of masks
and customers.

The copy is part of the approved GPU node/chain of the same frame as RGB/depth. Worker
requires end of frame+1 and a marker in a given readback, compares all the words of the palette
and the transformation of the IA with the copy at the application. status1 is a complete
match; 2 palette difference, 3 GPU waiting, 4 not supported shader/layout, 5 no bonds/graph, 6
stan/zasIA unconfirmed, 7 allocation, 8 marker/zakres, 9 different transformations, 0 no
proof. The result applies only to indicated drafts and sequences, not all NPC materials or
compute skinning for BLAS. In addition, PosePaletteMatches play each active matrix from saved
QS and selected inverse-bind: model *inverse-bind, CMesh columnally, palette 3x4 rowly. This
results from 0x298f4c → 0x299d80 → 0x298ee0. Error must fit in
64*epsilon_float*(1+suma_abs_ilocenses). This is a conservative cover for rounding QS and dot4
structures; the reading of the GPU still compares bit. CPU5 status means incompatible pose; it
retains raw data, but does not create a skeleton from it. A compatible GPU palette with an
incompatible pose does not set root_skin_source_verified. Copy only the first main drawing of
a given source sequence/proxy lifetime, in target frame Masks; the result indicates exactly
this draw, not all. Unsupported attempts without buffers do not occupy the GPU allocation
budget.

The GPU has a separate limit64MiB including compensation for committed allocations; the CPU
retains the limit64MiB. The overflow rejects the capture. Resources pass retire.

### Export and joint overlay

The final inventors combine the skin target with the actual observed source and the
reconfirmed komponentem/zasobem animated. Body and head have common npc_id, but separate
source_component_id and rig_id. Overlay takes their hierarchies, without combining parents by
similar names. Full areas of rigs are recorded in checks[].bones: available position or null
with unavailable_in_skinning_sample. Each sample also stores model_transform_qs and CPU matrix
and GPU result. Cyjan=GPU confirmed, blue=CPU without GPU proof, orange=fallback graph. Global
flags require confirmation of all exported samples and their final links of rigs. They do not
declare full coverage or Exact DLSS.

Verification before release: Debug and Release, CS compilation with -WX, parcel control.
Validation of new hooks, morph and GPU proof requires trial in the game; it was not done here.
Final package: CyberpunkVisionDataCollector-0.19.0.zip.

## Match the CPU/GPU version and export — 0.20.0 / cvdc.15

The 0.19.0 trial with 2026-11-11 includes nine captures (17:03:58–17:09:09), 401 samples.
All past CPU control (status 1, stage 9). For 355 read GPU palettes, the instance
transformation was identical, but bytes of different palettes; 45 attempts had unsupported
shader/uk, one had no GPU proof. There was no GPU confirmation. The compatibility of the QS
with its own CPU palette does not prove compliance with the palette of the particular draft. The
older caps do not contain a full GPU readback or a CPU history, so it is not possible to
retrospectively confirm the transfer by a certain number of framesZZ.

In 0.19.0 SkinAtAppend took the latest completed update component. There was no connection of
this version to the version selected by the asynchronous upload/renderer. 0.20.0 removes this
assumption rather than compliance control:

- `instance_owners.cpp` retains the invariable string of completed versions in the current CPU
  budget 64 MiB. Append clips his previous head. Updates after application cannot be selected
  backwards.
- After the approved function, we compare the full actual VS t10 bytes with versions of the
  same component, epoch, binding sources and the attached rig. The transient position buffer
  rate is not an asset identifier. Each candidate retains prior identity/full copy checks
  inverse-bind and QS × inverse-bind.
- No exact match still gives `palette_bytes_differ`. Many equal palettes are allowed only for
  identical named QS, indexes and mapping. Different positions give
  `ambiguous_exact_palette_versions` (10). We do not select the nearest time or any error, we
  do not increase tolerance of palettes.
- Skinning API 4 adds `skinning_resolve` and match proof fields in `rg_skinning_gpu`. The
  function returns only a pre-confirmed copy. The collector copies the entire version (QS,
  names, mapping, sequence, QPC, source), retaining the evidence of the drawing and world from
  the application. The transfer error gives the status of 11, rather than the false
  confirmation. Overflow hosta/klienta rejects the entire capture also when no sample has
  arrived. We do not shorten the story quietly.
- `render_collector.cpp/.hpp` stores both `append_sequence` and `resolved_sequence`. JSON22
  retains the number of candidates/matches and `append_different_words` and
  `append_max_finite_absolute_error`. Zeros in the final comparison indicate the exact match,
  without hiding the original error.
- `capture.cpp` save `checks[].bones` After selecting the source of skinning. W 0.19.0 copying
  graphics pozycje/dostVulnerability before replacing them with skinning: the head could have
  all the null despite the drawn skeleton. JSON and the cover now use the same items. Added
  explicit `pose_palette_consistent` i `pose_palette_max_absolute_error`;fallback graph has a
  separate bone status.

Masks, shaders, hair, read both pairs of images and sync graphs remain in the same variant.
Build ABI 2, Owner API 1 and Mask API 6 unchanged; upstream and SDK remain fastened. One
package contains the collector 0.20.0 and REDGraph 0.6.0+cvdc.15. Do not install one DLL
separately.

Final attempt: several F8 with a close face, whole body, motion and distant NPC. Check
`gpu_palette.status`, proof of the selected sequence, QS control, and compatibility of check
bones[] with pose_check.dds, RGB and DLSS mask. Unsupported blades remain explicitly
unconfirmed. The build itself does not confirm runtime solution; the result of the new match
requires this attempt in the game.

Local verification 2026-11-11: the final code was built in Debug and Release x64 by existing
Visual Studio/MSBuild. Release solution created ZIP with six files: both DLL x64, three
licenses and UPSTREAM.json. CRC checked, compatibility of both DLL with the Release directory
and cvdc.15/API4. host manifest Only previous upgrade warnings were left with C4996 u8path.
Removed ZIP 0.19.0 and working staging CPack; user data and standard cache builda have been
preserved. Trials in the game 0.20.0 were not performed locally. SHA256 packages:
`4cc92fd6cce51d8b172b49c5085be4cc7301665d605b1e6fb1a3d7ad728bdae9`.

### Test result in 0.20.0 game — 2026-11-11

The 18:01:56 session logs and five complete JSON22 captures have been reviewed: 18:04:15,
18:04:21, 18:04:25, 18:06:26 and 18:06:46. Host confirms 0.6.0+cvdc.15. No changes were made
to the implementation or new build in this analysis.

- Total 217 CPU samples, all 1 status / 9 stage, with a valid real source, attached to the rig
  and final component connection. All have pose_palette_consistent=true; the largest
  reconstruction error QS × inverse-bind is 2.3384135494630698e-7.
- 199 readings of GPU has a fully compatible full range and transformation of instances, zero
  different words and zero final error. Each has one exact candidate among the three completed
  versions; all matches select the earlier version than append_sequence. There was no
  palette_bytes_differ, ambiguity or error of passing the solved copy. This confirms the error
  of the previous assumption with the latest CPU sample; the frame spacing is not determined
  from the difference of global sequence numbers.
- The remaining 18 samples have the status of 4, unsupported_shader_or_instance_layout. Their
  GPU palettes have not been read. They concern the NPC 681 (15), 1247 (2), 888 (1), body and
  face sources. In the recorded metadata, their VS hash is zero: copy_palette ends before
  copying the hash. The data does not determine whether it is an unaudited VS, a lack of
  recognized PSO or an entry system. Registered draws are indexed and have single instances
  ranges. We do not call these attempts a palette difference. Global GPU confirmation flags
  remain false in all five captures.
- All JSONs parsing without NaN/Infinity. 56 sets checks (38 body, 13 face, 3 collar, 2
  hair_dangle) retains the proper definition of the rig, name and parent. In the full domain
  of 7240 entries is 5029 items available; each agrees with the proper skinning sample of this
  NPC/source_component_id/rig_id. Availability counters and null/status are consistent.
- All five RGB/pose_check pairs have been visually viewed after DLSS, including pedestrian
  movement on the last two. Visible body chains and facial points match the form; no visible
  systematic offset of skeletons. In 13 facesets 3376 with 3466 designed points hit its own
  label, 90 in the background, none in the label of another NPC. This is an auxiliary control,
  not proof of the visibility of each pond nor the temporal accuracy of the DLSS.
- In the last capture of NPC 888 has 5 conflicts named body positions; the overlay retains 57
  bones instead of typical 62. Raw samples of this source include both confirmed earlier
  versions and one unconfirmed latest sample status of 4. Five rejections are consistent with
  the control of coordinates discrepancies in SkinPoints. Do not average them or remove them.
- The collector's log does not contain error/warning or write-offs. REDGraph reports a known
  public warning of the mesh proxy subscription (4096), without proof that it caused the
  palettes analyzed to fail. This limit has not been changed.

Conclusion: repairing the match of JSON's version and export was confirmed in runtime. There
is a close to GPU proof for 18 unsupported attempts and the selection of a uniform source of
pose when merging the skeleton. Until then, do not declare full GPU confirmation of all bodies
and heads or complete the entire stage.

## More GPUs and skeletons — 0.21.0 / cvdc.16

Accepted range: re-reading after rejected draw, exact reasons for rejection, skeleton only
with confirmed GPU data and one common package. No change was made to the whitelist shaders,
instance system, or palette tolerance.

In the analysis of 0.20.0, all 18 unsupported attempts were single indexed with draws in the
main node. For 17, there are more drays of the same owner_generation, but g_gpuSeen blocked
their reading after the first rejection. VS hash was not saved until after a successful audit
and Layout control, which hid the specific reason. We do not extract from the availability of
another dray that it certainly has supported shader.

Changes in existing files:

- `instance_mask.cpp/.hpp`: separate causes for the lack of PSO, unaudited VS, lack of hash,
  transformation/layout/semantics/format/offset/stream/step-rate, stride/range instances,
  descriptors, graph, resource status, and alokacji/mapowania. Hash is copied before rejecting
  the audit. When known, we save slot/stride. The cause code has a name from the
  rg_skinning_copy_reason enum, without guessing the variants.
- `instance_owners.cpp`: The group of proof is frame/append_sequence/owner_generation.
  Rejection does not use the group. Another draft can record a copy only on the same frozen
  version and world. After recording one copy we do not try any more drawings to hide the
  incompatibility of palettes after readback. Confirmation still requires graph, fence/markera,
  full bytes palette, world, origin of binding and reconstruction of QS × inverse-bind. The
  history of CPU does not grow backwards.
- Each actually taken attempt retains draw_id, copy status, reason, VS hash, slot and stride.
  The register and its capacity participates in the CPU 64 MiB. GPU copies have the current
  separate budget 64 MiB with alignment. Overflow/bad_alloc rejects the capture. Window stop
  blocks the modification of the register by late callbacks before transferring the worker;
  GPU resources are still subject to retire.
- `rg_host.h`: skinning API 5 extends rg_skinning_gpu with a test log, reason and semantics
  draw_id indicating a real copy. Lookup and skinning_resolve continue to use the original
  observation tree. We do not mark the rejected draw as verified just because another course
  has been successful.
- `render_collector.cpp/.hpp`: own copy of the register, separate firstDraw/gpuDraw. Dissolved
  version and register must also fit during the temporary copy. The observed world conflict
  cannot be deleted later resolve.
- `capture.cpp`: SkinPoints allows only CPU status 1, QS/palety compliance, GPU status 1, the
  same frame/view and final source/rigu connection. Common names require identical full QS,
  apart from the current world control 1 mm to the co-ordinate. The conflicting bone has null
  and conflicting_gpu_confirmed_samples. Unconfirmed CPU/graf remain in JSON; their path of
  drawing and restocking has been removed.
- JSON23: gpu_palette.attempts[], copy_reason, evidence_draw_id; checks gives
  selected_gpu_samples/excluded_unverified_samples and the full source domain of the rig.
  Global flags still require proof for all exported samples; the bypass itself does not change
  them to the true.

The analysis of the 0.20.0 data for the new rule showed zero conflicts full of QS/world
between confirmed samples in all five captures. For the NPC 888 confirmed copies give 62 from
the source of the rig instead of previous 57: Hips, Spine, LeftUpLeg, RightUpLeg and Spine1
are no longer mixed with an unconfirmed new copy of the CPU. This analysis of existing data,
not the 0.21.0 runtime attempt.

Release: 0.21.0 collector, REDGraph 0.6.0+cvdc.16, skinning API 5, JSON23. Build ABI 2, API
mask 6, Owner API 1, upstream and SDK unchanged. In the game, check out several F8 with
body/face and movement: retrieved attempts have GPU status 1 and actual later
evidence_draw_id, and rejected earlier lumbers remain in the attempts. No service must be
given the exact reason/hash. Skelet and checks must only use confirmed copies, without
suppressing conflicts.

Local verification 2026-11-11: the final code is compiled in Debug and Release x64 by the
existing Visual Studio solution. CRC ZIP, both EP x64, compliance with Release and
cvdc.16/API5. ZIP manifest has six files: two DLL files, three licenses, manifesto; does not
contain PDB, INI, logs or bytecode games. Other earlier warnings upstream C4996 u8path. Trials
runtime 0.21.0 has not been performed. SHA256 packages:
`1a2b1f78d46a117703ff47eb74b61271142548fde3238c5ab5bf980926b7b569`.

### Test result 0.21.0 — 2026-11-12, session 00:38:26

Five complete JSON23 captures were analysed: 00:39:38, 00:39:41, 00:39:47, 00:40:00 i
00:40:08Log confirms host cvdc.16. Total 225 CPU samples have status 1 / step 9; 210 has
received accurate GPU confirmation, 15 not supported. There were no differences in palettes or
errors world/readback/resolve.

The readback works in runtime: 19 groups had more than one attempt, 18 retrieved with accurate
proof from the later draft. The first capture: 13/13 retrieved; the second: 5/6. In the
remaining three there were no repetitions. For all retrieved groups, evidence_draw_id
indicates the later draft with the recorded copy, and the earlier rejections remain in the
attempts.

All 15 final rejections have the exact cause of vertex_shader_not_audited:

| VS hash | Samples without GPU proof | Components observed |
| --- | ---: | --- |
| 561b0b667147c6617339376c8fffaa0e | 8 | clothing, jewelry, cyber-arms, shoes |
| 80dfaee119dc993f08541842ff3df35e | 4 | hair/headgear/additions |
| a24e5c533c183fad37c07314026b3898 | 3 | basehead and head variant |

The full register includes 36 rejected attempts, also preceding successful readings: 27 for VS
561b..., 4 for 80df..., 3 for a24e..., 2 for cc9ebc03c4d76c02d47f04032e1c6cc0. The last VS
left no final lack of proof.

The control of the JSON showed no inconsistencies of meters/nulls, names and parents of rigs,
origin of available bones or links of confirmed sekwencji/draws. In 77 sets of checks (56
root, 13 face_rig and 8 additional), all available positions come from the appropriate GPU
samples of this NPC and source rig. Animated0506 with NPC 819 has explicitly zero available
bones and one excluded sample.

Four captures have no conflicts. In the first capture, NPC 782 has two root
conflicts, Neck1 (index 19) and Head (22), leaving 60 of 62 bones available. The
GPU samples have identical full QS values and engine counter 19032 for those
bones, with different render-proxy world transforms. Hat h1_003_ma_hat__beanie4819
is offset from body t0_000_ma__c_base_full9394 and eyes heb_006_ma_c__middle by
(+0.00411224365, -0.00283813477, 0) m, approximately 5 mm. The world rotation is
identical. Each world transform has its own GPU verification. The conflict comes
from transforming the shared pose with different mesh transforms. Further
investigation must determine whether the offset is due to the accessory placement
or a proxy update. Keep the existing tolerance and require an unambiguous mesh.

Visually, all pose_checks after DLSS: bodies, faces, sitting positions and walking NPCs match
images without a visible systematic shift. The rejected and unconfirmed bones remain
inaccessible. Mask overlap is not a standalone proof of synchronizacji/zasZ. Collector log
does not have error/warning nor write error; REDGraph continues to report a known limitation
of public mesh proxy subscriptions 4096, without proof of connection with the described
deficiencies.

Conclusion: the retras, the exact reasons and the removal of the unconfirmed CPU from the
overlay have been confirmed. The stage remains partial: the need to audit three specific VSs
and to establish one correct skeleton transformation without transferring various
siatek/akcesori shifts to it. No changes to the code or the new package were made as part of
this analysis. Temporary DDS previews were removed.

## Collective audit of cache VS — 0.22.0 / cvdc.17

Accepted range: audit of both local cache games 2.5, expansion of palette reading with
statically verified variants and one common package. Does not include change of transformation
of szkieletu/akcesori (conflict of NPC 782 about 5 mm), expansion of masks or acceptance of
PSshaders without audit.

### Sources and identification

Engine/shader_final.cache and engine/staticshader_final.cache files have been tested from the
user installation. Cache and directory are not taken during the build. The audit identity is
preserved by the UPSTREAM.json manifest in the repository and package:

| Cache | Bytes | SHA256 |
| --- | ---: | --- |
| shader_final.cache | 176912852 | `fcce67714691edfac0e19282b28062d57612c2d87dfbb6638550629756417b26` |
| staticshader_final.cache | 16192446 | `768511fc012197f21b460cf363187d59cb9c44fa6b1a0840a1ac5e4032ef62b4` |

The DXBC/DXIL containers were recognized by magic, size, boundaries of the chatboard and their
payloads. Shader identity comes from HASH, not a checksum of the DXBC header. The kindd program
in DXIL selects VS. All repetitions of the same HASH had an identical full container (SHA256),
without content conflict. We do not claim that it is the parser of all future cache formats.

| Collection | Result |
| --- | ---: |
| Shader_final.cache Containers | 20109 (14672 VS + 5437 PS) |
| Staticshader_final.cache Containers | 906 (63 VS + 136 PS + 629 CS + 78 library) |
| Unique VS containers in both files | 4388 |
| VS from INSTANCE_SKINNING_DATA | 3071 |
| Without this semantics, beyond the current path | 1317 |
| Verified for palette reading | 2369 |
| No single raw SRV t10 | 682 |
| Unproven address expression | 8 |
| Not all current lines affect SV_Position | 12 |

3071 candidates were de-assembled Windows SDK DXC 10.0.22621.0; all calls ended correctly and
HASH agreed with the DXC result.

### Conditions of authorisation

The audit only qualifies the reading of the palette, not covering the materials or the entire
reconstruction of the vertices.

1. VS declares a single raw/byte SRV t10, creates its direct trades and uses recognized
   BufferLoad.i32. Reject paths that write to UAVs.
2. LoadInput IDs are derived from signature metadata, not the name or physical registry
   number. Distinguishes skin.x (current database), skin.y (stride) and skin.z (previous
   database). Previous lines do not replace current proof.
3. Addresses are standardized in uint32 arithmetic: current/previous base + index*stride
   + 0/16/32. In recognized stride families comes from skin.y. For indexes
   direct are BLENDINDICES; for the converted, the closed total path from the
   BONEINDEX/BLENDINDICES inputs and CBV data, including bitcast metadata masks, Countbits,
   offsets, select and IMax, has been allowed. Unknown memory access or unrecognized
   expression does not become correct by default.
4. Each current block has three rows under 0, 16 and 32 offsets. An additional review of the
   47433 charging instructions t10 confirmed four DWORD extractions from bitcast to float; no
   complete data was confused with the matrices.
5. Data flow from all three current lines to write SV_Position must exist. The entry itself in
   the resource table or the use of the previous palety/normalnych only is not sufficient.
   Unknown cases remain outside the directory.

Families allowed: 1262 VS with four direct indexes, 988 with eight and 119 with one index
converted, among others by the morning of the bit masks. All existing 67 VS met the conditions
of the collective audit. The extension therefore includes 2302 additional hashe, without
automatic release of the entire cache.

The current three VS blockers are verified:

| VS | Current/Foreign Line Loading | Indexes |
| --- | --- | --- |
| 561b0b667147c6617339376c8fffaa0e | 24 / 24 | 8 direct |
| 80dfaee119dc993f08541842ff3df35e | 12 / 12 | 4 direct |
| a24e5c533c183fad37c07314026b3898 | 24 / 24 | 8 direct |

### Integration and restrictions

Existing PaletteVertexShaders in instance_mask.cpp contains 2369 sorted HASH identifiers;
binary_search replaces a linear search when creating PSO. No second copy of the folder or
runtime of pobierania/kompilowania code has been added. SHA256 directory (sorted small hex,
one hash + LF per row): `b9783dd626a8d928f8b3d424a40befe0771ad3b81f0909b7842b234f94b3f2ce`.
Manifeste saves audit policy, number and sum of sources. It does not contain bytecode.

Runtime still requires audited VS, a real IA unt4 on +48 in the same stream as the three
float4 world, stride 64, known zasobu/stanu, t10 with the right stack, correct graph and
view/frame, fence/markera, full bytes palety/world and QS × proper inverse-bind. Budgets,
retrere, retry and rejection on error have not been changed. The Whitelist
ReadOnlyVs/ReadOnlyPs mask has not been increased. The VS audit hates missing PS from UAV,
blending or unknown stencil.

New VS-approved clothes do not require manually adding its name. A new VS with mod or
upgrade may still require separate audit; we do not promise to operate unknown shaders or all
future versions of the game. A static audit does not confirm the correct layoutu/stanu of each
actual draw.

Edition: collector 0.22.0, host cvdc.17; skinning API 5, JSON23, build ABI 2, mask API 6 and
Owner API 1 unchanged. In the game, check scenes with clothing, head, hair/additions and
movement. The former 15 rejects should pass the VS goal; further checks may still reject
unsupported layout or condition and must retain the exact reason. The conflict of accession
transformation remains separate.

Local verification 2026-11-12: Debug and Release x64 was built by the existing Visual Studio.
Checked sortowanie/unikalnoZ and sum 2369 entries with manifesto, the presence of three
required VS, CRC ZIP, both EP x64 and their compatibility with Release. The package has six
expected files and audit manifest, without bytecode/cache games, deasemblation, PDB, INI and
logs. Other previous upstream warnings C4996 u8path. No attempts were made to 0.22.0 in the
game. SHA256 packages: `14817cec21cdae4e9c15af411708dfc12ec60cd66a9b62806b15712c8c54ae5c`.
Removed the working kontenery/deasemblacje/raporty audit, staging CPack and ZIP 0.21.0; the
user data and standard cache build have been preserved.

### Test result 0.22.0 — 2026-11-12, session 01:21:21

Three complete JSON23 captures have been reviewed: 01:22:36 (44 samples), 01:23:33 (78
samples), 01:24:00 (283 samples). Host confirms cvdc.17. All 405 samples have CPU status 1 /
stage 9 and GPU verified_exact_palette_and_instance_world. There are no different words for
palettes, world errors, resolve rejections, ambiguities and retry-required tests. Both global
GPU ID flags have true in the declared range of exported samples in all three captures. Do not
extend this to all material or temporal accuracy of DLSS.

Three previously blocking VS actually undergo full runtime control:
561b0b667147c6617339376c8fffaa0e — 13 samples; 80dfaee119dc993f08541842ff3df35e — 7;
a24e5c533c183fad37c07314026b3898 — 1. Total 21 confirmed samples. Not only has the unsupported
status removed: each has a complete GPU comparison. This does not mean a runtime validation of
all 2369 variants of the directory.

JSON retains the correct links of NPC/source component/rig, nazwy/rodzic, the full domain of
rigs, counters and nulls. All available check positions[] agree with the correct confirmed
copy of skinning, without admixture of CPU. In 84 check sets are 42 root, 27 face_rig and 15
extra rigs. No set reports a conflict of named bones or an excluded GPU sample.

In captures occurs appropriately 3, 11 i 28 visible NPC; all have confirmed available
bones of the body. Separate dynamic face_rig has 3, 6 i 18 NPC. Other 15 only a reduced root
(18 available bones), with the definition loaded and enabled face_rig, but without a confirmed
observation of this component as a skinning source. This is consistent with the possibility of
simplified renderowania/LOD, but the data alone do not prove a specific level or cause. The
static definition is not a dynamic face pose and cannot be supplemented. Example of NPC 2002:
face_rig/rig_5 loaded, runtime source ID null; no checks on this face_rigYou have to keep it.
explicit scope or missing-data status instead of declaring a full face.

Partial data is still available correctly: NPC 1954 has 23/71 bones root and 11/344 face_rig,
without conflict. NPC 2628 has 61/71 root; among the shortcomings is Head, despite the
available separate face_rig 286 bones. Do not stick both hierarchy by name and do not add
missing Head to the reference post.

All three pose_checks on RGB after DLSS have been visually viewed, including pedestrians in
motion and the group around the bonfire. Visible bodies and faces match without systematic
shift. Points outside the mask, for example at the cover, are not proof of a pose error.
Collector log does not report error/warning or write errors. REDGraph has a known warning to
the public about the mesh proxy 4096, without the shown effect on these 405 correct
comparisons.

Conclusion: Extending the skinning directory is confirmed in runtime for observed variants. In
this series, the world NPC conflict has not been restored. 782 z 0.21.0, but the
transformation designation code has not been changed: known 5 mm difference czapka/ciaIt
remains to be recognized. To close the range of skeletons you also need explicitly determine
the absence of a separate dynamic face and partial bones, not identify the global flag of
correct samples with the full domain of all rigs. No implementation or package has been
changed in this analysis; working previews have been removed.

## Recognition of the world of rigs and nets — a proposal, without implementation

At the user's request, the difference between the cap and body of NPC 782 with capture
2026-11-12_00-39-38_D1147B7C-4BA0-4208-9357-C710FDB21DA4 was analysed. This is a range
proposal to be agreed; no code, API, manifesto or new package was changed.

### Confirmed observations

Neck1 and Head have identical full QS in confirmed GPU samples. Matrixs 3x3 world caps, bodies
and eyes are identical. The translation of the cap differs by (+0.00411224365234375,
-0.002838134765625, 0) m. After turning the common rotation it is about (+0.00000282434,
+0.00499655392, 0) m: almost 5 mm in local Y. This is not an argument for increasing the
conflict threshold nor constant correction of 5 mm.

The saved world component of the animated root 0f6239cf5d28b000 has exactly the same position
as the world body and eyes. This is not yet proof of the synchronization of the world source
with the renderer: the field was observed at Sample and has unverified status. The cap and
body are GarmentSkinnedMeshComponent; eyes SkinnedMeshComponent. All three have the same
actual source component and rig_4 confirmed. The transfer source (local offset/binding or
other update event) was not read in the old cap. We do not assign semantics based on the hat
name, its type or the 5 mm value.

### Static integration points 2.5

SDK IPlacedComponent has parentTransform +90, localTransform +c0, worldTransform +e0.
AnimatedComponent inherits this layout by ISkinableComponent; existing source-dispatch 325580
identifies the source and iterates its runtime bindingi.

Native 3281a4 reads the transform from component offset +e0, builds a descriptor
with position, orientation, and unit scale, and calls slot +298. In the ordinary
Skinned/Garment paths, the observed vtables route to 328664. In the identified
Morph vtable 30495b8, slot +240 also contains 3281a4 and +298 contains bfc97c. Both
paths forward to 32d3bc, and 32d400 copies position, orientation, and scale into
the render-proxy update message. The alternative 3dbbdc branch and cold paths
require their own validation. This is static data-flow evidence. Add new
integration points to engine_250.hpp during implementation and validate the hook
at runtime.

### Proposed method

Keep the source animation component's world transform (W_source) separate from
the actual world transform of the drawn mesh (W_mesh_GPU). The column convention
is P_skeleton_world = W_source * P_model and P_mesh_world = W_mesh_GPU * P_model.
Verify QS and mapping in the relevant rig's space before applying individual
clothing world transforms. Body and head retain separate sources and rig_id values.

W_source cannot be an NPC entity position, arbitraryly selected body, average world grid or
later reading on the game's theme. You have to observe the publication of the transformation
to the renderer, keep its version/identifier and link it to the same instance/draw that the
world is already checked with the GPU. The age of the QS palette and the world publication may
be different; choosing the older palette does not entitle you to choose the world from the
moment of this sample or to assign the later world backwards.

For the supported actual parentTransform/bindingu path, copy the independent local
transformations and identifiers between the source and skin target. Their folding with
W_source must reproduce the transformation actually published for the grid and verified by
GPU, while maintaining the recognized float packaging and fixed-point. A relative matrix
counted only as inverse(W_source)*W_GPU can measure the difference, but not proof of origin or
correctness of the world. Do not remove the offset cap from image or mask or enter the
correction 0.005 rigidly.

If you do not recognize binding, publication time or transformation variant, canonical world
has explicit status niepotwierdzony/null; correct images, per-mesh world and palette proof
remain preserved. GPU confirmation of the palette is not a new confirmation of W_source. The
contradiction of model-space or unreconstituted world position remains a mistake, without
averaging or altering the existing tolerance.

### Proposed files and criteria

- instance_owners.cpp/.hpp, engine_250.hpp: passive observation of the source, bindings and
  transformation transfer; connection to the life of the proxies and existing append/draw.
- rg_host.h, host.cpp: Versed copy contract world/source/mesh, status and proof of
  publication. Without changing the existing general API of other clients.
- game_collector.cpp/.hpp: The actual components/bindings and resources are attached to the
  game thread; the writer receives only his own copies. Without Load/Fetch.
- render_collector.cpp/.hpp: transport of frozen copy and separate status of proof
  palety/world. Limitation, timeout and retire.
- capture.cpp: one model-space skeleton on source component/rig, world with W_source, separate
  per-mesh projekcje/offsety control, explicit deficiencies. Without binding rigs by names.
  Keep the current raw data.
- With approved implementation: rewizja/API host and data schema according to contract,
  AGENTS.md, manifesto and specyfikacja/dokumentacja.

Test criterion: reconstructing the source/binding/published mesh world/GPU relationship
without increasing tolerance, correct moving NPC, non-identical world accessory preserved as
grid property, common QS without false conflict Neck1/Head. The lack of such proof cannot be
marked as solved simply because the cover looks good. The scope is to include working
integration and one package, not only another reading of diagnostic addresses.


## Separating skeleton and mesh world transforms — 0.23.0 / cvdc.18

The implementation uses existing files. engine_250.hpp contains statically proven points of
the new 2.5 path; they require runtime:

- 32a844: native promotion of parent/child. TLS retains context in recursion.
- 32a97d -> 93a638: setter of the child, only after successful binding vtable+D8. We require a
  consistent referencing of parentTransform+90 and pair child/binding in the parent board +a0
  (inscription 32 B, count +ac). The source must actually be a registered, attached component
  of animowanym/rigiem, not an NPC or component name.
- 93a697 -> 32a758: original Compose. We copy the child's independent local +c0, world source
  +e0 and the actual result of the native composition. The recognized direct binding must
  return exactly the source world (fixed position + quaternion). We do not reconstruct the
  offset by inverse(source)*mesh. Padding is not data.
- 32d400: a copy of the original payload of proxy publication (world and unit scale). Compose
  score must be identical to the world of the child and payload of the publication.
- 2e78c20: actual setter matrix render proxy. Copy input payload and output 48 B proxy+18.
  Matching includes proxies, its generation, component, epoch and identical
  position/quaternion/scale. Equal publications are only equivalent to the same source, source
  world and local transformation; otherwise, the status of
  ambiguous_equal_publication_payloads. We do not choose after QPC or the proximity of the
  matrix.
- The Append freezes the last actually received result, as long as all 48 B proxies are still
  identical. The current reading of the IA GPU must confirm the same world, palette, proper QS,
  graph, marker and function. The selection of the older version of the palette does not
  replace the world to later or to the world from the time of UpdateSkinning.

publication_sequence identifies local equivalent proof of publication; consumption_sequence
identifies the observation of a specific setter call. These are not engine IDs of the queue
package. We combine accurate payloads rather than temporary message addresses. We do not
resolve between identical payloads that lead to different sources of world/local or sources.

Direct binding source -> skin target with unit scale and publication by 32d400 is supported.
Slot/bone binding returns another world, intermediate chains, alternative publication and
unrecognized layouts remain explicitly unsupported. We do not declare covering these branches
on the basis of a common setter. No world rejects valid images or palette proof.

Skinning API 6 adds own copy rg_skinning_worldJSON24 preserves proxy_world_at_append_3x4 i
mesh_world_position/mesh_post_dlss_uv_depthand saves separately skeleton_world, source/local
fixed positions and quaternions, status and numbers publikacji/odbioru. world_position and
overlay use only confirmed source world; in the absence of proof are null/niedostVulnerable.
Global skeleton_world_draw_link_verified is independent of flags palety/QS. Full QS control of
common bones and to date 1 mm in the world is still valid. No tolerances for palettes or
shaders, masks, hair or DLSS sync have been changed. New registers are located in the existing
CPU 64 MiB; overflow rejects capture. Anulowanie/nowe the window removes the records without
leaving the indicators in the client.

The existing game_collector connectors are sufficient: the sources and rigs holds the collector,
and child/binding has a native propagator on callback. We do not create new handles on the
worker nor change the graph, animation, or game transforms games. The new hooks check PE, 20 B prologs
and indicated callsites; the incomplete setting disconnects the entire new set and disables
the canonical overlay, retaining obrazy/palety.

Attempt to perform: NPC in cap (including motion and rotation), normal body and close head. We require
source world status 1 + GPU status 1, preserved various world grids with compatible QS and no
false conflict Neck1/Head. Other status should be interpreted before the stage is terminated.
This attempt was not made in the game.

### 0.23.0 release verification

Debug and Release with Visual Studio/MSBuild completed correctly. Local PE tested: five
prologues, three direct callsites and slot +90 vtable render proxy. Quaternion convention ->
world tested on historical NPC data 782: maximum difference in 3x3 coefficients with respect
to grid matrix = 1.63e-8. This is not a runtime attempt for new hooks or proof for new
captures.

ZIP has six files; each is byte-compatible with the Release tree. Manifesto: cvdc.18 /
skinning API 6 / API mask 6 / Owner API 1 / build ABI 2.
CyberpunkVisionDataCollector-0.23.0.zip: 698647 B, SHA256
4fa6cdb96dd2ea96f1d812a57b7720538394da0da97c53cb46128fac1f4eadfd. Removed the old 0.22.0
package; stagging CPack contains only the current version. No build for the game was installed
or the F8 attempt was performed.


## Start Crash Repair — 0.23.1 / cvdc.19

Report from 2026-11-12 session 02:34:00: access vibration c0000005 in EXE+32d3ef,
rcx=cccccccccc000000, even before F8. Sender 32d3bc saves the work in R10, calls the designer
32d400, then uses [r10+8] as the recipient of the queue. The native constructor does not
change R10. Detour C++ with 0.23.0 could change it because R10 is volatile in standard Windows
x64 ABI. The verification of PE/prologu does not detect this kind of incompatibility. It comes
in a new collector's hook.

The 32d400 detour was removed. Observation covers the complete four-argument
sender 32d3bc. The native sender and constructor execute together exactly once in
the original code, including when capture is inactive. Observation copies the
sender inputs before enqueueing to avoid racing the receiver. The constructor
prologue and call at 32d3e1 are still checked. The helper is preserved.

The evidence is the verified sender's input payload. The renderer receiver still
requires the entire world/scale payload to match, along with the correct proxy,
generation and epoch and unambiguous source world/local transforms. Append and GPU
checks still verify the actual instance matrix.

The global detour leaf Compose 32a758 (43 direct callers) has also been removed. The clean
function consists of its own source world and child-local copies, and the result must be
identical to the world of the real child and the input of the sender. We again control the
parentTransform, local, source and attached rig at the publication. We do not modify animation
or transformation of the game. Native call 93a697, prolog Compose and other controls remain
checked.

The set now has four hooks: propagator, setter child, sender, setter proxy. Both direct setter
proxy callers (2ea4754 and 2ebe13c) tested: the condition needed after call is in nonvolatile
RBX/RDI, without the dependencies of R10/R11/XMM volatile. The setter child and the propagator
contain unknown virtual calls; the sender triggers a virtual queue, so they are not leaf
helpers with a narrowed clobber set.

Release: 0.23.1 / cvdc.19, API and JSON24 unchanged. We keep masks, hair, shaders and palette
proof. Trying to run the game and F8 with a new package stays on the user side; we do not
consider the compilation itself as confirmation of the runtime repair.

Debug and Release builds succeeded. The six ZIP files are byte-identical to the
Release outputs, with manifest cvdc.19. Six prologues, five call sites, and the
four matching attach/detach points were checked. The constructor and Compose
detours have been removed. An in-game startup and F8 test are pending.


## Verified queue reception and preserved rejection reasons — 0.23.2 / cvdc.20

Four capture 0.23.1 with 2026-11-12 02:43:13/19/26/32 are complete, have a total of 238/238
samples with accurate GPU proof (paleta + world grid) and zero confirmed source world. Each
has status8 despite zero publication and reception events. Overlay contains only white
contours, without cyan skeletons. This does not prove the compatibility of the skeleton or
resolution of the hat conflict.

Integration error: we observed 2e78c20, achieved by Mesh vtable+90 -> 2e7795c -> 2ea4714. The
current queue uses 32daa0; call 32dbc6 calls Mesh vtable+88 -> 29aaa60 -> tail 29ab0d to
32be4c. This helper himself writes the proxy+18..44 and does not call 2e78c20. It was
necessary to verify the actual queue string, not only to find any matrix record. Z zero in
JSON does not prove lack of publication: export of the publication number passes through the
collection record which was not here.

Repair in existing files:
- engine_250.hpp: receiver 29aa60, prolog 20 B, guardian of a six-byte virtual call +88, Mesh
  vtable and jump to 32be4c. We do not hook a low helper, builder or Compose. The known caller
  queue returns at 32dbcc.
- instance_owners.cpp: hook bool(proxy,bounds,descriptor), all three arguments and the
  original result are passed unchanged, exactly one call. Copy descriptor before call, the
  actual proxy world after call. Bool is not proof of the success of the provenance.
  Ledger/append/GPU checked still without tolerating differences.
- Variant 32dbce -> 401290, with a synthetic world of multiple instances and call +88 under
  40147f, remains explicitly not supported for source world. Other callers also. Even
  identical payload does not promote such reception for normal publication.
- No reception entry has status0. The receipt without the corresponding publication has
  status6 and the reception number. The publication error outside the recognized binding is no
  longer replaced by an empty work status. The identity check in resolve only works on the
  correct proof, instead of reworking every lack on the status8.
- status8 = source identity changed; 10 = proxy world changed after consumption; 11 =
  conflicting world evidence between applications; 12 = read failed. The crossings of
  append/resolve do not overwrite previous rejections. observation_status is an unchanging
  cause of reception (0 if not observed). The conflict is not hidden by zeroing errors or
  selecting a subsequent version of the world.
- rg_host.h/render_collector: skinning API7 gives the former reserved field the meaning of
  observation_status; the client copies it to his own data. JSON25 exports both statuses and
  null for absent events/source ID. We preserve source world, world grids, control projections
  and full proof of the palette.

The cover still requires source world status1 and accurate proof GPU/prawidQS and final
attachment komponentu/rigu. Tolerance was not increased, masking, shaders and source data were
not altered. CPU64/GPU64 MiB, retire, fence, graph and conditions for rejection of the capture
remain intact. No new code files or tests have been added. 0.23.2 / cvdc.20 / skinning API7 /
JSON25; mask6, owner1 and build ABI2 remain unchanged. Runtime correctness requires a new F8.

Verification of the release: Debug and Release correct; six ZIP files according to the Byte
Release tree, manifest cvdc.20/API7. Control of six prologues, both callsite +88, vtable Mesh,
tail-jump and the same attach/detach set have passed. We do not hook Compose or builder; there
is no hook 2e78c20 anymore. ZIP: 699014 B, SHA256
56960e8aa272256c2228163f8552789f3850d332edf4f6a7ca045f9f256c32f0. The previous ZIP 0.23.1 has
been removed; staging contains only 0.23.2. No package for the game was installed or the F8.
Required subsequent NPC captures in motion, caps and close face, with status control1
source world + GPU and cover.


## Both ways of publishing world — 0.23.3 / cvdc.21

Two capture 0.23.2 with 03:19:39/46 have 179/179 with accurate evidence palety/world with GPU
grid and 179 with receiving observations +88, but each has status6: no matching publication.
The caps contain only white contours. The observation of reception and status behavior were
confirmed by this attempt; the source world remained unconfirmed.

The previously missed sender 3dbbdc was identified. Native 328664 selects it for
an active skinned/garment object with an available skinning object and positive
entry count, subject also to the flag mask at +12a. The call is at 3286f4. The
identified morph path uses bfc9d9. Map 298860 writes the entry count at skinning
object offset +112. Method 930fd0 returns it to the update descriptor. The
observed samples have positive palettes and enabled=true. Sender-selection flags
were not recorded for every historical sample, so the exact runtime branch of
that group is unresolved.

Both senders usequeue vtable+80, statically identified handler 32c058. Normal message has
proxy+0, world+10 i bounds+40; the dealer copies the world without changing the value under
+20 queue entries 128 B, a bounce pod +50Receiver 32dbc6 transmits queue+20 as the third
argument of method +88There is no need to increase tolerance or match the quarterboard after
the error. Moving offset structure is not a difference in payload value. The second sender
adds references in package+8 and +80, keeping the same world/scale. Spany transformation
pack+60..78 remain empty: this publication route is not a synthetic variant of many instances.

Implementation in existing instance_owners.cpp and engine_250.hpp:
- the second hook 3dbbdc and its prologue 20 B; the verification of both callsite
  3286f4/bfc9d9;
- a signature of six arguments, with the fifth pointer and sixth boom on the stack; all go to
  the original exactly once, without changing. Caller uses the state of nonvolatile; we
  observe the entire sender with the calling of a virtual queue, without the designer's detour
  or a low mathematical helper;
- both senders trigger ObserveWorldPublication -> RecordWorldPublication before the original.
  This prevents the pick-up race with only later registration;
- common controls of the parent binding/source rig/child-local/native Compose, the actual
  world component and unit scale. Unrecognized binding preserves status4/3/5 instead of
  getting confirmation by the same selection of the sender;
- the same ledger and accurate position/quaternion/scale, proxy/generation/component/ epoch,
  ambiguity control, frozen appendix and existing full GPU proof;
- skinning references remain owned by silnika/kolejki. Our writer does not get indicators for
  additional resources. Budgets, cancellations and retire unchanged;
- five hooks assumed/unhooked together; incomplete setting unplugs the set.

The tolerance, QS control, mask or hair behavior or shaders have not been changed. API7 and JSON25
unchanged because transport/source world does not change the contract. Release: 0.23.3 /
cvdc.21, mask6, owner1, build ABI2. The runtime attempt is to confirm publication and
reception numbers, source world status1 and GPU status1 for the cover. The status6
disappearance itself is not enough: the subsequent shortcomings of bindingu/Compose must
remain explicit.

Verification of the release: Debug and Release correct. Seven prologues and six direct
callsites according to local PE; the same set of five hooks in attach/rollback/detach. We do
not hook a constructor or Compose. ZIP has six files byte-compatible with Release and manifest
cvdc.21/API7. Size 699170 B; SHA256
4d9cfd54be9166889c8b3f5e7520041f185f3999b88de3888575f97c39e72505. Removed the previous package
0.23.2; staging CPack contains only 0.23.3. No DLL was installed for the game nor any F8
attempts were made; further capture required.


## Review fixes for observation windows and actual enqueue — 0.23.4 / cvdc.22

The review showed two problems: the result of the old pickup could have been saved after the
window was changed and the Ledger included attempts to publish which queue could have missed.
In 32c058 path 32c1eb -> 32c500 returns true without booking an entry. The first problem
requires a freeze of context, a second proof of a specific acceptance, not an interpretation
of a bool or a change of tolerance.

The implementation remains in existing files. Sender of both variants creates only a private
nest copy of TLS WorldPublication. Recalls all arguments of the original exactly once. Source,
parent binding, local, Compose, world component, rig and unit scale are checked before copying
the sample. The skinning references still belong to the engine and the writer does not receive
them.

The new hook includes the entire 32c058 (bool(this,packet)) carrier, with no atomic manual or
left helper. The original is done exactly once, without our mutex. We copy before it:
generation, owner, payload, active buffer header (lane +267ba4, count +267ba0,
pointer/capacity under +267b80 + lane*16), engine/host frame. After the return both headers
and frame must be consistent, the counter cannot go back, and the range of observation is
limited. We do not reduce silently the number of NPCs or the size of the engine buffer to the
host budget.

Of the new indexes we require exactly one entry of 128 B for this proxy, with identical
world/scale, bounds (6 float, without padding), both references, flag and empty range of
multiple instances. Slot stores the world under +20, bounds +50, references +8/+10, flag +68,
count +7c. Other parallel proxy can not provide a matching entry. Applying calls for this
SAMego proxy invalidates the identification of both operations; we do not select the nearest
index or the last counter. Skipped/odrzucony/niejednoznaczny request does not provide proof.

Ledger is a map of specific slots. Known receiver with return 32dbcc indicates slot by the
descriptor-20h. Freezes its copy before calling the original, checking the
epoch/proxy/generation component and the entire payload. Marker consumed prevents the re-use of
the proof; with the new slot recording it is invalidated before the publication of the new
confirmation. Guard native 32dd84 and 26117fc checks the protocol to zero the proxy handle
after receiving; we do not hook these helpers. There is no global search for equal payloads and
select later attempts.

The generation of the world is separate from the watch_epoch palettes. It grows in
ClearWorldEvidence, also when replacing skinning_sources in the same watch_epoch. The pick-up
and handler of the queue copy it at the input, control it before the match and after the
original. The recall of the old generation does not save the result or decrement the state of
the new one. Active callbacks and pickups are counted by a short RAII scope, also at unwind;
after reset we do not accept the evidence until the old calls come out naturally. We do not
wait for them actively and do not stop the engine. It is also a protection from an unobserved
request before the new window is activated.

Overlaying odbiory/handler queues for proxies have status13
(overlapping_world_queue_operations). The senior ending callback cannot overwrite the newer
result. The owner is rechecked after the original. Maps and their conservative cost
node/bucket are included in the CPU64 MiB; overflow rejects the capture. Records with marker
consumed remain settled for reset, and the reuse of the same key is not counted as another
allocation. We retain full control of palety/QS/GPU, frozen append, retire and GPU limits.

### Review

Tracks were analyzed: true without allocation; false with no queue space; new entry; parallel
proxy; two parallel calls of the same proxy; change lane, header, or frame; reset before or after
freezing; change of source registration without new watch_epoch; reuse of slot; late old
callback; budget exhaustion. With ambiguity no proof, no fallback or increasing tolerance.
During the review, a separate generation of world and natural callback drainage were added to
cover the reset of skinning_sources and callbacks started before the observation was started.
rozmiary/offsety structures, arguments 4/6/2/3 and the same set of six attach/rollback/detach.
hooks were tested.

PE guards include a new handler, a reservation of atomic xadd, branch skip, calling both
senders via slot80, receiver slot88, cleanup/swap and previous prologs. No assembler, tools or
test files added. API7/JSON25 remain compatible; publication_sequence now identifies confirmed
acceptance (according to contract intent), without exporting entries addresses. Release of
0.23.4/cvdc.22. No trial in the game; static review does not replace runtime F8.

Release verification: final Debug and Release built correctly. 16 Prologue/protocol guardians
were compared to local EXE; six hooks have an identical set attach/rollback/detach. Machine
code Release retains caller return address at the entrance to the receiver and the boot of the
original by the destroyer view; queue handler has two arguments. A restatic review closed the
indicated P1/P2, with the protection of the source reset and both types of active callbacks.
This is not a confirmation of the lack of runtime errors or the completion of validation of
the skeleton. ZIP: 703171 B, six files identical to Release, manifesto cvdc.22/API7. SHA256
1d6d347462eb6eac1966771d3bded9e58724da6c1a6312f7a41efe49452c813aPrevious ZIP removed 0.23.3;
CPack staging contains only the current edition. No package was installed for the game and no
F8.


## Runtime attachment and both updates world — 0.24.0 / cvdc.23

Two capture 0.23.4 with 2026-11-14 01:49: 203/203 with accurate evidence of the GPU palette and
the grid world, but 203/203 world status4. Publication and reception existed, source world was
null. Old data do not allow you to assign a caller to each sample.

Identification of local PE 2.5:
- 329460 calls resolver attachment (slot d8) and 329890. The second function consists of a
  local +c0, saves the world +e0 and publishes by slot240 PRE 32a844. The old observation
  limited to ChildWorld/TLS promoter did not include this.
- ParentTransform +90 is a definition of entITransformBinding, not runtime attachment.
  Comparison of its handle with the runtime object of the children's board was wrong.

The hook propagator has been removed; the entire 329890 and 93a638. Preparation is performed
only for the observed NPC. Native 405ab8/4056c8 select ITransformAttachment in the incoming
part of the array attachments +70, to uint16 +80; full count +7c and capital +78 are checked
before and after reading. One entry of the attachment identical to the actual call, compatible
destination + is required40 and important week controllers. RTTI recognizes the parent chain
+10 to type from global 3bc2ec0. GetType decode as leaf mov rax,[rip+disp32]; ret, without
calling a foreign code. Constructor 202fcc copy weak source +30/+38 and destination +40/+48.
HardAttachment 3614618 / resolver 32b100 copy source world +e0/+f0. SlotAttachment 3030580 /
329a20 uses index +58 and 32a4d4; its equal result does not prove direct binding. Slot (21)
and unknown layout (22) are not available.

The identity card is not based on the similarity of the world. Windows x64
RtlCaptureContext/RtlVirtualUnwind play audited caller and nonvolatile records, without
changing the stack, breakpoints and hook shared resolver:
- 32a97d -> 93a638: attachment [RBP-30], source RDI, child [RBP-40], outlet RBP-20;
- 3296cd -> 329890: 40 B record in RDI: child +0, source +10, attachment +18, outlet RBP-20;
- 402a13 and 29b2fdd: RDI attachment, child RBX, source [RSI], output RSP+30;
- 92fc4a: attachment RBX, child RDI, source [RSI], outlet RSP+30;
- 246bdd2: attachment [RBP-30], source [RBP-40], child RBX, output RBP-20.
These indicators must agree with the specific attachment and update argument. Unwind has the
limit of 24 frames, stack limits, monotonous RSPs and SEH cover. Failure gives 47, various
binding/source 48, different child/output 49. 329555 passes root world without resolver:
status46, no binding guesses. 2456f8c constructs explicit world: status14/path8. Other
callers: status14. Callsites, prologs, resolver slots and native helpers are controlled with
PE. Callers both updates do not require additional volatile registers after call; left
constructor, Compose and resolver remain without hooki.

Before the update we copy the attached source/rig, source world and child-local. Clean Compose
works on its own copies. During the synchronized sender we again control attachment/list,
source/rig, update result, payload world and unit scale. The proof of the new queue entry,
pickup, apend, full GPU compatibility world/palety and QS, grafu/marker/fence is still valid.
Without the active capture update goes straight back to the original. Generation and passive
extinction now includes updates and both senders, not only queue/receiver. We do not change
the game with our own mutex around the original update nor read the later world back.

API skinning 8 adds update_path/binding_kind to rg_skinning_world. JSON26 retains these fields
and detailed statuses of 14.49: caller/context, no attachment, read or weak reference,
destination/source/rig, slot/layout, resolver, quaternion, Compose, result native/publikacja,
local/attachment/source modified, unit scale, epoch/generation and exact mismatches of
sender->queue. The new code does not emit overall status4. observation_status still retains
primary receipt reason. The sizeof budgets include greater proof; the limits of CPU/GPU and
overflow are unchanged.

Compilation and review do not confirm the runtime of all bindings or compatibility with the
temporal reconstruction of DLSS. An attempt is required in the game with movement, cap and
head.

Review 0.24.0: Many different attachments do not cause rejection. The identity comes from the
actual caller, not from the order or value of the world. One compatible entry of this
particular attachment is required; its duplicates give 43. The source component ID and rig
path are also checked during the publication.


Verification of issue 0.24.0: Debug and Release compilation by Visual Studio/MSBuild
successfully completed. A re-manual review included the selection of the actual attachment,
weak/source/rig, callsites and non-volatile records, granice/niepowodzenie unwind, TLS at
nesting, anulowanie/generacje, no mutex around the engine update, transport to the final JSON
and unchanged goal GPU/nakChecked. 17 PE sets of bytes, 7 direct callsites both update and two
slots resolvers vtable. The same set of six hooks is assumed, withdrawn at failure and
detached; the old hook propagator has been removed. ZIP contains six permitted files, byte
equal to the Release tree; manifest cvdc.23/API8. Size 706535 B; SHA256
27d728247943100f8c8f070be1857a8a7e0b440891a31385aedeecc5dff97bcbPrevious ZIP removed 0.23.4;
CPack staging contains only 0.24.0No game was installed, no F8 or runtime unwind test was
conducted.


## Attachment flags, evidence of selected drawing and diagnostics — 0.24.1 / cvdc.24

Four captures 0.24.0 with 2026-11-14 03:01:43/52/58 and 03:02:03: 155/155 with exact GPU
palettes and world grids, but 155/155 world status44, all path3/direct. with no GPU
refurbishment. Runtime confirmed the read-out of the audited caller, attachment and reference
source/destination; further checks were not performed. We do not have the stored 0.24.0 flag
value, so status44 does not distinguish bits.

Attachment+ Filter50 (bit3 required, bit1 excluded) comes from 403fd4, building a cache of
recursive propagation. It is not a universal test of attachment activity. 329460 calls
resolver from a particular queue record without such a veta. 32b100 for the recognized
HardAttachment copy source world and return true. AA044c sets bit1 after 4056c8, AA0558
deletes it; we don't call global bits aktywne/nieaktywne. The new permit is based on the
actual resolver call and unchanged controls callsite/attachment/source/child/output,
RTTI/weak, source/rigu, full world/Compose/local, unit scale and transport GPU. It does not
emit status44, but retains byte of flags and checks its invariability in AttachmentStableIt
does not support slots, unknown layouts, or root update without resolver. No flag observation
saves null rather than default zero.

The review showed a separate gap: PaletteEvidence stopped the world of the first attempt,
despite later recording a copy under another evidence_draw_id. Now, after the first successful
REGISTRATION of the copy, we freeze the certificate from the application of this particular
drawing. We do not change the first, unchanged history of the CPU or the initial world of the
grid. fence/marker/grafAll GPU Bytes palety/world and QS. After recording the copy there is no
next attempt to hide the non-compliance. API also checks the compatibility of the
world.evidence_draw_id with the correct drawing copy; non-compliance has status50. The first
rejected certificate does not disappear: each GPU sample saves its own world_status,
observation_status, path/kind, flags and numbers publikacji/odbioru. Any conflict of valid
source world and full certificates source/local Transforms remain permanent. The lack of a
certificate from another draft is not compared as an empty source and does not overwrite the
proof of the actual recorded copy. We do not choose the world after the slightest error or
QPC.

The 9 skinning API extends rg_skinning_world and rg_skinning_attempt. All copies and records
still include sizeof to the 64 MiB CPU; GPU budget/retire unchanged. JSON27 replaces the
ambiguous incomplete with three separate information:
- sample_collection_incomplete: sample collection incomplete to date;
- exported_samples_world_verification: no_exported_samples / incomplete /
  all_exported_samples_verified (only range of exported samples);
- skeleton_output_status: Unavailable / available_for_confirmed_bones_only.
These are not declarations of complete skeletons, all materials or temporal GT DLSS. Source
RGB, depth, and masks, hair/shaders and tolerances unchanged.

No new hooks or dependencies were added. The compilation itself does not confirm runtime
controls that were previously blocked by status44. Required attempt F8.


Verification 0.24.1: Debug and Release compilation successfully completed. A re-hand review
included: the source of the flag rule vs the actual call, unchanged checks
identity/rig/Compose/GPU and tolerances, selection of the application certificate when
recording a copy, no history swap CPU/world grid, persistence of conflicts and primary causes,
lack of re-recording, transfer of new fields via API9 to JSON27 and sizeof/budno tests or new
hooks added. ZIP has six permitted files, identical byte to Release, correct CRC and manifest
cvdc.24/API9. Size 708520 B. SHA256
be08bf545b50453d7cba269d039ba630daaf3ae1520a4015081549c7cefeec60. Not installed in the game
and not performed F8 on 0.24.1; runtime after removing the wrong flag goal still requires
checking in the game.


## Skinning readback scope — collector 0.24.2 / host cvdc.24 unchanged

In the capture of 0.24.1 with 2026-11-15 16:20:15, four visible NPCs had 10/10 correct
exported samples CPU/GPU/world. The main scene also included 9 draw ranges for NPC
1088,1099,1110,1143,1157, except for the observed set of visible IDs. UpdateSkin deliberately
did not read them, but OnOwnedDraw asked about skinning_snapshot and his RG_E_UNAVAILABLE set
the global disability flag.

Currently, WatchNpcSkinning publishes under g_instanceMutex a sorted set of requested IDs and
the actual result of host registration. OnOwnedDraw checks the range before requesting to
host. The range outside the set is still in the diagnostics of owners and masks, but does not
cause a skinning error. The deficiencies inside the set, failed registration, world conflicts
and memory limits still mean incompleteness. The set is kept by the final load and frustum
changes; it is not copied from the later mask. Stop/anulowanie will zero the scope. The frame
result has its own ID and counter, so the release of the pins does not change the saved JSON.
The IDs are counted in the collector's budget. Cancelation cleanup after registration moved
beyond the mutex callback because StopNpcSkinning also blocks it; there is no recursive lock.

JSON28 adds sample_collection_scope, sample_collection_npc_ids, watch_registration_result i
skipped_out_of_scope_rangesSources not changed REDGraph, host manifesto, API9, masks, shaders,
source world, QS or tolerance. Quality rule frames with missing postaciami/ciaThe current
setting assigns a qualification to the Python dataset; mod retains technical controls and
saves source material with obvious shortcomings. Detection of omitted objects and offline
qualification are not part of this amendment.


Review 0.24.2: Debug and Release compiled by Visual Studio/MSBuild. Manual review included
compatibility with registration arguments, behavior by reading and frame reset, lack of
queries outside the set, preservation of registration errors and readings inside the set,
stop/anulowanie, lack of recursive lock and own copy ID in the writer. No tests or hooks
added. ZIP: six files, correct CRC, identity with Release. DLL and manifest REDGraph are byte
identical to 0.24.1. Size of 711328 B; SHA256
f44c477561635ee8f95ecda296af3b24bfebd3c6f5b765b3f972968398fb71c4. No games were started and no
F8 attempts were performed on 0.24.2. The target frames qualification with the omitted
characters belongs to the future Python application; mod is responsible for technical
capture, and the recording is not accepted for the dataset.


## 0.25.0 — GPU camera and DLSS input

Host 0.6.0+cvdc.25, camera API 1, JSON29. host/build-info fields added at the end; other APIs
and tolerances unchanged. Collector requires exact buildu/API.

engine_blocks.cpp retains the BufferRef record cb12 and passively watches public Streamline
exports. The plug-in at BaseInitialization and symmetrical files include SetConstants, SetTag
and EvaluateFeature. The callsite SetConstants 7eecb8 in engine_250.hpp has been verified in
the local EXE 2.5. We do not hook a new engine leaf and do not block the originals with Mutex.
Fixed/tags are frozen before Evaluate, and match includes token, viewport, frame/view, command
list, actual resources and extensions. The observation is limited to the selected frame; they
do not overwrite its next renderings while waiting for GPU.

Public contract x64 Constants: BaseStructure 32 B, projection +32, reverse +96, jitter +352,
position +376, Axles +388/+400/+412, near/far/FOV/aspect +424We control GUID and versions 1/2.
Resource, ResourceTag and ViewportHandle have separate GUID and version 1. FrameToken is only the
key of identity when calling; we do not call its methods or export the address. ABI sources:
https://github.com/NVIDIA-RTX/Streamline/tree/main/include (sl_struct.h, sl_consts.h,
sl_core_types.h, sl_core_api.h), without SDK update. SR feature=0, RR=1001; FG is not a proof
of overscaling.

instance_mask.cpp copies 40 of the lines by the actual VS descriptor b1, solved from the known
graphics root table/mapy CBV. It requires a full viewport, a known heap and approved graph.
Private UAV/readback has a frame/draw marker; snapshot checks the Fence. After dispatch we
play graphics root, heats, tables, and PSO. Zasoby/pipeline goes through a retire. Two
committed buffers to 128 KiB, included in the cost of the mask. A copy without
readback/markera rejects the capture.

Once again, 2369 VS has been removed from both clipped cache games. 1650 had a direct string
b1 rows 28..31 to four SV_Position. Further trace xyz to subtract integer origin from row 38
and conversion /131072 left 1048 variants. Qualification checks the actual trade cb1, common
xyz and string fmul/fmad/fadd to StoreOutput, instead of the material name/presence of the
register. The sorted HASH and SHA256 canonic hash+LF are in the manifest; cache sources are
common with skinning_shader_audit. Without distribution bytecode/deasemblacji..

render_collector.cpp compares the full projection of the GPU/CPU data to the real original,
for three depths and different x/y. Budget results from float epsilon and conditioning the
calculation, not from matching in pixels. It also verifies Streamline and jitter (clip
+2*jx/w, -2*jy/h), without searching for another character. Only the full chain allows the
projection of Streamline without jitter to post-DLSS. Lacks remain in metadata, without a
false verified flag.

camera_check is on RGB after DLSS. pose_check uses a new projection after its confirmation.
Depth/maska remains native and the temporal compatibility of each DLSS pixel is not declared.
The change does not implement Python.

In addition, the same control was followed by the other 2019 VS from both caches: 453 variants
statycznej/innej geometry fulfilled the full projection and origin contract. The final catalog
has 1501 hashy (1048 from the skinning collection + 453 others). Camera proof does not require
owner/NPC ID: UNKNOWN_OWNER is allowed only for viewing the camera from the audited draft.
Other flags, zero draw, unknown viewport/binding and no graph proof remain a lock. This does
not change the qualification of owners or mask filters. This allows certification also in the
frame without NPC if the recognized VS scene is used.

Verification of issue 0.25.0: Debug and Release built MSVC 19.51 / CMake / Ninja. Review
included the compatibility of public ABI and callsite, playing back the state of graphics,
marker/fence, resource retire and pipeline, selected frame window, pre-Evaluate
constants/tags, version change when calling, identity listy/zasobThis, zero draws, unknown
owners and the lack of NPC and the lack of promotion of unverified projection. CameraJson and
she was parsed with a strict JSON parser for three states, null/NaN/Inf ZIP has six files,
correct CRC, manifest and DLL byte according to Release. Exporter audit and control files
removed; one ZIP remains 0.25.0. The game was not started and the F8 was not executed; the
pass of certificates and DLSS caps require user testing. ZIP: 739720 B; SHA256
971ef4592e9e0acc71025442946423498c915a83aad84096d8ed43044be76099.


## 0.25.1 — historical approach, replaced after review by 0.25.2 — depth geometers and the entrance of ModifyDepth to DLSS

Host cvdc.26 / camera API 2 / JSON30. The new function of camera_depth_snapshot is at the end
of the table; the previous features and input systems remain. The API mask 6, skinning API 9,
Owner API 1, or tolerance. The collector requires a compatible host. The new
identyfikatory/callsite and PS hash are in engine_250.hpp.

Reason 3/3 Locks 0.25.0 there was a comparison of different depths: a record 61f178d4, DLSS
debf0c27Native 77e537 declares debf0c27; 77f26d downloads his TextureRef, 77f2e3 transmits to
manager 228f210, tag at 228f47b (internal 3 ->public BufferTypeDepth=0 ed 2290540) goes to
SetTag 2e818d9. Evaluate callsite 228f815/return 228f81b is now controlled. Public ABI does
not require a new engine hook. node_shaders.csv upstream has an old hashe: actual cache 2.5
has WeaponDepthCorrection e8544afe49d22533c310e38b5da3c9cc.

Audit of this PS: the only Texture2D<float>t0, point Load, depth<0.9f returns unchanged; the
second variant reconstructs depth, among others by cb1/cb12, and saves SV_Depth. There is no
basis to call ModifiedDepth with identical bit. The limit of float32(0.9) comes from
comparison in shadera. We do not extend tolerance.

engine_blocks freezes tags and before Evaluate runs private depth readback. instance_mask
copies the 0 plane of a real resource from the tag. render_flow provides internal
flush_pending_for_list: checks the list with TLS and materializes already queued barriers with
the same function as flow_transition. Only then we require the observed NPSR on the same
list/epoch. CopyTextureRegion ->readback, own frame marker, accurate restoration of the
original flags. None of root/PSO/heaps are changed. The allocations are limited by budget and
go through retire together with the attached source.

frame_readback holds a separate reference to ModifiedDepth from the same pre
callback, view, and frame. After the fence, camera_depth_snapshot checks the
source, size, marker, and entire float32 payload bit for bit without an epsilon.
Any difference at native<0.9f prevents confirmation. Other differences require
the known ModifyDepth PS to be observed in the approved graph. Record rejection
counts as well. Reasons include 1 for unknown binding/state, 2 for format or size,
3 for budget, 4 for allocation or mapping during recording, 5 for Map after the
fence, 6 for marker, 8 for multiple Evaluate calls, and 9 for an unknown list/TLS.
Missing evidence leaves camera status unverified. Reject the capture on a recorded
copy error.

We're not changing. resource_match_mask au 7. Separate dlss_depth_correspondence describes the
source relationship, not the identicality of the corrected pixels. The new field does not
declare a full reconstruction of the gun correction or the temporal segmentation of the DLSS.
The values of the corrected depth are the game's observation, and their qualification belongs
to Python. Null/nieobsLuged tag invalidates the older resource, and the validator removes the
earlier flags on recheck. The old fixed string binding=unverified in the log was replaced by
the result of the actual control.

Verification 0.25.1: Debug and Release built MSVC 19.51 / CMake The review took over the
native chain. tagu/evaluatethe actual FVCs ModifyDepth and its threshold, plane state 0, flush
queued barriers on the same list, restore full flags, marker/fence, retire, budget and many
Evaluate. Additionally: zeroing old flags, nullification null/nieobsLuged tags and failed
SetTag/SetConstants instead of maintaining prior evidence. The actual validator and export
were compiled on the one hand CameraJson, giving the saved GPU/cb12/SL matrices of three shots
0.25.0 and modeled proof of depth. All three went further checks; deliberately wrong pixel
outside the correction range blocked the result and removed the previous Verified. JSON
sparred strictly. This is not a verification of a new GPU copy in the game. Working files have
been removed; no constant tests/tools have been added. ZIP has six files, correct CRC and DLL
byte according to Release. No F8 on the new version. ZIP: 744445 B; SHA256
d1063634994ee4e6c8df49ae9ebc9dc5f20441041f2fcff45100d0c28c0a1530.

## 0.25.2 — patch after review of camera and depth

Host cvdc.27 / API camera 3 / JSON31. Replaces the pass rule with 0.25.1: PS ModifyDepth
itself and native==0.9 do not show calculated correction. Each difference blocks
gpu_link_verified; correction_verified=false. The observation of a particular draft binds the
audited PS to the actual DSV (watched creation/ copy of the descriptor), frame/view and the
approved graph node. JSON records producer_draw_id and the compatibility of the trade fair
with the tagged depths. This is not yet proof of the t0/CBV reading nor of the full recovery
of the corrected payload. These deficiencies are explicit; we do not raise tolerance and do
not promote them to the certificate.

ResourceLifecycle: OnlyValidNow=0 is copied before the original SetTag. The copy and
references of COM are created during the period of validity of the resource; at Evaluate we
use only identity, never deference of this tag. UntilPresent=1 i UntilEvaluate=2 are copied
before Evaluate, according to the contract. Tag 2 is invalidated after calling, also with
error. Unsupported lifecycle and next chains (including PrecisionInfo), duplicates of relevant
tags and the ephemeral RGB cannot confirm the later image. Known plane state 0 It might still
be. DEPTH_WRITE: After flush barriers we copy and accurately restore the state, without
guessing the future NPSR. Same root/PSO/heaps are not changed.

Snapshot has tag_accepted and evaluation_linked, its own marker/fence and the budget of the
aligned allocations. Multiple Evaluate cancels the certificate instead of choosing a
convenient result. The markera/Map error of the recorded copy rejects the capture also when
the source is ambiguous.

The verification of the camera matrix is independent: GPU VS b1/cb12, token/list/view, RGB,
extents, position, axles, reverse projection and jitter still have to pass the controls. Only
then does the overlay use the observed projection without jitter. The lack of a depth
certificate remains a separate result and does not pretend to be a matrix error. This does not
mean the confirmation of each DLSS temporal pixel. API 3 adds fields to rg_camera_depth,
retaining the prefix and limited write of struct_size client. Table rg_host unchanged, other
APIs and tolerances unchanged.

In-game reception: one pack with both DLL; two similar shots with shared scene, movement
NPC/kamery and comparison schowanej/wyciTo judge the camera separately.verification_status and
dlss_depth_correspondence: status/reason, tag_lifecycle, snapshot_timing
(1=SetTag,2=Evaluate), tag_accepted, evaluation_linked, producer_target_matches, differential
counters and gpu_link_verifiedNo full proof of correction is expected explicit restriction,
non-acceptance of unproven values.

Verification 0.25.2: Final Debug and Release past MSVC 19.51 Ninja CMakeA re-view included a
lifecycle, the expiration of tags and many Evaluate, behavior markera/fence also with an
ambiguous source, limits, retire and API prefix compatibility. VerifyCaptureCameras i
CameraJson on the matrices of three recorded images 0.25.0, with model depth reading result:
accurate compatibility, depth difference, no depths, incorrect extent and unconfirmed
Evaluate. All controls have passed, JSON sparred strictly. This is not a sample of new GPU
hooks/reads in the game. No regular tests have been added. ZIP: six files, CRC correct,
content byte according to Release and manifest. Size 745877 B, SHA256
7ea81ce1f8f8b947efb898d76fa9e21e98387f8e847f3beec0df455c7c7c7d1f.

## 0.26.0 — full audit of the producer of depths and DLSS inputs

Host cvdc.28 / camera API 4 / JSON32. Scope replaces ban on any differences with 0.25.2:
approval now requires full proof of the original producer's calculations, not exception
for the range >=0.9. The camera remains assessed independently.

Identified gaps 0.25.2: mask_submission_nodes collected only RenderElements, so ModifyDepth
always dropped in g_allowedNodes; the observer additionally rejected RG_DRAW_SYSTEM and
depended on the NPC road. The history of the states had only eight entries per thread, reset
with arm/rearm and ClearState. reason=1 included several conditions, so the old logs do not
indicate clearly who stopped the specific copy. We do not present each of these problems as
the confirmed cause of each old capture. The new version removes these gaps and separates the
reasons for rejection.

Implementation in existing files:
- graph_probe.cpp allows unambiguous ModifyDepth on the same verified submission string of
  type 1 between clear and copy.
- passes.cpp calls for a separate observation of the actual fullscreen of the draw before
  callbacks of customers, without depending on NPC mapping.
- instance_mask.cpp keeps the continuous history of list/generacji, attaches the identity of
  COM and does not lose the status when submitting the list to another worker. Reset starts a
  new generation; ClearState retains resource states and active queries. The register is
  limited to 256 list, 1024 resource/list, 64 resource/stock and 131072 state entries
  globally. Lost history becomes unknown; overflow in active capture rejects the attempt.
- Hooks CreateSRV, CreateCBV, CreateUAV and both CopyDescriptors track t0 including
  invalidating the descriptor overwritten by another type. We do not decode the handles. The
  identity is derived from the actually related shader-visible head and its observed content,
  and the records from the current root definition of the 2.5 engine.
- Audited hashe: PS e8544afe49d22533c310e38b5da3c9cc, VS ebc6c7bdf5bebf6cefabffb9feab42d9
  (SV_VertexID, fullscreen triangle, lack of VS resources). PS reads only t0 and b0/b1/b6/b12,
  saves SV_Depth, without UAV/discard. Identifiers and registers are in
  engine_250.hpp/UPSTREAM.json. Bytecode games or deasemblations are not included in
  repo/wydania.
- Observer requires direct command list, root identity with real PSO, known tables/heaps, full
  viewport/scissor, correct SRV/DSV type, separate input/exit resources, depth ALWAYS/write
  ALL, colorless, stencil, predication and aktywnych/nieznanych questions. Allows 3x1 only,
  including RG_DRAW_SYSTEM. Cull state must pass audited fullscreen VS.
- The original VS/PS and the bindings draw for a private DSV in the same format; a separate
  readback replay is created. The run is independent of the previous content of the target
  depth (full ALVAYS draw without stencil/discard/predykacji). We do not change the Shader to
  a permanent label and do not play CPU arithmetic.
- Design CS copy b0/b1/b6/b12 (33/54/7/157 float4, including alignment b1) along with the
  frame/audit draw marker. All allocations and setups end before the first change in the list
  status. OM, PSO, graphics root, heats and all known tables are restored; the engine cache is
  invalidated.
- Three copies of the images have separate frame/draw/kind. markers After having seen all,
  also when another part of the audit is not available. The Map/markera error of the recorded
  copy rejects all capture. Many of the drawings are ambiguous. Committed allocations are
  counted with the alignment in the GPU budget of 512 MiB, and sources, heads, pipeline and
  buffers retain the retire also after cancellation.

Condition correction_verified:
1. The input SRV is the recorded depth geometers and all its pixels are equal.
2. The whole score of the original draw is bitally equal to the replay of the original
   shaders.
3. The DSV result is a resource actually tagged for DLSS and has an identical payload.
4. Markery/fence, constant, unambiguous and SetTag/Evaluate/frame/view/token/ viewport/list
   are subject to checks. We do not use epsilon, fitter or derogation for the range of weapons
   itself.

API 4 adds the fields rg_camera_depth and camera_depth_audit_snapshot and camera_depth_pixels
at the end of the table. The older camera_depth_snapshot retains the prefix and respects
struct_size. Collector requires an accurate host build. producer_draw_id is the local audit
number, not the NPC owner's ID.

After a successful readback, save pre_dlss/dlss_input_depth.dds as R32_FLOAT at
internal resolution. It shares the atomic write and disk budget. The explicit
RemovePending list includes it for post-crash cleanup. JSON records availability,
source, format, and pitch, with null for missing data. Keep existing depth.dds and
masks. Raw weapon and hand geometry depth uses specialized encoding, so use normal
scene depth for unprojection. The actual DLSS input uses the renderer's input
resolution and depth encoding. Output RGB pixel accuracy remains unverified.

S.L. read-reason separated: 11=None listy/zasobu, 12=No generation, 13=unseen resource,
14=unknown plane, 15= unsupported list, 16=COMMON without proof; 9 is missing kontekstu/flush.
Producer reason is a named enum rg_depth_audit_reason: 100 no drawing, 101 ambiguity 102.113
control grafu/drawu/PSO/stanu/wiNarrow/setup, 119 the CPU exception, 120 Tracker limit,
121..129 Map/markery, 130 size, 131 Map tag, 132 Geometric input, 133 replay, 134 wynik/tag,
135 No confirmation tagu/evaluate. The reasons and all the counters are in JSON/logu.

Receipt of this version requires one pack and F8: hidden gun, knife, gun, rifle, movement
kamery/NPC. For correction we expect producer_status=2, correction_verified=true,
constants_verified=true and full number of pixels at zero
producer_input_differences/replay_differences/producer_tag_differences. Different_pixels
native-vs-DLSS can be positive: it must result from the confirmed producer. We
individually check the image of the new DDS and the existing pose_check after DLSS. We do not
consider this result to be achieved on the basis of the compilation itself.

Review supplements 0.26.0: The certificate also requires compliance of GPU cb12 with the
components actually read by PS: rows 21..24.xyz and 27.so the comparison is bit;
shared_camera_different_words retains the differences of the entire block, and
shared_camera_used_word_mismatches includes the components used. Changing unused
ekspozycji/paddingu does not pretend to change the camera. GPU b6 must have a scale=(1,1),
offset=(0,0) and clamp retaining pixel indices. Both checks are required for
correction_verified; separate fields reveal the score.

The audit requires the compliance of the observed root, PSO, native root of the device
(+0x1410638) and context cache (+0x3d8). RestoreState 2fa5278 and its callees 3e3be8/3e3c18
have been tested in the local EXE 2.5: they play both root signatures and heads; then we play
all known graphics tables and original PSOs. Subscriptions of the original draw are frozen
before the operation of the observers so that zmiana/inwalidacja their cache does not remove
events for other customers. New offsets are in engine_250.hpp; historical file names have not
been changed.

The full scissor may be larger than the viewport, but it must include the whole image. SRV
MipLevels=UINT_MAX is only allowed with one cup. Scalar t0 requires first channel mapping on
memory component 0. Read-only stencil in the original DSV does not change the course without
stencil; private DSV has NONE flags, and the original is played unchanged.

Producer reason 136 means the various components of the cameras used, 137 other pixel
addressing. Reasons 140..166 separates in detail the lack of generation, state OM/root/
heaps/viewport/scissor/predication/querynative root/cache, individual t0 and b0/b1/b6/b12,
DSV/SRV and nieznany/niewa simple state of entry and exit. Their names are an enum in
rg_host.h; we're not going back to aggregate reason=1.

Maintenance ClearState and predication was checked with Microsoft documentation:
[ClearState](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-clearstate),
[predication](https://learn.microsoft.com/en-us/windows/win32/direct3d12/predication)COM slots
were tested programically with the vtable used Windows SDK 10.0.26100.0: Device
CBV=17/SRV=18/UAV=19/DSV=21/Sampler=22/Copy=23/Simple=24; GraphicsCommandList
Reset=10/Clear=11/Viewport=21/Scissor=22/Barrier=26/
BeginQuery=52/EndQuery=53/Predication=55Sampler remains intact.

Review and control 0.26.0:
- The verification of native root/cache and the retention of other clients' subscriptions has
  been completed. The audited VS uses only SV_VertexID, so we do not reject PSO solely for the
  existence of unused input layout.
- ClearState/query lifetime, separated EndQuery timestamp from other questions, predication
  control, limits, generations and reasons for source/target states.
- The current audit reading and tracking features of the buffers and Map results models and
  the COM/native callbacks have been compiled on a single basis. The 38 checks passed: full
  correct string, differences in each segment, camera and pixel addressing, damaged markers, Map
  errors, lack of fence, ambiguity, failed tag/evaluate, older API prefix and limits, more than 8 lists,
  transfer of the list to the worker, query/timestamp, Reset/ClearState, plane transitions,
  split/aliasing and history before the arm.
- On the matrices of six actual 0.25.2 shots with weapons, the current VerifyCaptureCameras
  and CameraJson were compiled. The 36 scenarios passed (6x6): accurate depth, difference without
  proof, full model proof of correction, incorrect values, no reading and incorrect extent.
  JSON six cameras and the available/missing additional image were paired strictly, without
  NaN/Infinity.
- Both local shader caches are sizes and SHA256 compatible with the attached audit manifest.
  Vtable slots and native code RestoreState checked independently. The controls used do not
  mean making new hooks, replay and GPU copies in a working game. Runtime requires receiving
  this package.
- No regular tests or tools have been added; work files are removed after checking.

0.26.0 edition: Final Debug and Release built MSVC 19.51 / CMake / Ninja, including design CS
audit by DXC Windows SDK 10.0.26100.0. ZIP contains six files, CRC correct; DLL and licenses
are byte-compatible with Release, a manifest with source UPSTREAM.json. It does not contain
user settings, PDB, logs, game shaders or work tools. Size 760992 B. SHA256:
728e7ad7369f71c97fc125cb6f0b406f01c5b75542cf1560261ff14ff2e7ccd8. New F8 attempt in the game
was not made.


## 0.26.1 — the time of life of the register of the letter and log of rejection

Host cvdc.29; camera API 4 and JSON32 remain unchanged. New values enum 167..170 extend the
reasons for errors without changing the layout of the structures and API functions. Compliance
checks, tolerances, shaders and limits remain preserved.

Two attempts by F8 2026-11-16 about 12:17:58 and 12:18:18 on 0.26.0 ended with a general
message about replay/readback. The attempts did not publish files. Log did not preserve
producer_reason or audit_readback_failed, so the historical rejection branch cannot be
explicitly reproduced from these data.

A recognized defect in instance_mask.cpp: the 256 table of entries attached each COM list
encountered to the end of the session. No release of entries resulted in a permanent
exhaustion of the register after the trading of 256 objects, regardless of the number of live
lists. A one-time attempt of the actual list of D3D12/WARP played a problem before the change:
256 completed cycles, 256 retained entries, registry_full=1.

The repair uses the existing standard in the host to check your own COM pin: before and before
refusing registration releases entries without external owners. Final release takes place
outside the mutex. It does not add a hook release, it does not remove the story of a living
letter, it does not increase the limit. 256 correctly tracked lists are allowed; registration
failed 257. causes an error. The first error remains in a given sample also after a later
release of the site. Reasons: 167=list_registry_full, 168=list_resource_limit,
169=global_state_limit, 170=state_allocation_failedThe next arm begins a separate evaluation.

frame_readback.cpp builds an error description before anulowaniem/zwolnieniem snapshot: frame,
completed_fence, api_result, snapshot_status/reason with name, producer_status/reason with
name, draw/draws, recording_generation, audit_readback_failed, constants_verified,
tag_accepted and evaluation_linked. Separately reports the production stage of the player
replay, tagged readback/pixels or the API contract error. The camera rejection includes
frame/fence/status/failure_reason/draw. capture.cpp adds the request and phase
preliminary_visibility/final_capture/file_write. Errors continue to reject the entire attempt;
we do not publish diagnostical bad copy.

One-time attempt at the final register on D3D12/WARP passed: 600 subsequent cycles
creation, close, and release, recovery of unused entries, preservation of history exactly
256 live list, rejection 257., permanent sample error and new generation without inherited
history. The actual formatting functions have been checked for 14 The critical reasons for the
producer and the Snapshot marker error; the description remains after zeroing the source
structure. Independent review picked up and improved misrecognition of the filling itself 256
Overflow entries; no further specific problems have been reported by the re-view.

These checks confirm the defect and repair of the register and the durability of the
information in the log. They do not prove that the register has just blocked historical
attempts, nor replace the reception of replay/GPU in the game. After installing both DLL, the
reception includes several F8, also after a longer gameplay, without weapons and with weapons,
and with the movement of kamery/NPC. We perform the depth/kamery compliance assessment from
files and detailed log of this version.

The release of 0.26.1: Debug and Release was built MSVC 19.51 / CMake / Ninja. Other previous
vendor warnings about std::filesystem::u8path; new files did not report warnings. ZIP has
exactly six permitted files; CRC is correct, by default content with Release, a
source-compatible manifest. Size of 763530 B; SHA256
b742c0fbbdd42fa4976acf5875a59cdfdd03f30186bd3b297563d24c1e1fbc44. No new F8 trial was
performed in the game. One-time control files and previous ZIP 0.26.0 were removed after
checking the new package.


## 0.26.2 — closing two audit gaps with review

Host cvdc.30; public camera API 4 and JSON32 remain structurally consistent. Shaders,
tolerances, limits and compliance criteria have not been changed.

- instance_mask.cpp: 65. a separate sub-strain when intercepted sets the first permanent error
  171=subresource_limit before losing the story. The next barrier does not remove the error.
  Outside the capture window, the story remains unknown without a certificate. The enum value
  has been added to rg_host.h and the error name in frame_readback.cpp.
- engine_blocks.cpp / instance_mask.cpp/.hpp: the acceptance of SetTag is separated from the
  confirmation Evaluate. Begin cancels the earlier depth link and gives the internal token.
  Finish only approves it after the original and control return of frame/view/token/viewport,
  one evaluation and invariability of constants and tags. The listy/zasobu binding and tag
  acceptance are still required. The second Evaluate, original error, change of observation,
  cancellation and old token do not confirm the depth. The series will survive the rearm; the
  token and test counter are zeroed at the retire. The original is called without mutex; the
  commit is outside of g_slMutex. For the lifecycle 0 we do not read the expired tag again,
  and the lifecycle 2 also expires at the error.

Prior to the one-time revision, the reading of the actual functions showed no error for
65. substock and six incorrect positive statuses in Evaluate scenarios.
After the change, the border control includes 64 entries, repeated entry, overflow, recovery
without erasure, booking and loss of history outside the capture. Twelve Evaluate scenarios
have passed with modeled native responses: correct single evaluation, duplicate, change of
tags/fixed, nesting, error, cancellation, frame change, lifecycle 0/2, lack of certificate
during the original and late termination before the warning. The current function code has
been verified without adding a permanent set of tests. This is not an attempt by
GPU/Streamline in the game.

A re-independent review found no blocking errors in both amendments; it also checked
duplikaty/zagnieTokens, tokens, lifecycles, and order of Mutexes. 19.51 / CMake / Ninja; other
known vendor warnings std::filesystem::u8pathZIP has six permitted files, correct CRC and
content identical byte to Release and source manifesto. Size 763802 B; SHA256
e5c95f51629a89bbf427be7e3d59eed9cdf2e338a52c133353675815f485c038No rehearsal in the game.
One-time control files and ZIP 0.26.1 removed after verification of the new package.


## Reconnaissance after the 0.26.2 test — first use of textures (2026-11-16)

Scope: Local EXE analysis 2.5 and the proposed amendment; without implementation or new
package. Both completed shots 13:10:00 / 13:10:22 have reason=13 (no resource in DLSS history)
and producer_reason=163 (no entry state ModifyDepthIt didn't happen. replay/porescrow; these
are not depth differences.

The EXE confirms the following mechanism, which the earlier registry omitted.

- TransitionTexture 337264 calls 337380 on the context tracker at +538. A new
  entry receives state sentinel 80000000. The first-use path 3375DB -> 337C78
  records the requested state in tracker+70 (context+5A8) and the current local
  state in the entry, without calling the barrier enqueue function 3377D0.
  Per-subresource paths use the analogous deferred array at tracker+D0.
- FlushPendingBarriers 3E3BB4 reads only context+528/+534 and calls COM
  ResourceBarrier through vtable+D0 (slot 26). It leaves the +5A8 map unresolved.
  A flush alone is therefore insufficient to populate our Binding.states.
- The first-use resolve path is 3E66DC -> 337F20. It uses the shared device state
  registry at +1AE39C8 and a separate context prepared for barriers. 3E7B5C
  iterates contexts. 22EF830 calls this step when assembling work. 3E6CFC merges
  requirements from two context sets. Evaluate their actual submission order.
- ModifyDepth Execute 7F476C retrieves geometry 61F178D4 and modified DEBF0C27.
  The recorded graph confirms both requests in PostGBufferOverrides/m5.
- ApplyDLSS Execute 77E4C8 obtains DEBF0C27. Tag wrapper 2E8175C calls slSetTag at
  2E818D9 and TransitionTexture at 2E818F0. For the input depth tag (caller
  228F404, type=0, read flag=1), it passes C0. This observation applies to the
  audited engine path. Require separate state evidence for other variants.

Cause of the gap: Binding.states is history explicit only one barrier listy/generacji. It does
not contain the local state of the first use known to the engine, accounted for later. Enlarge
the register, remove the old pins or reflush do not add this missing road. Historical logs
frames do not store tables of natives or prologues: the mechanism itself is confirmed
statically; the certificate of its execution for a specific capture must be collected.

Proposed implementing scope (for approval):
1. engine_250.hpp: verified points and layout for this version of the game.
   render_flow.cpp/.hpp: read the current local state and first use with the identity of
   TextureRef/COM, kontekstu/listy/generacji and the plane. Do not use the later global state
   or sentimental as COMMON.
2. Watch the settlement of the first use and connect to the actual work prepared before the
   list. It requires proof of transition or verified lack of need to change the state, with
   control of the same identity and generation. Do not move the state from any other list
   according to CPU time.
3. instance_mask.cpp: copies use the observed local state, retain the exact flags and the
   original state after the copy. The proof is pending for the control of
   rozliczenia/submission and the existing markers/fence. No required proof can be created by
   correction_verified. Reveal the origin and result of the proof in API/metadanych while
   maintaining the old prefix and versioning. Keep all comparisons of images, replay, cameras
   and Evaluate. The new road concerns the confirmed first use. It cannot be a general
   fallback after overflow, split/aliasing nor a loss of history. Such previous rejections
   remain valid until there is no separate complete proof; the current native entry itself
   does not erase the cause of the unknown state.

The reception must show real copies and complete comparison counters for both textures, not
only lack of reason=13/163. Verify also no-op first use, separate barrier list, Reset/ponowne
use context and explicit lack of proof. Without runtime we do not declare a confirmed
correction_verified or a close of this stage. In this analysis no change of the code or user
capture has been made.


## 0.27.0 / cvdc.31 — first-use and safe Shader reading

This range of analysis has been accepted. The implementation replaces the idea of direct
barriers COPY_SOURCE on the original reading textures: during the review, it has been shown
that merging contexts can extend the requirements of the read flags after the body has been
recorded. Returning to a narrower local state would then be incorrect, and subsequent
rejection of proof would not reverse the error of the GPU command. The user separately
accepted his own shader without changing the source's state.

Files: existing engine_250.hpp, render_flow.cpp and internal.hpp (there is no separate
render_flow.hpp), instance_mask.cpp/.hpp, rg_host.h, common CMake and
frame_readback.cpp/capture.cpp collector. The own HLSL remains embedded in the file
instance_mask.cpp; CMake generates only working headers VS/PS in build. Host cvdc.31, camera
API5, JSON33; the old field rg_host and prefix rg_camera_depth remain consistent. Wrapper
audit respects struct_size of the older client.

Reading native maps: 32 B header, 20 B (next/hash/key/StateRange), control of repeated header
and entry, limited string transition. Subresource plates have ptr/uint32 capacity/uint32 used
(A1FDA8), not 16-bit used. Write first/count in StateRange remains 16-bit. None, sentimental
or incompatible local domain required does not form a state. Current TextureRef indicates the
same fastened COM text. Before and after resolver we also check the COM current context so
that the popoling contexts do not attach a new list to the old pin.

337F20 is observed in three verified callers: 3E679D, 3E70AB and C3F1BE. Whole-sender 3E6CFC /
caller 22EFB73 retains the context of merging by TLS. Callers have also been tested for live
volatile registers; the originals are called without our muxes. Prefixing the episode before
the original allows you to observe the real barrier from the resolver; no need for transition
results from the read condition, not from the lack of callback. Transfer without your own
first-use requires an exact anchor of explicit prefix history. The local entry or any equal
payload of another list is not enough.

Queue ExecuteCommandLists slot10 freezes generations before and after the original and stores
the actual order on the same direct queue. Applying, duplicate, reverse order, reset and old
epoch block the certificate. The active call counter also includes a period outside of the
army so that the rearm does not hide the old work. Claim and each episode enter into the
existing budget of 131072 entries; 8 slots / 256 episodes is a memory limitation, never
permission to shorten. The overflow has a reason172 and rejects the capture. Cancellation
slows the entries and returns COM to the retire outside of the mutex. No settlement retains
the status of pending/unavailable, does not confirm correction_verified.

Own FVC Load/asuint uses private RTV R32_UINT and SRV sources float; the original texture does
not get barriers. PSR/read The unions come from observation. Target ModifyDepth still needs
exact DEPTH_WRITEWe're playing graphics. root/tables, compute tables, heaps, PSO, OM,
viewport/scissor and topology. root/constants/root descriptors are not changed by this
process. The change in heaps invalidates both domains of the tables, therefore compute has a
separate observation29/31. SetPipelineState1 slot75 invalidates PSO graphics knowledge. Slots
and QI version4 were verified in the used Windows SDK; starsze/interfejsy The native GSroot
contains only tables: 1.0: 108c7e0 -> 108cb24 -> 108cba4; 1.1: 2fa4ddc -> 2faa154 -> 2faa020.
Both creators save the device+1410638; helpers enter the full parameter32B type0. We do not
transfer this assumption to any root of any other mod or other version of the game.

API/JSON retains three state_proofs, named Reason, Source and Anchor, local/ first/resolved
state, generation and submission_verified. The reading is separated from the certificate;
source_read_shader_recorded does not mean compatibility. Full comparisons of all
input/replay/tag pixels, GPU CBV, markers, fence, cameras and Evaluate remain unchanged.

Verification before issue:
- The actual functions of depthReadPipeline/prepareDepthRead/recordDepthRead and Shader were
  launched on D3D12 WARP with the debug layer on. R32_FLOAT 19x11, R32_TYPELESS 1485x835 and
  R32G8X24_TYPELESS 19x11 have undergone full bit comparisons, including 0/-0, denormal, the
  largest finished float and spatially variable data. Another draw and dispatch without
  re-binding confirmed the reproduction of GS/CS, also the original celu/scissor. No errors
  ERROR/CORRUPTION debug layer.
- One-time real fixture stateMap/rangeState/stateCovers,
  verifyStatePath/stateExecuteLists/native_state_barriers checked collisions, cycle,
  layout/counts, sentimental, read unions, no barrier, split/aliasing, order in one and
  several packs, duplicate, overlap, Reset and list limit. COM came from WARP; engine events
  and call queues were modeled. This is not the execution of the game resolver or proof of the
  entire runtime chain.
- The actual wrapper API passed the canary of the old prefix and the rejection of the too
  small struct_size. CameraJson exports were parsed strictly, checking the new role/reason/ID,
  boolean and null for an infinite number.
- Two independent reviews did not find new blocking errors after the COM/generacji fixes and
  playing compute tables. An additional GSroot audit confirmed the local EXE. Trials are
  one-time and do not form a permanent test framework.

The reception of the game remains to be performed after installing the package: we require
real state_proofs_verified and full comparison counters, separately compatible camera. We do
not yet declare correction_verified for any new game shot.


0.27.0 edition: Debug and Release built MSVC 19.51 / CMake / Ninja. Only existing vendor
u8path warnings remain; the new enum comparison no longer generates signed/unsigned. ZIP
warnings has six authorised files, correct CRC, both DLL identical to Release and manifest
identical to the source. Size of 778405 B; SHA256
6b7fd484914536b7ee38c3c268e70350e661b7d7339208408d08ec62876d51e2. After validation, disposable
control files, staging CPack and replaced ZIP0.26.2. The user data and unrelated build
directory have been preserved.


## Recognition after three shots of 0.27.0 — 2026-11-16, without new build

Materials: capture 14:49:14 / 14:49:20 / 14:49:27, frame126950 / 127290 / 127557, both session
logs14:38:07. All JSON33 complete, GPU/Streamline camera confirmed;
source_read_shader_recorded=false, state_proofs all zero, producer_reason163, snapshot
Reason13, zero comparisons and no dlss_input_depth.dds. This is no pixel difference or
rejection of the recorded copy marker.

Which can be accurately deduced from the record:
- Refusal occurs in captureTextureState before native_texture_state. The latter will zero the
  score and set the reason1 immediately at the input; such a reason does not occur.
- g_bindingFailure excludes the final readout: audit_readback_failed=false and no detailed
  register error reason. They remain stateHistoryInvalidated or the existing resource entry
  without the known plane0/all. state The code returns false before writing the distinction
  and therefore none of the two conditions are to be presented as an individually observed
  value for historical shots. The game process was no longer running during the analysis; RAM
  status is not available.

The source and local EXE2.5 confirm these design issues and remaining blockers.

1. In instance_mask.cpp, any ALIASING barrier clears all list states and sets
   stateHistoryInvalidated until Reset, even when it concerns a buffer or another
   texture. captureTextureState and recorded_texture_state then reject the
   native/anchor path. native_state_barriers also rejects any aliasing in the
   prefix regardless of the resource or stage. The capture needs a resource- and
   stage-specific lifetime check.
2. SRenderFlow HandleRequest334A34 phase 2 handles a texture lifetime start via
   334B51->3E3540, or 334B58->3E8C04 for a buffer. 3E3540 creates the actual
   ALIASING barrier (3E35A3 type1, Before+E8, After+F0), enqueues it at 3377D0,
   and calls 3E380C with the precise TextureRef. After aliasing, 3E380C creates or
   finds the local StateRange at 3E3830, reads the global entry under the lock at
   3E3854, and writes the local current map at 3E386A..3E38B1. The engine's
   3E3865 zeroing branch handles a missing global entry, and the mod requires
   execution and identity evidence before using that result. This path does not
   create a first-use map. A subsequent TransitionTexture may be a no-op, with
   neither a COM transition nor a first-use entry. native_texture_state requires
   both current and first-use maps and would reject a correctly seeded resource
   with reason2. Collect complete evidence of aliasing, seeding, and later
   consumption before admitting this path.
3. captureTextureState blocks native access whenever states.contains(resource),
   including when the observation only concerns another plane such as stencil
   plane1. Distinguish unknown plane0 from split state or lost history on plane0.
   Keep checks for existing entries.
4. stateResolve rejects prefix==effective with reason19, but 337F20 can resolve
   in place. 3E709A..3E70A6 passes target=ctx and destination=source=ctx+538.
   The current code rejects anchoring on the same recorded list after transferring
   evidence to that prefix. An in-list anchor and a prefix->body dependency are
   distinct. Keep self-edges out of the DAG and disallow prefixIndex==bodyIndex.
5. Missing first/global maps and unsupported resolvers share overly broad
   reasons. Early history checks and depthReadBindings/prepareDepthRead details
   also need explicit results. reason_name=none on an unattempted read does not
   explain the missing evidence. The next agreed implementation must retain a
   reason and evaluation status for each condition.

The review also checked the downstream path. The earlier WARP test established
private shader support for source format19. Extents1485x835 match, and lifecycle1,
the unambiguous Evaluate, and its list, token, and viewport pass the independent
camera certificate. There is one producer draw with a known shader. The previously
verified root, DSV, SRV, viewport, and scissor reach the state check. There is no
observed overflow. The state rejection stopped depthReadBindings, full setup and
replay, new claim resolution, and complete comparisons. Their runtime results
remain unverified in these captures.

Conclusion: The problem is the incomplete model of origin stanu/lifetime, not a copyshader,
nor the need for greater tolerances. The scope of the next amendment requires the handling of
specific eras of aliasing and native planting, separation of plans0, in-place anchors and
details of all wickets. Keep overflow, split, null/wildcard aliasing without proof, control of
COM/generacji, submission, markery/fence and all comparisons.


## 0.28.0 / cvdc.32 — implementation of the correct road alias/reseed

The agreed amendments were made in existing files, without a new framework. API6 adds four
diagnostic fields at the end of rg_camera_depth; JSON34. Prefixes of API4/API5, other ABIs and
attached base upstream/SDK. were preserved.

Proof of origin of the alias:
- Whole senders3E3540(texture) /3E8C04(buffer), sig vod(bool,u32 after,u32 before), and actual
  reeseed3E380C(global,local,id), returnn3E35F9. Callery/rejestry volatile was tested in local
  EXE2.5; we do not repeat an earlier R10 error.
- Texture ledger is created at the entry to resed, already after the application3377D0. Buffer
  ledger after the original sender: after the application3377D0 no flush or list change, only CPU
  map operations under native lock. We save the last loading index, full barrier32B, context,
  COMlist/gen and resources Before/After.
- COMflush3E3BB4 reads pendingptr+528/count+534 and return3E3BDB before zeroing the count. The
  Observer requires this caller, the same ptr/count, index and full payload. We use the entry
  once; the remaining certificates of this listy/generacji expire after callback, also at
  unknown flush.
- Only a recognized native alias limits the nullification of the STATE to the indicated ID.
  This is not an independent physical audit of the heap nonoverlap. For the intercepted
  texture we still require our own live TextureRef/COM, local state, frame and approved
  grafu/okna of life and evidence of the GPU/submission. Unqualified alias from NULL continues
  to invalidate the entire history and seed.
- Seed is collected only for geometry/modified depths, selected frame and main view, from the
  beginning of the arm (not only after the first claim). The observation of the actual resed,
  correct COM/gen before or after and the actual qualified barrier are mandatory. The result local=0
  can come from native missing-global branch, but the lack of entry itself is not a permission
  for COMMON. No performance/witness, change of state and ambiguity have a separate reason.

Full Path Amendments:
- Bounded tombstones also include previously untraceable exploit endpoints. Plane1 without
  knowledge of plane0 does not block native proof plane0. Split and history loss are not
  healed by such fallback. Preserve0 does not bypass the limit64.
- count0 stops native lookup before old pickets, according to 1DC4F4.
- In-place is a separate anchor, not self-edge. It requires prior transfer and
  prefix-before-body. Zero-edge in-place does not confirm the barrier added after snapshot.
  The final state of the prefix must continue to cover the body requirement; the earlier
  compatible barrier itself is not enough after further state change.
- Both native compute-root creatory108C954/2FA4C28 use the same tables-only helpers as
  graphics. Camera/palette/constants/merge restore savedcompute root/tables after heaps, with
  its own copy of Binding. They do not use nativeRestoreState to select another root; direct
  COM restoration leaves the native root cache unchanged. Unknown layout blocks from commands.
- ExecuteBundle invalidates additional domains of the state. The base committed resources of
  mask and scene are counted by GetResourceAllocationInfo, without increasing the 512 MiB limit. Ledger and
  seeds consume existing131072 entries; limit1024/liste preserved, MaxStateClaims8 and
  MaxStateEdges256 remain. Retire includes all pins.
- API6/JSON34/logDepthsetup shows separately the preparation stage and the specific bindings
  goal. status0 is not_attempted; no proof looks like success. All images, full bit
  comparisons, CBV, markery/fence, lifecycles, token/unikalne Evaluate and skinning/world.
  tolerances have been preserved.

Verification of the actual code, made one time before issue:
- Fixture functions captureTextureState/barriers, native alias/reseed/ledger,
  native_texture_state/stateResolve/stateExecuteLists/snapshot/cancel. Engine calls and
  modeled contexts, COMidentity from WARP. Past: pending alias without witness, correct seed
  without first-use, recognized alias of another resource, unknown caller/wildcard,
  tombstones, plane1-only, border64, transfer->in-place->ordered submission, no barrier, late
  change in prefix status, Reset, history loss and balance of budget after cancel. Fixture
  detected two gaps (count0 and lack of source qualification when setting seed.barrierSeen);
  after repairing both scenarios reject invalid evidence, and positive cases pass.
- The actual restoreComputeTables was launched on D3D12 WARP: another private root and heap,
  then restore the original and dispatch without rebinding the tables. Uint32 score
  bit-compatible (0,-0,1,variable bits); debug layer D3D12 enabled, without ERROR/CORRUPTION.
  Shader reading depth has not changed since the sample 0.27.0.
- Canary prefixes API4/API5/API6 and the actual wrapper snapshot does not overwrite memory
  except struct_size. CameraJson has been strictly parsed: new reason/steps, not_attempted,
  boolean and null values for infinite number are correct.
- Independent review of the entire path and re-view after the amendments found no further
  P1/P2. Additional audit confirmed the lack of legal zero-edge in-place in a proven caller;
  the controls were not weakened for a positive result.

No new attempt has been made in the game. We require a full real audit of input/replay/tag and
a separate camera certificate after installation. We do not assign historical images0.27.0
flag values that are not saved.

For release 0.28.0, Debug and Release built with MSVC19.51/CMake/Ninja and exit0.
Existing vendor u8path warnings remained. The changed functions generated no new
warnings. The six permitted ZIP files passed CRC verification. Both DLLs and the
manifest are byte-identical to Release and the source. The package is 787401 B,
with SHA256 88d3af1fa7b2ef6963f1da1685ede2d43f2ff36944d49983457199154a93d86d.
After validation, the superseded ZIP0.27.0, CPack staging, one-off fixtures,
programs, and working copies were removed. Captures and unrelated builds were
retained.


## Recognition of topology_unknown after a sample 0.28.0 — 2026-11-17

No change in the code and no new package. Pictures01:09:43/53/57, frame51873/52387/52625,
JSON34, confirmed hostcvdc.32. In all: three state proofs status2, producer_status2, 1,239,975
compared pixels, input_diff0/replay_diff0, constants/camera/pixel mapping true. Snapshot SL
reason17, bindingreason7, dlss_setup_step0: no copy of the DLSS input has been recorded.
producerreason134 describes no positive connection to the tag; it is not the result of
detection of pixel differences, because producer/tag combination has not yet had a snapshot.

Confirmed direct condition: depthReadBindingReason ends at !saved.topologyKnown. In this
function is for pipeline/root/OM/heaps, before viewport/scissor/predication/queries. This is
not an inaccessibility of depth or camera incompatibility. Our technical copy uses VS/PS and
DrawInstanced3, so it changes topology; the lack of known old value prevents accurate return.
Reset/ClearState will correctly nullify this knowledge and ExecuteBundle will invalidate it.
With these JSONs it is impossible to distinguish a specific zero event in a given list; we do
not attribute an unobserved call of Reset/bundle historical frame. The call of Evaluate is the
upscaler point, without guaranteeing the complete IA/RS.Z You cannot enter the default
TRIANGLELIST or restore the legendary value.

The proposed solution: replace a common self-copy of depth (the producer's input and
the DLSS input) with one computer pipeline. Texture2D<float>.Load + assuit saves to private
RWTexture2D<uint>/R32_UINT. Without filtering and interpolating, full pixel domain and
dispatch border control. Private UAV -> COPY_SOURCE -> UAV, readback/marker and retire so far.
Original replay ModifyDepth VS/PS the DSV remains unchanged. Do not keep your own alternative
draw-shader as a fallback; remove replaced technical VS/PS and generated old headers. Original
source textures do not switch. We require NPSR from proof rather than the PSR itself.
Current0xC0 inputs SL i0xE0 inputs of the producer include NRSR0x40. D3D12 primary source:
https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_resource_states

Compute does not modify topology/viewport/scissor/OM/graphics root. It still changes
PSO/compute root/heaps; it must require a known condition for accurate restoration, audited
native compute tables-only root or confirmed unset. Changing heats requires return to both
domains descriptor tables; an unknown state cannot become the default. Predication and queries
remain security controls. This replaces an operation requiring IA/RS with another operation,
not to disable control.

Further conditions were checked in the code and compared to the result recorded:
- Confirmed in runtime: frame/view/list/generation and three state proofs, extents1485x835
  compatible producer/tag, lifecycle1, unique Evaluate, token/list/viewport, separate camera
  certificate; no overflow. Own resources budget ~193MiB from the sparse_storage mask field,
  limit512MiB remains.
- The new helper must check at the same time all the other required fields of bindings (not
  only the first error), format/flags/mip/slice/sample and the compatibility of the full
  resource with the tag. The specific compute of root/argument and the state of query/
  predication at the SL point of the current JSON do not write: DO NOT declare their runtime
  confirmation based on the success of the previous producer from another list.
- Allocations of SRV/UAV/output/readback/marker according to GetResourceAllocationInfo, row
  pitch and offset marker, budget and all Map/marker/fence. errors These SL stages have not
  yet been completed. No data proves their success.
- After the copy: post-Evaluate commit with unchanged token/tag sequence/frame/view, a
  complete comparison of the producer output to the tag snapshot, zero differences, all
  markers and fence. They do not care about the current code. correction_verified can only be
  created after completion of the entire chain, not after removal of the Reason7.
- Errors of all gate/setup must be disclosed collectively before the first command, with exact
  formatem/flags and separate status of not_attempted. Distinguish producer_tag_unavailable
  from the actually compared producer_tag_mismatch.

Scope of subsequent implementation (for approval): instance_mask.cpp (shader, resources,
compute-only gate, snapshot and restoration), CMakeLists.txt (CS instead of own VS/PS),
rg_host.h/capture.cpp/frame_readback.cpp (full diagnostics, versioning and correct labels of
data missing), manifesto and documentation. Without new framework, directory, or raising
limits/tolerance. Before the package the WARP attempt with unset IA/viewport/scissor/OM and
full restoration of GS/CS tables, negative check of gate/lifecycle/markers and review of the
whole. No new mod code or build in this analysis has been prepared.

## 0.29.0 / cvdc.33 — common compute reader

The approved range described above has been implemented. instance_mask.cpp contains one CS
Load/asuint for both inputs; CMake generates only depth_read_shader.hpp. Private RTV has been
replaced by UAV and one stack of SRV/UAV. The status of the original resource remains
unchanged, NPSR is required. The playback includes PSO, CS root, heats, and known GS/CS
tables, without changing IA/RS/OM/GS root.

Preflight evaluates all relevant conditions at once: binding knowledge and root layout,
query/predication, dimension/extent/format/flags/mip/array/sample and NPSR. API7 adds
evaluated/failed masks and a description of the source for both inputs, JSON35 and log write
the named shortcomings. evaluated=0 is an unexecuted stage. Allocations and Map retain
separate setup_step masks. No tag snapshot is producer_tag_mismatch: reason175,
comparison_performed=false and null counter in JSON.

The review retained separate graphic requirements of the original replay: explicit
TRIANGLELIST and compliance of the observed PSO with the actual drawing (powody176/177).
Checks of origin of the states, submission, frame/view, lifecycle/Evaluate, fence, markers,
bitexact comparisons and budgets remain unchanged. No test result outside the game indicates
confirmation of DLSS entry in the new capture.

Verification 0.29.0 (2026-11-17Debug and Release MSVC/CMake Exit0. WARP with debug D3D12 layer
on: R32_FLOAT, R32_TYPELESS and R32G8X24_TYPELESS (plane0, SRV) R32_FLOAT_X8X24_TYPELESS),
sizes13x11 i1485x835; no bit differences and no warnings/mistakes. Signed zero and subnormal
floats have been checked. Used a real compiled CS and unaltered recordDepthRead function; own
hooks have been replaced by direct COM calls. Without a set GS root/IA/viewport/scissor/OM
readout works. Another dispatch without rebinding confirmed the playback of an earlier,
different CS root, PSO, stacks and tables. GS tables played in a review of the code.

Preflight Trials Covered 15 Concurrent deficiency, condition NPSR/PSR and not allowed save
flags, unknown history and invalid empty root from table. Actual CameraJson passes a strict
parser: null without comparison, number after comparison, all named shortcomings. Canary's
actual rapper API confirmed the limitation of copies of the old prefixes; the size of the old
API6 is consistent with the beginning of the written API7.

Two gaps have been corrected in the review: topology and compatibility of the original play
PSO, and independent binding conditions of the producer are assessed before its early
outputs. The unknown descriptor leaves its bits as invaluable. A re-view showed no further
blocking problems. No test in the game was performed.

ZIP0.29.0: 787862B, SHA256 9cb4bace2428a6d60b7c6b6c3d491a334fe075713deed815673757893dfafc63.
CRC, list of six files, and full compatibility of the Bytes with Release and
cvdc.33/cameraAPI7 manifest checked. Temporary attempts were removed after verification.

## 2026-11-17 failures — native BufferRef pool, recognition without correction

Three REDEngine reports: 02:14:25 (cvdc.32), 02:17:48 and02:21:03 (cvdc.33). The same read AV
C0000005, EXE+2FA84E6; the last occurred about65s after completed F8. The second run did not
have F8. The two DLL installed are byte compatible with Release0.29.0 — the mixed package was
excluded.

The uplifted contexts developed according to the actual PE .pdata/.xdata, without guessing
RBP/RSP. Chain2E92B2C ->3445AC ->344C50 creates a buffer then used in the description of the
geometry RT:2FA819C ->2FA8434. The result of CreateBuffer goes through a shared record to
descriptor+CC. In all three it is0; the requests are positive:0x91A00,0x2000,0x2300
bytes.2FA84D6 reads the ID, subtracts 1, multiples byB0 and w2FA84E6 indexes the device+5C0B00
outside the container.

The latest dump contains the header of the native device+5C0AE0 container:
freeCount(+08)=0.344C50 checks this number and at <=0 returns a zero ID. The supported
capacity is 32768 entries; this is a separate pool from the limit of 4096 reported mesh proxy
and from its own mod memory budgets. Hence a specific mechanism of zero grip: no free IDs,
no zero request size. We do not identify it with the proven lack of VRAM.

Native release34BF28 and2FA5EE0 returns slot/zwimuch more freeCount before private release
payloadu/COM. COM AddRef does not in itself prove native detention BufferRefReview: our GPU
buffers are created by COM, without the use of this pool; mesh_proxy::d_dtor unconditionally
calls the original, overcrowded4096 reporting slots do not ignore the destroyer. WeakHandle;
alias observers/UpdateBuffer do not acquire native BufferRef Aa1f8 is just a wrapper Execute,
not evidence of guilt.

Limitation of proof: minidump only provides 5 headers with 32768 slots, no allocation history,
exemptions or all ownership structures. FreeCount=0 itself does not indicate who has
maintained the entries, nor does it exclude an indirect error of hooka/ABI or any other
mod. No reason for exhaustion has been considered as established. No limit has been
changed, no allocation or control has been omitted, and no corrections have been built. You
agreed to compare the same save and route by=5min without both DLL package, with the other mods
and RT/DLSS unchanged. The expected result; no failure in a single attempt does not prove the
fault of a particular hook alone.

F8 z02:19:50/53/56: complete=true, strict JSON also for rigs. Camera after DLSS verified, all
preflight failed=0; three state proofs confirmed, producer replay/camera/constants/pixel
mapping/Evaluate confirmed. Compared full1239975px for each; input/replay/tag differences0,
invalid_pixels=0, correction_verified=true. Also checked files: full bytes native depths and
separate dlss_input_depth are equal, all finished floats, masks have only labels assigned to
the NPC. RGB after DLSS2560x1440. In these attempts weapon_input_pixels=0So they don't finish
validating scenes with guns.

Visible etykiety28/26/30; exported samples of skinning201/249/191, all with confirmed
GPU/world, without conflicting named bones. The second capture has
sample_collection_incomplete=true — an incomplete observation range remains explicit, without
rejecting correct images. This does not mean damage to JSON or invalidate already confirmed
samples.

Further review of the same F8: each exported sample was verified, not only the collective flag
— npc_id i mask_label agree with the NPC, rig_id has an existing file in rigs/, GPU status=1,
different_words=0, QS/palette compatible, final component compatible. Numbers of definitions
of rigs41/38/38 (shared in capture, not number of people). Conflicts called bones0 in all
three. Review RGB, masks, and pose_check After DLSS shows visual overlay of the character in motion;
it does not prove the exact temporal segmentation of DLSS. The second capture has
sample_collection_incomplete Despite valid249 exported samples. The current JSON does not
retain the identifier and result of any failed attempt skinning_snapshot, so no warning was
attributed to a specific NPC or material on the basis of the difference in the list itself.
The semantics of this control have not been changed.

## Cause of sample_collection_incomplete in F8 02:19:53 — further correlation

Comparing the full ranges of main GBuffer with the collected observed and stored samples
allowed to indicate a specific absence, despite the lack of a register of rejections: 219
unique (npc_id,owner_generation) in the first F8 =219 observed, 254 in the second at 253
observed,192 in the third =192 observed. After subtracting the NPC from the final
mask:201/249/191 The second one is missing exactly one generation of visible proxy: NPC1539,
mask_label71, owner_generation2121, proxy_handle14183, mesh_hash91803852af7f636bDraw85107 (360
indexes) i86414 (12), frame23092, view0, GBuffer.

Both of the drawings have entries missing the mask:85107 blend/depth bias838,
VS4b6312c5df247309cfaaa1b1007f5605;86414 Unaudited PS, VS63b953ceda8a5e56c1ab75dbbcac0962.
Original containers from local were read shader_final.cache2.5 and deassembled DXC. Both VS
bind exclusively CBV, benefit from POSITION/INSTANCE_TRANSFORM; None SRV/t10 i
INSTANCE_SKINNING_DATAMetadata Cache techniques qualify them as MeshStatic: first mesh_decal*
(among others. renderstage_gbuffer_regular), second metal_base /
metal_base_cyberware_customization w renderstage_gbuffer_velbuff_regular. It is not omitted
from the hash of a simple palette reading in VS. The name of a particular component from the
hash grid itself has not been established; we do not guess that it is a specific clothing,
sticker or hair. The CPU inventory has several components without runtime source.

Collector path: OnOwnedDraw asks skinning_snapshot for each range of observed NPC, without
classifying the suitability of the observer. SkinAtAppend can return an empty record; snapshot
returns RG_E_UNAVAILABLE. Each such result sets skinningIncomplete=true, without
distinguishing the expected absence for a non-reading palette from the actual lack of the
required sample. The lack of a record of this generation and the above selection of the drawas
explains the warning. Other body/head samples of NPC1539 have their own, confirmed links;
flags should not be interpreted as missing a whole skeleton. No additional short rejections
are excluded, which the current diagnosis does not hold.

Request verified independent review: the classification concerns the lack of reading of the
palette by these draws, no lack of rig or exclusion of previous deformation of the compute.
Proposed amendment (NO Implemented): explicit not_applicable_to_palette_observer only for
precisely audited roads, with hash/proweniencjA and cause. The expected lack should not be a
collection failure. We do not confirm the pose for it, we do not extend the whistlelist mask
and we do not remove errors of registration, overflow, unknown shaders or deficiencies on the
right roads. Please keep the detailed reason for the unsuccessful snapshot and the original
status before the final GPU resolve. The mod code and build unchanged, temporary bytecode and
deletions removed.

## Implementation check for missing-palette qualification — 2026-11-17

Harness compiled real types with render_collector.hpp and unchanged functions of
ResetSkinningFrame, CopySkinningSample and OnOwnedDraw on request. Saved F8 ranges were used
to recreate 254 unique observed proxy generation. Host was replaced by a controlled atrap:253
correct samples and no record for
2121. The unchanged collector reproduces incomplete=true. In the function copy,
Only in the harness, support for the apparent missing result was added. This branch retains
a253 sample and does not set the flag; the two-time raft of the missing generation also does
not change the result. The exit0 trial completed.

Negative checks were carried out: unknown draw, actual lack of required sample, RG_E_ARG,
RG_E_FULL, watch registration error, status5 sample, world conflict, CPU64MiB exhaustion and
range outside of watch. The previous errors remain. If the record exists also with non-reading
palettes, it is copied and controlled — it is not allowed to implement unconditional omissions
of the entire draw.

The independent reviewer reviewed Harness and launched his exe (both PASS). Test restrictions
are explicit: sample data and draw IDs were synthetic, a set of generations was created, not
full run of all the drawings. The application was made by an atrapa; this test does NOT
confirm the future classification of the real PSO or its integracji/runtime. confirms the
effect and safety of a particular collector branch for the listed results. The test files have
been removed; the mod code unchanged.

A further review showed the conditions for implementation:
- The classification is valid; it cannot be inherited from an application, batcha or any other
  shader of the same grid. The VS change between the drawas is legal.
- The qualification must be independent of the result of the whitelist mask. The current
  check(d,p) ends with the unaudited PS before the control of GS/HS/DS and layout.
  Self-reason=UNKNOWN_SHADER or palletLayoutReason does not confirm the road without the
  palette. A separate certificate from the original CreateGraphicsPSO is required: audited VS,
  compatible with IA/layout and no additional geometers of stages/stream output; reading the
  current PSO from the confirmed draft context. Do not change the whitelist mask.
- Customer validation, active callback, index, generacji/zakresu and overflow has priority
  over expected lack. Existing samples and error statuses remain controlled. No classification
  is uncertainty, not not_applicable.
- Keep the skinning_snapshot Legacy and its behavior for older customers. The application
  certificate can be a new, sized request added to the end of the API host, rather than
  changing the sizeof required by the snapshot legacy. Compliance with the hosta/wersji
  identification remains required.
- The record of causes and certificates is accounted for in the CPU64MiB; overflow rejects the
  capture, does not cut the log. Not_applicable does not set the GPU/szkieletu confirmation
  nor does it exclude prior compute deformation.

The specified direction eliminates the shown qualification error while maintaining errors in
the restored cases. Other sources of the old flag that did not have an event record were not
arbitraryly considered non-existent.

## 0.30.0 / cvdc.34 — implementation of palette drawing qualification

A separate, written request from skinning_draw_status (skinning API10) was implemented,
without any changes to the legacies of snapshot and rg_skinning_sample. JSON36. on_pso
qualifies two previously audited VS independently of the masks of check/PS. Required original
VS, no GS/HS/DS/SO, consistent POSITION and three INSTANCE_TRANSFORM without the skinning
semantics. The classification of the current draft checks the actual PSO/list generation, IA
stream48/64, frame/view, zero draw flags and the exact node of the approved graph.

The new result does not replace or create a sample. Only the lack of the RG_E_UNAVAILABLE
record legacy can get not_applicable_to_palette_observer. The existing records remain
controlled. The body/head uses existing certificates, without Fallback and without changing
tolerance. Whitelist and maskshaders unchanged.

collection_events saves the expected missing, incorrect snapshot, original sample status,
application-world conflict, and resolve error; stores draw/NPC/generation, mesh/VS and cause
and stage. The missing IDs and statuses are null. Full events go to JSON; log has the numerator and
the first 8 positions. Vector capacity accounted for in CPU64MiB. The sample is settled before
booking its event, and overflow stops further copying and rejects the capture. No GPU
qualification from not_applicable itself.

The review of the entire path found two gaps: summing up the sample and booking event may have
exceeded the budget and lacked the control of a specific node/low-level flags. Both have been
corrected, along with the freezing of the era before the classification. A re-independent
review found no further blocking problems. A separate crash BufferRef remains the subject of
analysis; it is not repaired or bypassed in this package.

Verification0.30.0: Debug and Release MSVC/CMake exit0. One-time harness compiled the actual
classifyPalettePso, classify_skinning_draw, new request, legacy snapshot, OnOwnedDraw,
budgeting events and their exporter. Attributes replaced the environment PSO/listy and
records, and254 generations came from F8. Chain retained253 samples and explicit Expected
event without incomplete. Both audited VS passed; other hashe, GS/SO, mistaken
layout/semantyka Skinning was rejected. Negatively checked unapproved node, flags SYSTEM,
unknown PSO/IA, change of age, overflow, foreign client, no callback, wrong indeks/rozmiar,
registration error, existing record and separately summarized sample+event cost. The latter
case reproduced the limit detected in the review; the budget was not exceeded without
rejection. The PSO change with the same proxy did not inherit the previous qualification.
Static_assert confirmed the preserved size of the old prefix rg_hostThe reviewer launched the
final haness independently (exit0) and found no blocks. No test in the game was performed; the
recording environment in the haness was controlled.

ZIP0.30.0:792324B, SHA256 053a20c1b7d0907b34bba856a11512550c3032a189b3f168d58a42eb6be1178d.
CRC, six required files, accurate compliance with Release and source manifest
cvdc.34/skinningAPI10/cameraAPI7 checked. One-time hardness, working backups, staging CPack
and earlier ZIP removed after verification. Game data was preserved.

## Test0.30.0 in the game — 2026-11-17 16:23

Six new F8:16:23:26/30/35/42/47/49, complete=true, JSON36, both DLL cvdc.34/skinningAPI10.
Strict JSON also for rigs; all exported samples have the correct npc_id/mask_label/rig_id and
the exact GPU palettes and compatible world. Sample numbers45/36/31/67/68/47 (total294),
visible etykiety21/17/14/24/24/14. No bone conflicts, sample_collection_incomplete=false in
all. collection_events empty: no audited expected deficiencies or new rejections occurred;
this does not yet confirm a specific variant of the old NPC1539. Masks: zero
depth_disagreement and ambiguous_native_pixels. Cover still partial.

The first two shots without a gun: full1239975 comparisons, input/replay/tag differences0,
correction_verified=true. Picture16:23:35 with a knife:137885 with a pixel gun correction;
16:23:42 with a pistol:52104. Both have an exact producer replay and a full string
geometry-input/output/tag/Evaluate, correction_verified=true. The difference between the
native and tagged depth refers only to native==0.9, but the certificate results from a full
replay, not from the exclusion of this range from comparisons.

Two final shots with an optical rifle: frame32846/32879,
producer_reason132=GEOMETRY_INPUT_MISMATCH.2521/2494 the input pixels of the producer
differ from the recorded depth geometers; replay_differences=0 and tag_differences=0State
proofs, binding preflight, camera/constants/pixel mapping, markers and sexe correct;
invalid_pixels=0. correction_verified=false and camera status explicitly
depth_correspondence_unverifiedThe data was not falsely confirmed. Weapon input
pixels213862/223341. It has not yet been established which recording or reading moment causes
the difference of entry; we do not attribute the fault of the optics based on the appearance
of the weapon. native/tag is not the input snapshot of the producer, so it does not
indicate the position tych2521/2494 differences. The graph observation also shows later
usages/records of depth geometers; we do not identify the declaration with proof of the actual
modifying material of this frame. Tolerance or code has not been changed.

Session Log16:19:01 ends with an o16:24:10 disconnect and has no crash entry. The user has not
yet made a comparative pass without our package; the reason for the exhaustion of the native
BufferRef pool has not been resolved.

## Diagnosis of ModifyDepth input — no build, 2026-11-17

The source and data for frames 32846/32879 (16:23:47/49) confirm this path.

1. PostGBufferOverrides / ModifyDepth (e37/m5 in the same graph signature) runs
   the original fullscreen draw. After the draw, observe_depth_draw saves texture
   t0 through shared compute Load/asuint to a private R32_UINT texture and the
   inputCopy readback. It separately retains the output and replay, GPU CBV, and
   markers.
2. Later, before SetStreamlineConstants in TXAA_Blurs (e58/m2), RecordPair resolves
   61f178d4 again and copies plane0 of the same texture to preDlss.depth. It checks
   frame, view, extents, rowBytes=width*4, footprint offset/rowPitch, and the
   individual marker. Padding removal is correct.
3. Before Evaluate, the actual tagged debf0c27 snapshot with lifecycle1 uses the
   shared compute reader and a separate marker. Producer, replay, and tag agree.
4. The CPU audit compares inputCopy from step 1 with the saved preDlss.depth from
   step 2. Those versions differ in 2521/2494 words. reason132 follows from the
   current check and is separate from a producer replay/tag mismatch.

The COM identity, frame and state consent do not show the invariability of the content between
points1 and2. The approved graph proves the unambiguous ModifyDepth on the string submission,
but does not control the full history of later entries to its entry. No footprint, rowPitch or
indexing error was found in both paths. Load/asuint does not perform conversion, interpolation
or matching of the usual float32. This did not consider all possible reasons for reading the
GPU to be excluded.

Graph003 has a frame31130 and Sigd7670953cff0bf7e, consistent with the F8 signature, but its
census includes an earlier 300 frames, not frame32846/32879. The DAG was tested separately for
type1: e37 ->38.50 ->51..53 ->54...58. After ModifyDepth and before the copy61f178d4 has write
declarations (access2) in:
- e37/m9 SetRenderTargetsGBuffer, then RenderElements/m10;
- e50/m27 RenderBackground;
- e53/m8 i/m11 SetRenderTargetsMain, then RenderElements/m9 i/m12.
InitUpscaledDepth occurs in e53/m18, before the later pre-copy. We do not select the specified
node as a perpetrator solely by declaration or name. Transparents_WeaponAndScreen in this
census declares reading(access1), not recording; so no fault is automatically attributed to
the telescope or this passage.

Saved native/tag differ only in native area>=0.9 (213862/223341px). The number of these pixels
is equal to the weapon_input_pixels counter, but this does not determine lokalizacji2521/2494
differences in input. There is no NaN/Inf/subnormal nor a negative zero in stored native/tag.
Zera55/36 is not a number of differences. The ModifyDepthshader itself has a
reprojection or branch change, depending on the b0/b1/b6/b12 — no arbitrary linear inverse or
epsilon input is allowed. The CPU recording does not contain the full frozen b6/b0 needed for
such analysis, only hash/wybrane check.

Limitation of recognition: inputCopy, targetCopy/replayCopy and full fixed ones are released
after the audit; current export does not save prior inputCopy, map of differences or
chronology of actual records. It is not possible to indicate from existing files a particular
type of print writer or to decide definitively between the subsequent modification of the
resource and the remaining observed reading events. The request for an independent review is
consistent with the above limit of proof.

The necessary next proof (to be agreed, NOT implemented): keep full existing snapshot of the
producer's input and frozen solid, compare bit with late depth and export the
coordinates/value of the differences. For THIS frame keep submission/list generation and
actually related Writable views/PSO/rodzaj commands. Snapshots after subsequent steps should
narrow down the first changing node, then draw/clear/copy/dispatch/alias. The readings must
respect the actual states – you must not insert SRV readings during DEPTH_WRITE or guess
StateBefore. Use existing observers and full comparisons, budgets/fence/markers, without
removing reason132 or promoting late geometers of depths to enter DLSS.

This diagnosis does not change the code, tolerance or source capture, build has not been
prepared. Works bytecode of the original PS/deasemblacjze removed.

## 0.31.0 / cvdc.35 — input ModifyDepth and log of the same frame

Camera API8 adds camera_depth_input_pixels and camera_depth_trace at the end of rg_host.
JSON37. Skinning API10, mask6, owner1 and prefixes are preserved. Exports re-require
fence/markers existing inputCopy/constantsRb; does not record a second, later copy of the
input. DDS R32_FLOAT retains bits compute R32_UINT. A full map of R32_UINT 0/1 has to give a
bit-exact audit counter. This does not change the reason132, replay/tag comparisons or
correction_verified.

The Journal prepares the storage before recording the graph, but publishes frame only after
all the allocations of the arm. It includes all the workers of this frame; the source filter
COM follows the identification of the actual t0 producer. It does not complete the
observation at the callback snapshot (CPU can record in a different order). PrivateDepthWork
excludes its own replay in which g_om bypasses the usual observation. The journal does not
insert additional GPU commands or barriers.

Hooks COM: Draw12, Indexed13, CopyTexture16, CopyResource17, CopyTiles18, Resolve19,
ClearDSV47, Discard51, Indirect59; for a verified interface4: ResolveRegion64,
BeginRenderPass68, EndRenderPass69. Alias and Bundle use existing hooks26/27. Types and slots
tested with SDK26100 C-vtable. The setting/ detaching is symmetric, the base area of
VirtualProtect reaches 59. The original argumenty/wywoZZZZZZ is passed unchanged; in addition
to the capture observation ends with early frame control. No new hooks of native games have
been added.

The graph map is created with the same type1 validation as the mask. CPUtype0 is omitted. The
common submission_rank allows you to compare only the non-zero, identical generation of the
list; member_order does not clean up the different workers. Missing or ambiguous leaf, unknown
target, alias/bundle/render-pass/indirect and unknown PSO are explicit. target_matches=true
means the same COM, null unknown target. The depth_write field comes from the original PSO in
the existing census; no observation means false. No entry provides an independent confirmation
that the pixel has changed.

4MiB entry storage, 1024 single resource pins and two maps8192 nodes are accounted for in the
CPU64MiB host; customer copies in its CPU64MiB. Kap is checked before the vector grows,
overflow does not cut the list. Resource pins go through retire. Both DDS added to the image
limit, needed and allowlist/RemovePending. JSON with constants and events arises before
checking the free space.

An independent review found and after the amendments checked: premature frame armaments,
unproven cross-list order, no sign of unknown target, unaccounted-out graph work map, and
faulty entry format fields. No tolerance, no existing controls removed. Runtime and causality
of differences in rifle shots require new data; the crash BufferRef is not repaired.

Verification 0.31.0: Debug and Release MSVC/CMake exit0. One-time harness made real
DepthDifferenceMetadata, WriteDds i RemovePending: signed-zero, 1ULP, NaN Payload, infinity,
wrong extent, JSON from escaping/null and protection of foreign files and cleaning of both new
DDS — PASS. Separate strict parser JSON37 and reading of DX10 and payload headers DDS confirmed
formaty41/42 Harness12 actual wrappers COM confirmed all arguments and one call of the
original; this does not replace a test of setting hooks in the game. Slots were also tested
programically with C-vtable SDK26100. The actual compactor was tested for type1, the same
generation and unknown at the same time. cross-list/list_id0. Old text prefix rg_host
preserved. The final independent review did not find new blocking gaps. Two warnings C4996
u8path in the upstream remain unchanged.

ZIP 0.31.0: 803548 B, SHA256 81f23f7d957a1d11a159fe67b1b7dd7e212d17ec92ae27e180c2951abce112c5.
CRC and accurate allowlist6 files correct; both DLL and licencje/manifest by default with
Release. Loaded export build identity confirms ABI2, cvdc.35/mask6/skinning10/camera8 and
rejects ABI1. No games were launched as part of this verification. Receipt requires new F8; we
do not declare the repair of differences132 or failure of BufferRef. Working files and
previous ZIP deleted after verification of the package.

## In-game validation of 0.31.0 — seven F8 captures on 2026-11-23

Capture 00:09:22/27/33 i 00:12:42/50/54/59, log session 00:05:55. All complete=true,
version0.31.0, JSON37. Checked the actual headers and sizes of all DDS, strict JSON capture
and 165 definition of rigs. Every entry ModifyDepth has 1485x835, full 1004 words frozen
solids; map R32_UINT is exactly equal to the bit difference between input and pre_dlss/depth
in each pixel. Post RGB/depth2560x1440. Source captures have not been changed.

| F8 | Differences input/saved geometers | Audit of the depth | Camera audit after DLSS |
| --- | ---: | --- | --- |
| 00:09:22 | 0 | Verified | Verified |
| 00:09:27 | 0 | Verified | Verified |
| 00:09:33 | 0 | Verified | Verified |
| 00:12:42 (Knive) | 0 | Verified | position_mismatch |
| 00:12:50 (optical carabine) | 2495 | reason132 | verified matrix, depth unverified matrix |
| 00:12:54 (optical carabine) | 2490 | reason132 | position_mismatch |
| 00:12:59 (pistol) | 0 | Verified | Verified |

In all seven replay_differences=0, producer_tag_differences=0, invalid_pixels=0, state proofs
and producer constants/camera/pixel mapping verified. Differences of geometry/tag in weapons
scenes are a separate, expected modification of the DLSS input; do not confuse it with the
z2495/2490 differences of previous input against geometry.

Both non-zero maps show the periphery of optical glass, confirmed by the viewing of RGB
clippings with real differences. Bounding boxes in native: 00:12:50 x961.1151,y555..742;
00:12:54 x957.1149,y557..742. All the different later values are greater than before; maximum
increments around0.0002979/0.0002977. There is no zer/NaN/Inf in these pixels.

The log of both frames indicates one observed indexed draw with a confirmed target of depth
geometers, depth-write=true, GREATER_EQUAL and a viewport MinDepth0.9, MaxDepth1 between
snapshots: graph53/member13, CRenderNode_RenderElements, VS8828227dde9ffffc7079a1f0c4d405595.
Other indexed draw and RenderBackground have a depth-write=false. In five shots without
differences there is no such written draw between points. This strongly indicates the later
depth pass of the optics, but coverage_unknown=true and the absence of per-draw
snapshots/markers do not entitle to declare full evidence of the causality of each pixel.

A separate control of the SL vs. cb12 viewToWorld positions rejects Z: 00:12:42
difference0.0000991821m at the limit0.0000957598m; 00:12:54 difference0.0000839233m at the
limit0.0000765371m. GPU projection is verified; source world/view and SL Axes are available.
Such a small excess does not prove a frame shift or entitles to increase tolerance. It
requires recognition of the origin and error of the position arithmetic before changing the
condition. max_position_error remains null as the function returns before assigning the
aggregate result — the recording of the cause should not lose the observed number when
rejected.

The diagnostics also exposed an error. graph_probe::Shaders.h is not cleared when
an individual stage has no bytecode/has flag, and traceDepthCommand copies both
hashes without checking shaders.has. The PS field 20000000000000002f00000000000000
is unreliable as an identifier. A later change must export unknown or missing
stages as null and propagate the presence mask. Exclude this PS hash from auditing
and allowlists. The code and API were unchanged at this stage.

457/457 exported samples have the proof of GPU/source/world/draw, collection is complete,
conflicts in checks0, no graph fallback. Visible ID8/10/14/18/14/16/16. This is not a new
declaration of completeness of all rigs/materials or visual fit of each skeleton. Log ends
with normal unload00:13:43; this session does not resolve a separate crash BufferRef. The user
has previously reported a missing crash on trasie/misji Motorbreath with the switched off
package; comparison result REDGraph without the collector has not yet been transmitted.

## 0.32.0 / cvdc.36 — recognition and implementation of a common way

Recognition before code:35 preserved samples from GPU b1 and SL position, including both
rejected cameras and older attempts. Each has an exact float32(int32 row38)*2^-17 equal to
SL.position. Two rejections resulted from a different source of comparison — translation
inverse cb12. Native7ee736.7ee773 converts source int32 by cvtdq2ps/mulss to node+1a0/1a4/1a8;
constant37b97dc in PE is exactly 2^-17.7eebb6.7eebc6 copies of XYZ to public
Constants.position, call7eecb2/return7eecb8. New audit endorsements are in engine_250.hpp;
without new hooks and guessing addresses.

The common rule for later depth changes does not depend on the optics, hash material, frame
position, range 0.9 or number of changed pixels. API9 adds producer_chain_verified, cause,
input identity and testimony of snapshot, relation to later geometry and counter of invalid
pixels of the producer. All input/target/replay/tag images are still compared bitually,
constant/mapping/ stany/markery/fence remain mandatory. New evidence requires the same
observed source (another COM is not guessed). The later snapshot has an independent relation:
0 unavailable,1equal,2changed,3different source.

The correction_verified and the camera gpu_link_verified do not change the meaning.
Independent producer_chain_gpu_link_verified collector passes only after full control of
GPU/SL. The camera compares the canonical position exactly, without epsilon; the old inverse
errors and limits are only diagnostics. The rejections retain the component and NaN/null.
Geometry_depth and post masks continue to describe the late snapshot, and RGB after DLSS is
temporal; no new bit proves their pixel-exact compatibility with the earlier input. We do not
promote broni/nieznanych material to the mask, we do not change the image or range of NPC
sources.

Shader census zeros Shaders.h, journal copy hash only at known has bit. Null means no proof of
stage. The new shader_hash_known_mask fills the former padding API8 event
(offset156,sizeof160); static_assert protects stride legacies. The uffix rg_camera_depth is
copied by the previous capacity wrapper. The budgets of CPU/GPU and the existing resources
remain; no new shaders or GPU commands. JSON38, camera API9, skinning10/mask6/owner1
unchanged.

The review detected and corrected two gaps: the new certificate cannot change the meaning of
the old gpu_link_verified; the new reason must also be finalized with the earlier
Map/marker/extent/overflow. outputs A new review has not found new blocking problems; NaN
aggregate has also been improved to null.

Verification0.32: Debug and Release MSVC/CMake exit0. One-time harness has performed actual
functions VerifyCameraPosition/VerifyCaptureCameras/verifyDepthDomains and Metadata.35
recorded exact items (old criterion rejected2), all 7 full camera paths from the last F8 and
both separated certificates — PASS. Borders int32/int24 and independent conversion of SEZ
compatible. Change1ULP of each axis, NaN and16 missing/irregular evidence of depth are
rejected. 4 terminal causes Map/marker/extent/overflow. The structures of the old API have
identical offsets of all fields and stride event160; an array rg_host Still unchanged. Strict
JSON38 confirmed null absent/unknown VS/PS and null aggregate NaN, flagsfalse legacy at
independent chaintree and explicit the stages of both images. Review and review without
further blocking faults. Appropriate constants/tolerances, complete comparisons,
graf/frame/view i marker/fence remain preserved.

ZIP0.32.0:806099B, SHA256 504fb553e578561e96a095570be4e701d2a8e21dac979744d29aae539a584295.
CRC, allowlist6 files, compatibility of all ZIP files with Release and source manifesto —
PASS. Loaded host export confirmed ABI2/cvdc.36/camera9, skinning10/mask6 and rejection of
ABI1. Warnings C4996 u8path remain upstream; haness had only local hacking fixture warnings.
No new DLL was tested in the game. Reanalysis of old F8 is not a receiver of a new runtime
version. Temporary hardness, backup and previous ZIP after verification of the new package; no
installation of the game or user data was changed. Crash BufferRef is not covered by this
scope or considered to be fixed.

## In-game validation of 0.32.0 — F8 captures on 2026-11-23 at 01:10

Two new complete=true/JSON38:01:10:03 (30588684-3986-4FBB-A782-E5A79FDDDFE) i01:10:07
(18290889-ED5B-4B0A-8EA5-F41964243EC4), both with a pistol visible in RGB.
producer_chain_verified and camera producer_chain_gpu_link_verified true, Reason0; relation1,
legacy correction_verified/gpu_link_verified true. Input/replay/tag difference0, producer
invalid0; weapon_input_pixels52445/51007. GPU_origin_exact=true, all XYZ errors0. Error
inverse0.0001220703125m/0 remained only diagnostic. GPU projection, SL and full chain of
pedestrian verified.

Validation checked strict capture and rig JSON, all DDS sizes and formats, and
the actual difference map versus input and saved depth for all bits and 1004
constants. Known shader presence masks agree with the hashes. Unknown or absent
PS and VS fields are null. Of the 488 entries, 477 are VS-only, and the spurious
PS hash did not recur. The 62/62 and 109/109 GPU samples have
collection_incomplete=false, conflicts0, and visible IDs16/24. This evidence
covers the observed materials and bones.

This attempt confirms the runtime of the new position control and improved export, but does
not perform the separated relation2 branch with rifle and optics — to receive it a suitable
new F8. The last log has a normal unload01:11:44. RGB/depth does not contain audio, so
captures do not resolve the absence of SFX or a separate BufferRef failure. No code or
source data has been changed.

## In-game validation of 0.32.0 — optics on 2026-11-23 at 01:23

Three new F8 complete=true/JSON38:01:23:35/38/50RGB's inspection confirmed the rifle with
optics in all three, in the last other arrangement broni/celownika. Camera GPU/SL and
canonical origin effect are verified, XYZ0 errors. producer_chain_verified i
producer_chain_gpu_link_verified true, chain_reason0;
replay_differences/tag_differences/producer_invalid_pixels0. Stany/sta/ pixel mapping also
verified. Relationship2 and Legacy correction/gpu_linkfalse remain explicit; input versus
subsequent latitudes2523/2493/1874 pixels. The DDS map is exactly equal to the comparison of
all the words of both saved images. These are different read points, not a replay failure or
false positive legacy proof.

All DDS formats and sizes, strict capture/rig JSON, and hash presence masks were
checked. Unknown or absent fields are null. GPU samples were 29/29, 30/30, and
125/125, with no collection_incomplete or conflicting checks and verified
world/source/draw flags. Visible IDs 22/22/16 do not establish complete skeletons
for every visible NPC. Together with two pistol F8 captures, this verifies the
runtime scope of 0.32 fixes, including the separate optics branch. The results
cover the recorded game states, materials, and stability conditions. The separate
BufferRef issue remains unresolved.

The user has submitted a stand-alone solution to the sound problem. He has not given a way or
cause; we do not assign the solution to our package or apply winy/niewinnosci hooks on this
basis. No new code changes or builds.

## User decision — postpone crash diagnostics

The user has decided to leave without further work the failure analysed in a specific
situation on the trasie/misji Motorbreath. We do not currently treat it as a lock of the PoC
lock. We do not prepare the proposed REDGraph-only package, new diagnostic hooks or further
isolation attempts. The reports so far remain diagnostic material, without a solution to the
cause and without a declaration of repair or confirmed fault mod.

## 0.33.0 — collector messages at presentation

Collector uses the same source package and verified cvdc.36 build. Status text and indicator
`REC` transmit to the existing company the raw material for the audited `m_present`, with a
limited scope to `CRenderNode_RenderFinal2D`Pre and post RGB retain the earlier readback
nodes. 2.5The attempt during the actual capture is to confirm the visibility of the
messages on the screen and their absence in both RGB. API9 camera, skinning API10, API6 mask
and Owner API1 are used by both modes. Full log export `ModifyDepth` is for diagnostic use.

## 0.34.0 / cvdc.37 — independent capture windows

The collector uses an extension at the end of `rg_host` with a separate selection of mask,
camera proof, surveillance of the projection Streamline, DLSS input, producer's audit and
log. The previous `mask_arm` incorporates all previously related observations. The ABI of
building identification remains 2, the API camera has a version of 10, the API mask 6, the
skinning API 10, the Owner API 1. The upstream database and SDK are fastened as in cvdc.36.

The producer's audit uses separate input reading metadata. It can check the connection to
the camera and the actual DLSS input without the log. Diagnosis of the log itself identifies
the resource without starting a full replay. When the producer's input point is missing,
the event relationship to both reading points remains unknown. RGB mode uses markers and the
fact of its copies without arming the mask observers and NPC.

JSON40 saves the actual copies and selected results. The 2.5 Cyberpunk reception includes menu
operation and comparison of selected options, saved files and steps recorded in the log for F8
and F10.

### User Trials in 2.5 game — 2026-11-25

Collector log and seven completed 0.34.0/JSON40 packages with cvdc.37 host were tested from
10:21-10:24. Manifestes corresponded to the contents of all directories. No package had an
additional file or missing link.

- RGB itself after DLSS about 10:23:07 saved one DDS and a manifesto. Log showed one copy of
  the image (`0x4`), without a mask, skinning and pre-trial attempt.
- The mask itself after DLSS about 10:21:18 and 10:23:18 has saved the mask and manifesto. The
  auxiliary depth in both domains (`0x1A` with native mask) has been read without writing it
  DDS. Manifests have shown 4 and 11 visible labels.
- 3D alone o 10:21:45 i 10:23:28 recorded only the manifesto from 1467 i 1202 available world
  positions and camera in status `gpu_verified`2D export, keypoint projection and rig export
  were excluded.
- The F10 series with an interval of 5 s saved two packages with selected RGB and depth after
  DLSS, 2D annotations and raw pose and rigami. The packages included 1212 and 402
  respectively available 2D points, 21 and 17 files of rigs. No unelected masks and native
  images. Log series showed 2 records, 0 omitted dates and 0 errors.

The material confirms the selection of files for these sets. It does not include the
self-diagnosis of raw pose, joint 2D and 3D exports in one drop or separate proof of F9.
Coordinates were not visually evaluated for images.

### Collective audit of NPC mask shaders — 2026-11-25

Reviewed. 476 manifests. Detailed mask reports were available in 469 older capturesof which
355 version 0.33.1Seven. captures 0.34.0 did not contain complete omissions. Samples include
4873 omissions due to an unaudited shader (104 Pairs) and 2778 due to geometry or topology (48
pairs). The number of entries includes the repetition of drawings in many frames.

Couples from both categories were transferred to the cache control with at least one entry
meeting the requirements of the PSO report. The current rules for depth, sampling and
rasterization, without blending and logical operations were applied. The stencil was allowed
to be disabled or with the ALWAYS test. The PSO record does not settle all runtime controls,
including additional geometry stages, actual bindings and graph order.

It has been 4565 entries and 93 pairs. All 121 non-zero identifiers have been found in caches
about SHA-256 totals identical to the host manifest. Each identifier had one unique container,
and Windows SDK DXC 10.0.26100.0 confirmed its hash and stage. The use of DXIL resources and
instructions, early depth flags, raster outputs and the presence of discard and wave
operations has been checked. The working containers have been removed. The catalog of 93 pairs
and examples of drawings are in the local file `shader-mask-audit-2026-11-25.csv`. The
following summary gives the couple qualification.

| Result of the qualification | Pairs | Skips after PSO filter |
| --- | ---: | ---: |
| For a typical game test | 74 | 2948 |
| A separate attempt with Wave operations | 13 | 899 |
| Forced early depth, outside the current method | 4 | 51 |
| FVC zero identifier, pending stage | 2 | 667 |

Z 74 candidates 39 does not use discard, and 35 uses discard. None saves SV_Depth. Includes
1295 z 4873 historical records of the unaudited shaderek and 1653 entries about geometry or
topology. These are reported omissions for candidates, without forecasting the recovery of
pixels. Deduplication gives 46 new VS hashs and 25 new PS hashs. Their independent addition to
the current list would also allow other combinations. The sample should limit the approval to
explicitly selected pairs VS/PS. Runtime controls remain required. Skipping due to blending
and UAV remain out of the test.

Proposed order of receipt in 2.5:

1. Group without discard. Play the coat scene with 01:56:46 and the scene with many NPCs from
   the area of 02:11:01. Start with PS pairs `4dd39bcd…`, `e5c3f550…` and `37efcfbe…` with the
   corresponding rows of the catalog. Compare RGB and both masks at a close frame, with the
   veiled part of the clothes.
2. Discard group. Recreate the interior with 02:04:21 and check the cutouts of the materials,
   starting with pairs with PS `200a59d3…` and `7fcd100a…`. Keep the original cutouts and
   check for no labels on the background.
3. Separately explore the wave, starting with the pair `c776e904…` / `c4bb7fcc…`. Play the
   scene at two frames or cover levels. Check whether the branch selection through shader does
   not change the cover in the replay.

Each time you try to enable a detailed diagnosis of masks, save both RGB and both masks and
confirm in the renderer data that the tested pair has occurred. Assess the recovered fragments
and number of omissions along with regression of veils, cutouts and hair. No missing entry
without proof of the presence of a drag is not a confirmation. The saved data does not prove
cover all clothes, variants of the LOD or rendering profiles. At this stage, the lists of
shaders, DLL or installation of the game were not changed.

## 0.34.1 / cvdc.38 — Audited pairs GBuffer in NPC mask

The list extends the approval with 71 exact pairs of VS/PS from the historical drawing report,
the DXC re-audit of both stages and the association with the `CompiledTechnique` GBuffer
record in the game cache 2.5. These are 39 regular pairs and 32 from `discard`. Three audit
pairs qualified in the cache only as a krekh prepass remain outside of the extension. Separate
attempts require running with wave operations, including `silverhand_overlay_blendable`. Also
excluded early depth, side effects and outstanding PS stage. Sources and association results
describes the clothing catalog (`reports/clothing-2.5/README.md`).

The host matches the full VS and PS hash from the new list at the same time. The existing
qualification path remains available. The qualification of the pair continues to be subject to
PSO, graph, owner, and bond controls. The original shaders retain `discard`. ABI builder 2,
mask API 6, Owner API 1, skinning API 10, camera API 10 and JSON40 scheme remain compatible.
Manifest hosta records the number of pairs and the sum of the standard list. The package
contains only identifiers, without bytecode game or directory.

Among three cases, `device_diode` (Maelstrom's shining eyes) and `metal_base_blendable`
(Silverhand) were allowed to be tested. The test in the game should show the presence of a
specific pair in the recording of the drawings, change the cover of both masks and the
behavior of cutouts and veils.

Offline verification included re-reading 121 Shaders by DXC, an attempt to qualify all 71
pairs, 4596 rehearsals of the unaudited combination and controls of the current path, PSO,
stencil and blending. Release compilation passed unchanged flags, and Debug with local `/Z7`
After MSVC C1902 error. CRC ZIP tested, both DLL export versions and DLL compatibility with
the Release artifacts. ZIP has 835637 B, SHA-256
`b14fd138ecea3fc315efaf344a71f0ad2724b74c04499556f8e8836939fc2f1b`The game wasn't started.

## 0.34.2 / cvdc.39 — separate character rendering groups

Connected 46 local PSO binding lists with a directory of compiled 2.5 game techniques and
historical draw diagnostics. To check, 256 pairs of non-existent hash control, linked by the
material name or grid path with hair, face, javelins or clothes. Categories can overlap and
the names are an audit guide. PSO census bindings cover the whole scene and do not themselves
indicate the owner of the draw.

The catalog includes 272 different pairs of solid hair, including variants `hair_blendable`,
`hair_hideable`, `hair_proxy`, `hair_cyberspace` and `blackwall_blendable_hair`. Before
changing the 7, the pair underwent hash control. Among the additional pairs with evidence of
use, 9 solid hair pairs were identified. DXC confirmed the hash and stages of all nine. The
release adds three `renderstage_hair_gbuffer_velbuff_solid` pairs with a historical connection
to the grid and with pixel shaders for which we already operate the stencil test.

| VS | PS | An example of a historical grid |
| --- | --- | --- |
| `d0ab3477845a55acdaefeb0930e7fab0` | `476a23ff00ebac8fdb2db7ce1d155e6c` | hair under a bonnet or scarf |
| `e836b2a7f9908ff45094eaada4549e62` | `476a23ff00ebac8fdb2db7ce1d155e6c` | Henry's hair, fur sleeve jacket |
| `e836b2a7f9908ff45094eaada4549e62` | `585859169ff0ed523277312dce1decad` | Henry’s hair |

The original PS retains `discard` and depth output. EQUAL test uses the existing stencil copy
path. Host still requires EQUAL at the front and back, stencil without modification and other
graph, binding, PSO, and owner controls. Six remaining solid pairs have different PS. Among
them are pairs with historical custom stencil including `hair_blendable` and Platide's hair.
They need state confirmation and source stencil on a particular draft. The version does not
extend stencil exceptions by new PS.

| Group | The observed link | Mask Restoration |
| --- | --- | --- |
| `Hair_Opaque` | solid, accumulation of alpha and blending hair color | Selected solid pairs are played. Accumulation includes savers for UAV, and blending requires separate coverage. |
| `Transparents`, `HologramDepth_and_Distortion` | eye shadow, glass face shields, glasses and parts of implants | Written examples include blending and UAV side effects. |
| `PostGBufferOverrides` and `post_gbuffer` | stickers, emission materials and variants on implants or clothing | The entry itself in this group does not prove the coverage of the figure. The observed variants include blending and recording motion vectors. |
| `depth_prepass`, `velocitybuffer` | Worker's jacket, gloves, cybernetic forearms and glasses, among others | These are earlier or auxiliary runs. Attaching them to the mask requires separate proof of compliance with the end geometry and depth. |

In the list of `graph-003-shaders.txt` with 2 December, the `e836b2a7…` / `476a23ff…` pair was
visible in `Hair_Opaque`. Capture with 08:48:25 did not contain diagnostics of the owner of
the drawing.

An offline attempt checked the release of three pairs in the state of stencil EQUAL, rejection
of stencil, blending and cross combination VS/PS. Release built both DLLs in one CMake graph.
Versions were verified in DLL exports, CRC ZIP and the sum of both list groups. ZIP has 835784
B, SHA-256 `248a930f466720f537a3d444adcea203a890d0f7543cc2a56e3d5de3c54a05aa`. The games were
not started.

## 0.35.0 / cvdc.40 — wholesale cache audit and mask diagnostics

From both attached cache Cyberpunk 2.5, the list of 21015 containers has been read. DXC
10.0.26100.0 has verified all 4388 unique VS and 3350 PS in terms of hash, stage, flags,
resources, inputs and outputs and operations used. Other stages, including 629 CS and 78
libraries, are out of the replay range. `CompiledTechnique` unique pairs have been read from
the table 20716 records, including 2729 with zero appeal to PS. Others indicated 13017 unique
VS/PS. pairs.

| Settlement for VS/PS pairs | Number |
| --- | ---: |
| Qualified normal GBuffer runs | 3193 |
| Qualified hair runs solid | 18 |
| Only runs outside the mask range | 7504 |
| Couple shared with the course outside the chosen family | 187 |
| Resource entries or other side effects | 244 |
| Wave or quad operations | 1226 |
| Operations outside the list of readings and calculations or no output recording | 359 |
| Unverified PS depth output | 286 |

The results show the first qualification decision. The filter also takes into account the
early depth, dynamic binding, unusual semantics and unknown flags. Automatic qualification
requires an accurate pair with GBuffer or solid hair. It retains the usual `discard`.
Additional depth outputs are limited to two previously audited PS hairs. The exception stencil
EQUAL has not been extended. Couples sharing with other families do not qualify with this
method until the steam identifier itself distinguishes their use in the course of the mask.

Version adds all 3211 au dic `mask_cache_250.inc`This includes 3068 new relative 0.34.2 and
all ten of the audit 5 December (`reports/maski-2026-12-05/raport.md`. Previous lists and
properties of their entries are preserved. For newly accepted pairs, the host compares before
creating a PSO replay both hashe DXIL and SHA-256 complete containers. There are existing
controls on the owner, resources, PSO and graph. New pairs also require a confirmed list of
triangles and an excluded predication. Budget has been preserved 64 MiB played PSO and
bytecode and a separate GPU budget. Qualified 1847 containers have a total 17750182 B.
Distributed are hashe and flags, without game containers. Manifest attaches the sum of both
lists.

**Mask and draw-owner details** in JSON41 provides `replays`, existing `omissions` and
`omissions_by_reason`. A successful entry includes a draft and grid ID, NPC label, instances
range, hash VS/PS, qualifier `cache_pair`, `observed_pair` or `legacy_stage_lists`, PS flags
and stencil copying information. The entry confirms the recording of the draw and merge in the
approved grid of the intercepted frame. The pixel data remains the result of resolve and are
not assigned to individual entries. No geometry binding to the owner may exclude it before
replay and is observed by the existing owner diagnostic.

The diagnostic lists are located after 4096 ranges. Reason counters also keep omissions
outside the list limit. We mark the cut of each list. The memory of both copies is included in
the diagnosis CPU budget. The API7 mask adds one function at the end of `rg_host`, which
copies both sets under one lock after the Fence of this frame. The ABI of building
identification remains 2. The original API prefix and the size of the old masks structures
have been preserved.

Offline verification confirmed the release of the actual pair with cache, the rejection of the
modified bytecode, blending and the additional stage of geometry, the control of the frame and
the diagnostic capacity, and the recording of the correct JSON. Release built both DLLs in one
CMake graph. Verified versions of DLL exports, CRC ZIP and sum of both generated lists. ZIP
has 960062 B, SHA-256 `969471daf2fcddf163073bb8b13507ad8c50b6ddce92a80a38a785ac8a128761`. The
games were not started.

## 0.36.0 / cvdc.41 — diagnostics of original rendering

The test edition adds `renderer_id_probe` in JSON42 under the option **Mask and draw-owner
details**. The section records the observed calls of the original main view renderer before
filtering through the replay mask, even when the owner or pair of VS/PS are unknown. `draw_id`
combines entries with the existing diagnostics. The position in the graph is derived
exclusively from the unique node in the submission chain of type 1. The missing data is
`null`.

The PSO formats declared by PSO have separate fields from the RTV and DSV targets observed in
binding. The PSO description requires compatibility of the game context with the observed
status of the list. The footprint includes descriptors created and copied by the known D3D12
methods, without certification of the life cycle of the stack. The resource ID given by the
private object field is used only for correlation in the session. The trace saves metadata. It
does not read pixels from candidates for the ID buffer and does not modify the rendered
images. `reed_meshes_session_counts` sees two grids in the known proxy creation pathways. The
counters refer to the session, so they do not themselves prove the presence of the grid in the
final frame.

The trail has a limit of 4096. `dropped_draws` reveals the cut, and
`descriptor_tracking_limited` signals a limit on the register of descriptors. Copys of the
trace and graph data are located in 8 MiB. Types and functions are added at the end of the
existing API. The extension version is 1, build ABI 2, mask API 7, camera API 10 and skinning
API 10. The use of the trace does not change the mechanism of creating masks or selecting
pose.

Release and separate configuration of Debug with symbols in object files have been compiled.
WARP's attempt to tap and unplug the device's methods, copy and reuse the descriptors, both
forms of RTV binding, frame isolation, trace limit and missing links. JSON syntax and export
of both DLL versions have been tested. ZIP has 970048 B and SHA-256
`46a4885236f03997b43becc1a4ac1491196558d73d69b9a9107f4ed2456f0aba`. The game renderer test
remains to be performed.

### Game Test

1. Install the 0.36.0 package in Vortex and see if both DLLs come from it.
2. Enable **Mask and draw-owner details**, **Post-DLSS RGB** and **Post-DLSS NPC mask**. Also
   enable 2D and 3D keypoints to try to connect the mask to the pose.
3. Make a manual captures driver in a jacket, Solomon Reed in a coat and preferably two NPCs,
   one of which is partially obscured. The default shortcut for a single capture is F8.
4. In `capture.json`, check the `0.36.0` version, the `42` diagram and the `renderer_id_probe`
   section with `host_frame` and the `recorded_draws` field. One additional capture after
   switching off **Mask and draw-owner details** will confirm that the section appears only on
   request.

An attempt to save ID in the original GBuffer pass is described in the
[0.36.2](#0362--cvdc43--experimental-id-in-gbuffer) section.

## 0.36.1 / cvdc.42 — reading the texture of the t0 hair pass

The trail from the 0.36.0 version showed that the full-screen hair pass saves `R32_UINT` by
processing the first `t0` texture channel. The 0.36.1 version tries to read this texture at
the original draw in the main view. The test only works with the **Mask and draw-owner
details** enabled. The result is material to determine the meaning of the value, and the mask
still comes from the replay.

Host checking the original pair VS/PS from audit 2.5 and unambiguous node
`CRenderNode_HairFullscreenPass` in the submission graph type 1It reads. `t0` by current
graphics root and the same shader-visible heap, verifies the scalar view and the known state
of NPSR, and then saves bits of values from `Texture2D<float>.Load` to private `R32_UINT`. The
source remains in play. Compute restores observed bindings and PSO. The diagnosis budget is 32
MiB and includes private texture, readable copying, marker and a stack. Resources are released
by the retire also after cancellation. Full proof requires a Florence, confirmation
stanu/submission i marker for this frame and the drawing. A second observation of the same
producer in frame It cancels the reading.

The successful result goes atomicly to `pre_dlss/hair_fullscreen_t0.dds`, even if the user
does not export native depth. `renderer_hair_source` in JSON43 contains status, cause of lack,
formats, `host_frame`, `draw_id`, the resource identity relationship with native depth, and
the number of bit-compatible pixels compared to its snapshot. The native depth in the
collector is downloaded at a later point. The divergence of content alone does not determine
whether it is another resource. The missing or unfulfilled reading condition leaves the
existing files and diagnostic status of `partial`. The extension is added at the end of
`rg_host`, without changing the ABI build, API mask, camera API and skinning API.

Release and Debug built both DLL. WARP confirmed the compatibility of the bits and read lines
and rejecting the lack of fence, the unconfirmed submission, the wrong marker and the
ambiguous draft. JSON for the available and missing file and the content of ZIP. ZIP has
974481 B and SHA-256 `4accf435431cb4d2bad8281440a39b32242bffe04aac7a270f5df81cb828d782`. The
games were not started.

### Texture test t0 in game

In Vortex, turn on the release of 0.36.1 with REDGraph cvdc.42. In the collector settings turn
on **Mask and draw-owner details**, **Post-DLSS RGB** and **Post-DLSS NPC mask**. Turn on the
manual capture F8 in a normal gameplay with a well-visible character. One NPC is sufficient to
first check whether the resource corresponds to the depth. The other person and similar
material are needed later if the values show the instance that needs to be checked in the
presence of two owners. Check `renderer_hair_source.status` and the `texture_path` field in
`capture.json`. For `unavailable`, keep the manifest with the `reason` field.

## 0.36.2 / cvdc.43 — experimental ID in GBuffer

**Experimental renderer ID ( native)** is disabled by default. The request opens the owner's
window only for the needed main view frame. For verified indexed drawing, in groups
`GBuffer_Solid`, `GBuffer_Discard` and their variants with motion vectors, the host adds the
private `R32_UINT` target to the original pipeline. Copys the RTV and DSV descriptors on
binding them and uses the same copies on restoration. D3D12 performs the original call once.
The label goes to VS from a separate stream per instance and to PS through flat interpolation.
The original resources, outputs, and shader operations remain tied during drag.

Variants prepare a separate thread with bytecode available when creating the game's PSO. The
prototype allows a verified DXIL structure and the state of pipeline, including a simple
`discard`. Variants with Wave, UAV operations, forced depth or depth output from the PS remain
out of the sample. This includes parts of the material, including the tested variant of Reyes
jacket with wave. Host adopts a matching pair of DXC alongside REDGraph or a registered
Windows SDK `10.0.26100.0` x64. The package contains two DLL mods along with licenses and
manifests. The compiler and processed game shaders are available locally.

Memory of variants descriptions has a limit 1024 alerts and 48 MiB. One readable resource is
in 96 MiB With alignment, stacks of descriptors and label buffer. The descriptor pool includes
512 bindings on frameReady-to-use resources return to use after a compatible marker and fence. On
cancellation, the host releases them by `retire`No ready-made variant, known state or place
retains the original execution of the game and goes to the counters or test status. Copy ID
cleans the submission string type 1Reading verifies separate cleaning and copying markers
associated with the same frame. Incomplete reading of the recorded copy rejects capture.

JSON44 adds `native_renderer_id` and a separate `pre_dlss/npc_renderer_id.dds` file. Positive
labels map to session NPC ID. Zero means cleaned pixel or recognized owner outside the
candidate list. `UINT32_MAX` means no confirmed owner in the marked course. Skipped runs may
leave earlier labels. The whole score range is partial, also when the pixel counter unknown is
zero. Classical masks and pose endorsements continue to use their own visibility selection.
New features are added at the end of `rg_host`, retaining the existing prefix.

The verification outside of the game included 11 actual pairs from the 13:32:45 frame
footprint. Seven pairs formed PSO variants in WARP. Four were rejected due to wave operation
or depth output in sample frequency mode. A synthetic WARP test returned 32 expected labels,
including for two owners in one piece and cover cases, discard and stencil. In the same test,
the original color outputs and both DSV planes were bit by bit. Reading with markers, re-use
of resources, rejection of lack of cleaning and handling of the missed frame. Both
configurations built two DLLs. The content and CRC of the Release package were tested. The
trial in the game remains open.

### Test ID in the game

1. In Vortex, turn on the current package of collectors and see if both DLLs come from it.
2. Enable **Experimental renderer ID ( native)** and **Native RGB**. Disable the classic
   masks, keypoints and other diagnostics to isolate the new path.
3. Make F8 with visible NPCs, preferably in a partially veiled shot by the environment. With
   `variants_pending`, make another capture in the same scene after preparing variants.
4. Keep `capture.json` and the entire sample directory. When the ID file is available, compare
   it with the native RGB of this frame. For `compiler_unavailable`, check the local DXC
   availability.

## 0.36.3 / cvdc.44 — Diagnosis of omissions

After testing 0.36.2 (`reports/maski-2026-12-07/proba-0362.md`) option **Experimental renderer
ID ( native)** joins JSON45 section `native_renderer_id.diagnostics`, also when the texture ID
is not available. Host classifies omitted drawing after confirmed original call instances.
`background` means recognized owner outside the NPC candidate set. In the absence of proof,
the group is `unknown`. Drawing with different groups enters each corresponding sum
`skipped_by_owner` and exactly once to `skipped_by_owner_mask`. Flags 1, 2 and 4 correspond to
NPC, background and unknown owner.

`skipped_by_reason` gives the first condition that stopped the ID path. `variants` groups
omissions according to this condition, the owner's mask, confirmed session ID PSO and
available hashs VS/PS. The preparation of the variant distinguishes the queue, compilation and
rejection. The number of instances includes a confirmed number of sticks, and
`uncounted_instance_draws` reveals intermediate calls without such a number. The overall
`reason_name` is still a summary of the whole sample. The NPC is used for the evaluation of
separate counters in `diagnostics`.

`limits` saves the threshold, number of hits and type of event separately for the number and
bytes of PSO descriptions, variants queues, copy of descriptors, instances in the draw,
label buffer, GPU resources and diagnostic details budgets. PSO hits the limit of descriptions
using previously rejected descriptions. Hits the limit of descriptors count the bindings at
which the spaces are missing. The counters refer to the selected frame. Details include the
2048 groups of variants, and `unlisted_draws` reveals the remaining omissions without losing
the sums by reason and owner.

The diagnostic readout checks frame and Fence and the sum of all omissions. Copies of
descriptors are limited to the current task frame, also when the worker reads the previous
one. The new diagnostic contract is the suffix of `rg_host` with the version of 1. The
qualification of the shaders and the format of the ID texture remains with 0.36.2.

Tests outside the game confirmed the exact sums for mixed owners, separate causes and limits,
the behavior of the meters after cutting the details, and the rejection of the wrong frame or
fence. JSON for saved and unavailable ID image was tested. Both DLLs were built in Release and
Debug. ZIP to Vortex has 1 011 962 B and SHA-256
`de12296063ff7035669b4d76d76d72bfc7f13cf5216710cfc040f444a9f789ce`. The games were not
started.

## 0.36.4 / cvdc.45 — instance label buffer

In the series with 9 December 2026 on the game 2.50 six captures recorded native RGB and
diagnostics. In five frames there was a label upload limit that included 536 NPC and 197
drawings with recognized background. None of the six frames recorded an experimental ID
texture.

The previous allocation burdened the budget with the sum of `StartInstanceLocation` and the
number of instances in each piece. The IA starts reading labels from the
`StartInstanceLocation` index, so the place before it serves only to determine the address of
the beginning of the view. Now the labels are stacked from the end of the 1 MiB buffer. The 15
slot view starts with the length of the prefix before the labels and ends with the last label
of this string. Prefixes can overlap and the saved label ranges do not overlap. All views are
included in the allocation section before the markers. The original draw retains its arguments
and streams, including the starting index.

JSON46 extends `native_renderer_id.diagnostics` to `instance_upload`. `label_bytes` measures
the actual label record, `prefix_bytes_avoided` adds up the omitted reservation in the
accepted draws, and `max_prefix_bytes` also includes attempts rejected at this stage.
`oversized_views` counts views that would not fit even in an empty buffer. Diagnostics in the
2 version retains support for the existing size of the structure in the 1 version.

The WARP test recreated the overflow on the previous code for two draperies, two instances
with the 200 000 starting index. After the change, they checked their labels and logs with a
zero index, the original per-instance input and `SV_InstanceID`, the view limits, the location
of the markers and the reading of both diagnostic versions. To test in the game it is enough
to repeat the captures with **Experimental renderer ID ( native)** and **Native RGB** on. In
the manifests check the `tagged_draws`, `limits.instance_upload.hits` and the new fields of
`instance_upload`.

## 0.36.5 / cvdc.46 — WaveActiveBitOr in GBuffer

In the 0.36.4 series, the three actual VS/PS pairs were responsible for 166. The NPC's omitted
NPCs with the status of `shader_unsupported`. Both PS use `WaveActiveBitOr(i32)` to merge bit
masks of material layers in the pixel group. The ID recording allows a class with one such
instruction in PS SM 6.0. Compliance is determined by the options and operand OR, the
declaration, the flag wave module and the current PSO conditions. Hashe is used for
diagnostics and selection of samples for the test. Shader wave with `discard` and other wave
or quad operations are still omitted. The UAV controls, early depth and output interface
remain in force. The extension adds the entry of the label and private `R32_UINT` output,
while maintaining the original instruction, control and resources. The format of the mask, the
JSON46 scheme and the host interface retains versions.

On NVIDIA GeForce RTX 4070 Ti with controller 621.01 compared five original pairs VS/PS with
cache game 2.50 with variants created by the release code. Three pairs from the last session
have four goals of GBuffer. Two pairs from previous captures have three goals. A/B/A They
used synthetic geometry, skinning, texture and layers masks. Five scenarios per pair included
a zero mask, a single bit, spatially differentiated layer masks, and reversed triangles with
depth blockages and stencil. Switching material masks changed the GBuffer control output. 25
comparisons A/B checked together 15 068 160 Bytes. All original GBuffer targets, D32 pixels
and S8 plane were identical bits. Both positive labels from the same draft were individually
confirmed and no labels in fragments rejected by depth and stencil tests. DXIL qualification
tests confirmed handling of the previous cases without wave and rejection of variants with
another wave operation, second reduction, quad, UAV, early depth or connection wave i
`discard`The reproduction of clothing covering in actual scenes remains an attempt in the
game.

## 0.36.6 / cvdc.47 — nonblended hair in native ID

In six captures with 14 December, diagnostics linked 124 hair runs with 28 NPC. The classic
mask played these runs, and the path of the original ID omitted their `Hair_Opaque` node. In
the flip of the blond NPC with 10:51:34 on 721 pixels, the label of the person at the back was
retained.

Host now qualifies a unique node `CRenderNode_RenderElements` group `Hair_Opaque` in the same
approved type chain 1Node and ready variant pipeline must belong to the same class. Qualifying
hair requires four GBuffer exits, `SV_DepthLessEqual`, `SV_Position` with an interpolation of
noperspective samples, `discard`, one sample and D32S8 with test GREATER_EQUAL and stencil
EQUAL without stencil writing. The depth output retains its own DXIL element index, and the
additional ID target receives a separate index and row. The original PSO and its descriptors
return after drawing. We retain the current controls of the owner, resources, frames and
limits. Blending, UAV, forced early depth and full-screen hair runs are beyond qualification.
Hashe pairs serve the selection of test samples. ABI, JSON46 and ID format remain consistent
with 0.36.5.

On RTX 4070 Ti launched five observed pairs VS/PS with cache game 2.50 on synthetic geometry
and textures. In 30 comparisons A/B/A Four GBuffer targets and both DSV planes were tested.
All 20 736 000 Bytes of comparison outputs were identical. Each pair recorded two instance
labels in pixels passing tests. The previous label remained in areas rejected by material,
depth or stencil. The sample included both depth recording settings, and variants with
blending or stencil ALWAYS were rejected. 25 comparisons of GBuffer with 0.36.5 and obtained
bit compatibility.

In the game, turn on **Experimental renderer ID ( native)** and **Native RGB**. Make an F8
with blond NPC, preferably with another NPC partially covered by hair. If the first capture
reports the preparation of variants, repeat F8 in the same scene. Compare
`pre_dlss/npc_renderer_id.dds` with native RGB and retain `capture.json`. Optionally attach
the classic mask and **Mask and draw-owner details** to the comparison. The actual hair
coverage in the game remains to be checked.

## 0.36.7 / cvdc.48 — hair_proxy and ID after DLSS

In the series 0.36.6 left 237 pixels with a classic mask label without a positive ID label.
All related to characters with a rejected run `hair_proxy` (PS `6404cbe7…`The option has four
GBuffer objectives, `SV_DepthLessEqual`, `SV_Position` in noperspective sample mode and uses
`SV_ClipDistance` with VS. There is no `discard`and original pipeline has stencil ALWAYS.
Class is recognized by these features and confirmed `Hair_Opaque`Hashe is used to select a GPU
sample. We still require GREATER_EQUAL, D32S8, one sample, no blending, UAV side effects,
stencil recording and forced early depth. Qualification `discard` and stencil EQUAL from
0.36.6 still based on a separate condition. Combination `discard` and ALWAYS remains outside
the qualified scope.

At RTX 4070 Ti six attempts were made for A/B/A real pair VS/PS with cache 2.50 on synthetic
geometry. Both depth recording configurations were compared for two instances, active clip
distance and depth block with different stencil values. The four goals of GBuffer, D32 and S8
were bit in all attempts, including 4 147 200 bytes. The label changed only in pixels accepted
by the original pipeline. The attempts also confirmed the rejection of stencil, blending, and
improper connection of `discard` with ALWAYS. The GBuffer regression test with wave passed 25
comparisons.

The new **Experimental renderer ID (Post-DLSS)** switch copy native and output depth in the
appropriate stages of the same frame and verify the dimensions of the RGB output. The
collector performs a mapping when reading on the work bag, together with the classic mask, if
both are needed. The positive labels retain at the existing depth comparison tolerance.
Incompatible pixels and source `UINT32_MAX` remain unknown. JSON47 reports the counters in
`post_dlss_renderer_id`. The lack of source ID results in explicit as an inaccessibility
status of both domains. The source base REDGraph and ABI host remain in accordance with
0.36.6. The test outside of the game checked the native, independent recording after DLSS,
common mapping with the classical mask, unrefused depth and lack of source labels. The result
after DLSS is a spatial mapping of the labels with depth control.

## 0.36.8 / cvdc.49 — diagnostics of rejected pipelines ID

In the 0.36.7 pipeline series `hair_proxy` was rejected 91 times as
`variant_pipeline_unsupported`. The cause code itself did not indicate an unfulfilled
condition. JSON48 records in `native_renderer_id.diagnostics.variants[].pipeline_rejection` a
list of unfulfilled qualification conditions. It includes original `read_mask` and
`write_mask` stencil and comparison and operations `fail_op`, `depth_fail_op` and `pass_op`
for both walls. The recording includes D3D12 values and their names, sampling quality and
number of IA elements. The omissions before the PSO qualification, such as the compilation in
progress, have `pipeline_rejection: null`.

Worker publishes the qualification result along with the state of preparation of the variant.
Diagnosis binds it to the confirmed session PSO ID and the applicable reason for omission.
Additional data enters the existing diagnostic budget. The new function
`renderer_id_diagnostics_v3` is added at the end of `rg_host`. The previous function retains
the line sizes and returns the version of 1 or 2 to existing customers. The PSO qualification
rules and image recording correspond to 0.36.7.

The WARP trial used a `hair_proxy` pair with a 2.50 cache game and given stencil states. When
depth or stencil writes were enabled, operations on both walls caused separate reasons for rejection.
With the zero write mask, the same pair created a variant. The test checked the asynchronous
transfer of diagnostics, counting omissions, rejection of reading before fence, compliance of
the 1 and 2 versions, and the JSON48 data for the 3 version.

To try to turn on one **Experimental renderer ID** switch and do F8 in the background hair
scene. When the variant is waiting for compilation, repeat capture in the same scene.
Additional diagnosis of masks is not needed to save the qualification result.

## 0.36.9 / cvdc.50 — hair_proxy with stencil recording

In captures with 16 December, 0.36.8 version rejected 34 drawing `hair_proxy` with marked
writing operation for both walls. The saved condition is stencil ALWAYS, read mask `0xE0`,
write mask `0xFF`, and KEEP, REPLACE operations for both walls.

The collector allows this configuration for `hair_proxy` with `SV_ClipDistance` and without
`discard`, under the current conditions DXIL, PSO and `Hair_Opaque`. The qualification is due
to the characteristics of modules and status of pipeline. The variant adjusts the target of
the labels for the same drawing and uses the original DSV, the state of stencil and dynamic
`StencilRef`. The separate qualification of the stencil EQUAL retains the condition of lack of
writing. Diagnostics v3, JSON48 and format ID remain compatible with 0.36.8.

On RTX 4070 Ti performed 12 comparisons A/B/A real pair of shaders with cache game 2.50 The
tests included both sides of the triangle, two depth recording modes, six values.
`StencilRef`Four goals of GBuffer, D32 plane and S8 plane gave identical 8 294 400 Bytes. In
accepted passages stencil received the current `StencilRef`, and the additional goal was given
a proper label. In the rejected fragments, the control confirmed the behavior of the previous
values. The test rejected, among other things, other masks, asymmetric operations and the
recording of stencil at the failure of the test. capture from the game.

## 0.36.10 / cvdc.51 — cache variants of PSO

In the 0.36.9 29 series `hair_proxy` drawings were omitted because 1024 entries occupied PSO
descriptions created earlier by the game. Slot was provided when creating the original
pipeline, even before trying to write ID.

Host retains the PSO description and assigns the variant slot at the first eligible drawing in
the captured frame. The descriptions are limited to 48 MiB and share bytecode only with the
compatibility of all bytes. With the full 1024 variant cache, the host recovers the place
after the rejection has been completed or removes the most formerly requested finished variant
from the frame completed by the GPU. Removed PSO is released by `retire`. Another request can
reproduce the variant from the preserved description. The tasks in the queue or compilation
retain their slots.

JSON48 continues to report `pipeline_cache_limit`. The `pipeline_entries` counter refers to
the lack of available variant slot, and `pipeline_bytes` refers to the PSO and bytecode
descriptions budget. The transient lack of slot can be repeated in the next frame
capture.

The WARP trial retained the 1500 descriptions and qualified a pair of `hair_proxy` with game
cache reported after exceeding the former 1024 description boundary. With the simulated full
cache, the deletion was checked after the finished fence, protection of the compiled variants,
recompiling and testing after a temporary lack of slot. The test was performed outside the
game.

## 0.36.11 / cvdc.52 — hair_proxy with card and stencil recording

The series with 0.36.10 revealed `hair_proxy` with PS `94fa93f8`, whose single `discard`
triggered the EQUAL rule without writing. Pipeline game had on both sides ALWAYS and KEEP,
KEY, REPLACE, with `0xE0` and `0xFF` masks.

The ALWAYS/REPLACE rule now allows zero or one of the `discard` instructions provided by
`SV_ClipDistance` in VS, the conservative `SV_DepthLessEqual` in PS, the exact stencil state
and the other controls of DXIL, PSO and `Hair_Opaque` node. The qualification is based on the
code and status of pipeline, without the hash list. We retain the original `discard`, DSV and
dynamic `StencilRef`. Labels from native ID go to mapping after DLSS with existing depth
control.

RTX 4070 Ti with a layer of debug D3D12 made 12 tests A/B/A true pair `ced4ca9d`/`94fa93f8`
with cache 2.50 The two depth recording modes, both sides, six values were compared.
`StencilRef`, clip distance, cover and three patterns `discard` PS source-controlled texture.
Four goals of GBuffer, D32 and S8 were bitually identical in all 8 294 400 The test checked
both instance ID and behavior of the previous ID, depth and stencil in 40 592 fragments
rejected by `discard`The current EQUAL qualifications have been tested without record and
ALWAYS/REPLACE without `discard`, as well as the rejection of other masks, asymmetries and
writing operations at failure. Validation of hair cover and label mapping after DLSS requires
capture from the game.

## 0.36.12 / cvdc.53 — preparation of ID variants before capture

In the 0.36.11 flip from 17:42:06 two NPC hair cards drawing 867 went to `variant_queued`. The
same pair of shaders appeared later in the ID. The native ID or ID after DLSS is enabled now
reported by pipelines in the usual gameplay from the actual indexed drawings
`CRenderNode_RenderElements` from the main view. The observation checks the identity of the
associated PSO and the status of the current list. It does not replace the PSO or the goals of
the game and does not provide proof of the release.

Variants prepare the existing worker. The stencil state serves only the hair priority. Full
qualification continues to check DXIL and PSO. Background preparation is limited to 6 hair
reports and 2 remaining on frame. With at least 16 waiting tasks we do not add tasks in the
background. For the normal GBuffer threshold is 8. The current capture moves its waiting
variant before the background task and has still a limit of 256 tasks. The background tasks
use existing cache budgets and do not displace the ready PSOs. The last 128 with 1024 slots is
available for hair and captures. Once you disable the ID or exit gameplay, the host stops
reporting pipelinesZ in the background. So far, the reported tasks can be terminated.

The optional suffix of `renderer_id_prewarm` API host has a version of 1. Previous prefixes,
v3 and JSON48 diagnostics remain consistent. It may still appear `variant_queued` or
`variant_compiling` when the new PSO appears only in frame capture or background preparation
failed.

At RTX 4070 Ti it was verified that the worker prepares the actual pair of
`42fc0fe8`/`58585916` beyond capture and stage one capture uses the ready-made PSO. The
queue sample checked the limits, the hair reserve, the shift of the pending variant on request
capture and the protection of the used variant before the removal before the function. The
games were not started.

## 0.36.13 / cvdc.54 — tracking ID descriptors in long session

In the 0.36.12 209 series with 608 attempts had NPC visible in the play and did not save a
pair of IDs. All 209 had `target_snapshot` omissions. The trail showed, among other things,
correct DSV and four unknown RTVs. The old registry had a limit of 32 768 addresses per type
and stored entries after the stack expired. The flag `descriptor_tracking_limited` remained
set also after the resource identification or exception error.

The host monitors the `CreateDescriptorHeap` since receiving the device at
`GpuApi::InitDevice`. For 2.5, it controls the call rate reading and the compliance of the
indicator with `D3D12CreateDevice` export. For Streamline proxy, it uses the documented
`QueryInterface` to the base interface. The voltage at the first observed PSO remains
available, and the diagnostics indicate the cause of the lack of early plug-in. If the devices
have different verified COM arrays, each call is transmitted by its own array. A private copy
of RTV and DSV uses the method of the device performing the capture.

The description is assigned to the identity of the COM device, type, range and generation of
stacks. A private COM observer means to expire without holding a reference to the stack. Host
unscrews the capture at the closure, and the observer code remains mapped to the end of
the process. The released range ceases to be known on the next check and is being cleaned
collectively. A copy from an unknown source invalidates the old description. The limit is 32
768 entries per type and 4096 stack together. When filling live entries, the new, unobserved
descriptors have explicit no description and refusal counter.

JSON49 adds `native_renderer_id.diagnostics.bindings`. You can distinguish the lack of list,
OM and current frame observation, the lack of stack or description of a specific RTV or DSV
slot, the incompatibility of the format, size, subbasement or sampling, and the limit of
binding copy. There may be several reasons for using one draw. Summarizing them according to
the owner's mask regardless of the limit of the variant lines. `descriptor_tracking` contains
session counters frozen on armament and when calling the final copy. The number of live
entries is measured after cleaning the expired piles, and the maximum is for entries stored
between cleanings. The new suffix of the host `renderer_id_binding_diagnostics` has a version
of 1. The old diagnostics and mask format remain consistent.

A check outside the game passed through 49 152 various slot addresses in subsequent synthetic
generations. Confirmed the re-use of the address, actual budget filling with live entries, and
recovery of the site. On WARP it was checked to plug in and unplug the methods of the device,
RTV and DSV, both calling copying and observing the ties on two lists. Control of the second
COM board checked the transfer of a private copy to its own method. The attempt to serialize
confirmed the counters according to the owner also in the absence of both ID files.

In a long in-game acceptance test, enable both ID outputs, RGB, and mask details.
Start with an F8 capture containing visible NPCs. Start F10 recording and visit
several districts and interiors. After a longer session and reloading, compare
`live_entries`, `heaps_retired`, `entry_limit`, and both mask results. For a missing
ID pair, inspect `skipped_by_check` and `device_dispatch_status` in its manifest.

## 0.36.14 — selected ID masks required

Mod Settings saves the `RejectMissingRendererId` switch. The collector freezes its value
together with the selection of the results when accepting the request. If the selected ID mask
is missing after the final frame reading, the collector completes the test before reading
static rigs and saving files. The log contains the frame number, missing result, reason for
rendering ID status and available bypass and binding counters for the NPC. Technical reading
errors retain their own status. REDGraph cvdc.54 and JSON49 scheme remain consistent with
0.36.13.

## 0.36.15 / cvdc.55 — discard and WaveActiveBitOr in GBuffer

In the 0.36.14 series with 17 December `bfbd4f5d` and `1762cfee` were responsible for 1394
with 1451 omitted NPC drawings due to `shader_unsupported`. At the 11:22:34 drop, the mark
tied the first PS with the NPC suit 8195, and the 11:48:22 with a vest, shirt, trousers and
footwear NPC 25822.

Host qualifies the four-target GBuffer and PS SM 6.0 with a single conditional `discard`
before `WaveActiveBitOr(i32)`. The manual `discard` must be in the input block before
branching. The variant retains the original flow of control, reduction and colour recording.
PSO requires a full sample mask, one sample, full filling without conservative raster and
white, D32S8 with GREATER_EQUAL and stencil ALWAYS on both walls. Allows KEEP at failure and
symmetrical KEEP or REPLACE at success. Qualification rejects unverified layouts, other wave
and quad operations, UAV and forced early depth. ID after DLSS uses existing depth mapping.
ABI and JSON49 are compatible with 0.36.14.

With RTX release code 4070 Ti, controller 621.01, performed 27 tests A/B/A three original
pairs with cache 2.50 `c2fbcbe4 / bfbd4f5d`, `561b0b66 / bfbd4f5d` i `80dfaee1 /
1762cfee`Three additional attempts used a pair without `discard` as a control. All four goals
of GBuffer, D32 and S8 were battle-compatible in all 20 736 000 Compared bytes. Mixed and
complete rejection of texture, variable layer mask, both sides of geometry, KEEP and REPLACE
as well as both depth recording modes. In 82 191 rejected by `discard` i 6729 The previous
label has been preserved, and both instances have received their own label in the accepted
fragments. Six additional attempts to regress on the actual hair pair `ced4ca9d / 94fa93f8`
confirmed the compatibility of further 4 147 200 bytes for stencil EQUAL without writing and
ALWAYS/REPLACE. Negative controls DXIL rejected another wave operation, second reduction,
quad, UAV, early depth and `discard` after reduction. Coverage in the game scenes remains to
be checked.

## 0.36.16 / cvdc.56 — full outside of the body and rejecting the whole capture

In the 0.36.14 dump with 11:18:22 NPC 1180 had 71 entries in the rig of the body. The actual
grid and runtime binding had by 18 matrix. Confirmed lumber contained all 18 named items from
the palette, but `LeftHand`, `RightHand`, `LeftFoot` and `RightFoot` were `null` already in 3D.
So far, the collector exported only entries related to the arrays of this grid.

Skinning API 11 adds the named model-space input to `rg_skinning_sample`. Host retains prefix
for older customers. The observation already uses existing hooks `SourceDispatch` and
`UpdateSkinning`. Checks known live pose calls `29b2daa` and `2131500` from the EXE file 2.5.
The input has sleeping names, parents and model-space under `+0`, `+20h` and `+38h`. The path
`4e4b4c` and the resource-based position buffers are excluded from this observation. Host
compares before and after the original call full headers and fairy tales, verifies the
connection to each confirmed mapping bone, excludes the recognised notations and retains only
live entry points. Copy and their versions enter into the existing CPU budgets.

JSON50 means the source per point and distinguishes the full body, technical bones and extra
rigs. The 2D or 3D recording requires 66 anatomical points of the standard humanoid rig for
each NPC detected after the DLSS. Missing or unrecognized rig, lack of pose, conflict or
non-verifiable selected projection ends the test before creating a temporary catalog. Frames
with points outside the image or behind the camera retain geometrical status. The F10 series
counts `rejected` and continues. Log distinguishes, among others, the NPC from preliminary
observation, the lack of evidence of palety/world, the inconclusive source and missing bones.

In addition to the game, signatures and goals of both calls were checked in the local PE 2.5
and the 71 compatibility of the profile names with the saved rig. Tests on the controlled data
checked the reading of the point outside the palette, the change of entry, divergent positions,
reference memory and behavior of the API prefix. On the recording side, the lack of a single
bone in the second NPC, a point outside the frame and behind the camera, incorrect projection,
the recording of the 3D itself, the empty stage and the RGB itself was checked. The attempts
rejected did not create files or temporary directories.

## 0.36.17 — wider observation of skinning candidates

Over. 0.36.16 z 18 December: from 18 the tests are saved 7, a 11 rejected (61,1%All rejections
had a cause. `outside_preliminary_observation`. They were 25 NPC speeches from the final mask,
of which 17 had a full skeleton in other recorded frames of this session. 5–6 frames host. W 7
saved frames all 235 NPC occurrences have been reported in patients receiving 66 body points,
total 15 510 points. Out of them 9808 came from a matched skinning entrance, and 5702 directly
from the GPU palette. All required projections were available, also 86 points out of frame.

The collector prepares a skinning observation for the sum of the candidates' collections from
the pre-test weaponry and re-read the frustum on the game thread on the registration. Both
sets use the existing potential visibility filter, along with uncertain bounces. NPCs with
zero pixels in the pre-mask also arrive for registration. We fastened animation sources
complete before opening the host's observation. The set of raw graph root remains limited to
the pre-visible NPCs, as waiting for all veiled roots could block the end frame's weapons.

The range of observation and the result of the recording of the sources are preserved by the
reader. JSON51 saves `sample_collection_npc_ids`, `preliminary_visible_npc_ids`,
`preliminary_frame`, `source_registration_result` and the NPC's end visibility meters in range
and out of range. Log `Skinning visibility` also provides these counters for rejected tests.
Static rigs, positions and samples are exported for the NPC with positive `postPixels`.
`outside_candidate_observation` stands for the newly visible NPC without registration in the
extended window. Lacks in the observed set and lack of required projection continue to reject
capture at the selected 2D or 3D annotation.

The CPU and GPU budgets remain after 64 MiB and retain the rejection when overflowing. The
earlier registration of sources does not alter the evidence of the same frame, selection of
the palette version or atomic publication. Host cvdc.56 and its ABI remain compatible. After
implementation in the game check `newly_visible_watched_npcs`, `visible_outside_watch_npcs`,
rejection of the pose and possible exceedance of budgets. With a quick return of the NPC
camera outside the frozen set, it may still be necessary to skip the test.

In addition to the game, a combination of non-duplicate collections, empty pre-mask, redm with
another final set, final reading of only visible ID, raw graph mode, registry error, overflow
of sources and state cleaning was checked. The attempt to write confirmed the full pose of the
newly visible NPC from the observed set, the omission of the incomplete pose of the obscure
NPC, and the absence of any files with the incomplete position of the visible figure, the NPC
outside the collection or failure of the registration of sources. JSON and the files of the
three samples taken were checked, including the empty stage and the separate 3D recording.

## 0.36.18 / cvdc.57 — evidence isolation and skinning registration

A review of 0.36.17 revealed four cases requiring improvement before trying in the game.
Skinning API 12 adds at the end of `rg_host` four methods. `skinning_gpu_owned` and
`skinning_resolve_owned` also require a generation of owner and observation age. Older methods
retain signatures and refuse to return a ambiguous result.

`skinning_watch_state` reports the epoch, the state of observation, active copies of sources
and errors and overflows of this era. Before the original UpdateSkin and after it the host
separately allows reading of the source under the control of the era. The original is
performed without blocking our mutex. After cancelling, the old call cannot save the sample or
mark the new window as overflowing. Also, the metadata errors of append/draw are assigned to
the owner's window. The collector retains the handles to stop the copy, checks their
expiration on Running update and only then starts the new preparation of the pose.

`skinning_sources_partial` returns the status of each source. Invalid component or conflict of
its descriptions excludes only this source. The identical duplicate can share the same
attachment. A global error or budget overrun remains an capture error. JSON52 and log
retain the IDs of the rejected sources without memory addresses. The recording and requirement
of the 66 set of bones still applies only to the NPC visible after DLSS.

The limit of the list of detailed diagnostics of the owners' drawings cuts off only the
diagnosis, and callback continues to collect evidence of skinning. The verification in the
game includes a longer series, a quick change of view, canceling and restarting the recording,
and both modes of diagnostics of the owners.

The regression attempts outside the game on the actual host and collector functions confirmed
the separation of two generations of owners for one draft and CPU version, the refusal of a
multi-faceted response of the older API, the rejection of the sample from the old era and the
lack of a transfer of its error to the new window. The blocked original UpdateSkin after
resuming does not use the new observation budget. The handle remains fastened during the
active copy. It has also been checked to record sources of correct, incorrect and repeated, an
overflowing list of drawings and to accept a complete position of the visible NPC at the error
of the masked character source. There is no single required bone of the visible NPC still
rejects capture.

### Receiving 18.12.2026, 17:16:57-17:19:24 recordings

The user performed 49 trials in Cyberpunk 2.5 on 0.36.18, cvdc.57, JSON52. The 35 (71,4%),
rejected 4 (8,2%), and 10 (20,4%) ended with a technical error. In the previous recording,
0.36.16 was saved 7 from 18 and rejected 11 from 18 (61,1%), without technical error. The
combined share of unrecorded attempts fell from 61,1% to 28,6%. These are two different
gameplay sessions.

The 0.36.18 version has written down the 74 occurrences of the NPC newly visible to the
preframe thanks to enhanced observation. All four pose rejections concern 7 NPC occurrences
outside the candidate set (`outside_candidate_observation`), with 17:17:00, 17:17:15, 17:18:42
and 17:19:18. All 49 sources registration and observations returned 0, without rejected
sources. Other 10 errors have a common message `skinning snapshot memory budget exceeded; no
capture published` in the `final_capture` phase. Log does not specify the exact location or
budget that has overflowed. The diagnosis of the CPU host's budget, GPU host's and collector's
copy should be separated. For 14 unrecorded attempts have not been created.

W 35 All DDS files and manifests have been checked. Among them 708 NPC visible occurrences
each has a set 66 body bones, total 46 728 3D points and 2D projection (46 398 in the frame,
330 outside of him). 21 392 points come from the GPU palette, 25 336 from a matched skinning
input. All of them 3369 the exported samples have confirmation of the palette and world of the
drava and the appropriate era, frame Each sample corresponds to the same NPC, the mesh and the
owner's generation at both the first draft and the GPU proof drawing. There was no repetition
of the old key in the frames. `draw_id`/`append_sequence` for different generations of owners.
There was no cutting of the list of owners' drawings or the flag of incomplete observation.
Twelve inaccessible bones in supplemental components remain explicit, except for the mandatory
profile 66 bone. Review of the overlay confirms a consistent position of the pose on proven
characters, also a full pose of drivers partially visible through the window.

All four masks (replay and ID, native and after DLSS) are present. Label numbers match with
DDS and JSON. Native→post mapping is consistent with point-load rule for all pixels, with zero
number of rejections by depth control. There was no error sparse mask or truncation diagnostic
ID. 914 957 z 914 965 positive pixel replay after DLSS with the same label, without label
conflicts. Additional pixel ID was 43 876 After DLSS (14 754 native).

In some cases, additional pixels ID properly complement the clothes. For NPC 966 o 17:17:09
replay has 7526 pixels and ID 10 612The game directory binds the missed course
`a899cba0e323af49591798ae319e21bd` / `d11daf58b2bf656c917253e1de59abfb` z `multilayered`,
`renderstage_gbuffer_velbuff_regular`, `GarmentMeshSkinned`Replay rejected this course due to
the stage of geometry or topology on the mesh of trousers, shirt and jacket. On the image of
the old mask are the clothes defects that the ID method covers. Similarly, NPC 1053 o 17:17:03
and NPC 1084 o 17:17:06NPC 1710 o 17:17:51 Both masks lack a small area in the area of dark
glasses/optical implant. There is no proof that the specific course is responsible for this
area. In the ID among the drawings with the recognized owner of the NPC is registered 699
omissions due to `rtv_count_mismatch`, zero due to `shader_unsupported` The Shaders with the
unrecognized owner remain a restriction on this assessment.

There is still penetration of ID labels into the opaque body of vehicles, e.g. 17:18:30 (NPC
2594/2597), 17:18:33 (3563/3564) and 17:18:48 (3696). The defect already exists in the native
ID mask. Seven appearances of labels belonging to NPCs not present in the replay cover only
the areas of vehicles in this recording. These are incorrect visibility labels on the
bodywork. The suspicion is that the original GBuffer tag is not invalid by blocking geometry.

### 0.36.19 / cvdc.58 — Label Cover Control ID

The passenger pixels remained on the body already in the native ID mask. The previous
additional MRT could keep the label even when the later drawing without variant ID overwritten
the depth of the scene. The previous native→post control compared the depth of the scene with
the depth of the scene after mapping. The same match left the old tag.

`native_id_shader` extends private MRT to `R32G32_UINT`Red channel saves instance label, green
bits `SV_Position.z` as Uint. In DXIL it updates the signature of the use of the item and the
PSV dependencies of new outputs. For class with `SV_DepthLessEqual` check in addition whether
the original PS saves directly From the item. Qualification results from DXIL and pipelineThe
original preserves its outputs, discard, stencil and DSV. The copy of both channels has a
common marker, frame and dance. `renderer_id_mask` API1 continues to return labels alone,
while added `renderer_id_fragments` API2 returns pairs 32-bit values.

After reading, the collector compares the depth of each positive tag to the full native depth
of geometry of the same frame. With a difference greater than `max(4 ULP(scene_depth), 1e-8)`
or incorrect depth gives the label uncertain `UINT32_MAX`. 0 still means a cleared pixel or
known owner from outside candidates. The changed label may refer to geometry blocking the
unknown owner. The result in JSON53 is in `native_renderer_id.native_depth_validation`
(`candidate_pixels`, `matched_pixels`, `rejected_pixels`, `nearer_scene_pixels`,
`farther_scene_pixels`, `invalid_depth_pixels`The native depth becomes the dependencies of
each ID option, and the disk recording results from the user's choice. After DLSS, the
collector is already mapping the tested native mask and performing depth control. ID files
retain one channel R32_UINT. Transparent surfaces and converging depths can remain ambiguous.
Replay continues to form the basis of the NPC set to export skeletons.

After ten overflows in 49 attempts on 0.36.18, three separate budgets increased
from 64 to 256 MiB for host CPU, host GPU evidence, and collector copies. Skinning
API13 adds the limit, usage, and reason flags to `rg_skinning_watch_state` while
retaining the earlier prefix. Host overflow reasons are scoped to the epoch.
Rejection logs also retain the collector's first local cause. The additional MRT
and readback have a budget of 192 MiB (previously 96 MiB). Temporary pair storage
in the collector counts against the existing 512 MiB image budget.

Review outside the game on RTX 4070 Ti included five actual pairs VS/PS GBuffer classes and
two pairs of hair (`6404cbe7`, `94fa93f8`), five scenarios each A/B/A GBuffer, D32, and S8. In
all seven pairs additional blocking of the wood without MRT ID retained 7571 positive pixels
and left 1176 outdated tags that depth control rejected. Further two pairs of hair
`42fc0fe8`/`58585916` and `42fc0fe8`/`476a23ff` passed the creation of the PSO variant and
after five comparisons with identical GBuffer, D32 and S8. In these two cases the original
shader rejected all fragments with artificial test data, so the test did not confirm a
positive coverage of these variants. On the material of the last video 66 pair GBuffer passed
folding and validation of DXIL with new MRT, and 3 pairs without color outputs remain outside
the ID class.

The actual D3D12 reading test (WARP) checked both API formats, lines with padding and markers,
fence, size and frame. The collector function test checked the matching and discarded label,
closer and further stage, incorrect depth and transfer of uncertainty after the DLSS. The host
test checked the separate budgets of 256 MiB, the exceedance report, the compatibility of the
older prefix and the isolation of the epochs.

The 0.36.19 test in the game includes captures with drivers and passengers behind the
bodywork, partly visible by windows and NPC in front of vehicles. Enable RGB and both replay
masks and ID, and with longer recording also skeletons and diagnostics of rejections. Check
the coverage of visible shapes, depth counters and new causes of overflow in the log.
Verification on the actual data remains to be performed by the user.

### 0.36.20 / cvdc.59 — depth identity and skinning memory settlement

The review of the 0.36.19 version showed five areas to improve. In the made change,
`renderer_id_scene_depth` records the actual geometry resource on the copy before
SetStreamlineConstants, and `renderer_id_depth_proof` compares its identifier with the DSV IDs
of all successful instrumentated draws. It also includes backgrounds and unknown owners that
can overwrite the label. The ids are local to the session and come from the COM metadata of
the actual resources. DSV mip0 and slice0 correspond to the subresource0 copy of the depth.
The source resource is attached to the safe release time. The DSV/RTV hooks and their copies
and the freezing of private descriptors use a common lock, making the metadata correspond to
the copied descriptors.

We check the unambiguous pre and post position in the same approved type string1. All ID nodes
must lie in groups prior to pre. Revalidation requires the same signature and the same graph
objects. Pre and post in one group are additionally bound by the current list control, thread,
frame and order of copies. JSON54 contains `native_renderer_id.depth_resource_proof`,
distinguishes the lack of observation, context or source layout error, resource conflict, DSV
incompatibility and unconfirmed reading. In the absence of proof, the collector considers both
ID masks to be unavailable. The rule for rejecting missing masks is still due to the user's
selection. API ID3 adds two functions to the table. The API1 and API2 readings remain
available.

The GPU Palette Proof Reservation was moved to `copy_palette`, for control pipeline, graph, IA
range, descriptors and resource state. The sizes of both commit buffers are given
`GetResourceAllocationInfo`, with a minimum alignment 64 KiB for a buffer. Each booking takes
place in a limited array `gpu_assets`Release does not create new dynamic entries. The failed
allocation returns the reservation after the release of private resources, and the recorded
copy transmits it for withdrawal after the Fence. Both buffers and pin engine instance release
with the remaining margin of two framesThe settlement ends after the release of all
references. No increase in the agreed budget 256 MiB.

The closure of the owner's window and the change of the era are synchronized with CPU booking
and recording errors. The callback started earlier may release its reservation after closing,
but cannot attach a new one or mark a closed or newer era by mistake. The GPU readback solves
previously frozen evidence. The collector also checks the condition after the resolution of
the samples. The local billing includes the volume of the sample vector, bone, entry pose and
drag trials and instant copies when changing the version.

Skinning API14 adds the memory waiting for Release and error counters to create GPU/readback,
mapping, allocation information, and preparation pipeline. Saves the first draw and frame
error along with reason and HRESULT. The `Skinning GPU failure` message goes to the log at the
final reading also when the later attempt has provided a complete pose. JSON54
`skinning_observation.budget_at_readback` retains this data with the selected skinning
diagnostics. The API12 and API13 prefixes retain the old size and API13 retains the active GPU
evidence counter.

Regress attempts outside the game confirmed the following cases:

- 40 with 46 preserved graphs has the required pre and post and the correct order of the
  instrumented groups. The other six have no inserted post node. In 35 manifests 0.36.18 all
  75 874 observed draws with native formats 3/4 goals GBuffer had one DSV inside the frame.
- The graph function test rejected a change in the signature or set of drawings, a lack and
  duplicate of the observation point, and an inappropriate submission rank.
- The WARP tested two actual DSVs, compatibility and source conflict, reversed CPU observation
  sequence, absent pre point, markery/fence copy ID, and old label reading. COM's real hook
  test confirmed blocking parallel overwriting while copying the descriptor and correct depth
  recording after re-use of the game grip.
- The Palette qualification function for the occupied 256 MiB rejected the unmatching draws
  of their own causes, without filing Overflow. Only the qualified draw received the cause
  of the GPU limit. The reservation and release test checked the full pool, keeping the load
  before fence and until the end of Release and recovering the seat after completion.
- The era test checked callback halted before booking, closing, refusal of booking and no
  later error. Confirmed active budget error, new era isolation, GPU crash counters and old
  API prefixes.
- Collector functions checked the behavior of the correct mask and the refusal to write
  native/post ID in the lack of compatibility of the resource or inconsistent metadata.

A re-view of the tracks included the order of the descriptor blocks, the graph identity at
revalidation, bookings and release, the follow-up race, API errors, and the compatibility of
the prefix sizes. The attempt of the game remains to be performed by the user. Check the
0.36.20 on a longer recording with vehicles and full position options. Verify the
`depth_resource_proof`, `native_depth_validation`, the `gpu_retiring_bytes` values and the
reasons for rejection.

### Receive 0.36.20 — 2026-12-19 recording

W 146 Tests are recorded 107 captures, 39 rejected, and 0 It ended in a technical error. In
the previous recording 0.36.18 saved 35 z 49 tests, 4 rejected by an endorsement check and 10
ended with a budget overflow of skinning. 0.36.20 all recorded frames had compatible DSV IDs
and complete required skeletons. The maximum budget of skinning was 153,70 MiB CPU and 78,12
MiB GPU with limit 256 MiB. 27 the trials were rejected due to an unconfirmed Evaluate for 2D
projection, 8 in the absence of an ID mask, other 4 due to the availability of skeletons. 97
the missed interval dates shall be a separate counter.

Take 01:05:41 with the vehicle 9508 native pixels and 28391 After the DLSS identical between
the play and ID, without penetration into the body. The depth control removed 18 The footage
with the cars was limited. 95 z 107 frames There were pixel rejections by a new native depth
control. 385958 positive tags, 193637 with a closer and 192321 with the further depth of the
stage. W frame 00:54:50 The apparent loss of visible clothing formed a regular grid. 95,2%
vertical and 93,1% the horizontal limits of the defects inside the silhouette were aligned to
multiples 16 native pixels. In this one frame ID mask lost 77,4% Replay coverings. All
positive labels that reached the native→post stage have passed depth control after DLSS. In
this recording, neither the raw depth of the fragment nor the image of native depths were
recorded, so it is not possible to recalculate the exact difference for a single rejected
pixel.

Comparison of 0.36.20 (`reports/maski-2026-12-19/porownanie-0.36.20.jpg`) masks

### 0.36.21 / cvdc.60 — depth at VRS and logical identity of DLSS tokens

On the local RTX 4070 Ti confirmed VRS tier2 with the size of the 16×16 tile. The GPU test
showed that the PS made in 2×2 mode can save the same `SV_Position.z` for four pixels, even
though their actual DSV depth is different. The result also corresponds to symmetrical errors
closer/further and the 16×16 grid from the video. The detailed VRS status of the game in those
frames was not saved. [VRS documentation Direct3D
12](https://learn.microsoft.com/en-us/windows/win32/direct3d12/vrs)

We do not change the variant of the original PS or the shadow mode of the game. The collector
retains a positive ID tag at a consistent depth of the fragment and scene according to the
tolerances. If important values differ, it is allowed only if the native replay after the
approved GPU resolve assigns the same pixel to the same person. This is independent control of
the actual depth of geometry and the owner. We do not transfer positive labels from the replay
to missing ID pixels. Invalid depth, lack of confirmation, other label or ambiguity in the
replay still indicate the unknown positive tag owner. No tolerance or conditions for rejecting
the overflowed sparse pool have been changed. The enabled ID option results in a native
replay, even without selecting its file. This does not trigger post-replay collection or
post-replay if not needed. JSON55 distinguishes direct compatibility, compatibility confirmed
by replay and other rejected pixels; the effect passes the existing control after DLSS.

W 2.5 SetConstants i EvaluateFeature independently download FrameToken by a public function
`slGetNewFrameToken` z explicit frame number. Callsite 7eec97 (return 7eec9d) receives an
index from the Set function argument, transmitted from the rendered context field +1a0.
Callsite 228f6a5 (return 228f6ab) retrieves the same index type from the +1a0 context of
Evaluate. In the installed sl.interposer.dll (SHA-256 w UPSTREAM.json) BA10 exports submit
arguments to BA30. Implementation compares explicit an index with the last pool object and
rotates six slots if the index differs. Therefore, a re-request of the same index after
another call can return a different address, despite the identity of the frame. The address
itself can also be reused for another index. The old logs had one common reason to reject
Evaluate; they do not prove that each of the 27 The rejections were due to to token rotation.
[Public Tracking Contract frames
Streamline](https://github.com/NVIDIA-RTX/Streamline/blob/main/docs/ProgrammingGuide.md#210-frame-tracking)

Camera API11 also watches the public export of the factory, with symmetrical switching. Copys
only explicit number and returned identity key, without reading the private FrameToken layout
and without calling its methods. Receipts are associated with the actual callsite, frame, view,
observation window and returned object. Registered objects have a limited generation register.
Incorporation of factories with different objects can be independent; conflicts of indices of
the same slot, loss of identity, illegible data, overflow or unfinished factory during the
final inspection invalidate the proof. Only two independently confirmed numbers have to agree.
We still require one effective Evaluate, compatible viewport, list, identity/extents of
resources and all GPU controls, mother, position, axis and jitter. Prefictions
`rg_camera_streamline` API10 retains the existing 336 byte; the copy takes into account the
customer's capacity.

Set and Tag begin and finish their own observation without mutex during the original. Parallel
modifications of the same fields or change of observation during Evaluate block the
certificate. Global counters also include calls started before weapons or cancellation; old
completions do not override the newer era data. Unobserved Tag can invalidate the record of
previous global tags of the selected viewport, and the unobserved index binding set; an
exception requires a stable, independently established other viewport or index. Another set
after Evaluate invalidates the proof already at the start of the call and retains an earlier
diagnostic result. JSON55 and 2D rejection log separate the absence of a factory, re-use of a
slot, non-conformity of a number, viewport or list, original result, number of Evaluate and
constant/tag changes. Indicators remain purely internal.

The verification outside of the game on RTX 4070 Ti compared the synthetic color target and
D32 bits in the A/B samples with the original PS and additional ID target. The later drawing
without the label covered 3640 pixels. The production functions of the collector retained all
24008 visible pixels in 1×1, 2×2 and with the VRS image on the 16×16 tiles chessboard,
rejecting all 3640 pixels obscured. Direct control rejected all visible pixels in 2×2 and
12008 in the chessboard; they were confirmed by replay. Another/emptive replay label,
incorrect depth, rejection of incompatible depth after DLSS, and the work plan for ID and RGB
options.

An observer code sample with modeled rotary factory and Set/Tag/Evaluate calls included
various addresses of the same index, another index, slot recycling before and during the call,
no factory confirmation, duplicates, data change, incorrect result, viewport and list,
overlapping modifications, late completion after re-arming and earlier API prefix. Streamline
in the game was not started. The next pickup should check with `replay_confirmed_pixels` in
scenes with visible clothes and vehicles, and in the log the exact reasons for possible
projection rejections and recording of both masks.

### 0.36.22 / cvdc.61 — register RTV/DSV and static equipment NPC

The latest 0.36.21 recording (20 December, 14:39:47–14:49:03) included 104
attempts, 60 writes, and 44 rejections. Missing IDs caused 34 rejections, including
30 `no_tagged_draw`. In the long session, the RTV registry reached 32768 entries
with five heaps still live. `entry_limit` rose to 98290. DSVs had about 1025
entries. Binding diagnostics showed missing RTV descriptions on NPC passes even
when their owners were observed. There were no technical or 2D projection
rejections.

The register is now based on the actual slot range of each stack RTV/DSV, indexing an entry
without allocation during subsequent copies. The capacity is 1 048 576 slots on type i 4096
The top limit of the description and revision tables is 72 MiB per type. DSV have an
additional array explicit descriptions to 40 MiB. The small ones are coming markers life and a
map of ranges. Resources and piles receive their own COM observer by private date, keeping
only the shared flag of life. Copyed descriptors retain marker resource. Reading and copy do
not use expired entries, and snapshot statistics cleans up descriptions of released resources.
Released pile returns all the reserved capacity. Re-use of the handle receives a new revision.
No observation, private date error and limit overrun remain explicitJSON56 and binding
diagnostic API2 retain the size of the existing structure, adding a number `allocated_slots`
in the old reserve field. `entry_limit` He's counting on refusing to take the pile now because
of the slot limit. `live_entries` in snapshots takes account of resource redundancies.

The existing separate DSV registry for stencil and audit ModifyDepth has been replaced by the
same description, device, stack and resource life register. OM, Clear and BeginRenderPass
bindings are observed together with the original operation under the descriptors' recording
lock. DSV retains the description frozen on binding, even when CPU later overwrites the slot.
Explicit description and living resource are required for stencil/ModifyDepth. Prior to the
private replay without being frozen in the current frame ID holders, we compare the revisions
of all original descriptors and hold the lock until the restore. This information is missing
because the restoration of the modified CPU holder could change the actual objectives of the
game. We maintain the existing conditions of resources, graph and GPU.

In several NPC frames, the 7715 had a complete body except for headphones. Identified materials
and look grids `mechanic_05` correspond to `citizen__aldecaldos_ma.app`. The standard
`entMeshComponent` `h1_019_ma_hat__headphones0680` uses a grid `fde3cf9861d1604e`, which was
not in the owner's map. The former condition of `st.skinned` in the mesh proxy designer
omitted all such components.

Static owner uses existing hooks SetupRenderProxy, constructor and destroyer of proxy. In the
local EP 2.5 determined one direct static callsite SetupRenderProxy (715323), w
`entMeshComponent::CreateRenderingProxy` 7152c8, preceding CreateProxy 715379. In this caller
RDI stores the component, and the init is in RSP+40h. With the constructor we passively
recover the actual caller 71537e by RtlVirtualUnwind and we require an identical component,
init and setup thread. No function detour added CreateRenderingProxyVerification of PE,
prologue and callsite is a condition of readiness of the owner API2. Proxy generation is
independent of the subscription limit (4096The label depends on the actual NPC, not on the
grid or shader name. The static component is disabled from the evidence. world/palety
skinning. A common resolver of labels supports both ID and replay masks. The session end log
gives the number of static registrations and rejected construction ranges for the entity. The
reception in the game remains necessary, including cases of equipment on separate units or
other proxy paths, which require own proof of the owner.

Out-of-game verification: on D3D12 WARP registered 163840 RTV's actual slots with a known
resource, in three stacks, followed by a description and release of the source. All its copies
became inaccessible and the new resource retained its own identity. 1 048 576 slots after
release of the remaining stacks, including the recording of the last slot. Checked the actual
setting/unloading of the hooks of the device, calling the original CreateDescriptorHeap,
CreateRTV/CreateDSV, CopyDescriptors i CopyDescriptorsSimple, slot behavior CreateSampler,
revisions and change of view with live previous observation, DSV extinction and rejection of
the re-establishment of handles from another frame. Static PE bytes 2.5 a separate Windows x64
test with assembler function and real unwind confirmed the recovery of the correct frame and
rejection of the incompatible component, init, thread, no setup and caller. The owner's map
test included a change of owner, confirmed transition to skinning, ending the proxy life and
reuse of the address with the new generation. Two code revisions were performed, including the
binding paths and the owner. The game was not started. Another attempt should be combined.
`allocated_slots`, `entry_limit`, `npc_skip_target_snapshot` and cover both masks during a
longer recording with visible static equipment.

#### Capture of 0.36.22 video in the game (20 December, 16:11–16:18)

110 trials brought 102 records and 8 rejections. The register reserved for 67590 slots RTV and
1540 DSV. Active entries in snapshots did not exceed 1025 RTV and 54 DSV, and 219 DSV stack
returned capacity. All limitations/fails of the registry and omissions of `target_snapshot`,
RTV/DSV `unobserved` and `heap_unknown` were zero in the saved frames. It did not repeat
`no_tagged_draw`. Six rejections of the ID had a reason for `variant_unsupported`, including
five with zeroes of visible NPC in the preliminary trial. Two other attempts were rejected due
to incomplete pose.

The owners of the instance included 19 static grids from the `entMeshComponent` catalogue,
including 15 head accessories. The grid of the previously omitted headphones of
`fde3cf9861d1604e` was seen in eight frames in two NPCs. In five visible cases, the replay of
this component and the ID covered exactly the pixel replay of the owner both natively and
after DLSS. The extensions confirm the earphone marking in several readable shots.

All 1569 positive labels from the replay in both ID masks have been preserved and no conflict
of positive labels has been found. The common area is 99,77% positive pixels of replay in both
domains. Four frames display point-of-view clothing defects, partly present in native RGB. The
pixels of difference have a zero ID and depth control rejected too few pixels to explain them.
The source is not yet settled. Separately in 16:14:09 missing NPC face pixels 2033 have a
unknown status, and its `h0_131_ma_l__middle.mesh` head grid corresponded to the only NPC draw
`variant_queued` of this frame.

Report and comparison 0.36.22 (`reports/maski-2026-12-20-03622/raport.md`)

### 0.36.23 / cvdc.62 — PSO preparation, frames and diagnostics covering

Analysis of video 0.36.22 identifies separately the lOD extinction in four pieces of clothing,
rejecting the unblend wave-only class in replay and the pending NPC face variant 2033Inside
the replay mask 11 086 z 11 091 The missing pixels corresponded to dark RGB native points. The
pattern was period 64 px, consistent with the discard operation in DXIL GBuffer and depth
prepass. All four NPCs have passed from proxy to detailed grids. The saved values do not
determine individually whether the zero tag comes from clear or background
drawing.`reports/maski-2026-12-20-03622/przyczyny-ubytkow.md`)

On registration, the PSO host shall accept the qualifying arrangement INSTANCE_SKINNING_DATA
as a guide to the preparation priority. Earlier sources go to the queue of weak references
limited to 32768 entries. On frame we operate up to eight preliminary character class orders,
six hairs and two regular GBffers. The queue limits are respectively 12, 16 i 8, a cache 960,
1024 i 896 Entries. Orders from capture take precedence. Preliminary order postaci/hair
can replace the finished cold variant after 240 The usual speculation of GBuffer does not
empty the finished positions. Worker continues to perform the full qualification of PSO and
DXIL. The preparation record includes the first and last state in the stage, time
zlecenia/kompilacji, histogram of prewarm results, promotions, publications, actual prepared
and instrumentated draws. The diagnostic capacity is limited to 2048 PSO and current CPU
budget. Unobserved condition is not proof of compilation error. With the pending NPC
candidate's raw material, the collector can resume frame twice, without blocking the renderer,
in the original five-second limit. If we collect the pose, the entire capture begins
again with an initial attempt with a new observation after safe release of the previous one.
JSON57 keeps the numbers repeated frames, and the existing rule of rejection of incomplete
pose still applies.

Replay expands to qualification `opaque_wave_class` (API mask8). Material `multilayered` o PS
`d11daf58…` and VS `33f2a6f8…` has previously been overlooked due to zero qualification,
returning the misleading reason geometry. Now the worker shares the DXIL analysis with ID. We
require VS with clip distance, PS with a single WaveActiveBitOr, without discard,
SV_Depth/SV_CoverageFull PSO has four goals expected GBuffer, D32S8, single sample, no blend
and logic op, GREATER_EQUAL, stencil ALWAYS or disabled, appropriate system
INSTANCE_TRANSFORMIn replay the recording to the private DSV is included regardless of the
source DepthWriteMask. The original PS remains unmodified, with unconnected color targets. On
the draw we require an unambiguous GBuffer before a copy of the native, known list,
root/topologii/viewportu/scissor, full formats and associated extents RTV/DSV and the source
identity of the PSO. Class DSV identity is compared to native source resource also with the
final readback, regardless of the order of recording by the workers. captureWe report lack of
qualifications as `shader_not_qualified_for_replay`.

On RTX 4070 Ti were performed 16 scripts A/B with original pairs of `33f2a6f8…/d11daf58…`
games, `a899cba0…/d11daf58…` for source DepthWriteMask ALL and ZERO (in the second case with
appropriate depth prepass). Used the production classifier, replay descriptor and modification
ID. Compared 22 118 400 bytes GBuffer, D32 and S8. All were identical bits. Clip distances
were disabled 5392 pixels per pair, occluder 1176, and reading depths of visible fragments and
IDs differed about 0 ULP. Negative checks of the blend and depth of ALWAYS were rejected.
Debug Layer recorded the expected warnings about the private colors of the game's replay and
the opposite of the full screen.

Raw fragment API3 retains the sentimental 0x40000000 (float32 2.0) in the second component of
clear R32G32_UINTConfirmed on GPU in 335616 background pixels. The API2 Legacy continues to
return zero depth for the originally zeroed pixels. JSON57 for the positive replay label
splits the raw zero-clear, observed zero with important compatible/other depth, incorrect
depth and raw unknown. For missing zero tests shifts 63, 64 i 65 px inside the same label in
the X and Y axes. Enters the number of comparisons and repetitions without automatic LOD
recognition. Post specifies the number of zeros transferred from the native pixel described by
the replay and their depth compatibility. We do not fill in the deficiencies by interpolation
or on the basis of periodicality itself. Exact values cb0/cb7 and the identity of t67 on the
drawings still require separate GPU proof if a distinction of runs is needed.

The user agreed to treat transparent lenses as part of the NPC, like clothing.
The shader analysis observed 3010 distortion draws in 102 frames at rank54
(D32S8, the native resource) and 2642 transparent draws in 93 frames at rank56
(D32, a different resource). The distortion PS writes UAVs. The read-only
transparent PS blends and executes two discards before multiple wave operations.
The existing ID-class parser rejects that layout.

The JSON57 `transparent_equipment` diagnostics retain up to 4096 attributed
ranges from unambiguous Transparents and HologramDepth_and_Distortion groups.
They record rank and relation to the native copy, PSO states, actual DSV, format,
size, view flags, and observed state on the same command list. They perform no
additional draw or depth modification. The next stage requires qualification of
the read-only transparent class with verified discard, private replay compared
with the actual transparent D32 at draw time, a separate layer of visible
fragments, and domain validation for native and post-DLSS. Visible glass can
supplement its owner's ID after those checks. Ambiguous owners remain explicit.
Mesh existence and matching shader hashes are insufficient pixel evidence. The
current release records these diagnostics for later validation of glass masks.

The game was not launched. The pickup should include the first detailed faces after the LOD,
eye frames, simultaneous recording of both masks and skeletons during the replays and fields
`preparation`, `replay_coverage_difference` and `transparent_equipment` in capture.json.

The verification of the queue code on an isolated bag with modeled compilation results checked
the source registration before the preparation was included, the queue handling, the
preparation cycle, the repeated drawings of the same PSO, the rejection of reading of another
frame and the choice of cold entry only after the appropriate fence. The resolve production
attempt on synthetic boards checked the distinction of four types of zeros, raw unknown, the
64 px period, and the preservation of the existing depth and label conflict control.
Independent review showed the need for a new preliminary test after the skinning watch
closure, and the strict connection of DSV and rank with native copy. Both problems were
corrected and re-examined. The attempt to re-examine the pose requires reception in the game.

### 0.36.24 / cvdc.63 — GBuffer qualification and full PSO preparation cycle

The amendments implement the 0.36.23 review arrangements (`reports/review-0.36.23.md`). API9
mask, API5 renderer ID, API3 prewarm, v4 variants diagnostics, v2 preparation and transparent
v2 add functions to maintain the size of existing ABI lines. JSON58 retains new information;
the collector requires close compatibility of the host build.

GPU Test on RTX 4070 Ti included three actual pairs of four-target GBuffer with a disccard
before WaveActiveBitOr (PS `be6817ac…`) and two pairs of three-target GBuffer without disccard
(PS `6797874c…`). W 42 the scenarios were compared 52 752 384 Bytes of original GBuffer, depth
D32 and stencil S8. They were all bit identical, 240 976 the positive labels had a consistent
proof of coverage and private depth. DepthWrite ALL/ZERO, clip distance, checker disccard,
wave differentiation and veil. Negative real-life attempts pipelines with zero RTV records and
velocity itself, an unusual rate of per-instance stream and declared SV_InstanceID have
confirmed the refusal of qualification. DXBC ISGN and DXIL ISG1 signatures have been checked.
The identification of all five pairs and test results are recorded in the manifesto
`UPSTREAM.json`Qualification in runtime is based on classes, code and state of PSO and actual
bindings.

A native label map is frozen for all NPCs registered at the time of the weapon. An entity type
outside the map checks the passive RTTI cache prepared on the game thread. Only proven non-NPC
receives the background tag. The skinning observation still has a conservative set of
candidates and its own budgets. The set of required endorsements is the sum of positive labels
with a replay post and depth-controlled ID post on the selected ID mask. With the native ID
and pose, we calculate the post visibility internally. The lack of required bones at the end
of the visible NPC results in the rejection of the entire capture.

The preparation of the replay-only and compile ID analysis has separate modes and diagnostics.
The retry also includes temporary queue and cache slots, while maintaining the term and limit
of two repeats. The change of mode does not allocate memory to the ID variant at the replay
itself. The PSO register slows down expired sources after the worker is finished. The marker
generation and the COM observer on the source object also protect the replay, skinning and
camera paths. The watcher does not pin the source, and the host attaches its module before
installing its vtable. The expired sources postpone clones to the retire. Metadata pipeline
used by the journal depth are also located on the current D3D object, so the historic census
entry does not confirm false status after re-use of the address.

JSON58 adds a full matrix of differences raw/resolved/post, owner conflicts, ambiguity and
actual RTV recording masks. Transparent v2 saves the status of graph, number of qualified
nodes, state and subresource parameters DSV, draw and Owner flags, instances range and RTV
masks. The established property of the visible glass geometry still requires proof of D32
banner and synchronization before the native/post. composition.

Review outside the game included the actual D3D12 WARP with 128 Source PSO (marker, rejection
of the old generation, recovery of only expired entries and clone retire), isolated schedule
worker with a real try WARP and CPU resolve code tests, matrix, visibility and serialization
JSON. Additional review included registration budgets, module life cycle and call integration.
2.5 remains to be performed, especially with the first visibility of a detailed face, frames
and longer recording of both masks and annotations. The games were not launched.


### 0.36.25 / cvdc.64 — depth prepass, sources of animation and diagnostics of coverage

Host develops the attached 0.6.0 base and retains the prefixes of the existing API. The API10
mask adds `RG_MASK_SHADER_DEPTH_CLASS` and suffix `coverage_diagnostics` (API1), with a
separate final capture flag. The collector requires an accurate build cvdc.64 and saves
JSON59.

Dynamic replay qualification now includes 3RT draws with discard and wave
operations. The separate colorless DepthPrepass class requires a writing DSV with
GE, an audited original PS without side effects, stencil ALWAYS, and splitting
that preserves instance semantics. The DSV must be bound in an unambiguous node
before the native copy, have confirmed DEPTH_WRITE, and match the final depth
resource. Replay records geometric visibility evidence. RGB agreement needs
separate evaluation. For diagnostic requests, blended materials are analyzed
asynchronously.

Reading the actual owners from the initial sample is independent of detailed diagnostic
records. Watch takes into account the compatible generation of NPC in total candidates and
actual drawings. Retry at the outside view transmits only identity and launches a new initial
sample. It retains the original term, a common limit of two trials and a complete skeleton for
each finally visible NPC. JSON59 also contains range maps with a regular write of the pose.

Coverage API1 stores to 4096 ranges and the result of their replay, status blended, state
RTV/DSV and dynamic values of OM. Scope graph includes DepthPrepass, GBuffer,
PostGBufferOverrides, Transparents and distortion. MaskDetails allows 32 copies of constant
dithering and possibly selected layer 64×64 t67. The CBV copy retains actual bindings, the second
dispatch uses a private played SRV based on a live description, with proof of PSR+NPSR all 64
possible layers, pin, marker and revision. Each unconfirmed condition has its own status. The
lack of texture status does not block copies of the constants themselves. Data are bit words
of float32, and the source remains in its state. GPU budget is 4 MiB Scratch allocations and
one stack 64 KiBThe new diagnostic does not start in the internal pre-test. MaskDetails along
with ID also retains compact raw tags `npc_renderer_id_raw.dds` before resolve (R32G32_UINT),
under the control of the image budget and disk. JSON gives the file availability.

The transparent audit reproduces the actual holder of the active RTUse request based on the
layout 2.5Compares live resource with DSV at the drawing and recognizes the condition at the
explicit The limit of four such attempts does not use slots for mandatory depth audit. In
JSON59 there are also rejected tests without assigned ID of proof. The transparent composition
looks forward to the actual proof of the domain of color and D32, the final veil and the
transfer native→post.

Review outside the game included 42 scenarios of GPU cache 2.5 for GBuffer, DepthPrepass and
blended, 144 scenarios of hologram and eight two-stage constants and t67 with the control of
restored graphic status and compute. Bit tests were carried out on RTX 4070 Ti. WARP confirmed
the life cycle of the SRV registry and the actual hooki COM dynamic OM states. CPU controls
included owners and generation of watch, holder requests and JSON contract. The results with
open reception points were described in `reports/review-0.36.25.md`. The games were not
launched.

### 0.36.26 / cvdc.65 — material binding, t67 and actual D32

Host is still based on the same versioned 0.6.0 database. The API11 mask retains the previous
prefixes. Coverage API2 adds a separate getter and extended lines with leaving the API1, its
size, filtering groups, numbers and dither indices. Collector verifies the exact build and
saves JSON60.

The statically identified t67 source is `bluenoise_64_rg.texarray` with 64 layers
of 64×64 pixels in DXGI11 format. `renderer_id_probe` keeps compact reserved slots
for actual live CPU and shader-visible heaps. Copies have their own revisions and
retain source metadata. A registry of 3M slots (48 MiB) and separate limits of
4096 noise sources and 65536 material views avoid multiplying full descriptors
through ring copies. Resource expiry invalidates each corresponding slot. JSON60
distinguishes unknown heap, unobserved slot, invalid type, copy, release, limit,
identity, and state. A revision change before readback invalidates evidence even
if the private copy is retained.

`DeferredDecals` and `Hair_Opaque` have their own coverage ranges in an approved 1 type graph.
`native_id_shader` recognizes structurally 3RT metal_base, decal with white 838, sparse
emissive and separate hair basecolor and hair solid. Asynchronous worker analyses the exact
DXIL also without dithering, and static direct readings of t8/t10/t33/t74/t67 have a separate
mask. The connection of SRV with real stuff includes a description, living resource,
revisions, origins, and state. Passive audit of known 8ad21348, 1f9c77e5 and 8a85545a tags
compares the holder to the actual SRV. It does not identify the actual compatibility of the
resource with effects on later material.

The new VS-only qualification includes all empty PS stages, also historical variants. Private
depth prepass retains VS and its clipping, without color and without impact on the scene
stencil. Lack of material proof prevents merge of independent geometry to mask. JSON60
distinguishes class readiness, actual recording of private drawing and DSV compatibility with
the final native depth. In the recording of 0.36.25 both 114 previously omitted and 251
previously supported no-PS ranges had a successful material replay of the same grid and owner.
Four actual VS on the GPU, without extending the hashy list to enforce the qualification.

`render_flow` identifies the right D32 and color based on proven native path of active holder
and passive unwind frame SetRenderTargetsMain and settera DSV. It retains the accepted
RTUseBegin from the right Main, generation, holder, native texture ID and revision of the
actual OM. The multiple of the legal Begin/End other tag does not block D32. The nesting, loss
of lifetime, bad callsite, denial of the Holder, DSV, color and evil Begin have separated
statuses. Each new OM, Reset, ClearState, Bundle, render pass and alias invalidates the
corresponding earlier certifications.

`material_probe` records in MaskDetails a maximum of four ROI evidence to 64×64: two decal,
one hair basecolor, one banner. The actual material RTV and original draw are tested without
repeating its PS. It is required to explicit observation of RENDER_TARGET, a single audit COM
draw, a full match of owner, lists, generation, PSO, graph member and current and frozen OM.
With private friken RTV/DSV, we retain their own observation and revision, independent of
original CPU slots. The RT copies return to accurate condition, without changing OM. Infinite
or NaN half components are distinguished, ±0 does not change the visible RGB. The budget is to
3 MiB registered read and upload, and uploaded, with both phasers. The ROI is not used for the
PCs.

For D32 with a confirmed holder, color, read-only DSV and explicit DEPTH_READ
and NPSR, an optional private dispatch reads the exact float32 bits before and
after the draw. Require actual R32_TYPELESS and a compatible R32_FLOAT SRV.
Preserve state, OM, and all known root tables. Raw setters and callback restore
preserve the tracker. A separate 1 MiB budget covers GPU outputs, two readback
markers, and individual statuses. The collector compares both D32 ROIs with saved
native depth bit for bit. Matching positive depth can be compared with the post
output using the same nearest mapping and existing DepthAgrees. The comparison
covers changed pixels and retains explicit clear0. Later writes and exact DLSS
ground truth are outside the scope of this evidence.

Tests outside the game are described in `reports/review-0.36.26.md`. Receiving actual bindings
and final material visibility requires 2.5 recording. The games were not started.

### 0.36.27 / cvdc.66 — SRV register and identity of the actual pile

In 185 captures 0.36.26 all 1890 readings t67 and 10 196 observing t8/t10/t33/t74
reported `heap_unknown`. At the same time, each capture included a confirmed GPU readback of t0
hair, using the same CreateSRV/CopyDescriptors hooks and converting the GPU handle on the CPU.
The RTV/DSV counters confirmed the early hook connection. Therefore, it was not possible to
associate the object with the SRV register; the previous status included many specific
reasons, without their counters.

The lookup of t67 and the materials receives the actual shader-visible head object from
`auditTable` and the device from the native list after unwrap Streamline, just like the
working reading of the OM. The register checks the owner of the COM stack, range and stride,
identity and living mark of the stack. When the stack was not previously registered, it can
register its current living object, leaving all unobserved slots unknown.

The independent registration of the two fixed consoles of the 2.5 game takes place in the
existing GpuApi::InitDevice hook, synchronously after the original has been successfully
returned. We verify the instructions init of both pools and their creation, the ready flag
setting code, the current device object and the actual stack descriptors. The CPU pool has
0x28000 slots, the 0xdc240+0x18000 ring, i.e. the 1 000 000 slots. On the familiar device, we
make sure that its real COM array is hoked. The observation uses engine handles in a confirmed
range of the initializer's life; the usual hooki records and copies do not dereference the
global engine structures.

On t67 we pin the actual source stack when registering a GPU copy. After the Fence we require
the same living stack, revision of the copy and the original view, resource and status of the
copy. We still apply the state of all layers, the original map of the SRV components, the
marker and previous conditions of the graphics/compute. Pin restaurant we release by retire.
We do not change the original disccard, masks or tolerance of depth.

Host cvdc.66, API12 mask, cover API2, JSON61. Suffix host `srv_registry_diagnostics` (v1)
gives explicit statuses of registration during InitDevice and counters of origin and refusal
of registration, use of budgets, live views, records, copies and readings. JSON61 saves them
in `coverage_diagnostics.srv_registry` with indication that they represent the sum of the
session at the time of readback. Previous API prefixes remain consistent. Test details and
review in the review of 0.36.27 (`reports/review-0.36.27.md`).

### 0.36.28 / cvdc.67 — conflicts of piles, VRAM and VRS

In the 0.36.27 recording with 62 attempts were saved 18. The register reported 26 900 refusals
of overlapping ranges. All attempts to read t67 and 2046 bindings of material textures did not
receive a confirmed view. 43 attempts did not obtain a DLSS certificate after the result of
Streamline 39.

The SRV register retains separate COM stacks and a private marker of the life cycle of each
pool. Ranges with different rests relative to the string do not divide slots. Even with equal
tokens, you can read the actual stack associated with the GPU if its slot has a proven
history. Unsolved mutation invalidates only matching slots. CopyDescriptors has a source from
the CPU-only stack. With unambiguously confirmed mutations, we retain the record of the
remaining stacks, also with a copy of the CPU→visible with equal tokens.

In the case of an exact slot conflict, additional proof of purpose may come from two audited
sites of the game 2.5. The return 3473b5 concerns CreateShaderResourceView, 335e8f concerns
CopyDescriptors table graphics. We will re-verify the instructions and data of the unwind, the
identity of the current allocator, the ticket of the pool published after InitDevice and the
actual parameters must be consistent. Passive unwind or reading local values do not perform
the function of the game.

Late registration may reveal a historic collision. The register retains a limited history of
CPU records, including transit copies. An era associated with the capture cancels earlier
uncertain claims about SRV and t67, also in the old coverage API. A lookup of depth t0 in
ModifyDepth and HairFullscreen uses an accurate register and a dedicated limit of depth views.
We maintain the current conditions of visibility, states, format, preferences of the shaders
and reading of the GPU.

Streamline 2.14.1 returns the VRAM eWarnOutOfVRAM (39) on the loss of the budget. The path in
the local sl.common.dll confirms the warning after control of the driver's budget. Before the
re-allocation, we wait passively for the watermark of the actual reap from the previous
capture and when cancelling the palettes. The gate does not extend without an end of the
attempt. Log distributes the warning, other Evaluate errors and budget readings. The
projection still confirms only the previous full proof, including the correct Evaluate.

W frame 25430 all 4796 pixel mask difference replay/ID NPC 1992 have a raw clear RTV ID and an
important depth. On RTX 4070 Ti carried out 32 scenarios A/B on real pairs VS/PS with cache
2.5. The same VRS confirmed bit compatibility 4RT/D32/S8 and ranges ID/replay. Various VRS
prepass and GBuffer alloys produce 1609–1630 unsaved tags at 2×2. Prepass itself does not
prove the final visibility of the geometric pixel. Allocation 32 Dithering trials now include
a reserve of eight for both groups. Passive hooks COM List5 retain information about the base
rate, combiners and VRS image presence. The content of the image remains unread, so the
effective foot has explicit No confirmation.

The MASK API13, JSON62. Registry v2, watermark retention and cover VRS API1 are separate
suffixes preserving the previous prefixes. Test results and review of the 0.36.28
(`reports/review-0.36.28.md`) as well as loss analysis
(`reports/maski-2026-12-21-03627/analiza-03628-maski.md`). The reception of the actual states
of t67/VRS, the efficiency of the memory gate and the label of both masks requires another 2.5
recording. The games were not started.

### 0.36.29 / cvdc.68 — Instantiated crowd, t67, VRS image and CPU skinning

Recording 0.36.28 confirmed the operation of the SRV registry and GPU memory gateway. All 1914
t67 samples had a view description, but the data read ended in status `state_unknown`. W 28
002 Coverage lines were bound by the VRS image. 40 ori dic 137 the trials started did not fit
in the CPU skinning budget 256 MiBDetails of lost characters and previous measurements are
preserved by the recording report 0.36.28.

The owners of the omitted silhouettes of Black Sapphire came from the system of the animated
crowd `entInstancedAnimationComponent`. Audit of 110 paradise templates and 42 inst_club
showed 1249 classified components and 863 unique keys with grid, AnimSet, animation sample,
source component name and order class. Keys are in `instanced_crowd_catalog.hpp`. Manifest
captures the sum of the sources and directory. According to the user's decision, the visible
crowd from this directory excludes the entire attempt to collect NPC data. The recording of
its mask and skeleton is postponed. The identification of the live, fastened component and the
actual grid occurs with the original draw. The raw background tags have a 31 bit, the crowd
additionally bit is additionally delayed.
30. Old API ID normalizes both types of tags to the background. New getter
The owner-raw API4 and its proof of depth can also be documented by frame without positive,
classic NPC labels, without changing its status in the current API. Effective readback, graph
proof, marker, fence, common D32 resource and bit equality of the positive depth of each pixel
as proof of rejection are required. The log and counter of the series are distinguished by
`ExcludedCrowd`. JSON records the state of the filter, range of observation and counters of
the lack of inventory. Lack of proof can leave the material for offline qualification. The
filter includes audited crowd systems and runs supported by the instrumentation ID, not all
body types in the game.

t67 still requires real SRV, correct description and origin of the copy. Local reading
requires known status of all 64 layers. In the absence of registration in local barrier
records, the additional path checks the exact, live COM resource and unique key of native
tracker 2.5, current and first C0 status for the entire resource, no alias changes,
split/enhanced and non-depreciated barriers. Evidence still requires the actual order of
letters prefix/body in ExecuteCommandLists, marker, fence, and recheck of the holder and SRV.
Texture with incomplete registration has explicit reason for refusal. Dither state API1
transmits separate layers, flags and native submission proof.

The VRS image is a real R8_UINT related by List5. A GPU copy near the original draft restores
`SHADING_RATE_SOURCE`. The state can come from the local barrier or from the audited setter of
the game 2.5 (22f1390 and back COM 22f13fa) and the native tracker and submission chain. A
separate marker is saved after the original draft. The maps include a maximum of 32 trial,
65536 bytes on trial, with limits according to runouts. The matrix of each draft retains its
identity and status. The observation Enhanced Barrier by the actual 80 List7 slot blocks
evidence based on incomplete barrier history. The results are re-verified at the end of the
readback. The loss of proof removes unverified payload with JSON. The VRS image content and
base rate and combinery are preserved as information for diagnosis.

Both CPU skinning limits have been raised to 1 GiB. The GPU budget is 256 MiB. Epoch checks,
overflows, completeness, release and cancellation remain active. The limit does not constitute
a whole memory reservation when starting the game.

Host cvdc.68, mask API14, JSON63. GPU tests RTX 4070 Ti and WARP for t67, GPU test VRS for RTX
4070 Ti, real-time COM hook test, CPU border testing, tag standardization, rejection and
customer contract have been completed correctly. Details and verification limits are in the
review of 0.36.29 (`reports/review-0.36.29.md`).


### 0.36.30 / cvdc.69 — prepared bodies, VRS and class Hair_Opaque

Owner raw API5 maintains a bit31 for the background tag and bit30 for the component disabled
from the dataset. The latter now includes both the stationary crowd and the prepared bodies.
The collector binds it to the classification and generation of the owner in the snapshot. The
3023 directory of keys comes from 27 templates, 476 apps and 429 confirmed groups. Rejecting
requires a bit consistent positive D32 end depth, before publishing files.

The API15 mask is added to the mask_material_recovery getter and the intercept flag.
Additional UAV R32_UINT is allocated to the mandatory sparse resource, with a backup for the
scene and the current budget. The sparse entry field stores independent bits of extra depth,
full-frequency material run. Resolve retains a normal label, displays separate proof only for
the unique common owner with accurate depth. The client checks the identity of both DSV,
marker and fence, uses proof only for the raw zero/clear, and the result passes a normal
post-DLSS control.

Private replay GBuffer requires positive readability of the pair, safe PSO and restoreable
VRS. Two PASSTHROUGH ignore input VRS image during 1×1, then return accurate old
combinery/rate. Private draw bypasses hook material/VRS diagnostics to not register double
drafts or enter again under capture mutex.

The new class of Hair_Opaque 3RT retains the conservative SV_DepthLessEqual, discard and
stencil condition. The GBuffer class with the second discard retains the original VS/PS and
WaveActiveBitOr. The tests qualify the structure, not the hashy list. Three carefully examined
shaders extend the catalog only to the diagnosis of t67. The native reading of t67 allows
independent first-use tracker when proving its condition and lack of current entry, also
traces the causes of 52–60 refusal. The global state or flag bypass do not allow reading.

JSON64 describes recoveries, owners of prepared bodies and new classes. Hardware results and
review are in review 0.36.30 (`reports/review-0.36.30.md`). The game was not started during
the release preparation.

### 0.36.31 / cvdc.70 — scene filters, Hair_Opaque 4RT and actual upload t67

The API16 mask contains new suffixes `renderer_id_empty_observation` (API1) and
`coverage_dither_uploads` (API1). The Dither state API2 distinguishes the upload certificate
from the current stock state at the draw. The API2 recovery mask retains the original VRS
foot. Legacy ID and its DSV proof are of current importance. JSON65 saves separate evidence
results, counters and filter status.

Hair_Opaque 4RT is eligible by the actual PSO and the audit of the DXIL structure, including 2
or 3 disccard, the recording of the exact SV_Position.z as SV_DepthLessEqual, EQUAL/KEEP and
the lack of external UAV recording. The qualified ID variant can provide the finished proof of
the replay structure without waiting for an independent analysis of the diagnostic material.
Split draft retains a range of instances, the original VS/PS and the private stencil plane.
GBuffer without the disccard has a wave class and opaque solid after the code has been
verified.

The VRS path no longer forces 1×1 or performs an additional private pass. The
shared merge from normal replay records separate material depth bits at the
original shading rate with verified GBuffer and DSV bindings. Supplementary label
evidence requires uniqueness, exact positive scene-depth bits, the matching owner,
markers, and a fence. Recover only raw clear pixels with positive evidence in the
ID image. A prepass alone does not establish visible material coverage. With
incomplete coverage in the remaining passes, keep the classic mask as a separate
observation and report `replay_only_raw_clear_unproved`.

Reading t67 has an additional track in `noise_upload.cpp`Verified callsite 2.5 copy full
subresource from upload buffer to COPY list. Observation approves actual commitd resource, its
generation, layout copy, full 64 layer and the same list/submission on the actual queue.
Private mirror uses the source of the original upload, saves the marker and its own match
queue. Expected digest 2 MiB comes from an audit of the actual texture of the game. It is an
additional control of the content of the observed upload, and the reading of the data is not
based on a copy of the Asset from the archive. We also require the compatibility of the live
holder with the flag bypass 0x40, SRV registry, its revisions, the mapping of components and
the invariability of the resource after upload. The observation of the texture takes place
without a barrier on its original resource. The myrror resources remain valid until the
confirmed end of their GPU and the life cycle of the list. The register compares the canonical
IUnknown at COM interfaces aliases. In case of unconfirmed submission retains limited pins,
and late setting a hook over another detour REDGraph is rejected. The four candidates pool has
512 MiB The unconfirmed upload has a detailed reason in JSON, preserving the reason of the
original native tracker. Legacy diagnostics retains constant without payload from the new
track.

The empty ID result is available by a separate certificate of actual buffer without positive
fragments, after clear/seal, checking both markers, Fence, D32 selection and graph. Reading
status is not a statement of coverage. Additionally, the collector requires a stable register,
the owner callback of this frame, no positive or ambiguous pixels of independent replay, no
omitted known NPCs, and a confirmed observation of the banner graph. Unknown omitted draws
with registered candidates prevents accepting an empty result. Unknown pixels remain explicit.

Receipt runtime still requires Cyberpunk 2077 2.5 captures. Test details and check range
include a review of 0.36.31 (`reports/review-0.36.31.md`).

### 0.36.32 / cvdc.71 — full directory qualification and ID separation from replay

Both attached cache 2.5 has been re-checked with DXC. The catalog includes 3350 unique PS and
all 13 017 par VS/PS read with CompiledTechnique. By using a thorough inspection, generating
an additional ID output and a DXIL host validator, each pair, including 5521 pairs of GBuffer
and Hair_Opaque families, was tested.

Z 4707 pairs in the contract of the number of targets 3/4 RT 4669 passed folding and
validation, to 4452 in cvdc.70. Accepted 217 new options, without loss of pre-validated. All
272 solid hair pairs now have proof of accurate depth. 38 the couple rejects the inspection:
14 UAV bindings, 16 pair of vehicles with two Wave operations and 8 par billboards vegetation
with exit SV_Depth. Couples outside the agreed range of runs have explicit status in the
directory. Z 4669 pair 4427 is static replay candidates, 140 there is no proof of the
independence of coverage from wave, and 102 does not meet the replay entry contract. All
require a real PSO and a draft.

`native_id_shader` separates the inspection of the program from the conditions of pipeline and
private replay. Hair_Opaque require full material outputs and single accurate recording of the
raster With the dominant return. CFG control retains all original conditions and rejections.
For a single WaveActiveBitOr we check whether rejections can occur after wave and whether the
wave result can affect control and coverage. Previous overlay 4RT contract retains separate
compatibility with hardware tests. Properties not confirmed in split replay can still be
tested by the original draw with an additional ID output at the exact PSO state. The rules for
composition of transparent materials have not been extended.

In Fallback historical qualification, the actual PSO according to the replay class can receive
a new asynchronous inspection after an old state refusal. Other historical reasons for refusal
retain meaning. All graph, instance, descriptor bindings, stencil, resolution and final depth
checks in both domains have been retained.

The mask API16 and JSON65 retain the structure. The shader_feature_bits field of preparation
PSO expands with bits 128, 256, 512 respectively for the independence of wave covering,
overlay compliance and accurate hair depth. Host and collector share known bit mask. Test
results and full catalog are described in the review of 0.36.32 (`reports/review-0.36.32.md`).

### 0.36.33 / cvdc.72 — proof of surface DepthPrepass and NPC register

The 0.36.32 session captured 67 frames. The three largest ID flaws were 4265, 3836 and 2748
native pixels. In their actual DepthPrepass rates were observed, 1×1 and the
PASSTHROUGH/OVERRIDE combination, respectively, were the foot of the observed VRS image. In
corresponding GBffer dithering, 1×1 and PASSTHROUGH/PASSTHROUGH. pixeles with the defect were
found to have a positive depth of the scene and a strict sentimental clear in the ID.

The new diagnostic path prepares variants only for original DepthPrepass draws
with a nonempty, qualified discard PS. The DXIL extension supports a null output
signature while preserving the original instructions. The variant adds a
per-instance label and an R32G32_UINT target with the label and raw raster Z. The
original PSO preserves D32 and S8 behavior. Rejection reasons include forced early
depth, UAVs, wave operations, sample frequency, SV_Depth output, and absence of
discard. Before drawing, require the actual bound DSV, state, revision, recorded
VRS settings, graph, and unambiguous wrapper. The private DSV snapshot has its own
pool. Restore the original OM, PSO, and IA slot after the actual draw.

Separate GPU buffers, markers, and readback function retain the status of deficiencies,
skipped draws, unknown owners, identity D32 and fence. The graph conflict is permanent within
the sample. Optional Shadow Sources have their own 16 MiB budget, preparation of options for a
separate queue 16 position and cache 128 PSO. The former worker handles the main tasks first.
The main pool of Shadow Sources remains 48 MiB.

In a private replay qualified DepthPrepass retains the original foot. A separate optional 4 B
buffer on the sparse entry saves the closest bits of depth of this course for a given NPC. The
basic 128 MiB pool and the field of independent material proof are preserved. Resolve confirms
only unique, accurately consistent with the positive D32 and classical pixel replay label. The
tag from the original DepthPrepass is a separate proof. The raw Z raster may be different from
the D32 at the coarse rasterization, which reveals the counter of various bits. Common
evidence does not replace GBuffer data. The image recording is optional and does not change
the ID label in this release.

The collector retains the condition of a complete, stable register for an empty ID mask. After
instability it can re-test when raw observation, an independent mask and a Owner callback are
correct. There is a common limit of two repeats, the frame selection date, cancellation,
retire and re-verify. The registry records from both window ends are available in JSON and
log.

Append-only API mask17 provides `renderer_id_depth_owner_observation` and
`mask_depth_owner_replay`. JSON66 adds their status, counters and optional images from the
original and private pass. Packaging and atomic cleaning include both files. Details of A/B
and review are described in the review of 0.36.33 (`reports/review-0.36.33.md`).

### 0.36.34 / cvdc.73 — Addition of ID mask confirmed by DepthPrepass owner

The user agreed to extend the ID mask to the confirmed pixels of the NPC surface. The
collector launches the DepthPrepass proof during the final capture, when the native or
post ID was selected, regardless of the Mask and draw-owner details. The data needed for the
calculation is also processed without saving the optional DDS files.

The supplement occurs when solving the native ID. It requires a valid primary ID with a
confirmed D32 identity, a raw Sentinel zero/clear, a positive label of the original
DepthPrepass, the same unambiguous label of the classic replay and corresponding accurate
private proof of the positive D32. The depth of the raw tag is controlled for a correct
positive Z breeder, and the exact compatibility provides independent proof per-pixel. We do
not loosen the condition of bital proof equality. Coverage of the material from the existing
material retains priority and separate counters. Options without proof cannot supplement the
label. Correctly read original positive, background and unknown tags are not overwritten.

The final native mask is transferred to resolution after the DLSS only the current nearest
source method, with the existing depth compatibility control. The meters distinguish between
the native complements, correctly moved and rejected points after the DLSS, also per NPC.
Evidence of material coverage still has an independent result in metadata. No replacement ID
mask is created for the failed original capture.

Prewarm bit 4 launches separate asynchronous preparation of DepthPrepass variants while
actually observing the 0 view when the ID is selected. Up to two requests for frame and four
pending speculative tasks, in the existing separate 16 queue and the 128 PSO cache. Active
capture demands take precedence over speculative ones, and the current main ID/replay
before the DepthPrepass queue. Prewarm activation does not run drags or changes the VRS of the
game.

The API mask18 extends the prewarm mask by the 4 bit. The layout of the previous API
structures remains available. JSON67 describes additions, unreturned evidence, and other
flaws. The verification outside the game describes the review of 0.36.34
(`reports/review-0.36.34.md`).

### 0.36.35 / cvdc.74 — proof and composition of transparent runs

Extension of the API mask19 adds append-only `transparent_mask_native_color` i
`transparent_mask_read` and a separate capture bit. New module `transparent_mask.cpp`
performs full-image copies of the actual RTV0 before and after the original draw and private
reading of the depth of the fragment and modified D32. The source depth remains in the
observed reading state. We distinguish three structurally verified blend classes. The original
PS remains unchanged, also for dual-source, which does not receive an additional RTV. Only
geometric zero-RT replay has its own D32S8 and depth recording.

The ambiguity of the `stateRead` overload for the literal offset zero and `uintptr_t` has been
removed. Native OM requires still audited callsite, unwind, active holder and accurate match
of descriptors; the empty RTV1 identifies by the actual path setting the 2.5 target. Copies of
all three RTV and DSVs made at the moment of the bindu restore the exact contents of the
descriptors after the private draw. Hooks retain the original COM call arguments. The new
register of potential entries uses a separate full 1 graph string, combines the original
indexed call with the actual batch and component and checks the next frame's Fence. The
unconfirmed later recording leaves no proof, and the Scissor of the proven RTV entry only sets
up the area of potential elimination.

JSON68 separates the original replay/ID compliance, proof of composition and final results. In
both domains, we assign the label only to the confirmed owner when checking depth and RGB
closely. Conflicts leave unset labels, while stops without proof do not make the masks
replenish on the basis of approximate geometry. Details of the GPU, budget, review and
validation limits are given in the review of 0.36.35 (`reports/review-0.36.35.md`).

### 0.36.36 / cvdc.75 — exact states of banner and RTV2

The 0.36.35 recording report confirmed 1371 rejected attempts, 1254 correctly
identified D32 and RTV0 resources, and 728 attempts with no local D32 state. In 453
of those 728, the native tracker gave later evidence of the D32 state. Some draws
with valid local D32 state also lacked the RTV0 state. Static inspection of 48
actual VS/PS and blend combinations found six rejected materials writing both
Target0 and Target2 (123 draws). Two draws from the remaining combination wrote
only RTV2 and had a zero RTV0 write mask.

A separate limited banner certificate pool has been added in `render_flow`, with existing CPU
evidence budget control. Reading the tracker of the only subresource for native depth and
color requires stable chart entries, confirmed Holder and identical generation of the list.
The strict RTV0=RENDER_TARGET and D32=DEPTH_READ|NPSR (with optional PSR) are checked before
and after the original draw. The local state of COM retains priority. Only the actual lack
of entry allows the tracker to read. Full proof of the first state and order of the submission
is mandatory before readback. The verification of the recording takes place before
ExecuteCommandLists and freezes existing edges so that the legal later Reset does not
invalidate the proof of the already made draft. Loss the clarity of the map, alias, split
barrier, generation change or unconfirmed later slot leaves explicit without proof.

`native_id_shader` recognizes non-dual-source with 1 or 5 output mask. It retains the original
code, the actual configuration of RTV0/RTV2 and the private zero-RT with the original discard.
The restatic inspection gave 47/48 compatible structures (1369/1371 observed drafts). The last
pipeline has no RGB input. In the leader, it does not block RTV0, if the actual recording mask
of this target is zero. Possible UAV records remain under control. The final reading checks
state proof also for later slots that could exclude the previous recording. Potential
recording without proof continues to block the appropriate area.

The owner's ID is removed from the optional diagnosis. The API20 mask is applied-only and
provides a separate set of reasons, to 2048 detailed test lines, status certificates and slot
statuses with a rank of later recording. JSON69 retains the previous fields and counts the
refusal of the budget only once. When the Mask and draw-owner details are included, the
`npc_transparent_composition.dds` captures the candidate, confirmed participant and two opaque
labels for pixel with composition. This allows you to re-create the native label and check its
transfer after the DLSS. It does not fix the full strict RGB and D32 buffers of all slots. The
image is subject to the existing budget of 512 MiB collector, the limit of the location,
optional resignation on the depth audit and safe cleaning.

GPU tests and the scope of the validation article describes the review of 0.36.36
(`reports/review-0.36.36.md`). The actual availability of certificates and the coverage of
transparent material in the game graph require a new recording.

### 0.36.37 / cvdc.76 — OM scope and copy of the actual depth tag

The audit of 144 captures from 0.36.36 found 532 `frozen_om` rejections and one
`targets` rejection. `freezeTransparentTargets` required membership in
`g_transparentNodes`, which held only `RenderElements` nodes. The audited bind in
game version 2.5 occurs in a separate `SetRenderTargetsMain` node. The recorded
graphs showed 144 `Transparents` groups, 432 draw nodes, and two unambiguous OM
scopes per group. The new implementation identifies the setter from the complete
scope ending at a unique `EndRenderTargetsMain`. It accepts only contiguous,
unique `RenderElements` nodes in the same group and rank, in the correct member
order, before the native copy. Draws and their rechecks require that exact setter,
frozen OM state, and a live RTUse certificate on the same frame, command list,
and generation. Rebind and Reset invalidate the previous snapshot.

The A/B test with game shaders froze three RTVs and a read-only DSV, reused the
original CPU handles, and issued the next draw after restoring OM. The comparison
checked RTV0, RTV2, and D32 bit for bit, plus a copy of the color after restoring
the binding.

The second audit investigated 144 `native_state_map_unavailable` rejections of
the actual DLSS input. The game's 2.5 wrapper at `2E8175C` calls public SetTag at
`2E818D9` (return address `2E818DF`) before `TransitionTexture` at `2E818F0`. The
verified `sl.common.dll` 2.14.1 (SHA-256 in the manifest) uses vtable slots 54 for
`transitionResources` and 55 for `copyResource` on the volatile clone path. At
`377D0` it calls the clone copy. D3D12 backend `81310` passes the exact resources
to `CopyResource` (slot 17, return address `8133D`). The state transition path
`681D0` -> `81170` emits the actual `ResourceBarrier` at `812A1`.

`copy_streamline_depth` retains the established compute path. When source state
is unavailable for the one audited `OnlyValidNow` tag, a passive TLS scope lasts
until the original SetTag returns. The additional readback runs at the actual SDK
CopyResource, with the same `debf0c27` flow, full extent and subresource, source,
command list, and generation, plus a confirmed local `COPY_SOURCE` state and a
known history. The private readback precedes the original SDK copy and preserves
source barriers and root, PSO, and OM bindings. Overlapping or nested Tag calls,
duplicate copies, scope changes, aliasing, unknown barriers, and missing
readbacks leave the certificate explicitly unavailable. Tag acceptance and
Evaluate also require the same generation. The marker contains frame, kind, and
recording generation. Resources follow the existing budget and retire path.

Camera API12 and JSON70 record the first reason, result, and copy-attempt count.
`snapshot_timing=3` identifies a copy recorded at the actual SDK call. The
independent producer evidence and bitwise comparison against the actual tag are
preserved. The 0.36.37 review contains the details (`reports/review-0.36.37.md`).
