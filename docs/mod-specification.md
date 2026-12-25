# Mod implementation specification

Release 0.36.37 uses host cvdc.76, mask API20, coverage API2, renderer ID API5,
owner raw API5, owner API2, skinning API14, camera API12, and JSON schema 70. The
latest sections on regular-gameplay captures define the current behavior.

Collector 0.35.0 used host cvdc.40, mask API7, skinning API10, camera API10, and
JSON schema 41. The cache catalog accepts 3211 exact VS/PS pairs with SHA-256
verification for both containers, including 3068 pairs added since 0.34.2. With
**Mask and draw-owner details** enabled, JSON41 adds replayed ranges, a flag for
list truncation, and counts for all reported skip reasons. At that stage, coverage
still awaited in-game validation.

Sections 2, 3, 7, and 8 describe the baseline menu, interval recording, and storage
limit. Version 0.32.0 established the baseline GPU evidence and the separation of
depth domains. See the [0.32.0 in-game test with optics](redgraph-integration.md#in-game-validation-of-0320--optics-on-2026-11-23-at-0123).

[Configurable output and capture scope](#configurable-recording-and-capture-range)
defines the current contract. It supersedes the 0.33.x description of output
selection, the F9 shortcut, and conditional capture stages.

In historical build 0.16.0, partial skeleton mapping could provide 27 of 71 bones,
with explicit nulls and statuses for missing bones and an overlay limited to
available connections (section 43). The full stack is retained. That build used
host cvdc.11, mask API 6, and JSON18. Synchronization with the renderer's pose
consumption was still unverified. Sections 41–42 describe earlier 0.15.0 tests,
including motion. The 0.16.0 test from 12:55–12:56 confirmed eight partial 27/71
mappings with 44 explicit omissions each (section 46). Exact synchronization was
still open at that stage.

The original PoC 1.0 specification remains a local source document. The current
agreements are recorded here. [AGENTS.md](../AGENTS.md) defines agent instructions.

## 1. Objective and scope

- The first publication is intended to address the method of data acquisition and validation.
- The current range covers only the mod to Cyberpunk 2077 2.5 during the usual gameplay. The
  Python application remains for later. We are not studying Photo Mode.
- PoC will be checked on the user's computer. The GPU NVIDIA GeForce RTX 4070 Ti has been read
  with approximately 12 GB VRAM; CPU and RAM have not yet been established.
- From the source document we maintain a range of raw data: RGB, camera and available
  information about many humanoid NPCs, their components, rigs and transformations. PoC also
  includes collecting such captures in automatic sessions captures. Export of finished
  labels remains outside PoC. Depth and instance segmentation remain research.
- Ultimately, we collect data while moving, without stopping simulation. Temporary stop is
  allowed for diagnosis in PoC.

## 2. Release and support of requests

- The collector supports four configurable keyboard shortcuts in C++. Default assignments are
  F8 for normal capture, F9 for diagnostic, F10 for start and stop of the series and F11 for
  canceling the current trial. It responds once to pressing in the active game window, after
  releasing the key when returning to the window. The menu key assignment does not trigger
  capture.
- All requests use a single worker. When the capture or recording takes place, the next
  manual request receives a busy message. The automatic term is lost. In both cases, the queue
  remains empty.
- Abbreviates the request. The collector can select the later frame if it meets the conditions
  of the common frame, view and GPU evidence.
- The initial limit to finding the synchronized frame is 5 seconds after accepting the
  request, covering the attempt to see and observe the pose. Waiting for the Fence and the
  target frame markers has a separate limit. Recording files is a separate phase. The times of
  the individual phases are measured in the game.
- Cancelling ends the current trial. Before publication, we stop the recording at the safe
  border of the operation and clean the recognized working directory. After atomic
  publication, the recording is completed. Cancellation and timeout use the current GPU
  resource release rules by `retire`.

### Settings Menu

- In the main menu and menu, the **Mod Settings** pause provides the **Cyberpunk Vision Data
  Collector** section. It includes shortcuts, series interval from 0 to 300 s and the **Space
  limit on captures (GB)** field from 1 to 5000 GB. The settings are used after approval in
  the menu, without restarting the game.
- The 2.5 edition requires 0.2.31 RED4ext 1.31.0+, ArchiveXL 1.28.0+ and the 0.5.32+
  redscript. The collector checks the C++ APIs during startup. Lack of compatible integration
  blocks capture and saves a clear cause in the log. Settings store Mod Settings in its
  `user.ini`. The release of shortcuts and series remains in C++. [Release for
  2.5](https://github.com/jackhumbert/mod_settings/releases/tag/v0.2.31) · [C++
  API](https://github.com/jackhumbert/mod_settings/blob/main/include/ModSettings/ModSettings.hpp)
- In the game we check the compatibility of the ABI with the fastened SDK, the moment to
  register the settings and transfer the selected key to C++. If the key assignment field
  requires engine action mapping, we use a list of supported keys.

### Automatic session captures

- When the game starts, the series is switched off. When the game starts, the first normal
  capture is immediately switched off. At the 1–300 interval, the next one falls in constant
  rhythm. The default value is 10 p. The 0 interval reports at most one test to the new frame
  engine when the collector is free. The test still includes the initial visibility, the final
  frame and the write. At the interval change, the next time is counted according to the new
  value.
- We skip the terms that fall during the workday, pause, open menu, loading or losing focus of
  the game. After returning to the gameplay, the series waits for the next date. Skipped
  captures are lost. Recognizing the states beyond the usual gameplay requires confirmation in
  the game 2.5.
- Stopping the series suspends new automatic requests and allows you to complete the start of
  the record. The cancellation abbreviated is a single sample. No space, exceeding the limit
  by the planned record or another error preventing further recording stops the series and
  shows the reason.

## 3. Sync and diagnostics

- Both modes use the same technical control of captures, including frame, view, fence,
  markers, limits and atomic publication. Critical error rejects the test in both modes.
  Technically correct material may have deficiencies of notation, which we attribute to the
  explicit status and cause, according to the division of responsibility described in the 55
  section.
- The usual capture records both pairs of RGB/depth, masks, available rigs and poses, and
  metadata of evidence. Diagnostic expands the package with `camera_check.dds`,
  `pose_check.dds`, and full export of the `ModifyDepth` log when available. JSON39 indicates
  `capture_mode` and `capture_source`. The unexported log has explicit status
  `omitted_by_capture_mode`. Both modes work during the usual gameplay. Stabilization of the
  scene by stopping simulation remains a separate issue.

## 4. NPC and completeness of data

- We also include dead and unconscious humanoid NPCs. Reading poses resulting from ragdoll
  physics requires separate verification.
- We allow partial NPC data. We save the available information, and the shortcomings mark
  explicitly at the appropriate entity or component, along with the cause.
- Completeness of data and synchronisation are assessed separately. The lack of additional
  data of the rig itself does not cross the correct link between other data and the image.
- The same NPC retains an ID for the Entity's lifetime in one game session. After the Entity
  has been removed, its ID is not reused.
- We do not guarantee to maintain your identity after restarting the game or loading the
  record.
- Each capture contains its own available rig definitions needed to interpret data,
  including bone names, hierarchy and reference transformations. It does not depend on the
  definition from previous captures.
- The common definition of a rig is recorded only once within a given capture.
  Inaccessible information remains explicitly marked as missing.

## 5. Image and initial graphic profile

- RGB does not contain HUD games, debug overlays or mod messages.
- We prefer PNG created by mod. We allow a lossless recording of raw texture and later
  conversion in Python if measurements show a performance benefit. Format and parameters of
  the image are stored in metadata.
- From 0.2.1 the user can leave DLSS, generate frames, and move blur enabled. The capture
  takes place before upscaling and blur, in the internal rendering resolution. We do not
  change the game settings. Details in the 19 section.
- The final image after rekonstrukcji/rozmyciu and the frames generated are not collected at
  this stage. The written color is raw, before tonemapping.

## 6. Location and identification of captures

- The directory is set automatically, without setting the path by the user:
  `%LOCALAPPDATA%\CyberpunkVisionDataCollector\captures\`.
- Since the version of 0.33.1 Mod Settings shows the full path in the header of **Save
  Folder** and the description of the space limit. The text originates from the same directory
  it uses to write.
- Each capture has a separate subfolder.
- The folder name contains date, time and random identifier, e.g.
  `2026-11-05_18-42-10_a7c3e921`. The same value is `capture_id` in metadata.
- We do not base numbering on a common counter. New captures cannot overwrite previous
  data.

## 7. Recording and errors

- We save only completed intercept recordings. If you fail to write, we remove the files of
  the failed attempt.
- We remove the residue after the process failure on the next run. They cannot be considered
  as completed captures.
- The current working record and residue removal describes the 19 section. We do not retain
  incomplete captures as research data.
- We never automatically remove previous captures to release the site. In the absence of
  space, we reject the new capture and show the message.
- The completion of file writing is separate from the NPC readability: completed writing may
  contain explicitly marked data gaps described in the 4 section.

### Space limit on captures

- The limit applies to the sum of the logical size of the capture files in the
  `captures/` directory. It applies from the first start and defaults to `50 GB` (`50 000 000
  000` bytes). The user can set the totals in the menu from 1 to 5000 GB, i.e. maximum 5 TB.
  We include previous captures, recognised work record residues and all new sample files,
  including DDS, JSON, rigs, optional diagnostics and working marker. We also use this value
  after reboot.
- Before creating a working directory, we set the full cost of the package in bytes and
  reserve it for the time of writing. We allow a record when the space taken and the booking
  is within the limit. The write permission is settled jointly for a given directory, also at
  parallel instances of collector. When the cost or occupation cannot be determined, the
  attempt ends before recording. Separately, we keep checking the free space on the volume
  with the existing stock.
- If the package does not fit, we reject it in its entirety. Lowering the limit below the
  already occupied space blocks new records and retains existing data. We use the limit change
  when writing on the secure border of the operation. If the current package stops to fit, we
  interrupt it before publication and clean up recognized work files. The user can increase
  the limit or move the data himself outside the intercept directory.
- The configured value must belong to the 1–5000 GB range. The reading or validation error of
  the set limit blocks the recording and is reported to the user. The limit controls the
  recording of the collector.
- In the receiver we check the default 50 GB at first startup, the package located exactly in
  the limit and the package larger than the remaining budget by one byte. We also check to
  include earlier captures after reboot, to preserve files after lowering the limit and to
  stop the message series when the next package does not fit.

## 8. Feedback

- In the game we display short messages about capture, end of recording and cause of
  failure. Technical details go to the log.
- The series has a start message, a discrete activity indicator and a summary after stopping.
  The omitted automatic deadline does not call a separate notification.
- The messages and the indicator are visible in the game outside of the RGB recording points.
  In the reception we check their simultaneous visibility on the screen and the absence in
  both saved RGB.

## 9. Technologies and building

- The base of PoC are RED4ext and REDGraph. RED4ext launches our plugin and provides
  integration with the engine; REDGraph is a selected dependence for integration with
  rendering, camera and image resources.
- The usefulness of specific APIs and capture points requires checking in the target build of
  the game. The choice of dependence is not proof of synchronization.
- Main user environment: Visual Studio. Compiler: MSVC, Windows x64.
- CMake is a common description of building for Visual Studio and Terminal.
- The configuration is stored in `mod/CMakeLists.txt` and `mod/CMakePresets.json`. The main
  input to Visual Studio is the version `mod/CyberpunkVisionDataCollector.slnx` with
  `mod/CyberpunkVisionDataCollector.vcxproj` and `mod/REDGraph.vcxproj` projects. Build,
  Rebuild and Clean trigger CMake with Ninja Multi-Config generator and MSVC compiler. We do
  not generate additional solution or projects `ALL_BUILD` and `ZERO_CHECK`.
- Output files go to ignored `mod/build/`.
- WolvenKit can help you analyze the game's resources. It is not a selected tool to compile
  our native plugin.

## 10. Code division

Accepted initial breakdown in `mod/src/`:

| File | Liability |
| --- | --- |
| `plugin.cpp` | Start and close plugin, registration of integration. |
| `capture.cpp` | Request, time limit, synchronization and capture. |
| `game_collector.cpp` | NPC, IDs, components, rigs, and pose samples. |
| `render_collector.cpp` | Integration with REDGraph and camera diagnostics so far. |
| `frame_readback.cpp` | D3D12 buffers, copies of RGB/depth, fence and transmission of CPU data. |

In the accepted division of 0.2.0 file saving and cleaning belong to `capture.cpp`; we do not
create the previously proposed `capture_writer.cpp`.

The headers with the same names with the extension `.hpp` are added where declarations shared
between files are needed. The exact location of the headers and interfaces remain to be
determined.

The division does not require classes to be created. We start with features and simple
structures. We use classes when they actually sort out the state, resources or
responsibilities. Logic sections and key code locations are described with sensible comments,
according to `AGENTS.md`. At this stage we do not create implementation files in stock.

## 11. Joint build and installation — 0.16.0

Open mod/CyberpunkVisionDataCollector.slnx at Visual Studio. The solution includes collector
and REDGraph projects. Select Release | x64 and build the solution. CMake/Ninja remains the
only compilation configuration; VS projects transmit to it building, and the relation of
projects ensures order without parallel configuration of the same directory. Debug builds both
DLLs; Release also ZIP.

With Developer PowerShell x64, in mod directory:

```powershell
cmake --preset windows-x64
cmake --build --preset debug
cmake --build --preset release
```

Host Sources: mod/third_party/REDGraph, 0.6.0 database, commit
29b7799e434101d5d6341eec4a609093bdd76e2a. UPSTREAM.json is a version manifesto used by build;
SDK is also fastened. We do not download the second REDGraph. Examples and independent
upstream test plugins are disabled.

Package: mod/build/windows-x64/bin/CyberpunkVisionDataCollector-0.16.0.zip. Release Tree
contains red4ext/plugins/CyberpunkVisionDataCollector and REDGraph. Each directory has its own
DLL and license information; the host also has UPSTREAM.json. CPack creates ZIP automatically
with explicit install rules. PDB, import libraries, REDGraph.ini and CET UI are not packed.
There is no additional solution in build/.

Installing on disabled game: whole ZIP via Vortex + Deploy or unpacking content into Cyberpunk
directory. Required RED4ext we install separately. Own host replaces the official REDGraph.dll
at the same place; Vortex conflict settles in favor of the collector package. We do not run
two hosts. We do not overwrite the existing REDGraph.ini and do not remove captures.

Collector requires the identity of the host in accordance with the manifest and checks it
through a separate versioned export, without changing the upstream API v1. Incompatibility
disables the capture with error. In the log we expect REDGraph build Verified: 0.6.0+cvdc.9
and after F8 RGB/depth Capture saved. Capture.json has a diagram 18 with redgraph, commit,
review, ABI, instance_owner_api_version=1 i mask_api_version=4Instance mask has partial
coverage of materials (section 32).

The full file structure, version contract, verification results and update procedure can be
found in [redgraph-integration.md](redgraph-integration.md).

## 12. Functional test of F8 input

### Scope and implementation

The first completed test checked the native abbreviation F8 and passed the request to
`cvdc::RequestDiagnostic` in `mod/src/capture.cpp`, with a unique ID in the log. The
declaration is found in `mod/src/capture.hpp`. The input support remains in the current
version, while the request function now activates the camera diagnostics and Bounds described
in the 14 section. We do not maintain a separate implementation of the old test.

`plugin.cpp` records the callback of the state of `Running` by the API RED4ext. In its updates
we read the state of F8 by Windows `GetAsyncKeyState`, without any additional thread and your
own entry hook. We support the key transition from the state released to the pressed; holding
does not repeat the request. After losing the window activity it is required to release the
key before the next request. We do not read the key for another process in the foreground.
After closing the plugin, its entry path is disabled.

We are not yet checking whether the game world is loaded; `Running` is the state of the
application, not proof of active gameplay. The test can also react on the menu. The shortcut
is sampled on game updates and does not block F8 support by the game or other fashions. The F8
is a constant test at this stage; the configuration of the target shortcuts remains to be
determined.

The test request ID is `YYYY-MM-DD_HH-MM-SS_<full GUID without braces>`.
Windows local time and `CoCreateGuid` supply the identifier. Preserve the full
GUID. The final capture contract is still being specified at this stage. Log an
ID generation failure and leave the request unsubmitted.

CMake compiles `plugin.cpp`, `capture.cpp`, `game_collector.cpp` and `render_collector.cpp`.
The included `user32` and `ole32` are standard Windows SDK libraries, not separate download
packages. There is still no capture, correlation frames, limit 5 seconds or screen messages;
diagnostics save results only to log.

### Result of completed entry test

The result of the test in the game: user confirmed plugin loading, F8 support and request
entry with unique ID. Passed logs from 5 November 2026 contain acceptance of the request for
21:35:12. User also confirmed correct behavior while holding down F8 and switching to another
application. The entry test is considered completed. This is not valid for image capture, NPC
data or synchronization. No automatic tests were added.

## 13. Diagnosis of NPC registry and components

### Scope and Files

The completed stage extended the F8 with a list of NPCs detected, their identifiers, and
component names and types. `game_collector.cpp` and `game_collector.hpp` include the
initialization, closure and diagnostic features of the registry. `plugin.cpp` plugs and
disconnects hooks; `capture.cpp` gives the request ID and calls diagnostics. Files are added
explicitly to CMake and `.vcxproj`. No new dependence or collector management classes have
been added.

### Integration points and compliance

We are observing the functions of `world::RuntimeEntityRegistry::RegisterEntity` and
`UnregisterEntity`. Their addresses in the library are `2840271332` and `3878623943`
respectively; the recognized signature of both functions is `void(registry*, ent::Entity*)`.
Technical sources: [signatures in
Codeware](https://github.com/psiberx/cp2077-codeware/blob/main/src/Red/RuntimeScene.hpp) and
[address library
IDs](https://github.com/psiberx/cp2077-codeware/blob/main/src/Red/Addresses/Library.hpp).
Codeware is not a starting relationship of our mod.

The addresses resolve the export of the `RED4ext_ResolveAddress` loaded loader. We check
whether both addresses are different and indicate the executable memory of the main module of
the game. In the absence of a resolver, an address or the ability to connect the hook
initialization ends with an error and entry into the log. The hooks connected are withdrawn at
the failure of further initialization. Each hook calls the original function.

This check does not prove the ABI or the completeness of the cover. Compliance with the target
build is limited by the 2.5 runtime declaration in the plugin; the correctness of the
observation points still needs to be confirmed in the game.

### The Life of Entity and Diagnostics

- The registry stores weak SDK handles and its own growing ID. The memory address only serves
  as an internal key and is not an export ID. We do not keep the NPC alive after the game
  removes it.
- Deregistration means entry as inactive. Re-registration of the same living object retains
  ID; the new object receives a new number. Expired entries are deleted on diagnosis. The
  numbers are not reused.
- Hooks can work on engine threads. The register protects mutex; hooks do not save logs and do
  not read components. alokacji/obslog lyes set explicit marker `tracking_error`.
- After F8 we obtain temporary strong grips for active entities. The NPC candidate is an
  object whose script type inherits `NPCPuppet`. We do not filter after health; dead and
  unconscious NPCs are not intentionally excluded.
- The `NPCPuppet` type itself does not confirm humanoid construction; the target
  classification remains open.
- Names, owners, entity status and component array can be read according to the attached SDK.
  We reject the incorrect entity status, incorrect board sizes, empty handles and the
  discrepancy of the owner. Limit 4096 components are read protection, not the target dataset
  limit.
- Obtaining component handles blocks our de-registration support. This is not a lock for all
  modifications of components by the engine. Diagnostic is not an atomic snapshot or a proof
  of synchronisation.
- At this stage, the list includes detected, loaded entities, without a frustum filter. It
  does not automatically cover all representations of the distant crowd.

The full release of the components was replaced by a summary of the Bounds in the 14 section.
The results of the previous test are retained as a record of the verification performed.

### Result of the first game register test

The log sent by the user from 5 November 2026 contains one complete diagnostic request from
23:41:01 hour. Hooks were connected and diagnostics noted:

| Observation | Result |
| --- | --- |
| Calling for registration / deregistration | 1182 / 70 |
| Active tracked activities of all types | 1112 |
| Unique NPC candidate identifiers | 142 |
| Declared/listed components | 18923 / 18923 |
| `entAnimatedComponent` components | 501 |
| Components named `root` / `deformations` / `face_rig` | 142 / 142 / 140 |
| `gameHumanoidBody` components | 142 |
| `tracking_error` / bug entries | false / 0 |

The numbers are derived from the complete analysis of the transmitted log. From the beginning
to the end of the diagnostics were taken 87 ms according to markers login; this is not an
independent measurement of the entire cover or rendering delay.

The result confirms the operation of observing the register and reading the names and types of
components in this sample. One request does not prove the stability of the ID between
captures, correctness of all erasures, completeness of crowd coverage or synchronization with
the image. The number of 142 refers to candidates from the loaded stage, without filtering the
frame. The presence of the animated component does not yet confirm reading the definition of
the rig or the current position of the bones.

## 14. Camera diagnostics and reference Bounds

### Scope and Files

The F8 gives an ID request, reads the camera diagnostics, and then summarizes all NPC
candidates and creates a list by frame filter. We skip the `outside` result only; we maintain
missing data and insecure cases. We do not check the veil or print out all components. We do
not read rigs, bones or RGB and we do not save the Capture Bundle.

- `render_collector.cpp/.hpp` — API REDGraph, camera copy for request and corner projection.
- `game_collector.cpp/.hpp` — register, classification of the blocks and resultant list of
  NPCs after filter.
- `capture.cpp/.hpp` — calling collectors after giving ID and accepting list after filter.
- `plugin.cpp` — initialization and closure of integration.
- `CMakeLists.txt` and `.vcxproj` — dependence API and explicit list of files in solution.

### Camera

We register the `CRenderInterface::CalculateSharedConstants` block by API REDGraph. We also
support the situation when the host loads after our plugin. We read a copy of the last cb12
save under host lock. We require 2512 bytes according to the layout for the game 2.5 and a
non-zero record counter.

The matrix candidates are float4 rows with indexes from zero: 1–4 (world-to-view), 9–12
(view-to-world), 13–16 (view-to-clip), according to [description
REDGraph](https://github.com/dimkatet/REDGraph/blob/29b7799e434101d5d6341eec4a609093bdd76e2a/docs/internals.md)Log
in matrices, candidate camera position, raw line 0, the record counter, its change from the
previous sample and the result of the reverse matrix control. `layout_check=consistent` is the
consistency control of the proposed system, not proof of reading the main view. Infinitive
values or other block size finish diagnostics of the camera explicit mistake.

The API does not provide the frame ID, viewport, or main view warranty. The explicitly log
means these shortcomings. We do not declare sync with NPC. No compatible REDGraph does not
block the diagnostics of the bounces; the camera reports an error.

### Bounds

For all candidates we check existing, enabled components of `entSkinnedMeshComponent` and
their already loaded `meshHandle`. We do not cause resource loading. We read
`CMesh.boundingBox` in the local grid space. Control checks coordinates finish, order min/max
and non-zero size.

These are resource reference frames, without deformation of the current pose. We do not
present them as ready-made world balls or the outline of the animated figure. We do not
combine frames from different local spaces. The reading is not an atomic snapshot engine.

Log contains counters for all candidates and at most five examples arranged after ID. Example
shows the first correct frame of the resource, the name of its component and its world
position; it is not the result of the selection of the NPC visible on the screen. Summary
distinguishes the lack of components, the lack of resources, incorrect frames and the disabled
grids.

### Diagnostic projection to the frame

Each request transmits the same copy of the camera matrix for the diagnosis of all NPCs. We do
not read the camera again for subsequent components. Lack of camera or failed matrix control
gives the result uncertain, without replacing it with an old sample.

The eight corners of each correct frame are converted with the SDK quarterboard rotation and
`worldTransform` position component, followed by world-to-view and view-to-clip matrices. We
require a finished position and quarterboard with a square of standard differing from 1 at
most by 0,01. This is the diagnostic arrangement of the rigid frame: it does not include
skinning, and the additional rendering scale is unverified.

At the convention of row vectors we examine the uniform volume of Direct3D: `-w <= x,y <= w`,
`0 <= z <= w`. Only all corners outside the same plane represent the frame outside the frame.
The absence of such a plane means only a potential intersection. We use the tolerances of
`1e-5 * max(1, abs(w))`; at the intersection of the area near the plane or eye the result is
uncertain, unless another common plane already proves separation. We do not divide by `w` at
the eye or behind it. We do not set a rectangle for the frame intersecting this area.

Summary `Projection diagnostic end` shares all candidates for:

- `potentially_in_frame` — at least one frame potentially intersects the frame;
- `outside` — all available frames are out of frame and no deficiencies were found;
- `uncertain` — other cases, including lack of resources, transformation or camera.

The total of the three meters corresponds to the number of NPC candidates. This classification
of reference geometry, not proof of the visibility of the figure. We do not check the cover.
We log up to two examples from each category, in addition to the previous five examples of
bounces. The rectangle of the sample component has standardized screen coordinates: the upper
left corner of `(0,0)`, the lower right corner of `(1,1)`. We do not trim it to these limits
or convert it to pixels without verified viewport. It is a rectangle of one frame, not the sum
of NPC frames. Examples of classification still include rejected, marked `retained=false`, for
control purposes.

### HR filter and NPC output list

`CollectNpcCandidates` in `game_collector.cpp/.hpp` replaces the existing
`LogNpcBoundsDiagnostics`. The function returns the list of `NpcCandidate`: ID, temporary
strong action grip and classification result. The result of `outside` does not go to the list
or further detailed diagnostics. `potentially_in_frame` and `uncertain` always go to it, also
in the absence of a list of components, a grid resource, a safe transformation, a frame or a
correct camera. We do not remove the entity from the game or the register; another attempt to
classify it again with ID behavior.

`capture.cpp` receives the result after the filter. The handles live only to finish the
request; we do not keep the list between the captures. The function returns `nullopt` with the
entire collection error, instead of presenting a partial list as a valid result. The correct
empty list is distinguished from the error.

The `Projection diagnostic end` applies to dependencies:

- `npc_candidates = potentially_in_frame + outside + uncertain`;
- `retained_npcs = potentially_in_frame + uncertain`;
- `rejected_npcs = outside` i `uncertain_retained = uncertain`.

`filter=frustum` means enabled rule. With an incorrect or inaccessible camera
`filter_applied=false`: all candidates remain insecure and preserved, and `rejected_npcs=0`.
No cap does not disable independent CPU classification. The filter requires the reference
geometry of all candidates to be read; it is not yet the optimization of this reading.

### Diagnostic cover after F8

When the F8 calculation is completed, it publishes the motionless projection result on the 3
second. It does not stop the game or track the NPC movement and the camera. The new F8
replaces the previous result; also the failed new attempt removes the previous overlay. After
time, mod stops demanding additional drawing. The closure of the collector disables this path.

This is the sum of available projections of its components in the screen space, cut to `[0,1]`
for drawing purposes. Frames without a safe rectangle, for example cutting through the eye
area, do not enter this sum. Green color means available reference frames, yellow — partial
result. No colour confirms the visibility, correctness of the animated figure or
synchronisation with RGB. NPCs can also get a frame behind the wall and remain on the list
after the frame filter. The retained NPC may not have a rectangle that can be safely drawn;
the number of frames does not have to correspond to the number of NPCs saved.

The cover has a limit of 120 rectangles, according to the limit of 4096 bytes of the constant
buffer REDGraph. When exceeding the limit, the log shows `truncated`; the order follows the
ID, not the distance. The limit only applies to drawing, without changing the projection
counters. The logo contains up to five IDs and caps rectangles, the number of frames prepared,
the first drawing request, and the counters of accepted and rejected requests after the end of
time. Acceptance of the request is not a proof of the image displayed on the GPU.

The implementation is left in existing collector files and `capture.cpp`. We use the draw
company REDGraph for the final `CRenderNode_RenderFinal2D` pass: the engine first draws its
image, and the host repeats its full screen draw with our pixel shader. Shader rejects the
pixels outside the frame edges. We keep the vertexshader, rendering target, viewport and
engine formats. The GPU buffer, descriptors and cloned life times PSO manages the host; we do
not store the indicators to the frames texture, nor add our own hook Present.

Pixel shader `m_present` for local installation 2.5 has a hash
`d168b35bae1bddd128bae1c9241213cd`; the data is confirmed in `staticshader_final.cache`. This
is a different hash than an example for older game in attached SDK REDGraph. The original
shader reads PS b0 and b6; our lease buffer b11, which the host additionally checks when
matching PSO. The overlay uses `TEXCOORD0` the original VS; its compatibility with the
projection of the scene remains for comparison in the game (`mapping=present_uv_unverified`).
The missing PSO, unsuccessful clone or unavailable lease gives explicit the error at F8,
without attempting to draw on another target render.

### User verification

1. Use RED4ext compatible with 2.5 and the official REDGraph 0.6.0 installed separately. Our
   package does not contain DLL host.
2. Build Release and change the mod package when the game is closed. The manually created
   ZIP does not refresh at build: repack the `red4ext` folder.
3. In the log check `NPC registry hooks installed`, the readiness of the API REDGraph and `F8
   camera/bounds diagnostic ready.`.
4. Load the NPC record and press F8. Check `Camera diagnostic`, matrix rows, `NPC bounds
   sample` and `Bounds diagnostic end` or explicit reason for the error.
5. Turn the camera and press F8 again; then change the player's position and repeat. Compare
   the matrices, the candidate position and the record counter. No change of the counter or
   `layout_check=failed` requires an explanation; the incorrect camera disables the rejection
   of NPC in this attempt.
6. Compare `Projection diagnostic end` and `Projection sample` before and after turning the
   camera towards NPC and in the opposite direction. Check the sum of categories,
   `retained_npcs=potentially_in_frame+uncertain`, `rejected_npcs=outside` and
   `uncertain_retained=uncertain`. `Diagnostic filtered result` must specify the same number
   of NPCs preserved. We do not require that the number of potential cuts be equal to the
   number of visible characters: the frames are referenced and no veil test.
7. Pass these log fragments. The number of NPCs may still well exceed the number of characters
   on the screen — the frame filter does not check the veil.
8. To check the cap stand in front of the NPC stationary, press F8 and through 3 seconds do
   not move the camera or player. Compare the location and size of the frame with the
   character; do capture screen when displaying frames. Repeat after the camera is turned,
   only after the F8. The previous cover does not follow the move. Capture we perform manually
   — mod does not save the image or PNG file yet.
9. Check `Diagnostic overlay registered`, `Diagnostic overlay snapshot`, `Diagnostic overlay
   first draw` and `Diagnostic overlay expired` or the entry `Diagnostic overlay unavailable`.
   If the frames do not appear, please report these messages and the corresponding REDGraph
   log errors.

6 November 2026 built Debug and Release by the main solution Visual Studio using MSVC
19.51.36260.0Both compilations finished correctly. Sent user logs with 6 November, 16:16:05 i
16:16:08, confirmed the connection REDGraph API 1 and block reading 2512 Bytes. The counter
has increased with 4592 ed 4780; both matrices underwent reverse control with a error of about
0,000063 i 0,000132. The orientation changed at almost constant position. All 289 i 294
candidates had reference frames. This does not prove sync with RGB.

Logs from three user attempts with 22:20:00, 22:20:06 and 22:20:09 included 73/272/5, 76/268/5
and 71/271/5 candidates potentially in the frame, except in the frame and insecure. Sums agree
with the number of candidates, the camera was consistent, and `rejected_npcs=0` respectively.
The test does not determine the visual compatibility of the frames: the changes in the
direction of the camera were minimal and we do not check the veil. The visual control was
followed by a cover; the result was described below. The cover and its shader were built 6
November 2026 by the main solution in Debug and Release, without a compilation error. At this
stage, the release package contained the DLL mod and two licenses. This version was not
launched on the agent's side. No automatic tests were added.

In a user sample with 23:31-23:32 the cover was not activated: `cbuffer=1 lease=-1
subscription=0`. The log of the installed REDGraph indicated the version of 0.5.1 and
`lease_register: no companion #1`. This is the lack of support for the draw company lease in
this host version, confirmed by the API documentation (from 0.5.2). The logs of both requests
continued to include camera reading and projection of 7/122/7 candidates. This attempt
required the update of REDGraph before the re-test; this is not a confirmation of the visual
correctness of the frames. The requirements and registration error were specified.

After the update of the log host from 23:50:24 confirmed the recording of the overlay, 12
frames, 221 accepted drawing requests, no rejected requests and ending after 3 seconds. The
user confirmed that the frames were surrounded by visible NPCs and were also visible through
the wall.

On this basis, it was agreed to enable the `outside`-rejected filter only. The list after the
filter was then checked in the game. For the value of the previous 133/12/115/6 log, it would
mean 18-rejected NPC and 115-rejected; the actual numbers may change with the stage. We do not
add a separate old implementation mode without the filter. The diagnostic cover still shows
the F8 result by 3 seconds. The new filter version was built in Debug and Release by the main
solution Visual Studio. The compilation does not replace the performance list test in the
game; no automatic tests were added.

The user test with 7 November, 00:00:19, confirmed the 135 classification of candidates: 9
potentially in the frame, 119 outside of him and 7 uncertain. The score list included 16 NPC;
119 rejected, all 7 uncertain were preserved. Examples of `retained=false` entries concerned
`outside` and `retained=true` included a lack of frame and incomplete geometry. The cover
prepared 9 frame and accepted 237 drawing requests without rejections. This verification of
filter rule in one attempt.

## 15. Diagnosing NPC ownership of renderer meshes

### Purpose and files

Before detecting a curtain, we check whether the rendering geometry is connected to a specific
NPC. Partially visible NPC is to remain in effect; the minimum threshold of visibility will be
determined later. The absence of geometry binding is not proof of invisibleness. We do not
turn on the cover filter, we do not read depth or the ID mask yet, and we do not change
the current frame filter or cover.

Changes remain in `render_collector.cpp/.hpp`, `game_collector.cpp/.hpp` and `capture.cpp`. We
do not add dependencies, files, or source folders. `AcquireComponents` shares the existing
controls on the life of the entity and the size of the component array between the diagnostics
of the fields and the diagnostics of the connections.

### Renderer observation and reading after F8

During the initialization of REDGraph we register `mesh_proxy_subscribe` for all grids created
by components. Callback collects only CREATED and DESTROYED metadata: proxy handle, component
and entity address as comparison keys, resource hash, number of caches from creation and
marker skinned. It does not dereference the game objects, does not log in and keeps them
alive. The map is mutex protected, and the update error sets `tracking_error`. When the
callback collector is disabled, it stops collecting data and the map is cleaned.

After F8 we copy metadata, slow down our own mutex and check the handles by
`mesh_proxy_frame`. We do not hold our own lock when calling the host. Query errors are
counted and such a record does not confirm a live connection. It is not an atomic snapshot:
the proxy can disappear or change after reading. We assign the record solely by component and
owner compatibility; the shared resource hash is not enough to identify the networks of
different NPCs.

Diagnosis includes the result of the HR filter, also the retained uncertain NPC. For each
enabled component recognized by RTTI we distinguish:

- `morph` — `entMorphTargetSkinnedMeshComponent`;
- `skinned` — `entSkinnedMeshComponent` and derived types;
- `mesh` — `entMeshComponent` and derived types.

Log does not automatically attribute this category to anatomy. It shows at most two examples
of related components of each type and five NPC summaries. All detected unrelated components
are listed separately, as described below; it does not list the full list of other components.
The counters include the entire preserved list; the component with several proxy is counted as
one related component.

### Identification of all identified deficiencies

Before deciding on the importance of missing nets, we write out the facts about each grid
turned on without a confirmed live link in the current sample:

- `Unlinked mesh owner` — once for the owner with deficiencies: diagnostic ID, engine ID, RTTI
  class, appearance name and hash of the agency template, and staff classification;
- `Unlinked mesh component` — any missing: Owner ID, name and actual component type,
  morph/skinned/mesh category, resource hash and mesh appearance name.

The missing list has no sampling limit. `unlinked_logged` should be equal to
`unlinked_components`; `owners_with_unlinked` gives the number of owners with deficiencies.
The range continues to include preserved candidates and correctly read, included components of
three recognized types. The inaccessible array of components is not presented as a complete
list of shortcomings; its absence is counted separately.

We do not remove the anatomy or meaning of the grid from the morph type itself. The name of
the displayed character remains `display_name=unavailable`; the appearance is a technical name
of the appearance, not a substitute character name. `player_class=true/false` only checks RTTI
inheritance after `PlayerPuppet`, without calling the game function. This does not confirm the
identity of the currently controlled player (`player_identity=unverified`). Hash resource is
read directly from the reference in the component, without loading or dissolving the resource.
We do not replace empty names and unknown roles with guesses. The missing may also result from
the limitations of the API, host limit or life cycle changes; they do not prove the lack of
grid in the render or its invisibleness.

### Restrictions and interpretation

The REDGraph API does not cover all representations: heads created as morph targets and a
distant crowd may remain outside of this subscription. We do not even consider the binding of
all recognized components as proof of the completeness of the body
(`head_coverage=unverified`). Host also has a limit of tracked proxy; no error in our callback
may still lack events after exceeding the host limit (`host_capacity_coverage=unverified`). In
case of deficiencies, check the log REDGraph.

`collected_frame` and `collected_views` show the grid collection through the renderer, not
passing its pixel through the depth test or confirming the main view. We do not reject NPC
based on these fields (`rejected_by_mesh_links=0`). No ready-made API or error of this
diagnosis does not change the resulting list of the frame filter.

### Game check

1. Use the official REDGraph 0.6.0. When the game is off, replace the collector package with
   Release; if you are using Vortex, repack the `red4ext` folder.
2. Check the message `Mesh-link diagnostic registered` or explicit API error.
3. Load the record from NPC and press F8. Repeat after changing the space or loading another
   record to see if the register reacts to creating and removing proxy.
4. Pass `Mesh-link diagnostic begin/end`, `Mesh-link NPC sample` and `Mesh-link component
   sample` along with associated `mesh_proxy` records. We need all `Unlinked mesh owner` and
   `Unlinked mesh component` to identify the deficiencies. Also check
   `unlinked_logged=unlinked_components`.
5. The cover and the frame filter are expected to continue to work as before. The number of
   NPCs preserved may exceed the number of visible characters because the veil is not tested.

Diagnosis was built 7 November 2026 in Debug and Release by the main solution Visual Studio,
without compilation errors. At this stage, the package contained DLL mod and two licenses.
The result requires user-checking runtime. We do not add automatic tests or treat compilation
as confirmation of connections in the game.

In the test with 00:28:42, 00:28:50 and 00:28:55 related respectively 323/347, 159/181 and
283/305 recognized components preserved by NPC. Morph remained unrelated: 0/16, 0/14 and 0/14;
there were no tracking errors or proxy queries. Previous samples did not identify all
deficiencies and did not confirm that they were heads.

## 16. Official REDGraph and further direction

Historical decision; the requirement for a non-modified host was replaced by a common build
described in section 11 and section redgraph-integration.md.

REDGraph remains an external, unmodified dependencies. The user rejected maintaining his own
host build; we develop our own solutions in `mod/`. The experimental capacity patch,
application script, host build, his files from the package and generated artifacts of this
variant are removed. The original source of the dependency has been restored. The official
REDGraph 0.6.0 is installed separately.

Confirmed overflow of 4096 proxy in the log with 01:42:53 remains a limitation of the current
diagnosis. Our subscription includes all the networks supported by the API, not only
candidates after the F8. Skipped entries are not replenished after the space has been
released. Reading connections cannot therefore be used to automatically reject NPC. Reducing
the NPC list after the HR filter does not remove previously created host shortages.

The current frame filter, overlay and diagnostics of connections remain in our mod. No
curtain test, id mask or new morph path has been implemented. Further way of testing
visibility has been agreed in the 17 section, without the assumption that the global REDGraph
proxy register is complete and without modification of host.

## 17. Accepted own GPU visibility test

### Method of implementation

The user accepted a separate GPU pass that creates the NPC badge mask, implemented in our
mod. Official REDGraph provides the device and the pass execution point; its mesh proxy
register is not a source of truth about geometry or completeness of data. We do not modify the
host.

1. Request handling shall forward the candidates after the current frame filter.
2. The self-integration of the renderer assigns geometry and drawing instances to a specific
   NPC; a common net resource is not enough to determine the owner.
3. For one frame we play the geometry of candidates in a separate ID mask, in relation to the
   finished depth of the opaque stage. We do not save to the engine depth or RGB. Current
   deformation, proper view, viewport and maintenance of cutting tests are required.
4. After the GPU is completed, we read the number of visible samples of individual IDs. The
   result refers to the same frame as geometry and depth.

`visible` is the positive number of confirmed visible samples. `occluded` is only allowed
after checking the complete required geometry of a given frame without visible samples. No
attribution, material, geometry or sync proof means `unknown`; such NPC remains preserved. The
minimum threshold of visibility will be determined later. The first range concerns direct
visibility against opaque obstacles; glass, hair, cut-outs and reflections require separate
validation. We do not approximate the shape of the bounding box itself.

### Files and Dependencies

The agreed files are `mod/src/npc_visibility.cpp`, `mod/src/npc_visibility.hpp` and
`mod/shaders/npc_visibility.hlsl`. They will be created with real implementation, without
empty modules or a shader to spare. Existing collectors and request handling transmit data,
CMake compiles a shader by DXC, and the VS project shows new sources.

### State of diagnosis, before implementation

Sources and local EXE 2.5 found the drawing point of the
`CRenderGeometryBatcher::DrawMeshInstances` grid batch, calling
`GpuApi::DrawIndexedPrimitive`. This does not yet confirm the ABI of the entire integration or
mapping of instances into the NPC. One call may include multiple instances. On this basis, the
hook has not been implemented, we do not guess the owners by a similar position and we do not
consider the identical resource to the identical entity.

The documentation of the REDGraph graph concerns the older version of the game. To select a
specific depth resource and execution location, you need capture graph from the target
configuration 2.5. The official option `[Diagnostics] RenderGraphDump = true` saves in
`red4ext/plugins/REDGraph/render-graph/` a list of nodes,shaders and resources
(`graph-NNN.txt`, `graph-NNN-shaders.txt`, `graph-NNN-resources.txt`).

### Analysis of transmitted capture graph 2.5

We have analyzed 16 files from the user installation, from the
`red4ext/plugins/REDGraph/render-graph/` directory. We do not copy captures diagnostics to the
repository. `graph-000` contains 13 nodes; `graph-001` has 91, and `graph-002` and `graph-003`
after 90. The last twoshader lists include 300 frames. For `graph-003`, the actual execution
confirms RT, without Path Trag. The nodes numbers are local for capture, they are not
permanent API identifiers.

Confirmed resource requests in `graph-002` and `graph-003`:

- `0x61f178d4` is saved by `DepthPrepass`, stages of GBuffer and `Hair_Opaque`, and then by
  `SetRenderTargetsMain` in `Skin_Post_and_Forward_Opaque`. It is a candidate for the depth of
  stage geometry.
- `PostGBufferOverrides / CRenderNode_ModifyDepth` declares reading of `0x61f178d4` and
  writing of **other** resource, `0xdebf0c27`. The second resource is later read, among
  others, by SSS and fog. The official example of REDGraph `selftest/flow_probe.cpp` uses
  `0xdebf0c27` as depth with DSV read-only; this does not prove the equivalence of both
  resources in our test.
- Both resources are declared in `DeclareCommonResourceAllocs`. In captures 002/003 their
  descriptors are the size of 1485 × 835; the engine format codes are `0x19` and `0x1b`
  respectively. These are not the values of `DXGI_FORMAT`. We do not assume the final
  resolution of RGB or the fulfillment of the native profile.

The point for further verification is the end of the `Skin_Post_and_Forward_Opaque` group,
before `HologramDepth_and_Distortion` and `Transparents`: it takes into account subsequent
declarations of depth recording, which does not include the end of `DepthPrepass` or GBuffer.
Capture confirms the dependency of the 53 groups → 54 in the 002/003 graphs and later users of
the resource. This selection of the integration point candidate, not yet proof of the correct
view, the Z convention or the finished depth of all final image elements. There is also a
later `Forward_NoTXAA` with the `0x61f178d4` writing statements; the scope of its geometry
needs to be taken into account for validation.

Before use, check the actual `ID3D12Resource::GetDesc`, view, depth convention and action
`ModifyDepth`; the recording declaration itself does not confirm that there has been a pixel
recording in each frame. The pass must declare the reading in RenderFlow and use the pass of
host states. We do not transfer the resource indicator between frames. Capture shaders shows
PSO and stages of execution, not the owners of the instance, nor the completeness of the
geometry of a specific NPC. It is still necessary to confirm the assignment of the instance to
the NPC, the current deformation and the preservation of materials before the mask is built.

### Custom Geometry Record Link to NPC — Static Recognition

The analysis was performed on the local EXE 2.5, SHA-256
`D36E74C47592E9C656AE250078CB40B2BE63C782AF5BFBEFF2280D43E653FAB4`, by reading the disassemble
of `dumpbin`. The following addresses are the RVA of this file, without the module database
and without any guarantee of compliance with any other update of the game. They are not
ready-to-use hook signatures. Sources of SDK and REDGraph were read as reference material; no
dependencies, EXE or installation of the game were changed.

A path based on the identity of the object, independent of the REDGraph proxy register, was
found:

1. In the SDK, the components `entSkinnedMeshComponent` and
   `entMorphTargetSkinnedMeshComponent` have `SharedPtr<IRenderProxy>` under offsets `0x1e0`
   and `0x1e8` respectively. This is the link point of the NPC component with a specific
   proxy, also for morph. It does not mean safe reading of this field at the same time as
   changing appearance. The usual `entMeshComponent` is not in the current header of the open
   proxy field.
2. `CollectElements` (`0x330320`) and `CollectChunkWithMaterial` (`0x3313bc`) work on a
   specific proxy. In the second function, the path at `0x331d47` reads `proxy + 0x98`, and
   `0x331d5a` limits the `0x3ffff` mask index and places it in the second word of the geometry
   record. The records recorded in the list have by 16 bytes. It is a renderer index, not an
   NPC identifier or visibility proof.
3. The record handling code in several independent functions recovers the proxy the same way:
   `index = uint32(record.word1) & 0x3ffff`, then reads the first word of the entry under
   `renderData + 0x270248 + 24 * index` and masks it by `0x00ffffffffffffff`. This can be
   seen, among others, at `0x49bf58`, `0x49c38f`, `0x49cad5` and `0xc36128`. The read
   indicator goes to the functions operating on transformation and custom data proxy. This
   confirms the meaning of the entry; we do not base the link on a position similarity or a
   grid resource.
4. The drawing preparation loop at `0x334fdc` reads the same index, and at `0x334fff`
   calculates the address of 24-byte entry. It saves it to `batch + 0x50`. At `0x335050`
   separately decodes the scope of the instance transformation. The engine thus retains
   information about the owner at the record processing stage, before the final GPU call.

**Do not assign the entire final draw to `batch + 0x50`.** This entry can change when building
a batch. The `0x335544` function reads the number of instances from the 18–32 bits and adds
the data to the existing batch buffers (e.g. `+0x0c` and `+0x1c` counters). The usual path
copies transformations by 48 bytes. There are separate variants and drawing performed by
`0x3335d8`; we do not assume one format of all instances. A common batch does not prove a
common NPC.

Executive proposal: Self integration should register the owner of **each added range of
instances** before the record is merged with others. The string takes the form of: geometry
record → renderer entry → specific proxy → our NPC identifier. Own metadata of ranges should
be linked to a specific batch, frame and view, taking into account the flush and buffer
change. The `DrawIndexedInstanced` itself and public callback draw REDGraph is not enough to
recreate all owners after the merge.

Before implementation, they remain to confirm: full ABI selected points, range of variants of
skinned/morph and the usual components, consistent reading of component-proxy connections and
the life time of entries. The Mutex of our NPC registry does not synchronize the replacement
of `SharedPtr` by the engine; the SEH itself or increasing the refcount after unsecured
reading does not solve this problem. The index and raw address are not a lasting identity:
re-use of wpisu/proxy must invalidate the old connection. Also, check the collaboration of
integration points with the detours installed by the official REDGraph.

The recognition confirms the actual record–proxy binding path including EXE, but is not yet
proven in the game mapping every GPU instance. The implementation must first verify these
links and ranges; it cannot prematurely reject the NPC or declare the ready-made visibility
mask.

### Historical build 0.1.1 — observer removed in 0.2.0

The following description documents the previous experiment. It is not an instruction for
testing the current build. Sources, recording of hooks and observer artifacts have been
replaced with the capture of RGB/depth from the 19 section.

Added `mod/src/npc_visibility.cpp` and `.hpp`, visible in the VS design and compiled by CMake.
Mod installs its own `0x3335d8` and `0x335544` detectors, after checking the marker PE time,
image size and the first 20 bytes of both functions. Incompatibility or refusal of
installation disables the observer, with the message in the log. Do not install the
kolekcji/proxy hooks REDGraph and does not modify its sources or DLL. The original features of
the game are always called.

After F8 candidates provide component addresses and observed proxy addresses skinned/morph. We
do not copy the unsecured `SharedPtr` and do not perform AddRef on a raw indicator. For three
seconds, the observer reads the current record and entry indicated by `batch + 0x50`; he
checks the compliance of the record index with the proxy index. He counts the records of both
paths and coded instances for matching addresses. He does not store the batch buffers. The
memory readings in the callback are shielded by the SEH, the C++ errors do not come out. No
entry is proof of the cover. There is no limit to the global number of proxy hosts; the map
contains only the addresses of the candidate components.

This is **monitoring of address links**, an uncompleted mapping of GPU instances: the
komponentu/proxy address can be reused and the F8 does not freeze the appearance. There is no
confirmed life time, frame, view, ranges after flush, assigning normal `entMeshComponent` or
recreating material/deformation. None of the counters of this observer authorize `visible` or
`occluded`. The cover filter and the ID mask remain unimplemented; no empty shader has been
added.

The F8 cleans the cover and explains the lack of visibility result in the log. The existing
rendering mechanism remains to connect real results; on this build, the lack of frames does
not mean the lack of visible NPCs. The current frustum filter and diagnostics of the REDGraph
connections remain for comparison, according to the principle of preserving them until a
working successor is provided.

Verification in the game of this build: load the scene with NPC, press F8, wait at least three
seconds and read `Native instance sample` and `Native instance observation` in the plugin log.
The first condition of continuation is confirmation of `installed=true`, records and matching
proxy without failure. Large `unreadable_records` or lack of matching require checking ABI and
record format; then we do not consider integration to be confirmed. Attempts to change
appearance/streaming require further solution of life time before filtering.

At this stage, the approved architecture was saved and limitations were recognized. The mask,
the reading of GPU meters and the filtering of the veil are not implemented. A build
suggesting the availability of these features has not been prepared.

## 18. Open issues

The list does not introduce new decisions. We discuss individual issues in turn.

- Confirm the build of the game installed, the RED4ext loader version and the compatibility of
  the installed host REDGraph. The API revision defines the 11 section.
- Qualifying NPC, world pools with a pose and a frustum filter after verifying the diagnostics
  of the camera and reference frames.
- Completeness of NPC grid connections (especially of heads), assignment of pixels to NPC,
  selection of stage depth and visibility rule including partial veil.
- Reading points for components and pose, their lifetime and the handling of ragdoll.
- The synchronisation proof criterion and its assessment for partial NPC data.
- Right rendering view, camera, RGB pass without HUD and geometry conventions.
- Validating GPU readbacks and formats from the 19 section; target conversion RGB to PNG.
- Stage stabilization mechanism and range of stopped updates.
- Detailed diagnostic capture without confirmed synchronisation.
- An accurate metadata and file contract, a time convention in names and a way to generate
  identifiers without overwriting data.
- Validation of the work record and cleaning after failure from the 19 section.
- Receiving shortcuts, series and late rendering messages in an active gameplay. Interface and
  default values describe sections 2 and 8.
- Interfaces between files, header location and the intended way of distribution of plugin.
  The manual installation of the first stage is described in the 11 section.
- Verification procedures and measurable acceptance criteria. We do not add automatic tests
  without discussing their specific purpose.

## 19. Capture of two pairs RGB/depth — build 0.3.0

### Performance and sync limits

The F8 orders one capture. Further pressing during active reading or writing is rejected.
You do not need to hit a specific frame input. Your own callback `before
CRenderNode_SetStreamlineConstants` takes the first view of 0, in which the resources of the
first pair are available. It is a candidate for the main view; visual compatibility with the
gameplay and the absence of HUD must be confirmed on the files.

In user graphics 002/003 for the game 2.5 is a member of the m2 group `TXAA_Blurs`, before
`ApplyDLSS`, `ApplyFSR2`, `ApplyFSR3`, `ApplyXESS` and `ApplyTXAA`. The group `DoF_MotionBlur`
follows later. `ApplyDLSS` declares reading both selected resources: `0x3d7e6258` and
`0x61f178d4`. Therefore, we copy this pair even before preparing the parameters Streamline and
later using the UPS. The older point before DrawHUD with 0.2.0 has been replaced; we do not
keep the falback to the late image. No new point or resource ends the request error.

The second callback, before `CRenderNode_PrepareFeedbackSSRBuffer_PostAA`, runs in the next
group `DoF_MotionBlur`, before DepthOfFieldSeparable/CombinedBlurs. Copys the `0x3d7e6258`
color tag and depth `0x5f3b69e1` with InitUpscaledDepth. ApplyDLSS redirects the color tag to
the upscaler result; we do not retain the indicator before DLSS or temporary hash target.

The second stage must have the same host frame number and view as the first. Moving to the
next frame or no second stage rejects the whole set. We do not record the first pair itself.
The pre_dlss/post_dlss names determine the position relative to the group of upscalers; mod
does not detect active upscaler and does not force the use of DLSS.

The depth of the second pair is **scaled by engine**, created before DLSS. It is not a depth
reconstruction by DLSS. We do not read the active filtering variant or guarantee the
consistency of contours with the temporal colour result. We keep the first pair to compare;
the diagnosis is in the 20 section.

The base rendering of the scene is captured without capturing the presentation and without
additional frames Frame Generation. The DLSS, Frame Generation and motion blur settings remain
intact. You can also leave RT/Path Traceng and Ray Reconstruction; their previous effects may
already be present in color. We do not declare the lack of the entire time history of the
renderer. The color is before tonepping, potentially HDR/preexposed; a simple preview of DDS
may not correspond to the brightness/colouristics of the end screen.

- Color of both stages: RenderFlow `0x3d7e6258`; depth before: `0x61f178d4`, after:
  `0x5f3b69e1`.
- The use of both pairs are declared as READ | KEEP by `node_wrap_use`.
- `flow_transition` switches the texture to COPY_SOURCE through the engine tracker.
- Within each pair, two `CopyTextureRegion`s are recorded in one callback and on one list. Two
  pairs may have different command lists.
- The marker by `CopyBufferRegion` from its own UPLOAD buffer is added to the end of each own
  READBACK GPU buffer. We do not use the Dev host API.
- The CPU thread requires both the Fence host at least `host_frame + 1` and the correct,
  separate markers of all four copies. The N signal precedes the N graph, so the Fence N
  itself is insufficient. We are not waiting for the GPU in the callback rendering.

Metadata in the diagram 3 confirm the common frameThe vision of both stages, the common
callback/listInside each pair and complete four GPU copies. They do not yet declare pixel
compatibility RGB/depth, Z, color space or sync with the pose. Camera and NPC data do not
enter the Bundle. Fields `pipeline` describe the frame domain and points before blur and
tonemapping. `pairs.pre_dlss` i `pairs.post_dlss` describe the stages, resolution, origin of
depth and both textures separately. Jitter projection is not yet read; active viewport remains
`unverified`DDS size is the size of the copied texture, not the declaration of active viewport
or monitor resolution. We do not stop the game. 5 seconds before finishing the reading rejects
the test. Buffers after anulowaniu/timeout go to `retire` host, instead of being released
before performing any delayed GPU commands.

### Formats and limits

We're reading the mip. 0, slice 0 and plan 0 2D texture without MSAA. Stencil is not saved.
`GetCopyableFootprints` defines the actual format and alignment; the employee removes padding
lines. Supported are explicitly the colour formats mentioned RGBA/BGRA 8-bit, RGB10A2 and RGBA
float16/float32, as well as families of depth D16, D24S8, D32 and D32S8. footprint/format
rejects the attempt. Interpretations typeless in DDS are explicitly recorded; values are not
converted.

Each pair requires identical dimensions of RGB/depth; between pairs can vary. Different
resolutions mean error, without scaling or guessing mapping. We allow maximum 16384 to size
and 512 MiB to total for four GPU buffers of capture; these are protective limits of this
readback, not a declaration of maximum game resolution.

### Files, Save and Errors

```text
%LOCALAPPDATA%/CyberpunkVisionDataCollector/captures/<capture_id>/
    pre_dlss/
        rgb.dds
        depth.dds
    post_dlss/
        rgb.dds
        depth.dds
    capture.json
```

The LocalAppData directory is set by Windows Know Folders, without manually configuring the
path in mod. The identifier contains a local date/time and full GUID, such as
`2026-11-08_12-34-56_00000000-0000-0000-0000-000000000000`. RGB stands for a scene color
buffer: DDS can contain four channels and HDR data. The depth convention is marked
`unverified`; we do not treat it as meters.

Your own employee performs mapping of completed buffers, rows and writing copies. Before
saving, check the space for all four images with a spare 1 MiB. Files are created as new, we
check the record and `FlushFileBuffers`. They are created in a reserved folder
`.cvdc-writing-<capture_id>`, with the owner's marker. After all five files are closed, the
name is changed to the final file. `<capture_id>`, without overwriting. The work folder is not
completed; after the error we delete its known files. On startup, the employee cleans up the
identified residues. I recognizes the V2 marker and subdirectories of both pairs and the
broken old V1 records. Before removing it checks the entire content; it does not recursively
removes it. It does not remove unknown content, reparse points or previous completed
captures. In case of failure after publication, the set of data remains valid, even if
the auxiliary one has not yet been removed. `owner.marker`.

`capture.json` includes the identifier, plugin version, frame and host view, intercept point,
fence/znaczniki, hashe resources, DXGI source formats, footprint and DDS, sizes and stride
GPU/CPU. Short status and details are currently in the plugin log. Screen notifications have
not yet been added to not enter a new UI path when you implement readback.

### Code and order breakdown

- `capture.cpp/.hpp`: request, ID, worker, DDS/JSON, save and cleanup.
- `frame_readback.cpp/.hpp`: two callbacks, waiting for the second stage, four copies, common
  control frame and view, fence and markers.
- `render_collector.cpp`: connection of readback registration to REDGraph readiness.
- `plugin.cpp`: start/stop employee, F8 and cancellation at exit from Running.

The VS project shows new files. CMake remains a common build configuration. Removed
`npc_visibility.cpp/.hpp`, the 0.1.1 experiment detoures, its sitting in the NPC collector and
the cancellations in the build. The NPC/kamery collector code is preserved. We do not modify
or package the REDGraph DLL.

### Game check

1. Install build Release as in the 11 section, with the official REDGraph 0.6.0.
2. Leave used while playing DLSS, Frame Generation and motion blur enabled. Load the usual
   gameplay; mod does not switch the graphic profile.
3. Press F8. In the log should appear `RGB/depth capture requested`, then `RGB/depth capture
   saved` and `Capture GPU evidence`. No both textures, unsupported format, different
   dimensions, no fence/znacznik or write error gives an error message instead of an
   incomplete bundle.
4. In JSON check out the 3, `same_host_frame_across_pairs=true`,
   `all_four_gpu_markers_verified=true` and both stages in `pairs`. In the log expect
   `all_four_markers=true` and dimensions of four images. In the directory there are four DDS
   and one JSON. With the existing profile we expect an indicative 1485 × 835 before DLSS and
   2560 × 1440 by DLSS; these are not forced values. In RenderDoc open colors as RGB, depth as
   R with range match. Compare contours of close and distant objects in both pairs, and the
   absence of HUD and motion Bluru. Color remains HDR before tonepping. Maintain strict depth;
   compatibility of dimensions does not prove consistency of contours.
5. Repeat when moving the camera and NPC, then check the F8 hold, re-request while working and
   switch to another application.

No automatic tests have been added. Build and parcel control do not replace the GPU test in
the target game; we are not yet declaring its performance.

8 November 2026 compilation Debug and Release 0.3.0 through the VS project posting to
CMake/Ninja the new build was not tested in the game. No classes, source files, dependencies
or automatic tests were added. Official REDGraph remains unchanged and is not packed. Replaced
ZIP 0.2.2 deleted; user archive VisionDataCollector.zip preserved.

### History of an earlier recording of one pair

8 November 2026 configurations of Debug and Release were built by the versioned Visual Studio
project posting to CMake/Ninja. Exports of `Main`, `Query`, `Supports` and the Release
package: DLL collector and two licenses, without the REDGraph DLL. The compilation objects and
our 0.1.1 experiment have been removed; the unbound `VisionDataCollector.zip` user archive
have not been removed.

The same day, 0.2.1 was prepared: the point before DrawHUD was replaced with the point before
SetStreamlineConstants, and the metadata was updated to the 2 scheme. Debug and Release were
compiled without warning. The 0.2.1 package replaces our 0.2.0 package. No rehearsals have
been made in the game with the active DLSS/Frame Generation.

The first attempt by 8 user on November 2026 on 0.2.1 reached callback, but three F8 requests
ended with `unsupported texture footprint or readback memory limit exceeded`; no capture
was published. A log from the game installation was read and no capture directory was
confirmed.

In 0.2.2, the D32S8 depth format error has been corrected: D3D12 copies the 0 plan as a
float32 in the R32 family, and not 64-bit view layout SRV/D3D11. DDS of this plane is now
`R32_FLOAT`, with 4 bytes per pixel and without stencil. The rule confirms [Microsoft Planar
Depth Stencil
specification](https://microsoft.github.io/DirectX-Specs/d3d/PlanarDepthStencilDDISpec.html).
This does not change depth values or linearize them to meters. The footprint error message
distinguishes RGB/depth and provides DXGI formats, dimensions and actual/expected row
size; the memory limit is a separate error.

After re-trying, completed Bundles 0.2.2
`2026-11-08_14-18-12_A2E1D9E1-F6C5-49B4-B470-4F4B21A14088` were found: both textures have 1485
× 835, color is RGBA float16, and depth is R32_FLOAT. Metadata provide common callback/frame
and confirmation of both markers GPU. File reading and preview have been checked; full
validation of the match remains open.

## 20. Recognize InitUpscaledDepth before deciding on two pairs

8 November 2026 read the local EXE 2.5 and the shader from its original
`staticshader_final.cache`. No mods, games or REDGraph were changed. Temporary files of
isolated shaders were removed after analysis.

- `CRenderNode_InitUpscaledDepth`, RVA `0x22a0df0`, reads `0x61f178d4` and tworzy/zapisuje
  `0x5f3b69e1`. W captures graphics 002/003 target descriptor has 2560 × 1440 and engine
  format 25 (D32FS8).
- It occurs in the `Skin_Post_and_Forward_Opaque` group, **before** `TXAA_Blurs` and
  `ApplyDLSS`. The 003 graph dependencies include the 53 path → 55 → 56 → 57 → 58. This is not
  a depth calculation after the image reconstruction by DLSS.
- Full screen PS Shader `e26a1b0e887a05b9d4e4ca2d831bf2f6` downloads single `Texture2D<float>`
  texture in t0 and saves `SV_Depth`. The code contains two variants selected with a fixed
  buffer flag: direct `TextureLoad` with scaled input coordinates and nine `SampleLevel`
  readings with `[1,2,1; 2,4,2; 1,2,1] / 16` weights. Scale and displacement factors are
  derived from the globalnych/kamery. buffers The flag value was not read during the
  execution; we do not attribute it to the guessed nazwy/opcji.
- It is an enlarged/filtering of the existing depth. It does not reproduce surfaces and
  details that are not in the input, nor does it reproduce temporal reconstruction of the
  color of DLSS. The filter branch can mix depths at the objects' borders.
- Later `Forward_NoTXAA` and `MaterialBasedPostProcess` declare a write to `0x5f3b69e1`; they
  can add geometry. The declaration does not prove that pixels were actually saved in each
  frame. To pair after DLSS, but before motion blur, a version of this resource would be
  needed before late records.
- In `ApplyDLSS` there is also a request of the 7 type for `0x3d7e6258` indicating the full
  resolution goal of `0xb0352274` in the 003 graph. This confirms the need to consider the
  current color resource after performing the upscaler, instead of using the indicator stored
  before it. Temporary target hash is not a constant API.

User's proposal: keep the RGB/depth pair before DLSS and the additional pair after DLSS,
without the motion of the Blur, assigned to the same base frame. In the second pair, the depth
must be described as **enlarged by engine**, with the raw pair preserved for comparison. The
compatibility of resolution is not yet proof of the exact alignment of contours. This
diagnosis preceded the implementation of two pairs in 0.3.0, described in section 19.

## 21. Camera on capture and comparison of projection — build 0.4.0

### Source and sync limits

`engine_block` of the official REDGraph makes available the last copy of the cb12 and the
record counter. It does not specify the frame, view or CBV actually used by drawing. The
callback read does not constitute an independent proof of connection to the image. We do not
add hooks or change the REDGraph to hide this limitation.

Each callback reads a block before recording a copy of the texture and again after recording
it. It retains a full 2512 bytes as 628 floats, both write counters, frame/observation view
and the compatibility of the block between readings. This is stability when recording
commands, not during their later execution on the GPU.

The candidate layout for 2.5: float4 1–4 world-to-view, 9–12 view-to-world, 13–16
view-to-clip, v*M row vectors. We check the matrix finish, afinity of the view matrix, the
residuum of the reverse pair and the invertibility of the projection. We also save the
projection inverse. The infinite values of the raw block are marked with null in JSON. We do
not recognise the correct algebra as proof of the main camera.

`capture.json` uses schema 4. Each `pairs.*.camera` contains the fields described
above, `candidate_layout_usable`, `stable_during_copy_recording`, and explicit
`engine_frame_view_binding_proven=false`. A missing or unstable camera sample
disables camera comparison for the attempt while preserving a valid RGB/depth
capture.

Table `axis_projection_samples` gives z/w and x/w, y/w for view axis points at distances 0.1,
1, 10, 100 and 1000 for view units, with direction Z selected from the matrix factor
determining the clip.w. These are projection attempts, not determined near/far nor distances
in metres. They allow you to measure depth direction and projection model.

### Checking on two images

After completed recording, the employee retains a rare cloud of world points from the 96 × 54
grid of native depth samples. Uses pixel centers, inverse projection and view-to-world. Skips
non-open values (0,1). This is the maximum of 5184 points, without storing previous full
images.

The next time you capture the same points of the world are projected with a new camera to the
current image before DLSS. Their z/w is compared with the new depth of the scene in the
nearest pixel. Metrics are abs(z/w - troth)/max(abs(trepth), 1e-8. We save the number of
points, the median and the percentile of the 95 relative error; no compared points gives null
in JSON. We do not use the count per metre.

Additional `camera_check.dds` contains a copy of the current RGB before DLSS with 2 points × 2
pixels: green for difference up to 1% raw depth, purple for larger. The threshold 1% is
explicitWith the parameter of this visualization, the uncalibrated tolerance of the visibility
filter. The comparison does not yet have the support of jitteru/subpikselowej reconstruction,
eclusion or movement of objects. These phenomena also give discrepancies. A static wall with a
low depth variation can accidentally fit into the wrong camera; you should use a scene with
objects at different distances and move the camera.

The first correct attempt after running the game establishes a reference and there is no
comparison image. We compare always with the previous completed capture with the usable
camera stored in `previous_capture_id`. All four original DDS remain without the applied
markers. Additional image supports the currently used RGBA16_FLOAT; numerical depth comparison
requires R32_FLOAT. Other formats are still stored normally, without a guessed diagnostic
conversion.

### Files and sample procedure

- `render_collector.cpp/.hpp`: camera reading, validation and projekcja/odwrotna projection.
- `frame_readback.cpp/.hpp`: before or after observation of each pair, transfer to the employee.
- `capture.cpp`: JSON 4, previous cloud, comparison and optional camera_check.dds.
- `plugin.cpp`: Standby message; CMake: 0.4.0 version.

No new source, class or dependencies are created. Additional DDS is included in the location
and atomic recording check. Cleanup recognizes it in the directory of the unfinished
capture; old completed data remains intact. Once the package has been prepared, the
replaced ZIP has been removed. 0.3.0.

1. Install 0.4.0, retaining the official REDGraph and the graphical effects used.
2. Select a stationary environment with edges and surfaces at different distances, with a
   small number of moving NPC/pojazds. Make F8, wait for the record.
3. Make another F8 without moving the camera — base control. Then rotate the camera
   moderately, maintaining a shared part of the scene, and make the third F8. Optionally
   repeat after a slight displacement of the character.
4. Open camera_check.dds from the second and third captures in RenderDoc as RGB. Points
   on unchanged, jointly visible surfaces should mostly remain green. Edges, new unveilings
   and moving objects may be purple. A single major error after the rotation suggests a
   camera/projection problem.
5. Send the log from `Camera capture check` and capture.json from these tests. Meters,
   matrices, projection table and metrics will allow you to distinguish an absent or unstable camera block from
   the block, change the projection and incorrect mapping. We do not consider the green image
   itself as proof of synchronization of all NPC data.

The verification of this stage includes the compilation of Debug/Release and the control of
the package. No automatic tests were added. Attempts in the target game were not made on the
agent's side.

## 22. Repair of capture rejection — build 0.4.1

In the session log from 8 November 2026 at 19:59, four F8 requests were accepted
and then rejected by the frame/view check. The installed DLL hash matched 0.4.0.
Keyboard input and disk writing had proceeded normally. The existing diagnostic
could not identify whether the change was detected at the post callback or only
at the next pre callback.

The second copy is no longer a wrapper before PrepareFeedbackSSRBuffer_PostAA in a separate
group DoF_MotionBlur. It replaces its own `CVDC_PostUpscalingCapture` knot inserted by the
official node_register after `CRenderNode_ApplyTXAA`, the last upscaler in TXAA_Blurs. Both
copies are therefore in one group. The declarations by READ | KEEP of the second stage are
implemented by node_use in its own node, except for the tag redirection in the Execute engine.

There is a requirement of the same host_frame and the view. There is control of the identical
command list and the recording thread; we do not allow adjacent frames. The sequence error now
gives the stage (post or next pre), both frames numbers and views. JSON 4 contains
same_command_list_across_pairs and same_recording_thread_across_pairs. The second pair stage
is `after CRenderNode_ApplyTXAA in TXAA_Blurs`. These arrangements replace the location of the
second copy described in section 19; the file format and the diagnostics of the camera from
section 21 remain unchanged.

Existing changes frame_readback.cpp/.hpp, capture.cpp, communication plugin.cppversion CMake
and documentation. No official change was made REDGraph or the installation of the game. After
the construction and control of the package, the replaced ZIP was removed 0.4.0Verification:
compilation Debug/Release and export/package control. Repair requires confirmation in the
game; Agent did not runtime attempt. First one F8 is enough and confirmation RGB/depth Capture
saved. Then you can try three camera captures.

## 23. Amendment to the deep diagnostic convention of the camera — build 0.4.2

The user attempts with 20:20:44, 20:20:48 and 20:20:55 confirmed the pair recording, but the
comparison of 0.4.1 had 0 compatible points, both without rotation and after. The reason was
the error of our reconstruction: the matrix cb12 13–16 has a depth growing in the direction of
the far plane, and the depth buffer uses the reverse Z. The stable camera block and the
algebraically correct inverse do not detect such error.

We keep the original view_to_clip. For unprojection and reprojection of depth, we use the
separate depth_view_to_clip: clip.z = original clip.w - original clip.z. We only reverse this
matrix. The conversion requires a recognized perspective layout 2.5 (clip.w = view.z, positive
Z factor, negative word near); another layout is not automatically converted. We do not change
the saved depth texture, the 1% threshold or the sampling method.

Offline calculations have been played directly with the delivered DDS and JSON. For pair
20:20:44 → 20:20:48 improved projection gives 4722 compared points, 94.24% at the threshold of
1% and the median relative error around 0.000486 (0.0486%). For 20:20:48 → 20:20:55: 4111
points, 93.36% and median around 0.000496. The old variant gives 0% compatibility in both
cases. The calculation used the matrix stored in JSON; remaining errors include movement,
edges, unveiling and unconfirmed assignment of bloku/jitteru. The result confirms the
convention on this sample, is not fully evidence of camera synchronization with the GPU.

The JSON 5 diagram adds depth_view_to_clip, depth_clip_to_view and explicit model description.
view_to_clip still contains original coefficients. The axis sample table now uses a
depth-compatible projection. The NPC or REDGraph filter has not been changed. The change
applies to existing render_collector.cpp/.hpp, capture.cpp and the CMake version. The
documentation has been updated; the replaced 0.4.1 package has been removed after the creation
of the new one. The user data has been left unchanged; we do not maintain the analysis script.

Verification: calculation on saved data and compilation of Debug and Release. No automatic
tests were added. New DLL was not launched in the game. A repeat attempt: the same layout of
the two F8s without motion and the third after the camera has turned. On common static
surfaces we expect the advantage of green points; individual purple points do not
automatically mean the camera error.

## 24. The result of the 0.4.2 camera check — the basis for the visibility prototype

8 November 2026 tested the latest 20:27:07 session log and 20:28:47, 20:28:52 and 20:29:00
sets. All three requests were saved without errors. The first set correctly set the reference,
without comparison image. Other results were recalculated offline with raw DDS and JSON
matrix:

| Comparison | Compared points | Difference to 1% | Median relative error |
| --- | ---: | ---: | ---: |
| 20:28:47 → 20:28:52, without deliberate rotation | 4797 | 4305 (89.74%) | 0.0359% |
| 20:28:52 → 20:29:00, rotation around 6.68° | 4162 | 3597 (86.42%) | approximately 0.0516% |

The numbers of compatible points agree with the log and metadata. The difference in the end
digits of mediany/percentyla when the calculation is repeated is due to rounding and sampling
of pixel limits; it does not change the application. The threshold of 1% has not been changed.

In the vicinity of 3 × 3 the difference in depth greater than 1% the current value has 466/492
the incompatible samples in the first comparison and 527/565 in the second. After excluding
such areas the compatibility is 99.18% and 98.52% respectively. For the neighbourhood of 9 × 9
the variable areas include 491/492 and 564/565 the discrepancy. This is not a description of
the location of the errors, it is not evidence that each of them comes exclusively from jitter
or from the property boundary. P95 error remains high: approximately 14.8% and 20.4%ZZ. We do
not raise global tolerance of the filter to hide this tail of the distribution.

Verified headers and payload lengths of all 12 DDS: Before DLSS 1485 × 835, after DLSS 2560 ×
1440colour RGBA16_FLOAT, depth R32_FLOATThe depth values are finished; zeros remain excluded
from the comparison. Each set has four confirmed markers and completed Fence N+1, common
command list, thread, view and frame both stages. The cb12 block is stable when recording each
pair and identical between stages; the counter changes between captures. The reverse matrix
residuum is from around 2.23e-5 ed 7.09e-5The user confirmed the advantage of green points in
the preview.

Rating: kamery/projekcji compatibility with native depth is sufficient to start the NPC cover
filter prototype in the proven 2.5 profile. This is not a full calibration of the NPC subpixel
or proof of NPC pose synchronization. We do not change the engine_frame_view_binding_proven to
true: API hosta still does not provide the block identifier actually configured by drawing. In
the filter it is necessary to determine separately the NPC geometry samples, their time of
collection and the state uncertain at edges, lack of depth and data incompatibility.
ramki/bounds itself does not confirm the visibility of the NPC specific pixel.

This stage included analysis of user data and recording of results in documentation. No code,
tolerance, build or REDGraph were changed. No agent-side game was launched and no analysis
files or automated tests were added.

## 25. Performance of an instance mask with original drawings — recognition

The user chose the direction of the mask of actually visible NPC pixels, instead of treating
the bounces as a final proof of visibility. This stage is an analysis of possibilities; it
does not mean ready integration or new build. The headers and implementation of the attached,
official REDGraph 0.6.0 were tested.

### Which is confirmed.

- rg_host.h: draw_subscribe transmits rg_draw_info (type of drawing, numbers, base_vertex,
  start_instance). There is no NPC, proxy, component identifier, or inventory of the owners of
  the instance of bitten drawing.
- draw_companion_register/request and src/core/passes.cpp: the host can record the same
  drawing, with the same direct/indirect arguments and preserved root arguments, buffers and
  other stages of the original PSO. This is the way to reuse the deformity of the game without
  self-playing skinning.
- The Companion also inherits the target render and the state of the game. Just setting the
  format in rg_pso_state does not create or mount a separate mask goal. pass_after_draw gives
  access to the list, but the host does not automatically play the target render, viewports,
  scissors and VB/IB. The own belt must have complete control and playback of this condition
  or use a separate, securely declared UAV output.
- The conversion of PS to permanent color does not retain the discard/alpha test of the
  original material. Maintaining the original VS is not enough to match the hair mask, cut out
  clothes, dissolv and transparency. It is necessary to maintain the correct material logic
  and explicit definition of partially transparent pixels.
- The replay performed immediately after the NPC does not yet know all the later obscure
  surfaces. The result must be settled in relation to the final depth of the proper stage, not
  only the condition of the troth at the time of the first draw.

### Missing Connection

The full path must take the form: NPC → component → proxy → each instance of a particular draw
→ geometry after deformation → material coverage → depth final test → mask ID. Shader
identity, mesh, material or start_instance does not replace the global NPC ID. Common draw may
include several characters. The conclusions of the 17 section remain up-to-date: batch +0x50
is not the owner of the entire draw. Public API does not provide the missing schedule. A
confirmed GPU of the instance key that can already be linked to our NPC ID.

Conclusion: The official API confirms the possibility to repeat drawing, but not complete NPC
mask. Self integration on the mod side is required, which will determine the owner of each
instance and maintain the link by batching/flush. We do not renew the former address observer
as an allegedly ready-to-use solution. Full ABI, lifetime and transfer of the owner to the
shader are still not confirmed.

### Considerable RT alternative

mesh_proxy_bvh_desc provides a final description of RT instances for the tracked proxy: frame,
InstanceID, transformation and GPU BLAS address. Own TLAS over such BLAS and RayQuery could
bypass rasterizing batching and use the game RT geometry. However, this is not a complete
solution:

- mesh_proxy_subscribe explicitly does not report, among others, morph heads and distant
  crowd; the implementation register has 4096 slots. It is only on F8 that NPC will not
  recover the proxy previously omitted by subscription;
- the description of the BLAS is the last description, not guaranteeing the actuality and
  readiness of the construction in relation to our frame; the strict GPU address does not give
  us the ownership of his memory;
- geometria/LOD/materiaRT do not have to agree with rasterized RGB, but simple RayQuery does
  not play original any-hit/alpha game shaders.

Therefore, we do not consider the RT variant to be ready to replace or full RGB mask. BVH
hooks were not enabled, swap/hide was not performed and host was not changed.

### Condition for transition to implementation

Before declaring the finished way, you need a confirmed draw instance path → NPC and a
strategy to preserve the coverage of the original material. The first vertical piece must give
a mask of one NPC, with another character using the same grid as separation control, animation
and stage blinding. It is not enough to counter addresses or mask all skinned meshes. At this
stage, no new implementation files were agreed and no Shader, empty module, dependence or
build suggesting ready functionality were added.

## 26. Versioned host and one package — 0.5.0

Maintenance of sources and changes of its own were accepted REDGraph of this repository.
Current scope implements structure, common CMake, two VS projects, CPack ZIP, manifest and
handshake versions. Changes to host cvdc.1 concern the origin of build, log and identification
contract; do not implement masks or new renderer hooks. Details of differences and updates are
in redgraph-integration.mdReplaced header download redgraph_sdk local snapshot and removed old
checkout/subbuild/build Dependency. Previous own ZIP 0.4.2 replaced by a package 0.5.0The
installation of the game or user capture has not been changed.

## 27. Scopes of instances and NPC ID — 0.6.0 / cvdc.2

The first stage of mapping with actual draws has been implemented. The recording includes
ranges added to both types of batch buffers, their owners and control of the flush, frame,
generation and number of instances. It does not attribute the entire piece to the last proxy.
A separate register of skinned owners makes the stage independent of the limit of 4096 proxy.

The ABI points, files, JSON format 7, uncertainty flags and the trial procedure are described
by [redgraph-integration.md](redgraph-integration.md), the instance owners section. The new
addresses and signatures 2.5 belong to engine_250.hpp; the engine_231.hpp upstream remains
unaltered. The integration revision to cvdc.2, instance_owner_api_version to 1,
mask_api_version remains 0 has been raised.

The verification includes the disassemble of the local EXE and its call sites, the compilation
of Debug/Release and the control of the common package. No automatic tests have been added. No
DLL tests were done in the game on the agent side. The correct mapping of the two NPCs and
behaviours during animation and streaming remains to be confirmed. Once the new package has been
created, the ZIP ZIP 0.5.0 has been removed.

## 28. First instance mapping attempt — 0.6.0 score

Session Logs 8 November 2026 22:20:40 and three sets 22:25:13/18/21 confirm the establishment
of five hooks, no error of the owner API and write 99/113/101 NPC ranges. Each sample
recognizes the same ID 499, 501, 511The same grid is found for two different NPCs, with
separate attribution. No two different NPCs were observed in a single drink; this variant
still requires confirmation. The number of IDs is not the number of characters visible in RGB.
The first skinned mapping was considered to be active in this session and sufficient as the
basis for the test mask. Full mask, morph heads, crowds and behaviour on streaming are not
confirmed. The details of numbers and limitations are recorded in
[redgraph-integration.md](redgraph-integration.md)This stage is an analysis of the user's logs
and data, without changing the code and build.


## 29. One NPC mask test — 0.7.0 / cvdc.3

The user has approved the replay of the actual geometry of the selected NPC for verified
opaque, to its own buffers, with comparison with native depths. We select the NPC closest to
the center of projection of the bounces; the bounces do not determine the mask. The
`npc_mask.dds` (R32_UINT, 0/1) goes next to existing pairs of RGB/depth, from the same frame.
The mask has a resolution of `pre_dlss/`, without resampling after DLSS. In JSON `npc_mask` we
save the NPC ID, the number of draws/pixels and the omissions of materials from shader/mesh
hash and cause; the material names are not guessed.

`coverage_complete=false` and `ground_truth_validated=false`: hairless, alpha-test/dissolve,
unknown shaders and unmapped heads/crowd. The change is not yet a filter for all NPCs. Game
state changes are restored after drawing, and sync errors or resources reject all
capture.

The exact files, PSO goals, depth tolerance, limits and comparison instructions are stored in
[REDGraph integration](redgraph-integration.md#test-mask-of-one-npc--collector-070--cvdc3).
The attempt in the game of this release has not yet been made.


## 30. Repair sync and mask after DLSS — 0.8.0 / cvdc.4

The user approved the mask for the pair after DLSS, with depth control, while maintaining the
native original. This stage replaces the way the mask from the 29 section is closed and saved.

- GPU: clear -> accepted drags -> snapshot after ApplyTXAA. The order follows the actual edges
  of the submission type 1 in the current frame graph; not from CPU time.
- Resources are created before the target full frame. Parallel recording of the CPU list does
  not cut off the drawings that precede snapshot on the GPU.
- Files: pre_dlss/npc_mask.dds and post_dlss/npc_mask.dds, R32_UINT 0/1.
- The mapping is pointed, consistent with the proven branch of InitUpscaledDepth, and each
  positive pixel passes the control of the intercepted post depth.
- JSON 9 describes graph, synchronization, both masks, depth compatibility and omission. We do
  not mark the result as accurate DLSS segmentation or full ground truth.
- Materials and one person remain in the current, partial range.

Detailed files, proof of Shader reading and previous captures, the 2 API contract,
limitations and trial in the game are in [REDGraph
integration](redgraph-integration.md#synchronization-of-gpu-and-mask-after-dlss--080--cvdc4).


## 31. Original shaders and alpha-test — 0.9.0 / cvdc.5

The user has approved the behavior of the original VS/PS in the course of his own depth
buffer, without RTV. This replaces the PS and a separate color mask buffer. We keep the disc
and shader depth, and guide the label from our own depth after comparison with the stage.

Verified PS and VS have been expanded, including metal variants, stickers and solid hair.
Shaders with UAV records, unverified, extorting early depth, and blending materials are not
played. Their omissions remain explicit. Still one NPC; no full morph/crowd and rules for
covering translucency.

Readback covers five images and five markers. Mask API 3 and JSON 10 describe the original PS,
no color targets, and ranges with discard/SV_Depth. Removed fixed Shader, RTV masks and
related elements of CMake. No runtime compiler added. The depth-only mechanism checked once on
WARP; full validation in the game remains open. Details in [REDGraph
integration](redgraph-integration.md#original-shaders-and-depth-only--090--cvdc5).


## 32. All persons and instances mask — 0.10.0 / cvdc.6

The user approved collecting every frustum candidate, including uncertain ones.
Each candidate has a separate depth layer. Compute resolve assigns R32_UINT labels
1..N based on agreement with scene depth and leaves ambiguous ownership unresolved.
Visible IDs come from positive pixels in the post-DLSS mask. An NPC can remain
visible under partial occlusion. Material coverage is partial, and missing pixels
can also reflect missing geometry or materials.

There are two masks left, five GPU readbacks and a submission order certificate. JSON 11 adds
etykiety/ID, the number of pixels and the exact PSO states of omissions to identify the hair
restriction. We do not present this as a hair repair. The actual CS test on WARP has passed;
the verification in the game is open. Details in [REDGraph
integration](redgraph-integration.md#masks-of-all-candidates--0100--cvdc6).


## 33. Hair: original shaders and stencil — 0.11.0 / cvdc.7

For two PS hair_gbuffer_velbuff_solid we allow EQUAL on the stencil only with the preservation
of the original data stencil and no changes to this buffer. We do not replace EQUAL by ALWAYS.
Our own depth layers are D32S8; before repeating the draw we copy the original stencil to the
NPC layer. The original StencilRef, read mask, discard and shader depth remain active. We do
not modify the game buffers or shaders; blending and UAV records are omitted.

The condition for replay is known DSV descriptor and the state of its stencil plane from
observed barriers on the same command list. Unknown data is revealed in omissions, without the
default resource state. Source status is accurately restored. 512 MiB after doubling the size
of the layers to 8 B/px. JSON 12 and API mask 5 add stencil_copied_ranges; log has
stencil_copiedFile range: instance_mask.cpp, include/rg_host.h, capture.cpp, manifesto,
version CMake and documentation; without new designs or ongoing tests. Details and test
criteria in the game describes the hair section in integration REDGraph.


## 34. Repair of hooks descriptors — 0.11.1 / cvdc.8

0.11.0 caused crash at the start of the game by omitting CreateSampler in the layout of the
ID3D12Device methods. The correct slots: CreateDepthStencilView=21, CreateSampler=22,
CopyDescriptors=23, CopyDescriptorsSimple=24. Installation and unwinding of hooks leave the
sampler intact. The rules of masking and the contract of API 5 do not change; the change of
host identity to cvdc.8 forces the installation of a compatible DLL pair.

The layout was confirmed with Windows SDK and the actual hook connection was checked on WARP
and local GPU, including the creation of samplers, copies of descriptors DSV/samplerand
odpinaniem/ponownym assuming. This does not replace the game start attempt and F8. An earlier
attempt to copy stencil did not check the hook installation.


## 35. Static rigs and associations of visible NPCs — 0.12.0

Accepted range: inventory of candidate components and static rig definitions, without reading
the current animated pose. After reading the mask, we keep egcs[] only for targets with
postPixels>0, according to the current visual rule. Each entry has npc_id, mask_label and
pixel counters of both masks. We retain NPC also in the absence of rigs. No visible people
means egcs=[], without the rigs directory.

The link shall be direct: npc_id -> components[] -> rig_id / rig_refComponents have a local
index for NPC/przechwycenia, CRUID (hex), name and class (CName hash, text or null with
status), enabled, kind and rig_status. We do not yet resolve the dependence of skinning
bindings. Skinned mesh does not receive a fictional indication on root; such lack has explicit
status. Ref<animRig> is read with entAnimatedComponent and its derivatives classes, also for
extra rigs. We do not force resource charging. None. tokenu/niezaThe loading resource/charge
error has the status on the component. The available component can exist without the available
definition.

Definitions in rigs/rig_<numer>.json contains full bone_names (hash and text), parent_indices,
reference_transforms_local/model (QsTransform), track_names and reference_tracksEvery field
has field_status. expected_bone_count is null if the header was not readable, read_bone_count
describes the actual copy. zerowych/identycznoWe don't reduce to COCO-17The vector preserves
X,Y,Z,W, quarter and,j,k,r. Spaces local/model comply with the names referencePoseLS/MS with
SDK; units remain engine_native, without unverified conversion to meters. This is an Asset
reference, not ragdoll nor animation.

The common loaded animRig object is copied once in the capture. Resource holders fasten
its life while copying; they are not transferred to the worker. The rig_1, rig_2 etc.
identifier is local for capture, not session or entire dataset. The hash paths and engine
hash are saved separately as hex. We do not connect different objects only because they have
similar names or the same hash paths. Definitions not used by visible NPCs are not saved on
the disk.

Reading on the game thread occurs before mask_arm And the choice of a full future frame.
offset/rozmiar rig fields and bone arraysNames, referencePoseMS, trackNames and
referenceTracks relative to the attached SDK. Address GetProperty is solved with explicit
missing control, without fatal fallback SDK. Other fields come from animRig system in SDK.
Buffers are copied by ReadProcessMemory; we check the headers of the boards before or after Copy,
number and capacity, end-of-transformation and track finish, quarterion standard (squared
standard deviation <=0.02), range of parents and lack of cycles. Limit 32768 entries
correspond to the scope of the parents’ int16; the budget of the copied static data is 64
MiBThere are crossings. explicit missing statuses. Reading does not show the invariability of
binding component->rig up to draw; metadata says
component_binding_at_render_frame=not_verified.

The recording is part of the current borrowing transaction -> rename. JSON rigs' sizes are
included in the free space control. Before publication, we check that each cancellation of the
visible NPC has a definition. Cleaning recognizes only its own rig_< cypher>.json in rigs/; a
foreign file or reparse point causes a refusal to clean. We do not change the data of existing
captures. Log Static rigs gives the number of visible NPCs, direct associations of
components and written definitions.

Files: game_collector.cpp/.hpp (safe reading and own DTO), render_collector.cpp/.hpp
(including snapshot to the same request), frame_readback.hpp (carrying it in
CapturedFrame.instances), capture.cpp (JSON, files, bugs and cleaning), CMake version and
documentation. Without new projects, tool classes, changes to the REDGraph host and maintained
test set.

To try: install the entire ZIP 0.12.0 and perform the F8 on several people, also with
different clothing/look. Check log Static rigs, nexcs[] in capture.json and each rig_ref. The
connection npc_id/mask_label must correspond to the table npc_mask.targets, bone counters and
board lengths must be consistent, and the shared rig has one file. The NPC with deficiencies
must remain in the record with the cause. Also check the capture without visible NPC.
Reading or synchronisation of the pose is not yet tested.


Review of 0.12.0: Release and Debug compiled by VS solo. One-time attempt of actual
serialization functions and RemovePending checked the escape names, null/status in the
absences, exact hashe, linking two visible NPCs to one definition (including several
components of the same NPC), rejecting a person without pixels, and refusing to remove a
foreign file in rigs/. Controlled its own rig directory was removed correctly. JSON checked
with parser. The attempt and its artifacts were removed; no stored set of tests was added. ZIP
contains six files compatible with Release; REDGraph DLL is identical to the installed cvdc.8.
Previous ZIP was removed from build/; no game installation or capture data was changed. No
real rigs were read in the game. What fields actually provides runtime requires the closest
attempt of F8.


## 36. Rig readback after confirmed visibility — 0.12.1

Replaces the reading moment from the section 35We no longer collect definitions for all
candidates when arming F8. Here only selection remains frustum/toPersonality needed mask.
Reading the rigs only occurs after reading the GPU and counting the final post-DLSS mask with
depth control. The qualification condition is the same as the visible ID: postPixels>0. Not
enough nativePixels>0 Or the very potential to be in the frame.

Worker transmits only the visible ID numbers to the RequestVisibleNpcRigs function.
UpdateNpcInstanceCapture, called in Running update, reads the components and resources only of
these NPCs. The queue includes one existing capture, without a separate mechanism to
collect candidates or new source files. The original strong candidate holders remain until the
data is collected, then they are released on the game thread. When reading local copies of the
handles also protect against parallel cancellation. The missing zarejestrowanej/attached
entity has explicit status; we do not replace it with other NPCs. The result is accepted only
for the same frame and condition of the request, preventing the cancel work from being
assigned to a new attempt. We do not hold the callback mutex while reading the register or
assists.

The lack of visible NPC ends the step without calling the rig collector. The read error has
collection_status=failed, and exceeding 5 is waiting for the game thread:
game_thread_collection_timeout. Correct images and mask remain saved with obvious inventory
deficiencies on the NPC. Cancellation or closure of the plugin interrupts the wait. The
request cannot forever block the next F8.

capture.json has a 14 diagram. rig_inventory. source_phase to
game_thread_after_post_dlss_mask_readback. collection_status and read_npc_count describe the
actual readout; log Static rigs gives visible_npcs and read_npcs. The binding of the
component->rig refers to the later reading time, is not proof of its invariability from
rendering. Still without dynamic pose. The NPC->component->rig recording method and definition
remains as in section 35.

The change does not reduce the layers of the GPU mask. In the session log 2026-11-09 10:46:28
successful F8 11:15:03 has 8 candidates. Trials 11:15:07, 11:15:13 i 11:15:34 rejected for
128, 120 i 130 candidates (RG_E_FULL). for 1485x835 Payload of layers would be approx. 1225,
1149 i 1244 MiB, above limit 512 MiB. This is a separate limitation of the mask algorithm, not
related to the reading of the rigs; we do not increase the limit here or cut candidates. These
captures came from the collector yet. 0.11.1 And they didn't contain rigs, so they didn't
validate their reading.

Change files: game_collector.cpp/.hpp, render_collector.cpp/.hpp, capture.cpp, CMake version
and documentation. Host cvdc.8 / mask API 5 remains unchanged.


0.12.1: Release and Debug compiled. One-time attempt of the real Request/TakeVisibleNpcRigs,
UpdateNpcInstanceCapture and cancellation, with the replaced read of the Assets (no game),
confirmed: 130 candidates -> exactly 6 ID with postPixels>0, no readings on the workman, no
reading on the update thread, frame control, no collector score for no visible persons,
cancellation, failed status after exception and correct next try and release. The attempt does
not confirm reading of the real resources or their content in the game. Six ZIP files were
compared to Release; REDGraph DLL is unchanged. The previous package and the sample files were
removed from build/. Documentation and AGENTS describe the new reading moment. The F8 version
of 0.12.1 in the game is still being performed by the user.


## 37. One buffer and saving GPU pixels — 0.13.0 / cvdc.9

It replaces the full image layers of each candidate. We still qualify all of the candidates of
the frustum, keep uncertain and do not cut the list due to the number of layers. Default
resources: one R32G8X24_TYPELESS D32S8 scratch, R32_UINT heads and labels, structured buffer
entries (16 B/wpis, 128 MiB at least one candidate), 16 B RAW control and the current private
copy of the depth of the scene. For zero candidates, the pool has one entry, without
unnecessary allocation of 128 MiB.

After each supported range, we clean only the scratch depth, copy the original stencil for the
allowed PS hair and repeat the original VS/PS to the private DSV. The input resources of the
shaders are used immediately with the original draw, without putting down the replay for a
later time when they could change the content. The Compute merge looks at the scratch pixels
and adds only the finished positive depth <=1. The pixel list includes a label, bits of depth,
next and reserved. The same NPC in the same pixel has one entry with the max depth (reversed
Z), also updated between materials/draws. The geometry of the obscure candidates can also take
entries; we don't call a pool of only visible pixels before the final comparison with the
depth of the scene.

One thread falls on the pixel in the dispatch. Draw/merge are ordered by the scratch
transition barriers and the global UAV barrier after the dispatch. Atom is the global
allocator of entries and error flags; the pixel lists are not changed in parallel by other
threads of this dispatch. Next is the index+1, 0 ends the list; the indicators must decrease
and fit in the capacity, label in 1..target_count. Traversal also has the limit of
target_count. We do not use the 64-bit atoms or the arbitrary limit of 52/128 NPC.

StartRender clears heads and control on the GPU before draws according to the
certified type 1 chain. ClearUAV uses a GPU descriptor from the shader-visible heap
and a CPU copy from a separate CPU-only heap. The entries/control buffers start
in COMMON and transition explicitly to UAV. Subsequent replays reuse the same
scratch allocation, with no image allocation per NPC. The existing 512 MiB
payload limit still applies at high resolutions. The estimated maximum payload is
pixels*24+pool+16. At 1485x835 with a nonempty list this is 163977144 B (about
156.4 MiB), regardless of the candidate count. This estimate covers the payload
rather than total driver memory or GPU time.

After merge we restore PSO, OM, both original descriptor heads and all known graphics root
descriptor tables (to 64Compute-root is independent of graphics; we do not modify graphics
root constants/descriptors, viewport, scissor, IA or StencilRefWe're following.
SetDescriptorHeaps (28), SetGraphicsRootSignature (30) i SetGraphicsRootDescriptorTable (32),
according to SDK; ExecuteBundle (27) invalidates knowledge of graphics root. Reset/ClearState
and change root/heap invalidate the appropriate values. Unknown bindings cause explicit Private
heaps changes during merge bypass the tracker, because we're about to play the original state.
BeginMask and post callback report RG_PASS_TOUCHED_STATE also after an error if they could
change the state. All heap and resources are released by retire/fence.

The final resolve still works after upscaling and compares the letters with a private copy of
the native depth of the same frame. It retains the former tolerance, per-NPC the nearest depth
and UINT_MAX for the matching few NPCs. One global closest person does not replace the full
list of pixel candidates. Native masks and post, their format, mapping and visibility rule
remain unchanged. Rigs are still read only for the final visible IDs.

control[0] is an allocation attempt, control[1] flags: 1 value means overflow, 2 value
incorrect list. Production capacity is 8388608 entries. An assignment attempt sets an error
outside of it and blocks a further merge; it does not save beyond the buffer or shuts down the
NPC. The status is copied from the GPU before the last of the five markers to date. Worker
requires Fence N+1 and all markers, reads the status and rejects the attempt at any flag or
count>capacy before passing the result to the rigs and SaveCapture. Previous completed data
remain.

JSON 15 save npc_mask.sparse_storage: working_depth_bytes, pool_bytes, entry_capacity,
entries_used, gpu_flags, estimated_max_payload_bytes, merge_dispatches i
reject_entire_captureOld. layer_bytes removed. Log Sparse mask shows use and refusal contains
count, capacity and flags. These are not time GPU measurements; the cost of additional
dispatch and state restoration requires a try. Coverage materials and ground truth are still
explicitly Partial/unverified.

Files: instance_mask.cpp (scratch, pool, two built-in CS, state and hooks), rg_host.h (API
mask 6, status), frame_readback.cpp/.hpp (16 B readback and error rejection), capture.cpp
(JSON/log), CMake (both entry points DXC), UPSTREAM.json (cvdc.9), AGENTS and documentation.
Without new projects and runtime, the Shaders compiler.


Verification 0.13.0: Release and Debug built by VS solo. One-time program compiled real
instance_mask.cpp and generated shaders, replacing the game reading with a fixed block of
dimensions/viso/graf. He used his own tests VS/PS with texture reading, disccard and
SV_DepthOn WARP and local GPU with debug layer D3D12 passed arm/begin/on_draw, copy stencil,
merge and resolve, root restoration tables/heaps/PSO/OM checked by additional original
drawings. For 130 goals and five draw results of eight pixels are [1,1,1,UINT_MAX,2,130,0,0],
14 This checks the update of the same NPC between draws, the case of several NPCs matching,
the preservation of a further NPC matching the final depth and the stencil EQUAL ref=3 (one of
the two pixels of hair rejected). The references to texture in the original draws continued
to work after merge. In addition, 130 NPC on the same eight pixels gave 1040 alerts and
UINT_MAX in each pixel, no list error. Forced capacity 8 gave the overflow flag=1 i count=12;
zero candidates gave zero entries and a background mask. There were no debug D3D12 errors;
after the descriptors were corrected ClearUAV The only warning concerned purposely a different
value of clear than the optimal clear value in the source texture of the sample.

A separate arm trial at 1485x835 on the local GPU confirmed the same single scratch allocation
and estimated payload 163977144 B for 130 and 300 candidates. The positions of the new hooks
were checked by offset vtable from Windows SDK. The actual function of MaskJson was checked
with JSON parser for the new sparse_storage object. The DLL export confirms cvdc.9/API 6 and
rejects foreign ABIs, and six ZIP files are in line with Release. All one-time programs, test
shaders and previous ZIPs were removed from build/.. The maintained test set was not added.

There was no attempt of this version in the game or to measure the cost of the actual scene.
After installing the full package, perform several more F8s in the previously crowded scene.
Check masks and hair, the same pairs of RGB/depth, static rigs only visible ID and log Sparse
mask (flags=0, entries<=capacity). Evaluate the delay on the basis of request/write logs and
possible jam of the game. In case of overflow there is to be a refusal, without a completed
intercept directory, and the next F8 is to work.


## 38. First try result 0.13.0 in the game — 2026-11-10

Capture: 2026-11-10_11-25-52_A44397F9-B8E8-4613-B6F4-C09B4D8B0192. Collector 0.13.0, JSON 15,
host cvdc.9/API 6, complete=true. The user assessed the visual score as realistic. The
analysis also compared the RGB and mask preview; there was no systematic shift of contours.
This is not a comprehensive measurement of the coverage of each distant character or mask
relative to ground Truth.

Mask: 43 candidates, 28 the final visible ID, 70392 pixels after DLSS. Direct reading of both
DDS confirms all etykiety/liczniki JSON. Zero ambiguous pixels and zero rejections of
post-steph mapping. GPU order, clear, scene copy, five markers and Fence N+1 omissions are
confirmed. 202 replay/merge, 12 copy stencil, 62 explicit omissions. Sparse pool:
28976/8388608 entries (approx. 0.345%), flags=0; respect for max payload 163977144 B. In this
scene, there is no overfilling nor previous problem of allocation of complete layers.

Static reading completed for exactly 28 ID present in the final mask; no inventory of the
remaining 15 candidates. All NPCs have available inventory, and the declared number of
components agrees with the actual copy. 94 direct links: face_rig=28, root=28,
deformations=28, collar=8 i hair_dangle=2They lead to 31 common definitions; all rig_ref
exist, rig_id correspond to files and there is no definition without reference. This 31
definition for the whole scene, no 31 rigs for each character. For example, NPC 577 i 582 They
have a common root=rig_2 i deformations=rig_3and separate face_rig=rig_1/rig_4. The link was
checked by npc_id/mask_label and actual component cancellations; not by name.

All six field groups of each 31 definition has the status of available. Numbers of bones: 19
definition after 344, 4 rod 71, 4 rod 181, 2 rod 8 and one of the following: 13 i 23 The
length of the boards, parents (ranges, no cycles), the finite value, the number of tracks and
the quartermented. The maximum deviation of the quadritted standards is approx. 1.08e-6.
Independent reconstruction of local hierarchy -> model gives maximum errors: translation
approx. 1.16e-6 engine units, quarters (including equivalence) q/-q) 2.94e-7, scale
2.93e-7This is a strong confirmation of the correct reading of the structure and conventions
of reference transformations in this sample.

It remains 435 components skin_target with explicit skin_binding_not_resolved and 3118 with
others without the supported direct rig field. We do not treat them as 435 missing definitions
or assigning them automatically root. For each visible NPC, the root/face/deformations is
read; this does not prove covering all possible components and kinning dependencies.

Log REDGraph 2026-11-10-11-18-22 confirms the proper host and does not contain the entries
error/warning/crash during analysis. Collector log from this session (11-18-11) had at the
time of verification 0 B, so it was not used to confirm the maintenance time or subsequent F8
attempts. One completed capture 0.13.0 is available; we do not yet declare validation of the
series of captures. This attempt confirms the static definitions of the rigs and their
connection to the mask. Dynamic beyond and compatibility of the ties at the time of the draws
are still outside the carried out validation.

No code or build was changed; temporary analytical preview removed.

## 39. Initial visibility and root samples — 0.14.0 / cvdc.10

Approved range: simple gameplay, root component, without face solver, clothing bones and
ragdolla. No part of the observer modifies animation.

One F8 run:
1. The current pipeline collects the RGB/depth/maska temporarily and designates postPixels>0.
   These images are not published.
2. Running update reads only these NPCs and records unambiguous, enabled entAnimatedComponent
   named root along with a loaded rig and strong NPC/komponentu/zasobu. handles Lack or
   ambiguity are not guessed.
3. Passive hook copy the result of the most external output of the Sample after the original.
   The context is solved each time; the target must be a accurately registered component. We
   do not collect the post of all candidates.
4. After receiving calls from registered roots or after 5 s you will re-arm on the game
   thread. No Running update has a separate limit of 6 s. Proper readback and read static rigs
   retain their limits after 5 s.
5. When recording the first copy of the right frame, we stop observation and copy the last
   completed samples. We do not assign the sample read from the image to the previous frame.
   Strong handles remain for the final examination of the connections and slow down on the
   game thread.
6. The final mask re-signs visibility. JSON saves samples only of the NPC's finally visible. A
   new person in this frame retains image data, but without a guessed pose. Definitions still
   come from reading after this mask.

Files: game_collector.cpp/.hpp — hook, components and own pose copies;
render_collector.cpp/.hpp — transfer of visible IDs and final verification of the same
komponentu/zasobu; frame_readback.cpp/.hpp — snapshot at first copy; capture.cpp/.hpp — two
stages, JSON16, atomic recording and pose_check.dds; plugin.cpp — readm support at Running
update. engine_250.hpp contains a candidate animation system alongside the previously verified
renderer points. We do not add new sources or a separate Python tool.

The method recognition uses RTTI animAnimNode_Output, 0x60 size class, 0x128 slot, executable
address in the expected PE and prologue control. We do not select one of the three prologue
scan results. No compatibility or earlier hook disables this reading, retaining the capture of
images with explicit status. The candidate ABI/kontekst describes the original recognition in
[Advanced
Pose](https://github.com/ObiOneStenobi/CP77AdvancedPoseMod/blob/main/src/Game/AnimGraphHook.cpp).
We do not copy his position editing mechanism and do not require the installation of this
mod. The PE/prolog itself does not confirm the position buffer layout in the 2.5 game.

The validation of the copy: the bone counter and the rig counter must correspond to the rig
read; the limits of the copy use the existing budget 64 MiB and int16 parents. We keep the
full QsTransforms, check the finality and standard of the quarters, check the header and
context again. We do not cut off additional transformations or recaptures of the LOD.
Trajectory is a separate field.

capture.json 16: egcs[].dynamic_pose binds npc_id to component_id and the final rig_id/rig_ref
only after the compatibility of the actual, fastened objects. Samples have sample_id, QPC
beginning/end, age at cutoff, two engine counter readings, header counters, transforms_local,
trajectory and world transformation. pose_observation contains frame initial/end, cutoff
before recording the copy, statistics, and the patch path. Final rig definitions may have
different numbers than in the initial attempt. We do not connect them by bone number or
number.

pose_check.dds shows cyan segments on a RGB copy after DLSS. It includes hierarchy and
transformation scales, without guessing missing parents. It does not reject veiled bones to be
able to evaluate the entire skeleton. The file is optional; the lack of data gives null and
status in JSON. It enters the budget of the place and the whitelist of safe cleaning the
broken record.

The limit of this stage: QPC and the engine counter are CPU observations, not a token of
palette consumption by the renderer. bone_order_verified, world_binding_verified and
render_consumption_verified are false. The graph result may differ from the final skinning
after IK/fizyce/innych modach. The control image serves validation, it does not prove ground
truth. We do not record the reference pose as dynamic.

Review in the game to be performed: several F8s in a quiet scene and while moving; check
further records, pose_observation, statusy/counts samples, component bindings and cyan
skeletons. New people in the final frame cannot disappear from the mask due to lack of sample.
Runtime results do not confirm the compilation itself.

Local verification of 0.14.0: Release and Debug compilation by VS solo. One-time launch of the
real serializer and cartridges on controlled data copies has checked two NPCs with a common
definition, separate component_id, new NPC without pose, refusal of rig_id at an inconsistent
resource and metadata of the sample age. It has also been verified that pose_check.dds enters
the cleaning of the exclusively recognized pending tree, and a foreign file suspends the
entire removal. No animation hook or proper gameplay was started in this check. Helpful
verification project was removed; no kept set of tests were added.

## 40. Full stack and explicit mapping — 0.15.0 / cvdc.11

Test 2026-11-10 18:58:41, host frame 23175: two visible ID 379/380, after three calling
Samples of each root. NPC 379 had 71/71 transformation, the skeleton visually corresponded to
the tilted figure in the foreground. NPC 380 had rig 71 and stack 73; control 0.14.0 rejected
the entire sample. Both components and rig resources were consistent. The old JSON does not
contain the content of additional entries.

Full record was approved to examine these two transformations. Existing
game_collector.cpp/.hpp files support copy and mapping, capture.cpp save JSON17/nakrell,
engine_250.hpp common offsets; CMake/UPSTREAM specify the release. No new source folders,
additional tool or separate installation.

Copy at the same Sample:
- the entire declared stack of QsTransforms, without reduction to rigBoneCount;
- breakdown of the header into rig, static_extra, dynamic_extra, total;
- independent runtime metadata counters, hashe names, int16 parents and LS references
  available for the entire declared metadata range;
- separate statuses of copies, references and mapping. Metadata of a different size are
  diagnostically recorded for the cause; they are not used for mapping.

The sum of the meters must match the range, the copy has the limit of int16 and the common
observation budget of 64 MiB. The headers/indicators and arrays of nazw/rodzics are re-read.
Parents/cycles ranges are being tested. NaN/Inf in the copied data becomes null with status,
without generating the incorrect JSON. We do not save addresses or unmarked memory blocks.
CName is solved only on the game thread during the final reading of the rigs. Writer receives
its own copies.

Mapping: each bone of the attached rig must have one, non-empty and unambiguous name in the
metadata stack. Parents' indexes must correspond to the rig hierarchy after applying mapping.
The transformations of the mapped bones must be correct. Before drawing we recheck the
name/hierarchy of the final definition and the same component and resource. We do not assume that the
bone and means transformation and. Additional entries may remain outside the mapping, but are
saved entirely.

JSON17: transforms_local contains a full stack. runtime_stack contains header_partitions,
metadata_partitions, names, parent_indices, reference_transforms_local, rig_mapping_status,
mapping_matches_final_rig, rig_bone_to_transform and unmapped_transform_indices. The names of
the additional entries and their parents are an observation; their destination is not guessed
by the number. No mapping gives null, retaining copied data for analysis. The new Root stack
NPC lines in the log specify the range, number of copies and reason for omission.

The cover only draws confirmed bones of the rig. It does not stick the auxiliary
transformation as bones of the body. We keep source RGB, depth, and masks, separate pose_check.dds,
preliminary course F8 and previous synchronisation restrictions.

An attempt in the game to perform: the same scene with two people, several F8 during
spoczynku/ruchu. Check full 73 entries NPC 380, their nazwy/rodzic, count partitions and
mapping 71 bones. Assess both skeletons.

Local verification 0.15.0: Release and Debug built by VS solo. One-time example started the
actual MapPoseToRig, MakePoseOverlay and serialization JSON17: 71 bones in the stack 73, with
additives at the beginning and in the middle. The result retained all entries, mapped the
correct 71 indexes and drew two skeletons (140 segments). The duplicate of the name,
inconsistent parent, no metadata or changed final definition blocked mapowanie/nak. The full
stack remained in JSON at the denial; NaN was the correct null. This controlled data, not
reading animation from the game. ZIP tested: 6 files, compliance with Release and
cvdc.11/API6, without configuration of the user/PDB. Helpful project was removed.

## 41. Try a full stack in the game — 2026-11-11

Four completed captures were analysed 0.15.0 JSON17 cvdc.11: 11:35:56 (frame 99431), 11:35:58
(99606), 11:36:05 (100140) and 11:36:08 (100335In all the final mask contains two NPCs,
784/786. Everyone does. 73 copied transformations, 73 nazwy/rodzicLS references available and
explicit mapping 71 bones. Irrespectively, hashe and parents were compared by mapping with
final rig files: eight compatible results, compatibility komponentu/zasobu confirmed by
collector data, definitions read to the end.

All circuits have a rig=71, static_extra=2, dynamic_extra=0, total=73. The indexes 71 and 72
have the names syncTrajectory and syncTrajectory1, parent -1, unit rotacje/skale, and small,
variable translations. They do not belong to 71 bones of the root definition. In these
attempts, verified mapping gives and→s to 0.70; this is the result of a comparison of names
and parents, not establishing an algorithm. Names suggest auxiliary synchronization of the
trajectory; the exact consumer, the importance of translation.In and the rule of operation
remain unconfirmed. We do not present these entries as bones or remove them from writing.

All of them were viewed pose_check.dds and close-up of the last. Both sitting characters have
skeletons visually matched to the torso, limbs and hands, with different camera settings. The
first three caps have 140 segments, last 136Independent rekonstrukcja/projekcja confirmed that
the four omitted edges belong to NPC feet 784 going beyond the bottom edge of the frame
(LeftFoot, LeftHeel, LeftToeBase, RightToeBase), not to the missing pose.

The age of completed samples before the CPU cutoff is 4.468–5.943 ms. This is not a
measurement of the delay relative to the consumption of the palette by the renderer. The
attempt confirms the readout, links and visual fit of these two NPCs; it does not prove
accurate synchronization during speed, final IK/fizyki or other rigs.

The latest 11:30:47/11:30:57 session logs were after 0 bytes during the analysis. Conclusions
are based on four completed capture.json, their rigs and images; we do not declare no session
errors based on empty logs. Work previews have been removed. In this step no code or mod
package was changed.

## 42. Subsequent scenes and movement — 2026-11-11 12:29

Four more 0.15.0/JSON17/cvdc.11 captures were analysed:
- 12:29:17, frame 609943: 3 visible NPC, 3 skeletons, 210 segments;
- 12:29:20, frame 610190: 5 visible NPC, 2 skeletons, 140 segments;
- 12:29:29, frame 610810: 5 visible NPC, 5 skeletons, 284 segments;
- 12:29:32, frame 611022: 4 visible NPC, 4 skeletons, 280 segments.

The user confirmed the movement on the last two images. All caps have been viewed: visible
gestures of hands, torsos and legs are visually consistent with skeletons, without clearly
dispersing in these attempts. In all 9 samples of the last two images mapping 71
nazw/rodzicThe four common NPCs between these frames have local rotation changes larger than 1
of the degree, respectively 57, 60, 27 i 57 bones (maximum changes 85.7, 59.5, 114.1 i 59.4
This confirms the reading of the variable animation rather than the constant reference pose.
Age of samples before the cutoff CPU: 6.695–7.260 ms. This is not a measurement of the sync
error relative to the renderer or pixel accuracy; palette consumption and final IK/fizyka
remain unconfirmed.

Separate restriction from 12:29:20: NPC 10485, 10839, 10956 ed 249–386 pixel mask and full
stack 28 Transformation: rig=27, static_extra=1, dynamic_extra=0The metadata are available.
All of them 27 hashy names and 27 parent relationships correspond to the final rig subset 71
bones; the entire buffer has been preserved. This is not an accident 71/73 no reading
component. The current Mapper requires a full number 71 and refuses to map with status
rig_count_or_parent_definition_mismatchThe reduction is consistent with the option of
animation with a smaller number of bones; a specific level of LOD has not been saved, so we do
not declare its number or the reason for the selection.

Possible further scope to be agreed: explicit partial mapping available 27 bones, with
deficiencies for the others 44, without completing a reference post and without guessing
indexes. This step did not change the implementation or package. The latest session logs still
had 0 Bytes; conclusions come from JSON, rigs and images. Work preview removed.

## 43. Partial skeleton with open gaps — 0.16.0

Approved range: support of reduced samples such as 27 bones + perception with 71 definition,
without supplementing the other 44. Changes apply to existing game_collector.cpp/.hpp
(mapping) and capture.cpp (JSON/nak) versions, CMake and documentation. REDGraph remains
cvdc.11 unchanged sources/ABI.

Mapper continues to check the uniqueness of hashy, full metadata, and parent relationships.
Each declared bone in a stack rig part must have the equivalent in the definition. Auxiliary
entries behind the rig range are not selected as bones of the body. The missing bone in the
sample has UINT32_MAX in the full rig index domain; the remaining indexes are derived from the
names. The available child must have an accessible, real parent and a compatible parent index
in the metadata range. We do not merge by omitted ancestors and do not replace their pose, IK
or interpolation references. Invalid hierarchia/niejednoznaczna name rejects mapping while
maintaining the fully copied diagnostic data.

JSON18 at dynamic_pose.runtime_stack:
- rig_bone_to_transform: full length of the definition, e.g. 71, with 27 indices and 44 with
  null values; no correct mapping still means null of the entire field;
- rig_bone_status: parallel available_in_sample/unavailable_in_sample;
- available_rig_bones and unavailable_rig_bones: meters, e.g. 27 and 44;
- rig_mapping_status distinguishes the correct partial mapping from the full.

Before the cover we recheck the name/parent with the final rig and identity komponentu/zasobu.
Matrix are created only for available bones; the missing positions are not designed. We draw
the edge only for the available child and parent. Source images, masks and the entire stack
28/71/73 remain unchanged. Log mapped gives the number of bones available, rather than the
length of the mapping domain.

Testing in the game to perform: a scene similar to 12:29:20, with distant characters; check
their partial skeletons, 27/44 in JSON and another F8, followed by a scene with
bliskimi/ruszajWe still don't present this cover as proof of accurate synchronization with the
renderer.

Local verification: actual mapper/serializator/nakthe deck recreated eight saved captures with
2026-11-11Total 25 samples. Three samples 27+1 obtained 27 indexes and 44 null/status;
perception remained beyond mapping. 12:29:20 changed from 2/140 au 5 skeletons/218 In the
remaining seven captures the number of skeletons and segments remained identical. The changed
parent in each sample resulted in a refusal to map. JSON18 correctly parses,
liczniki/statusy/null is compatible. This is a playback of previously saved copies of data,
not a new runtime mod attempt. Release/Debug built by VS, ZIP proven: both DLL and
licencje/manifest, 6 Release files. A helpful project and an old package have been removed.

## 44. Further tests made on 0.15.0 — 2026-11-11 12:42

Seven new captures 12:42:14–12:42:35 has plugin_version=0.15.0, schema_version=17. They
do not verify partial corrections of skeletons with 0.16.0. In 12:42:27: 7 visible NPC, 2
skeletons. Five samples with rig=27 and total=27/28 retains full data, but the old mapper
refuses with status rig_count_or_parent_definition_mismatch. Log confirms mapped=0 for these
IDs.

In the same capture of NPC 25929 has rig=71, static_extra=2, total=73: 73
transformacje/nazwy/rodzic are stored, 71 bones map correctly. Extras: 71 syncTractory index
(parent -1) and 72 perception (parent 0). This is a different set than
syncTrajectory/syncTrajectory1 from the 11:35 trials. We do not set a permanent list of
additives or their semantics based on the number itself. Other new intercepts also include
full stacks of 71 and 72Z; the number of copies agree with the declared ranges.

The 11:30 session logs have already been stored on the disk. The collector has no error or
warning entries; REDGraph has a Warning from 11:36:17 with the 4096 limit reported mesh
proxies. The impact of this separate limit on coverage needs to be verified; this is not the
cause of the above explicit refusal to map 27/71. Another attempt of partial skeletons must
come from 0.16.0 / JSON18. This step has not been changed to implement or package.

## 45. First attempt 0.16.0 — 2026-11-11 12:48–12:49

Five completed captures have been verified with plugin_version=0.16.0, schema_version=18:
12:48:58 (2 NPC), 12:49:04 (2), 12:49:09 (2), 12:49:14 (1), 12:49:23 (6). Each cap contains as
many skeletons as the number of NPCs in the final mask. All pose_check.dds were observed. Full
skeletons correspond visually to characters in different extras; diagnostics still draw bones
also behind obstacles.

Independent check of 13 samples: compatible with nazwy/rodzice with final definitions,
compliance with komponentu/zasobu reported by collector, correct JSON status18. In each sample
there are available 71 bones, unavailable 0, all available_in_sample status. Eight full stacks
have 71 transformation, four 72, and one 73. Copyed ranges transformacji/nazw/rodzics are
compatible with total. NPC 792 in 12:49:04 has 73 entries: syncTrackery and perception
additives. The other stacks of 72s contain perception or syncTrackery, without cutout.

These five caps do NOT contain rig=27 nor map with 44 null. The attempt confirms the
preservation of full maps and stacks of 71/72/73 in 0.16.0, but does not yet confirm the
partial skeletal path in runtime. Its current verification remains the reproduction of the
stored samples described in the 43 section. To try a scene with actually reduced trials, such
as the far NPC as 12:29:20.

The 12:47:12 session collector log without error/warning. REDGraph has again reported the 4096
proxy limit (12:49:00); the impact on coverage remains a separate open topic.
implementacji/paczki has not been changed; the work preview has been removed.

## 46. Partial skeletons confirmed in game data — 2026-11-11

Three new completed captures of 0.16.0 / JSON18 were analyzed:
- 12:55:05: 6 visible NPC and 6 skeletons; 4 partial and 2 full;
- 12:56:05: 3 visible NPC and 3 partial skeletons;
- 12:56:36: 1 visible NPC and 1 partial skeleton.

Eight partial samples have available 27 bones by the definition of 71. Irrespectively checked
each mapping position and status: length of 71, exactly 27 indexes with status status of
available_in_sample and 44 null/unavailable_in_sample. counters available_rig_bones=27 and
unavailable_rig_bones=44 agree with the arrays. Each available hash parent name and index
agrees with the final definition. All mapping_matches_final_rig and komponentu/zasobu
compatibility are true. There is no replenishment of missing bones with reference
transformations.

The four partial stacks contain 27 entries without additions. The four remaining ones have 28
entries: 27 bones and unmapped perception or sync Trajectory. The ranges of
transformacji/nazw/rodzics agree with declared total. The two full samples of the first
capture retain 71 available bones and stacks of 72 transformation, without shortages.

A close-up of all eight partial samples was observed. Skeletons are drawn; the characters are
distant and often obscured. 36–939 We do not declare the anatomical or pixel accuracy of the
mask; the cover, according to the assumption, also shows available bones behind obstacles. The
result confirms the path of partial mapping and explicit Shortcomings in runtime, does not
prove final consumption palety/IK/fizyki by a renderer.

Collector Log without error/warning; REDGraph warning about 4096 proxy remains an earlier,
separate limit to cover. No code or package was changed. Work preview removed.

## 47. Skinning observation and control after DLSS — 0.17.0 / cvdc.12

Approved direction: read closer to the data used for drawing and compare primarily with RGB
and DLSS mask, especially in motion. Changes are included in existing files; no new tools,
classes and tests.

Static local recognition EXE 2.5 (timestamp 0x6ad55daf, image 0x581b000):
- 0x325706 calls 0x2983c8 with ISkinTargetComponent and runtime binding +0x1a8;
- UpdateSkinning causes palette mapping by vtable +0x28, then fills in the buffer received by
  0x2982dc → 0x298f4c;
- CRenderSkinningData has vtable 0x305ca08, mapping 0x298860; the allocation has 48 bytes on
  the entry. The group zero mapping comes from 0x2987e4: the beginning in the bottom 10 bits,
  the number of entries from the 21 bit;
- the binding record has 12 bytes. Packed: source bits 0..10, inverse-bind 11..21, destination
  22..31. Byte +4 determines activity, +8 is used in bounces;
- the input outside has the span QsTransform under +0x38/+0x40. The name of the target grid is
  read only after the equality of the binding[0] with CMesh.boneRigMatrices.data;
- an entry of the render proxy array contains skin object under +8 (0x49bc60). Append saves
  its current copy and proxy transformation. The 0x1b2378 function confirms the proxy
  transformation system: three float3 + fixed32 / 131072.

These are the arrangements from the executable file, not the runtime confirmation. Hooks check
PE, prologies, call site Update and slot Map. The connection error disables skinning
observation while retaining image capture/mask. The callback of the original function is
always done once; we do not change the pose or graph.

After the initial mask, the NPC with visible pixels are only observed. After the original
Update, we copy the named model items and the resulting CPU arrays of the palettes. Entries
without a live source position are not supplemented with a reference. On the application, the
copy passes through a specific batch/range to callback draft. The customer receives only data
belonging to this copy, not later reading the proxy. The collector retains only the main view
and the same node of the scene as the course of the mask. After reading the final mask, the
writer saves samples only ultimately visible ID. The statuses reveal the lack of
layout/binding and world conflict between dravas. The buffers have the limit of 64 MiB; the
overflow rejects the capture, without publication of the files.

JSON19 adds skinning_observation: NPC/mask_label, component_id, mesh_hash, owner_generation,
sequence/watch_epoch, QPC, observed engine counter, draw_host_frame/draw_id/view, proxy world
3x4, mapping source/mesh/palette, named model/world, projection after DLSS, mask label at the
point and CPU_palette_float12. This data is typed, without addresses or captures memory. The
full current graph stack remains in egcs[].dynamic_pose as a comparison.

pose_check.dds is created on a copy of post_dlss/rgb.dds: white contour shows
post_dlss/npc_mask.dds, cyan skinning observation lines, orange explicit fallback graph.
Hierarchy is derived from an existing root definition; names are combined with an exact
hashem. The position conflict of the same name between grids or versions (>1 mm on the axis,
tolerance of the copy, not the synchronisation threshold) excludes bone. We do not average,
interpolate, and do not mix bone sources. The green point hits its own label, purple beyond
it. The counters are in JSON and log. They are not a measure of the visibility of the joint or
proof of synchronisation: the pond can lie inside the veiled geometry. In the absence of the
frame, the contour still arises.

The limit remains explicit: snapshot CPU at the append is not a token version of the palette
actually read by the GPU. gpu_palette_consumption_verified=false;
root_skin_source_verified=false. The entire transfer of the allocation to binding the buffer
in the wood has not yet been traced. The new cover is used to assess the compatibility of
observed skinning data with the image after DLSS, it does not finish this proof.

User trial: install both DLL with 0.17.0, perform a few more F8 in a quiet scene and during
NPC movement and cameras, leaving DLSS/FG. Check source colors, skeleton location for RGB and
white contour; upload capture.json, pose_check.dds and both logs. The criterion of progress:
real samples from skinner and consistent named positions in motion, not just the attack
message. In this change, no attempt was made in the game and no GPU compatibility was
indicated as confirmed. Local verification: Release and Debug with Visual Studio solution
built correctly; only the previous Warningi C4996 upstream u8path. ZIP has 6 files, both
Windows x64 DLL identical to the Release results and the cvdc.12 / ABI2 / mask6 / skinning1
manifest. It does not contain INI, logs or PDB. The previous ZIP has been removed. 0.16.0No
temporary files or tests added.

## 48. Test 0.17.0 — skinning locked on inverse-bind — 2026-11-11

Seven captures of 14:18:11–14:19:01 were tested: plugin 0.17.0, JSON19, host cvdc.12 / ABI2.
Session logs of 14:10:40 were analysed and all pose_check.dds were viewed and the NPC and
traffic scenes were brought together.

The Update/Map Hooks are connected to and perform surveillance. All 380 records are stored by
the status_code=2, validation_stage=3 and an empty license plate. Each record agrees with the
final component_id. They pass the stages of mapping the palette and grid loaded arrays, but the
inverse-bind connection control does not pass once. The 3 step checks the readout of the
binding array, the equality of its address with CMesh.boneRigMatrices.data and the
compatibility of the counters. The 0.17.0 does not divide these causes, so it does not
specifically prove the difference of addresses or number of items. It is not allowed to remove
this check and assign names according to the index.

In all captures skinning_skeletons=0 and incomplete=true. The caps contain only orange
graph_fallback: in turn 6/6, 9/9, 8/8, 1/1, 13/14, 7/8 and 7/8 skeletons with respect to
visible ID. Three deficiencies (NPC 1169, 1417, 1422) have dynamic_pose=null /
not_preselected_or_no_supported_root, without any guessing the pose. Overall, it is 51
skeletons with 54 sighting cases, not 54 with different persons.

Visual inspection: Graph skeletons mostly correspond to characters and white contours of the
masks after DLSS, also in traffic scenes; there are disparity of limbs and sections going
beyond the silhouettes. In the control 14:18:46 (NPC824) 67 with 71 designed points hits its
own label. Covering by other NPC affects counters (e.g. 14:18:11 NPC924: 1 own / 62 other / 8
background), so we do not interpret them as accuracy or proof of bad synchronization.

Seven consecutive entries completed, both logs without warning/error. The new skinning path
still does NOT provide bones or palettes for the cover. The graph matching does not verify this
path or the GPU synchronization. The next problem to solve is the actual connection of runtime
binding to the array inverse-bind grid; the current identity condition has not been confirmed
by the sample.

## 49. Origin of runtime inverse-bind — explanation of stage 3 — 2026-11-11

Unchanged implementation. The local EXE 2.5 tracked the building of the binding, its use in
UpdateSkinning and the source reading of CMesh. The game was not started; no new memory
reading was performed.

Collector 0.17.0 required boundInverse==CMesh.boneRigMatrices.data. The runtime
binding has its own matrix allocation populated by a copy. Nonempty arrays should
therefore have different addresses. The address-equality condition was an invalid
binding criterion and explains why all 380 observations stopped at stage 3.
Short-circuit evaluation can skip the subsequent count check. JSON19 does not
retain both address and count pairs. The cause was confirmed from the actual
construction path.

Static evidence chain (RVA, 0x140000000 image base):
- vtable SkinnedMeshComponent 0x3031250, slot +0x2c0 → 0x325ed4; this function creates a
  binding by 0x716254 and assigns the score to component+0x1a8;
- 0x325db4 creates CMesh view: names from +0x80/+0x8c, +0x90/+0x9c matrix with step 64 B,
  boneVertexEpsilons +0xa0/+0xac and lodBoneMask +0xb0/+0xbc;
- 0x716254 allocates a new 0x58 B binding object. Under 0x716339 calls 0x716ca0, which sets
  the number of its matrices and provides a separate allocation of 64 B elements by 0x716d58 →
  0x270174;
- The 0x7163d1–0x716402 loop copies four float4 from the selected source to binding[0]. It
  does not assign the original CMesh indicator. In the usual 0x325f7a span override call is
  empty, so the source is the view of the BoneRigMatrices;
- The same function builds records from the names: 0x716467 → 0x7167e4 searches for CName in
  the source list of bones. Bits 0..10 are the index of the found pose, 11..21 by the index of
  bones/grid maters, 22..31 place in the palette. Further groups of LODs may choose subsets;
  the order of palettes must not be considered i→i;
- 0x325648 transmits binding from component+0x1a8 to UpdateSkinning (0x325706). This is the
  same object whose matrix copy is read by 0x298f4c.

There is a real identification of the source without equal numbering addresses: 0x716888
transmits loaded meshHandle (+0x200) to 0x7168c8. Rises 24-byte auxiliary object: poor CMesh
reference and 64-bit fingerprint pod +0x10. 0x716a8b–0x716af7 counts it by names, matrices,
epsilons and LOD mask. Function 0x49dcac is FNV-1a 64 (offset bass) 0xcbf29ce484222325, prime
0x100000001b3Binding constructor saves fingerprint holder under +0x50, and value from field
+0x30 the source context of the pose under +0x48The engine checks both values in 0x325f98 We
do not attribute the second value of the rendering token or GPU's confirmation of consumption.

The 0xc0a030 path has also been found → 0x716254 with the override component+0x2f8,
count+0x304. The constructor can therefore copy another consciously given array. The lack of
compliance with the CMesh base does not prove damage; at the same time it is not allowed to
consider any array as compatible.

Proposed next amendment, not yet implemented: control the source resource by the Holder
reference, markers the validity used by the engine, the number and the full content of the
copied matrix of the selected source, and then the actual records source/mesh/palette.
Fingerprint does not replace resource reference and data comparison. Override requires a
separate source recognition or explicit refusal. Separate the reasons for refusal in metadata,
maintain the limits of copy and re-stability control. Do not remove controls without replacing
its origin and content control. AGENTS.md continues to describe the condition of the current
build 0.17.0; in the agreed implementation, it must be adapted to this arrangement.

In this step, only the description of the diagnosis has been changed. DLL/ZIP and the
validation of 0.17.0 remain unchanged. New samples from the game will be needed to check the
patch, but no further F8 attempt is needed to find an equality error.

## 50. Source control runtime binding — 0.18.0

An amendment agreed upon after recognition in §49 is implemented. Equality of
CMesh.boneRigMatrices addresses and private binding board is not required. A recognized path
of a simple grid requires a consistent resource holder, a current component binding, both
markers engine validity, a compatible FNV-1a fingerprint and all matrix bytes copied in the
source order. Final control re-reads the identity, markers and the full source data. Fixed
methods are stored in engine_250.hpp; we do not call designers, Load or Resolve resources.
Working copies use the common limit of 64 MiB.

Options override/innego the designer are explicitly not available. We do not guess the source
of the matrix for morph. Other refusals have separate causes, including source change,
incompatible copy and outdated tokens. JSON20 makes available
skinning_observation.samples[].binding_reason, binding_checks and
source_matrix_count/binding_matrix_count. Bit descriptions are in binding_check_bitsNo bones
are not supplemented by references. Source/grid/pallet mapping, palette copy, binding by
append/draw and separate fallback graphs remain.

Collector 0.18.0, host 0.6.0+cvdc.13, skinning API 2; other API unchanged. Compilation and
verification of the package do not replace runtime. We expect new F8s with NPC stationary and
in motion: available skinning samples, explicit refusals and comparisons of cyan lines with
RGB and DLSS mask. We still do not declare GPU palette consumption nor accurate temporal
reconstruction of DLSS.

## 51. Integrated outside the body and head GPU — 0.19.0

A combined range was implemented accepted after 0.18: the actual skinning source, the reading
of the palette used on the GPU, dynamic body/head rig bones and one DLSS cover. The detailed
contract, addresses, limits and statuses describes the section “GPU Palette, body and head —
0.19.0 / cvdc.14” in redgraph-integration.md. The source determines the dispatch of the
component to runtime binding and compliance with the secured resource rather than the
component name. The supported morph uses the actual baseMesh and the array of override. The
controls of origin and stability remain active.

The GPU reads the current raw VS t10 by a real descriptor, offset and stride with
INSTANCE_SKINNING_DATA in the actual IA instance. The copy at a given piece is arranged in the
frame graph, has a marker and finished the Fence. We compare the full bytes of palettes and the
transformation of instances. The contract is limited to 67 with the certified VS, layout64 and
a single occurrence in the range. Unsupported variants have explicit without confirmation;
they do not become true after compilation. This is not a confirmation of the compute skinning
of BLAS or full reconstruction of the DLSS.

JSON21: skinning_observation.samples includes source_component_id, rig_id,
source_rig_matches_pin, source_variant, model_transform_qs and gpu_palette. checks[] is a
separate source hierarchy of the same NPC with a full bone domain, a world position or
null/status for deficiencies. We do not stick to rigs and do not invent missing bones.
Cyjan=GPU confirmed, blue=CPU, orange=graf.

The release uses collector 0.19.0, REDGraph 0.6.0+cvdc.14, and skinning API3.
Other APIs and ABIs are unchanged. One final package was built. Runtime acceptance
requires more F8 captures, including a face close-up, a moving NPC, and distant
LOD. Check for crash-free operation, consistent ID/rig and GPU results, and a
matching combined post-DLSS overlay.

The compatibility of the palette does not replace the compatibility of the pose: the saved
model-space QS must numerically reproduce the CPU palette by the selected inverse-bind,
according to the native kernel convention. status5 and pose_palette_consistent=false retain
the data, but block the skeleton from this sample and confirm the source pose. Tolerance this
informs the error of the float arithmetic; GPU still requires compatible bits.

## 52. Correction of palette and export version — 0.20.0

Accepted range: explanation and repair of differences CPU/GPU, correct JSON pose, one package
to common check without removing compliance control. Details of implementation and results of
nine captures 0.19.0 are recorded in the section “Suitable version of CPU/GPU and export
— 0.20.0 / cvdc.15” of the integration documentation.

The Append freezes the history of completed versions. After the Fence we only allow a complete
match to the actual GPU palette and the real skinning source; at the same time we require the
correct playing of the palette from QS and inverse-bind. We do not include later updates or
select the version after time. pozy/mapowania with the same palette remains explicitWriter
receives the entire selected version and JSON22 retains the original differences and sequences
before and after matching. pozycji/dostVulnerability, also for the head and partial skeletons.

Edition: collector 0.20.0, host cvdc.15, skinning API 4, JSON22; other ABI/API and
dependencies unchanged. Final compatibility assessment after DLSS requires a new user trial;
old data do not contain the history needed to restore the match result.

## 53. GPU evidence retries and consistent pose output — 0.21.0

Remissions were accepted for subsequent draws, detailed reasons for rejection and body/head
folding from confirmed GPU samples. We do not remove controls or allow new shaders without
audit. Implementation and test criteria describes “Other GPUs and skeletons — 0.21.0 /
cvdc.16” in integration.

Each attempt retains its own draw/reason/hash. Selection of the later draft gives evidence
only for it, not for the previously rejected one. The recorded copy still requires complete
match and control of QS. CPU and graph remain a strict comparison base in JSON, without
admixture to cover. A real conflict between confirmed bones means null with status, without
averaging.

Release: 0.21.0 / cvdc.16 / skinning API 5 / JSON23. A new attempt in the game must confirm
the recovery of evidence at subsequent draws and the compatibility of the body/head after
DLSS, especially in motion. Previous data do not prove that each of the 18 variants has
supported VS/layout; this remains explicit in metadata.

## 54. Collective skinning variant directory — 0.22.0

The user accepted the collective audit of both caches of the game and the extension of the
handling of verified variants with compliance control. The audit includes 4388 unique VS
containers; 2369 has confirmed reading of the current float3x4 palette with raw t10 and using
it in SV_Position. The full method, rejections, families and totals of cache/katalogu are
included in the "Comprehensive audit of the VS cache — 0.22.0 / cvdc.17" of the integration
documentation and UPSTREAM.json.

The existing instance_mask.cpp extended the typed 67 directory → 2369 VS, including three
blocking readings in 0.21.0. The Whitelist masek/PS has not been changed, copyshaders, Layout,
resource/graph control, CPU/GPU tolerance, or the selection of confirmed bones. The cache
update is not automatically trusted.

Package: 0.22.0 / cvdc.17; API and JSON scheme unchanged. Compilation and static audit require
test completion in the game. The recognition of various body transformations and accessories
remains a separate range; no increased tolerance.


## 55. A separate world of skeletons and nets — 0.23.0

Collector 0.23.0 / host cvdc.18 / skinning API 6 / JSON24. The existing proof of the palette
remains independent of the source world proof. The actual parent binding, childhood-local,
native Compose and payload publications must agree with the reading of the setter rendering
proxy, then with the frozen append and IA GPU of this frame. We do not determine the source
world with body name, world essence, QPC or matrix match. The detailed range of hooks/status
and limitations: the section “World skeleton separated from grids — 0.23.0 / cvdc.18” in
redgraph-integration.md.

The common bones still require compatible full QS and existing tolerance of the world 1 mm,
without averaging. In the absence of source world points are null and do not hit the cover. We
retain correct images, masks, palettes and raw world grids. Direct binding to a fastened
source, unit scale and publication 32d400 is a supported range. The other variants are
explicit status. The limit of the CPU 64 MiB includes a new register; the overflow rejects the
capture. One package of both DLL. The runtime attempt is to cover the NPC in caps, head and
movement; it is not replaced by a compilation or a visual overlap.


### Correction 0.23.1: publication hooka limit

The starting crash of 0.23.0 resulted from the behavior of R10 by native builder 32d400 above
the ABI standard. In the cvdc.19 detour was transferred to the sender 32d3bc, and the
constructor and common Compose remain without hooks. Compose's mathematics on its own copies
must recreate the real world of the child and payload sender. Receipt, append, GPU, identity
and previous tolerances still apply. Details of crash proof and range in
redgraph-integration.md (0.23.1 / cvdc.19).


### Correction 0.23.2: receiver queues and world statuses

Host cvdc.20, skinning API7, JSON25. We receive the normal update we see in Mesh vtable+88
(29aa60), hailed by 32dbc6. The previous +90/2e78c20 did not support this queue. We retain
three arguments and a boom of the original method. The conditions of identity, payload,
source/local, append and GPU are still valid. Unconfirmed multi-instance world remain
unavailable with explicit reason. No reception is a conflict of identity. observation_status
retains the reason for receipt, the end status reveals possible later incompatibility. Missing
IDs and events have null; world and overlay still require full proof. The scope of files, RVA
and sample criteria describes the 0.23.2 section in redgraph-integration.md.


### Correction 0.23.3: both senders world

Host cvdc.21, API7/JSON25 unchanged. Senders 32d3bc and 3dbbdc use common registration and
control of the source/payload. The second transmits additional skinning references, retaining
six arguments of the original and its resource management. Normal receiver +88, frozen append,
effect GPU and existing tolerances are still in force. Lack of recognition of binding is not
avoided. The synthetic world of many instances remains a separate, unconfirmed path. Details
of 0.23.3 in the integration documentation; one common package to try movement, body/head and
hats.


### Correction 0.23.4: proof of acceptance and generation world

Host cvdc.22, API7/JSON25 unchanged. Sender's attempt is not published proof. We require a
new, unambiguous slot common queue with full data compatibility. Receiver freezes the record
of this slot and the world generation before the original; reset invalidates the old
callbacks, also when re-recording sources. Re-use of slot, uploading operations and omitting
by the queue do not create confirmation. Tolerances and controls of GPU/source remain
preserved. Protocol details, memory and re-view in the 0.23.4 section of integration
documentation. One package after compilation and control of ZIP; the correct runtime requires
an F8 attempt.


### 0.24.0 update: runtime attachment and both world roads

Host cvdc.23 / skinning API8 / JSON26. We observe 93a638 and 329890Source comes from runtime
ITransformAttachment, no definition of parentTransform or TLS propagator. Audited caller
confirms attachment/source/child/bufor the result by passive Windows unwind. The following
applies controls Compose, unit scale, source/rigu, publication, specific queue entry, pickup,
append and GPU. Update without resolver, slot and unknown variants have explicit status, no
Fallback. JSON saves update_path, binding_kind and the exact reasons for rejection. Callsite
details and scope: redgraph-integration.mdSection 0.24.0One common package; validation in the
game still required.


### 0.24.1 update: flags and world certificate of a particular draft

Host cvdc.24 / skinning API9 / JSON27. Runtime attachment flags do not constitute a universal
activity test; allowing a confirmed resolver call and existing
source/rigu/Compose/publication/receive/GPU control. We maintain strict flags and stability
control. The world certificate is frozen with the GPU copy download app; the previous reasons
for rejection remain in the trial register. The CPU history, tolerances and world grids are
preserved. Conflicts of confirmed sources/source-local are permanent, and the lack of other
proof is not a conflict nor a pretext for replacing the recorded copy certificate. JSON27
separates sample_collection_incomplete, exported_samples_world_verification, and
skeleton_output_status, without declaring the full frame of the samples. Details and scope:
redgraph-integration.md, section 0.24.1.


### Responsibilities division: capture and qualification of dataset

This arrangement replaces an earlier requirement for mods to reject the entire frame with an
omitted figure or body before recording.

Mod is responsible for the technical correctness of the capture: recording the required
images, secure reading of the GPU, existing frame and view controls, memory budgets and atomic
file publication. Critical reading error, overflow, confirmed inconsistency of the required
capture data or disk error rejects the entire attempt. We do not weaken the existing
sync, data sources or tolerance controls.

The recording of mod is the source material for offline evaluation. Technically correct
images can be saved with partial or non-verified annotations, whose shortcomings and causes
are explicit in metadata. This includes, among other things, an inaccessible pose, unconfirmed
world, bone conflict, or partial mask cover. Mod does not replace the missing guesses and does
not mean unconfirmed data as valid. The recording itself is not a sample acceptance for
dataset. The later requirement for the selected 2D or 3D pose export describes section
[complete animated skeleton](#full-03616-animated-skeleton).

Python qualifies material for dataset export according to agreed criteria. It evaluates the
completeness of files and annotations, the compatibility of frame and IDs, the
available evidence of GPU/world, bone conflicts and required coverage. The rejected frame is
excluded from export with a specific cause. The originals remain for diagnosis and retraining
after changing the criteria; their deletion requires separate arrangement.

The visible form/body without the required valid markings excludes frame from the target
dataset, also when it is prepared body or decoration outside the supported NPC representation.
Mod can save it as source material. We do not now add to the mod of detecting these cases
or their maskowania/rigs.
#### Planning to check the completeness of the RGB masks

In the offline application we will introduce independent segmentation with RGB. Comparison
with the mod mask in the same frame and the resolution domain is intended to indicate
visible characters without label, significant body defects and ambiguous assignments in the
crowd. Expressive shortcomings exclude the sample from export with a given cause. Inconclusive
cases are subject to manual evaluation. Original images, masks and identifiers are preserved.

Segmentation indicates a discrepancy of coverage. The determination of whether the cause was a
shader requires diagnostic data of the drawings. The choice of the model and automatic
rejection thresholds will be determined during offline work after evaluation of manually
checked frames. The filter cover will be validated.

At this stage, we are changing only liability specifications. Python, qualification mechanisms
and report format are not yet implemented.

### Update 0.24.2: range sample_collection_incomplete

Collector 0.24.2 / JSON28, host cvdc.24 and skinning API9 unchanged. Samples are collected
only for the ID transmitted to WatchNpcSkinning after testing for visibility. The candidate of
the frustum outside of this set is consciously unobserved, so the lack of its sample does not
set sample_collection_incomplete. Registration errors, deficiencies, conflicts and reading
errors inside the observed set are still reported.

We retain the collection by re-arming the final frame, regardless of the selection of the
frustum and the final mask. Stop/anulowanie will zero it; the result of the frame has its own
copy of the sorted ID, the registration result and the counter of the omitted ranges of
drawings outside the set. Newly visible people still save the lack of a sample of pose without
removing them from the mask. We do not change the control of GPU/source world, tolerance
thresholds, masks, rigs or sync after DLSS.


## GPU camera and reference after DLSS — 0.25.0

We save CPU cb12 and read the actual VS b1 at one qualified GBuffer main drawing. The 1501
catalogue of audited VS and its hash are in the manifesto. The audit includes SV_Position with
ditches 28..31 and subtraction of integer origin row 38 / 131072. This is proof of
representative draw, not all materials. The certificate includes frame/view/draw, VS hash,
viewport, source write/buffer-ref and 40 poems b1 as unat32, without addresses.

The copy requires an approved graph, known tables CBV/heaps, a frame/draw marker and a Fence.
We compare the full projection of the GPU with the unchanged cb12 of the drawings and both
callbacks of the images, also reversed the W-Z depths. We do not match the matrix.

For DLSS we passively observe slSetConstants/slSetTag/slEvaluateFeature. We require correct
GUID/version, callsite games 2.5, context node/view, same frame/token/viewport/list,
successful SR or RR, and compatibility of actual image resources and extenders. We freeze
before Evaluate, control the constant version. resource_match_mask: bit 1=RGB input, 2=strekh,
4=RGB output. We do not match the size of this proof. Frame Generation does not replace this
proof.

Native retains jittered rasterization projection. RGB after DLSS receives observed
non-jitter-free projection only after confirmation of the GPU camera, pozy/osi Streamline,
reverse matrix, depth, jitter and resources. The actual off-center components remain. Without
looking for znaku/offsetu with the slightest error. The tolerances of skinning/world remain
unchanged.

JSON29 adds verification_status, gpu_camera, dlss_input, projection_domain,
output_view_to_clip, viewport and resolution. The not available output projection is null. No
camera ID is explicit without annotation and does not remove valid source images.
markera/readback's recorded copy rejects the capture.

pose_check.dds uses confirmed projection after DLSS; camera_check.dds compares the static
points of the scene between captures on RGB after DLSS. Source images, resolve and hair remain
unchanged. Post tropeth is point-map native depth, and the mask is also not a temporal
reconstruction. We do not declare the compatibility of each reconstructed RGB pixel with the
current geometry.

One-pack receiver test: several F8 with static camera, camera movement and moving NPC, with
DLSS/FG on and motion blur on. We evaluate statuses, errors and caps mainly after DLSS. No
audited VS, unknown crop/upscaler or no observation API means explicitly. A compilation or
round-trip matrix does not close the runtime validation.


## Historical approach 0.25.1 — replaced after review by 0.25.2

Tests 0.25.0 with 16 November 00:04:51, 00:04:55 and 00:05:07 confirmed the VS b1 camera in
three frames (98445, 98774, 99691). Past GPU marker/fence, view/viewport, and compatibility of
full projection with cb12. Public DLSS SR used the same token, port and listview; input and
output RGB matched. resource_match_mask=5 resulted from a physically different source of
depth. This was not proof of the faulty camera.

The local EXE 2.5 has been tracked: ApplyDLSS at 77f2e3 calls manager 228f210. Depth comes
from flow 0xdebf0c27; depth tag at 228f47b hits through the wrapper 2e8175c and SetTag at
2e818d9. Evaluate is at 228f815. It is ModifiedDepth, not recorded depth geometers 0x61f178d4.
The current m_postFXWeaponDepthCorrection e8544afe49d22533c310e38b5da3c9cc has been reading
below the float32(0.9) and for higher values rekonstruuje/koryguje, the depth of the weapon.
From this code comes the limit of the scope; we do not add geometric tolerance.

The copy requires the same list from TLS, the emptying of the existing barrier queue by the
REDGraph mechanism and the known 0 plane state. After the copy, we play the exact state. The
own marker and fence confirm the execution. The buffers and resource are released by the retire,
with an equalization of the budget allocation. The lack of proper completion of the recorded
copy rejects the capture.

Snapshot is compared with all pixels of saved depth geometers as float32 bit after bit.
Invalid values or differences outside the scope of correction block confirmation. Differences
in range >=0.9f are allowed only when observing audited PS in ModifyDepth in the same
frame, graph, and view. We do not change old direct resource_match_mask: remains 5. New proof is
in camera.dlss_depth_correspondence: frame, source, status/reason, number of comparisons,
differences, differences outside the scope of correction, incorrect pixels and Shadera
observation.

There was a one-time control of the camera's further logic on the actual stored matrices from
three attempts, with the model result of depth proof provided. The rest of the check was not
omitted: past position, axes, reverse projection and jitter (Jitter matrix errors max.
3.1e-11). On purpose, the wrong depth is discarded, and the previous verified zerowana flag.
This is not an attempt of a new GPU copy in the game. The cover after DLSS will use the
projection without jitter after passing the entire chain.

There is one package and F8 left in the game: two shots in a similar direction with a common
scene, then NPC/kamera in motion. We check Camera proof, DLSS depth link, JSON30 and
pose_check. Temporal accuracy of each DLSS pixel and full dataset qualification we still do
not declare.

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


## 0.27.0 — Postponed states and safe snapshot depth

The range accepted by the user, including its own depth reader. Changes remain in existing
audit files: engine_250.hpp, render_flow.cpp, internal.hpp, instance_mask.cpp/.hpp, rg_host.h,
CMakeLists.txt and collector code frame_readback.cpp/capture.cpp. We do not add a separate
framework.

1. Explicit the history of the same barrier listy/generacji remains the primary source of the
   state. With the confirmed first use you can read the local engine register and the map of
   deferred requirements. Sentinel does not mean COMMON. Loss of history, split, aliasing and
   previous overflows block fallback.
2. The proof is waiting for observation of the native resolver 337F20, also inside the 3E6CFC
   merge. Checks the source TextureRef/COM, the context and generation before and after the
   original. Each episode requires an observed barrier or a confirmed lack of need to change
   the state. The anchor is a real global engine entry or the exact state with the explicit
   prefix history; we do not select according to CPU time.
3. ExecuteCommandLists confirms the prefix before the body on the actual direct queue.
   Duplicate, reverse order, overlapping calls and generation change do not create a
   certificate. Anulowanie/rearm invalidates the old evidence.
4. Geometry depth and DLSS input copy the pixelshader `Texture2D<float>.Load`
   + `asuint` to private R32_UINT. We do not make barriers on original
   read textures. Shader requires observed PSR in the permitted read flags combination.
   Sources R32_FLOAT, R32_TYPELESS and R32G8X24_TYPELESS, single warstwa/mip/sample; other
   variants have explicit no support. Private image passes RT/COPY_SOURCE/RT; the result is
   recorded as the current R32_FLOAT. The original ModifyDepth target is copied only with the
   exact DEPTH_WRITE.
5. Your own course retains the state of graphics and compute: PSO, root, heats, both domains
   tables, OM, viewport, scissor and topology. We do not run it with unknown
   queries/predykacji or inability to recreate the state. Native graphics root verified in
   both creators 2.5 contains only tables.
6. API5 adds three rg_depth_state_proof at the end rg_camera_depthJSON33 records the origin,
   lokalny/first/resolved state, generation, number of episodes, anchor_source, status and
   named reason. Roles: producer_input / producer_target / dlss_inputStatus 0=None,
   1=expected, 2=confirmed, 3=Rejected. state_source 1=explicit barrier, 2= Native register;
   anchor_source 1=explicit history, 2=global clearing entry. For explicit history
   submission_verified means the existing local basis, without a new proof_id.
7. Claim and each episode consume an entry from the current global limit of 131072; the
   private register has 8 slots and max. 256 episodes for proof. We do not shorten the proof:
   overflow rejects all capture. Own images, stacks and readback count to 512 MiB;
   release by retire, also on cancellation. Critical errors recorded by kopii/markers still
   reject capture.

audit reason 172=limit of native evidence, 173=unconfirmed native state, 174=unreplaceable
state of own reading. Detailed proof reason contain names in JSON/logu. correction_verified
requires all three evidence, complete comparisons of input/replay/tag and previous controls of
kamery/Evaluate. Even bitally equal to the depth does not care about confirmation of the DLSS
entry status.

Receiving F8: no weapons and no weapons, also kamera/NPC in motion. We require real meters
full image, zero differences input/replay/tag, correct markers, state_proofs_verified and
independent camera_and_jitter_verifiedThe compilation itself, model test or image appearance
does not close validation in the game.


## 0.28.0 — full state path after aliasing

The scope includes amendments agreed after three failed audits0.27.0 and gaps in state and
budget restoration found in a comprehensive review. Files and technologies remain consistent
with 0.27.0, without new bibliotek/klas/frameworka.

- We observe the entire native alias senders3E3540(textures),3E8C04(buffers) and actual
  resed3E380C for texture, with the behavior of TLS/epoch and ABI. The register records the
  exact indeks/payload in line native before flush. COMResourceBarrier confirms
  list/gen/ptr/count/caller3E3BDB compatible and uses the certificate once.
- Only such a qualified native alias restricts state loss to Before/After. Another alias with
  an unknown scope retains global nullification. We do not declare knowledge of physical heap
  offsets or independent audit of their imposition.
- Reseed depth is collected only for two named resources in the selected klatce/main view.
  Each seed has its own ID, COM, list/gen, actual local state score and barrier certificate.
  No first-use after such resed is legal; this does not mean allowing the undocumented local
  state itself.
- The division of the planes allows native proof for depths despite the entry only stencil.
  They do not bypass the split depths, loss of history or limits. The buffers of old buckets
  are not read at count=0, just as in native lookup1DC4F4.
- In-place global resolution uses a separate anchor without self-edge. In the audited caller,
  the merged root current map is first cleaned; another variant has the exact reason for
  refusal. The result of resolved_state is explicit for the anchor. In-place requires prior
  transfer and prefix relationship before the body; we do not allow a barrier added after
  snapshot to the same list. The final state of the prefix must continue to cover the body
  requirement.
- Original Shader reading, VS/PS replay, complete comparisons, all markers, fence,
  lifecycles0/1/2, the only Evaluate, token/viewport and camera remain.
- Corrected restoration of native compute root/tables after all inline dispatches and merge,
  nullification of knowledge after ExecuteBundle, and actual accounting of basic GPU
  allocations. Limit512MiB and other limits without increasing.

API6 adds at the end of rg_camera_depth producer_binding_reason, dlss_binding_reason,
producer_setup_step, dlss_setup_step. The prefixes API4/5 remain limited to struct_size.
JSON34 contains these fields and named causes. state_source3 / anchor_source3 denotes native
reeseed associated with an alias; the status of pending does not become verified before the
actual submission of this list. It is not a self-edge nor a guessing state with the wrapper
Streamline.

Binding Reasons:1=no identity list4,2=PSO,3=graphics root,4=the history of compute
root,5=OM,6=heaps,7=topology,8=viewport,9=cissor,10=unknown predication, 11=active
predication,12=history of questions,13=active query,14=non-innavigable GSroot, 15=unverified
layout compute. Zero means no refusal of this goal; it does not prove the completion of later
stages.

Producer setup step:0=validation,1=private reading,2=replay resource,3=DSV,
4/5/6=input/output/replay readback,7=constants pipeline,8=constants GPU, 9=constants
readback,10=marker upload,11=map marker,12=map constants, 13=recorded commands. DLSS
steps:0=validation,1=private reading,2=footprint, 3= budget,4=readback,5=marker upload,6=map
marker,7=map readback,8=recorded commands. Full state reason names are in JSON/logu; status0
has not_attempted.

Receipt requires new shots in the game and full results of three comparisons and a separate
camera certificate. We do not consider this version confirmed by build/review. itself

## 0.29.0 — shared compute depth readback

Both technical snapshots (geometry input and tagged DLSS input) use one CS:
Texture2D<float>.Load, assuit, RWTexture2D<uint>. Dispatch 8x8 checks the limits, without
interpolation and changes in the state of the source. A well-known NPSR and the previous
certificate stanu/submission. Baseline UAV R32_UINT passes only UAV -> COPY_SOURCE -> UAV. The
full pixel domain remains. Preflight collects all the correct bindings and source description
before commands. It does not require IA/RS/OM for compute. Played PSO/CS root/heaps/GS and CS
tables must have a known origin; unknown root is not the default empty root. Original
ModifyDepth VS/PS replay keeps its own controls grafiki/topologii.

API7 appends read_conditions[2] and producer_tag_comparison_performed after the
API6 prefix. JSON35 includes evaluated/failed, the source description, and named
missing conditions. A missing tag snapshot has reason 175 and a null mismatch
count. Unequal compared pixels retain reason 134. Existing budgets, tolerances,
markers, GPU fence, full comparisons, and atomic writes still apply. Acceptance
requires an F8 capture.

## 0.30.0 — Palette readability and deficiency causes

Legacy snapshot unchanged. A separate query skinning_draw_status added to the host API
identifies the actual draw, frame, generation list, watch epoch, owner generation, hash
siatki/VS and the qualification of the IA. The classification requires the correct instance of
the approved graph node, the main view and the original PSO. Two audited MeshStatic VS may
justify the expected lack of direct reading of the palette; this is not proof of the lack of
prior deformity compute or pose. The classification is separate from the whitelist mask and
frozen before the private work of the GPU.

The collector questions the relevance only after RG_E_UNAVAILABLE. FULL/ARG and other errors
must not become the expected absence. With the existing record, all controls are performed.
The earlier rejection can continue to set sample_collection_incomplete, even if the later
resolve of the GPU succeeds. collection_events retains these events and primary statuses.
Checks of GPU/world, masks, images and tolerances remain unchanged. CPU64MiB includes the
reserved log capacity; the override rejects the attempt instead of cutting the data.

Host cvdc.34/skinning API10, JSON36, camera API7. Receipt requires new F8. This change does
not repair a separate native buffer holder pool failure.

## 0.31.0 — preserving the input of the producer and records to the depth

Accepted range: export of ModifyDepth inputs, bitmap of differences and command log to the
same resource in the captured frame, without changing qualification. New images are in
`pre_dlss/modify_depth_input.dds` (R32_FLOAT) and `pre_dlss/modify_depth_difference.dds`
(R32_UINT, 0 identical / 1 various bits). Full map counter must match with
producer_input_differences audit. The actual source format and footprint/pitch complex copy
are preserved in JSON.

`modify_depth_audit` contains 1004 words Uint32 constants GPU in order b0[132], b1[216],
b6[28], b12[628], without the marker header. The log has frame, graph signature, list
generation identifiers, hash/nazw node type, command type, depth-write/depth-func PSO if
known, viewport/scissor, subset and target_matches. It does not contain engine indicators.
Unknown data remains null or explicitly unknown; it is not assigned to the producer by the
name.

The observation includes draw/indexed/indirect, clear depth, copy texture/resource/tiles,
resolve/resolve-region, discard, alias, and border render pass/bundle. Render pass and Bundle
are not developed in full registration; coverage_unknown remains explicit. Resource without
ALLOW_UNORDERED_ACCESS is not an independent proof of lack of records by alias.

Between_snapshots: 0 account unknown, 1 outside the compartment, 2 inside. It requires a type1
submission or order of the same generation of list inside the group. record_id itself is the
order of CPU registration. The log indicates potential manufacturers; the reason for changes
in specific pixels must be confirmed by data. It does not raise correction_verified and does
not bypass the error132. Critical export error, marker/readback or overflow rejects the entire
sample. Both additional DDS and JSON are part of the site checking, atomic recording and
controlled cleaning.

Receipt: new F8 on the same scene without weapons and with karabinem/lunetA. Set the gap map
area with RGB, producer input and later geometry and confirmed log accounts. Do not
declare the end of the depth audit before the attempt in the game. The native failure of the
BufferRef pool remains a separate issue.

## 0.32.0 — uniform separation of depths and position control

Each reading point retains its own domain. The earlier ModifyDepth input is an independent
diagnostic image; we do not create a non-existent RGB pair for it. The later pair pre_dlss and
post_dlss remain unchanged in content and stage. The certificate of the earlier chain and the
relation to the later geometry are separated, and the previous
correction_verified/gpu_link_verified retain a strict meaning. The schema38 and the camera
API9 explicitly describe this division.

The new producer_chain_verified requires read and correct entry of a particular producer,
one attempt, a complete comparison of the original replay and its result with the actual
tagged depth Evaluate, fixed cameras and pixel mapping, states, markers/fence and resource
identity. producer_chain_gpu_link_verified adds full confirmation of the SL camera. Later
changes of the same resource do not invalidate the earlier proof, but remain visible as
geometry_snapshot_relation2, incompatibility of the old certificate and a full map of
differences. Another resource: relation3 and lack of new evidence from Reason178. NaN/Inf or
depth outside[0,1] at any point of producenta/replay/tag exclude new evidence (reason179). We
do not identify the author of the difference nor recognize the incomplete log as complete
proof of causality.

Position control uses the same representation as native: three int32 of the current GPU
original row38 converted float32 *2^-17. SL must be exactly equal to this result. Full
projection of GPU/cb12 and osie/jitter/frame remain required. We do not raise tolerance for
inverse translation; we retain observed errors of this other representation as diagnostics.
All axes are also recorded when rejected. Hash without proof of the presence of a given stage
has null.

Acceptance requires new F8 captures on 0.32.0 with scoped weapons and movement.
Reanalyzing recorded data verifies the mathematics and criteria. Verify the new
DLL separately in game. The existing limits and mask, hair, pose, and atomic
write mechanisms remain in force. This change adds no GPU buffer, shader, or
native hook.

## 0.33.0 — Collector support

Registration of six C++ variables occurs when loading the DLL, via the Mod Settings API 1
queue. In the first attempt to callback `BaseInitialization` started after processing the
scripts and the collector remained blank. After transferring the registration in the game 2.5
and with Mod Settings 0.2.31, the collector section with all four keys was visible, the 10
interval and the 50 GB limit. The collector picked up these values, and the game was closed
after the menu test.

The normal JSON39 package retains both RGB/depth pairs, masks, available rigs, poses, audits
and diagnostic depth input images. The `trace` field of normal capture has `null` and
`trace_status=omitted_by_capture_mode`. In diagnostic mode we export the log and available DDS
caps. The host watcher and technical read rejection retain the existing policy.

Second mode uses a monotonic clock, and a mode 0 counter frames Engine. We limit the final
frame selection to 5 s from the application, with the last second reserved for the final
recording in the absence of a sample pose. Waiting for the final fence and markers has separate
5 p. The game thread accepts the keys and tries to readm only in the active gameplay. The
collector reads the player's status, restore the game, menu and progress of the simulation
clock by SDK and RTTI methods. `REC` use a compound draw `m_present` Limited to
`CRenderNode_RenderFinal2D`.

The local attempt included new ranges of settings, one sample per frame number, omitting
deadlines, precise budget limit, rejecting a larger package by byte, cancelling, another
successful record and publication order relative to the change of limit. JSON39 of both modes
and sizes of DDS were also tested. The reception of shortcuts, pause menu, series, timeouts
and message visibility during the gameplay and the control of both RGB are part of the further
attempt in the game.

## Configurable recording and capture range

The agreed range for the next stage after 0.33.1. This applies to the usual gameplay in
Cyberpunk 2077 2.5. The results of the 0.34.0 version trials are described in [REDGraph
integration documentation](redgraph-integration.md#user-trials-in-25-game--2026-11-25).

### Menu and requests

The F8 reports a single capture, F10 launches or stops the series, F11 cancels the current
trial before publication. We remove the action and assignment field F9. F8 and F10 use the
same sections **Data saved** and **Diagnosis** in Mod Settings. Each accepted request freezes
the selection of results, and the subsequent requests of the series apply the last approved
settings. The space limit still works according to the separate update rule for publication.

| Independent Data Options | Result |
| --- | --- |
| Native RGB, native depth, native NPC mask | Three separate DDS file options in `pre_dlss/`. |
| RGB after DLSS, Deep after DLSS, NPC mask after DLSS | Three separate DDS file options in `post_dlss/`. |
| 2D skeletal endorsements after DLSS | Current outside with the projection of available keypoints into the output image. |
| 3D skeletal endorsements after DLSS | Current outside with keypoint positions in the game world. “After DLSS” defines the selection domain of visible NPCs. |

All diagnostic options are disabled by default. By default, six image and mask options and 3D
options are enabled. The 2D option is disabled. When all results are disabled, the collector
refuses capture or starts a series with a message in the game and without creating empty
captures.

| Independent diagnostic option | Result |
| --- | --- |
| DLSS input depth | `pre_dlss/dlss_input_depth.dds` and information about the actual Evaluate entrance. |
| Audit of ModifyDepth | `pre_dlss/modify_depth_input.dds`, `pre_dlss/modify_depth_difference.dds`, frozen constant GPU and comparison result. |
| Log of deep operations | Nodes and events in JSON with scope and observation limitations. |
| Camera reproducibility control | `camera_check.dds` and statistics relative to available capture references. |
| DLSS skeleton cover | `pose_check.dds` with confirmed bones and bonnet contour in output resolution. |
| Raw out of the animation graph | Graff samples, mapping and full related definitions in `rigs/rig_*.json`. |
| Details of skinning verification | Palettes, evidence of the connection of pose to the world, the attempts of drawings and the causes of rejections. |
| Details of the masks and the owners of the drawings | Detailed mapping of drawings and omissions of replay masks. |
| Raw data of the renderer camera | Fixed GPUs and Streamline and camera control details. |

Collector operation logs and development tools REDGraph remain separate mechanisms. Switches
refer to the intercept package.

### Notes and recording contract

- For both NPC annotations, it must have at least one unambiguous pixel of the final mask
  after DLSS. From 0.36.17 skinning observes fraustum candidates from the initial testing and
  recording of observations, also obscured. NPC visible only in frame the final can have a
  complete pose; if it is outside the set of observations, it remains explicit missing. Native
  RGB, depth and mask have their own recording options.
- Keypoints represent the current animation from confirmed skinning samples of the same frame
  and view. We retain the NPC ID, source component, names, hierarchy and status. Palettes
  compatibility, connection to the world and handling conflicts remain required. Body and head
  retain their hierarchy. The deficiencies have `null` with cause. Full definition of rigs
  saves only the raw pose option.
- For 3D we record the positions of the dice in the game world and the position and
  orientation of the rendering camera once on frame. We document the axis and matrix
  convention. The conversion of points to the camera system remains offline. For 2D we use the
  confirmed output projection without jitter. When it is missing, 2D has `null` with cause and
  the correct 3D remains available. If the 3D camera is unavailable, its status is explicit,
  and the confirmed world positions remain available.
- If 2D and 3D are selected together, they share the calculated positions and one keypoint
  entry. In 2D we save fractional pixel coordinates, starting in the upper left corner, image
  dimensions and the position of the point outside the frame or behind the camera. Geometric
  projection of the image after the DLSS has temporal limitations. The visibility of the NPC
  according to the mask does not determine the visibility of a single pond.
- `capture.json` in the new diagram contains the source of the request, versions, frame, view,
  selection of results, actual files and statuses. Distinguishes the disabled option, the
  desired result unavailable and the result saved. It preserves formats, dimensions, mapping
  of mask labels and brief evidence required to interpret the selected data. We remove the
  distinction `capture_mode` normal/diagnostic. Neighborhood files of older diagrams continue
  to enter the budget.

#### Full 0.36.16 animated skeleton

- If the user chooses to record a 2D or 3D skeleton, each NPC detected in the final mask after
  the DLSS must have a confirmed position of the entire body of the same frame. There is no
  even one required anatomic bone, for example a hand or foot, rejects capture. Completeness
  concerns the anatomy of the body, including fingers, and does not require technical nodes
  such as `Trajectory` or arms holders.
- The cover of the body part and the position of the pond outside the frame do not reduce the
  required position. The 3D coordinates remain required. In 2D the position outside the frame
  or behind the camera has a separate status. The absence of a confirmed projection of the
  entire frame prevents the recording of the selected 2D anotation.
- Rejection occurs before creating a directory and saving any capture file. Log contains the
  cause, NPC ID and missing points, if possible. F10 counts the discarded test and continues
  the series. Frame without the detected NPC may have a valid empty skeleton list. Checking
  the completeness of the pose works only with the selected 2D or 3D anotation. The evaluation
  of body defects and bodies omitted by the mask still belongs to offline qualification.
- JSON50 describes the currently recognized standard humanoid rig with 71 names. It requires
  66 anatomic points, including fingers, and explicitly distinguishes technical bones and
  complementary components. Runs can only share a portion of the palette. Additional points
  come from a stable named input pose of the same skinning after selecting the version and
  verifying the connection to the world. The status of `available_from_matched_skinning_input`
  distinguishes such points from the directly proven GPU matrix. The skeleton of the
  unrecognized type results in the rejection of the selected annotation.

#### Observation of 0.36.17 candidates

- Skinning observes the sum of the two collections designated by the existing conservative
  frustum filter: candidates attached to the pre-frame and the current candidates read on the
  game's theme when recording observation. The filter takes into account uncertain bounces and
  obscured characters. The collection composition is frozen for the time of capture.
- Before the observation begins, we fasten the actual, loaded animated components of the
  candidates. The raw root graph still has the scope of the initial mask. Registration of the
  veiled NPC does not require receiving its sample before the final frame is armed. Further
  selection and reading of static rigs result from the final mask after DLSS. The recording of
  bones and control of the 66 points include only the final visible NPC.
- JSON51 and log distinguish between the set of observations, the ID visible in frame
  preliminary, the newly visible NPC under observation and visible outside the collection. The
  recording also includes the results of the registration of the ID and sources. NPC outside
  the observation or with the missing required bone still rejects the whole capture at the
  selected 2D or 3D. We preserve the budgets of the CPU and GPU, timeouts and atomic
  recording.

### Conditional implementation

- The request sets the sum of the dependencies of the selected results separately for the
  initial and final frame. The initial frame is needed for animation observation and provides
  visibility after DLSS for diagnostics and root selection of raw graph. Skinning itself
  includes a wider set of candidates. The export of masks, images or depth diagnostics starts
  with the final frame.
- The native mask requires replay and native depth. The mask after the DLSS also requires
  depth after the DLSS and mapping labels with depth control. The pose and frame cover require
  visibility after the DLSS. The 3D itself omits the projection of keypoints, and the cover
  needs RGB pixels after the DLSS. The camera for 3D coordinates and the proper 2D projection
  have separate requirements from depth input audit.
- A raw animation graph and skinning proof have separate observation windows. Keypoint export
  requires skinning proof, and the export of the raw pose itself requires graphs and related
  rigs. Covers, full reports and comparisons of reproductions run only the necessary
  calculations. The reproduction uses camera and output depth and RGB to cover and retains a
  reference only for the enabled option.
- Host is to separate the requests of mask, camera, DLSS input reading, ModifyDepth
  producer's audit and his log. The log retains the identification of the observed
  resource and markers, and the full image audit export has its own read description. The
  separation also applies to reservation and copying of data, not only the conditions of
  serialization. We preserve the evidence of resources, the order of the submission, frame,
  view, markers and fence required by the active stages.
- Intermediate data remain in memory even when their export is disabled. GPU buffers are
  released by the existing `retire` mechanism. The list of files before saving contains only
  the selected available results and manifest. Limit of 1–5000 GB (default 50 GB), check of
  free space and atomic publication include a full package with diagnostics. We maintain
  timeouts and cancellations.

### Experimental ID with original GBuffer — 0.36.2

The independent **Experimental renderer ID ( native)** option includes an additional label
target for the time of the selected frame. Labels come from the recognized ranges of real call
instances. A standalone attempt can save the manifest and native ID texture without playing
geometry, RGB and depth and without pre-frame. Parallel marked results retain their existing
dependencies.

We mark exports as partial. We keep unknown owners as `UINT32_MAX`Options outside the
qualification retain the original pipeline games and are reported as omitted. Graff checks,
resource life time, frame compatibility and reading remain required. [Integration and
testing](redgraph-integration.md#0362--cvdc43--experimental-id-in-gbuffer)

In the 0.36.3 manifest JSON45 saves the reasons for omissions for confirmed NPCs, known
backgrounds and unknown owners, also without the stored ID mask. The exact combinations of
owners allow you to sum up drags once. Each variant group contains available Shader
identifiers and session ID pipeline. Limits are reported separately with the threshold and
number of events. Cut details leaves full sum. [Integration of
diagnostics](redgraph-integration.md#0363--cvdc44--diagnosis-of-omissions)

From 0.36.4 buffer 1 MiB stores only saved instance labels. IA input views share the address
area preceding the first instance and the original draw retains its start index. JSON46
provides the size of the actual label saved, the cost avoided by omitting prefixes and the
number of views exceeding the empty buffer capacity. [Buffer
Integration](redgraph-integration.md#0364--cvdc45--instance-label-buffer)

From 0.36.5 experimental ID allows GBuffer runs with single `WaveActiveBitOr` to 32-bit value
in PS SM 6.0. We check the instructions, its declaration and the DXIL module flag and the
current conditions of pipeline. In this class, `discard`, other wave and quad operations, UAV
side effects and forced early depth. The original PS retains wave operation and its control
flow. [Comparison on GPU](redgraph-integration.md#0365--cvdc46--waveactivebitor-in-gbuffer)

From 0.36.6, the experimental ID also includes qualified non-blend hair drawing in
`Hair_Opaque`. We require a compatible graph node, four GBuffer targets, the original
`SV_DepthLessEqual` and the original EQUAL stencil-free stencil. The new ID target works in
original drawing, with the behavior of `discard` and depth test. The qualification results
from DXIL and the status of pipeline. Blending and auxiliary runs remain disabled. [GPU
conditions and test](redgraph-integration.md#0366--cvdc47--nonblended-hair-in-native-id)

From 0.36.7, the second qualification in `Hair_Opaque` includes `hair_proxy` without
`discard`, with `SV_ClipDistance` on the VS side and stencil ALWAYS without stencil. Other
DXIL, pipeline and graph conditions are required. The variant retains original geometry, depth
and DSV tests and condition.

**Experimental renderer ID (Post-DLSS)** separately turns on the
`post_dlss/npc_renderer_id.dds` record. The calculation requires native ID and both depths
from the same frame. When only ID after DLSS is selected, native ID and depth images are used
to calculate. The recording of these images depends on their own switches. Labels are
transferred without interpolation according to the previous classic mask mapping. The positive
label is preserved at a consistent depth. Incompatibility is given by `UINT32_MAX`, just like
the unknown owner in the source pixel. JSON47 saves availability, depth rejection and label
counters separately. The result remains a partial mapping with output dimensions, with a
temporal reconstruction of DLSS outside the scope of validation.

From 0.36.8 JSON48 completes the omitted variants of ID with `pipeline_rejection`. The field
contains a list of unfulfilled conditions and a mask for reading and writing stencil and
operations of both walls from the original PSO. The recording also includes comparison mode,
sampling quality and number of input elements. `null` signals the lack of a certificate of PSO
rejection for the given entry. The data is available on each ID capture, also when the
label texture has not been created. The conditions for allowing variants retain the rules of
0.36.7.

From 0.36.9 qualified `hair_proxy` can save stencil during the original drawing ID. Pipeline
requires read mask `0xE0` and full write mask `0xFF`. Both walls have a comparison of ALWAYS,
KEEP at failure of the stentcil or depth test and REPLACE at success. The variant retains
operations, DSV and dynamic `StencilRef` calls. The class is recognized according to DXIL, the
status of pipeline and the graph node.

From 0.36.10 limit 1024 refers to options ID adopted to cache after notification of actual
drawing in captured frame. Original PSO descriptions have a separate budget 48 MiB and share
identical bytecode. With the full cache, you can reuse the place after the rejection completed
or after the variant, the last use of which confirms the completed function. The preserved
description allows you to prepare the removed variant again. The crossings of both limits
remain visible in JSON48.

From 0.36.11 variant `hair_proxy` with `SV_ClipDistance` and the state stencil ALWAYS/REPLACE
with 0.36.9 can also have a single instruction `discard` in PS. Fragment rejected by the
original shader retains the previous stencil and ID label. Qualification according to DXIL,
status pipeline and `Hair_Opaque` provides native ID and its mapping after DLSS with existing
depth control.

From 0.36.12 to select the native ID or ID after DLSS starts in the usual gameplay the
preparation of PSO variants observed on the actual indexed main view drawings. A common worker
gives priority to requests from the intercepted frame and variants with a stencil condition
typical of the hair. Preparation is limited by budget and does not stop the drawing. Pipeline
appearing for the first time during capture can still be reported from this frame. Expectation
remains visible in diagnostics.

From 0.36.13, the RTV and DSV records attribute the observed view to the range and generation
of the living pile of a given device. Extinction of the stack allows you to recover entries
and re-use the address requires a new view observation. If the copy is from an unknown source,
the target description becomes unknown. In JSON49, `native_renderer_id.diagnostics.bindings`
gives detailed reasons for the lack of binding and counters by the owner. It includes the
register status of the weapon and the planning of the output copy, also when the ID images are
not available.

From 0.36.14, the **Skip capture if a selected renderer ID mask is missing** option in the
**Diagnostics** section is disabled by default. After switching on the collector checks the
presence of selected ID results after reading the end frame. For each missing result, it saves
the reason in the log and skips the writing of the entire capture, including the manifest.
Concerns F8 and F10. The ongoing series continues to try again, and the summary counts the
rejected captures as `rejected`. When selecting the ID only after DLSS, the native version
remains its inner dependencies. The empty content of the existing mask and the loss of the
silhouette are subject to subsequent offline qualification.

From 0.36.15 the ID record includes a quadruple GBuffer with a single conditional `discard` in
the PS SM input block 6.0 in front of a single `WaveActiveBitOr(i32)`. Allowance requires a
proven PSO with D32S8, GREATER_EQUAL and a symmetrical stencil ALWAYS with KEEP or REPLACE at
success. The variant retains the original drawing and saves a separate label. The choice of
the Shader is due to the DXIL and PSO features. The rules for mapping labels after DLSS and
offline sample qualification remain the same as for other non-blended GBuffer classes.

#### Isolation of skinning observations 0.36.18

- GPU score and solved outside require a compatible frame, first draft, CPU version, owner
  generation and observation period. Inconclusive evidence remains unavailable.
- Cancelling invalidates observations of the previous era. Errors and overflows are assigned
  to the era, and the fastened grips of the sources of animation we release passively on the
  theme of the game after the active copies are finished.
- We record correct and unambiguous sources of animation regardless of defective components.
  The equivalent duplicate is shared, and the conflict excludes a given component indicator.
  The incomplete required beyond the visible NPC still rejects capture. Log gives the cause
  per source and JSON52 in skinning diagnostics contains `watch_epoch` and
  `source_registration_rejections`.
- Reaching the limit of 8 MiB, the owner's list of diagnostic drawings means cutting off this
  list. Collecting post evidence and its separate budgets 64 MiB work further.

#### Label Cover Control ID 0.36.19

- Qualified original drawing saves the instance label and bits of `SV_Position.z` for the
  extra purpose of `R32G32_UINT`. We keep the original outputs of GBuffer, disccard, depth
  test and recording and stencil. Allowing PS from `SV_DepthLessEqual` requires proof that it
  saves exactly the component from the input of `SV_Position`.
- The native ID mask requires an internal reading of the full depth of geometry of the same
  frame also with the option of writing it disabled. Each positive label undergoes checking
  the depth of the scene in the reversed Z convention. The `max(4 ULP(scene_depth), 1e-8)`
  tolerance applies. With the inconsistency or incorrect depth, the label becomes `UINT32_MAX`
  (uncertain owner). JSON53 retains the counters separately for compatibility, closer
  geometry, further geometry, and incorrect depth.
- The files of both ID masks retain `R32_UINT`. The mask after the DLSS uses verified native
  labels and the current depth control on the DLSS. The depth of the fragment is given to the
  workpiece.
- The budget of the skinning of the CPU host, GPU host and copies of the collector are by 256
  MiBThe budget of the resources of the purpose ID and its reading is 192 MiB. When filling in
  the required skinning proof we reject the whole captureLog lists the use of host and
  collector, limits, epoch and separate causes in host and the first local cause in collector.
  Other conditions of completeness and atomic recording apply further.

#### Control of depth and skinning budgets 0.36.20

- Host cvdc.59, renderer ID API3, skinning API14, JSON54. Two new API ID entries record the
  source of native depth and return the result of the proof. API1 and API2 label readings
  retain their contract.
- We require an unambiguous pre node and post node in the approved type 1 submission string.
  All instrumentated ID nodes must belong to earlier groups than pre. When rechecking the
  graph, we retain the same signature and set of nodes. Collector records the actual source of
  native depth at the time of recording its copies.
- The DSV identifier is recorded for each successful instrumentated drawing, including
  backgrounds and unknown owners. The observation of the descriptor and its private copy are
  protected against parallel overwriting. The comparison of the source identifier with the
  entire set of drawings allows the mask only with one compatible resource and verified GPU
  reading. The non-compliance causes both ID results, due to `depth_resource_proof`. If the
  rejection of missing ID masks is enabled, we reject the entire capture.
- Reservation of the GPU skinning follows the control of the tree, owner, binding, resource
  status and pipeline copies. The load results from the device's allocation information for
  both committed buffers. The budget overrun by the qualified draw rejects the capture. The
  buffers already recorded retain the reservation to perform the actual Release after Fence.
  The limit of 256 MiB also includes the resources awaiting release.
- Closing the observation window syncs with reservations and publishing errors of this era.
  Readers started earlier can passively finish and release their earlier bookings. After
  closing, they do not reserve new data or change the capture result.
- Log and optional skinning diagnostics record the use of GPU including the pending memory,
  allocation error counters, mapping, allocation and preparation information pipeline. The
  first error indicates the actual frame, draw, reason and HRESULT when the API passed it on.
  The collector also calculates the capacity of the copied skinning vectors.

#### VRS depth validation and DLSS 0.36.21 token identity

- A positive tag ID from the original MRT is retained when important depth values of the
  fragment and scene are consistent with the current tolerance or independent replay mask
  after native GPU resolve confirms exactly the same label in the same pixel. VRS can
  broadcast several pixels common `SV_Position.z` while DSV retains individual depth. Lack,
  other or ambiguous replay label and incorrect depth values leave unconfirmed tag as
  `UINT32_MAX`. We do not move labels from replay to pixels without a positive ID tag.
- When selecting any ID mask, we also calculate the native replay mask as a validation
  dependence. Its recording, replaying by DLSS, reading rigs and skinning remain dependent on
  their options. The DSV source controls, graphs, GPU markers, fence, sizes and limits of both
  masks are valid before using the evidence. After DLSS we continue to check each positive
  transferred pixel with the output depth.
- JSON55 `native_depth_validation` retains the sum of accepted pixels in `matched_pixels`,
  separating `direct_depth_matched_pixels` and `replay_confirmed_pixels` and the direction of
  the original difference. Other rejections retain the causes. The masks remain partial proof.
- Camera API11 binds SetConstants and EvaluateFeature by two passive observations of the
  successful `slGetNewFrameToken` factory from the established callsite of the 2.5 game and
  identical explicit frame number. Each observation must confirm the actually transmitted
  token, number stability, pool generation and lack of ambiguous overwrite during the original
  call. We do not call the FrameToken method or read its private layout. We retain the current
  GPU camera controls, lists, viewports, tags, resource identity and projection without
  jitter.
- Collector requires one Evaluate. Started and completed constant/tage modifications have
  limited observation with window generation; old calls cannot confirm the new attempt in
  secret. By the original APIs we do not maintain our own lock. Unverified projection still
  rejects capture on the requirement of 2D. JSON55 and log save frames numbers only from the
  confirmed factory, Evaluate score, number of attempts, token observation status and exact
  reason for rejection.

#### Register of descriptors and owners of static equipment 0.36.22

- The RTV/DSV registry reserves the capacity of the actual observed stacks, to 1 048 576 slots
  for each type and 4096 stacks combined. The recording and copy of the reserved slot does not
  require an additional entry in the global map. The release of the stacks restores its
  capacity, and the release of the resource invalidates all its descriptions and copies. Mod
  does not attach the resource to the entire session. JSON56 `descriptor_tracking` gives
  `allocated_slots`, `live_entries`, peak usage and limitations. The limit of the entries
  applies to unadopted stacks exceeding the capacity of a given type.
- With the real OM we save the DSV view binding and revisions of the original descriptors.
  Hair stencil and audit ModifyDepth use this specific, still living link. With private replay
  we restore the frozen current frame ID descriptors or require compatibility of all original
  RTV/DSV until the OM is restored. Unknown stack, unobserved entry, change of revision and
  lack of consistent proof means explicit skips the course.
- The owner's register also includes static `entMeshComponent`, regardless of the grid's name,
  shader and mesh proxy subscription limit. We require the observed SetupRenderProxy, audited
  callsite CreateRenderingProxy game 2.5, the same component, thread and buffer init during
  the constructor and compatible current entity owner. The destroyer will nullify the
  generation identity. The assignment of NPC still requires compliance with the actual extent
  of the instance and target set of NPC. The static equipment does not initiate the evidence
  of a palette or world skinning.

#### PSO preparation, holder, LOD and transparency 0.36.23

- Asynchronous worker prepares pipelines ID of the character also from PSO source
  registration. The actual skinning input system sets the priority of the preparation. Sources
  registered before the observation can enter a limited queue. Separate order limits and
  cache, active priority capture and release only after a secure Fence. JSON57 binds the state
  of preparation with session PSO ID and real stage attempts. It preserves the origin of the
  order, refusal, compilation moments, removal from cache, number of ready-made and executed
  instrumentated drawings.
- With a non-set NPC variant, the collector can re-test the final test up to twice at the
  original frame selection date. With the required pose or raw observation, the resume starts
  with a new pre-test after the full screening of the previous observation, with a new set and
  epoch. It does not move images or pose from the old sample. JSON and log record the number
  of the abandoned frame.
- Replay allows an overall class of non-blended, fully-screened pipelines GBuffer with a
  real-time instance system, clip distance and PS containing WaveActiveBitOr without disccard,
  UAV, SV_Depth and SV_Coverage. It retains the original VS/PS and tests depth in a private
  DSV. It requires a confirmed 1 type node before a native copy, OM state, PSO and DSV
  identity consistent with a real source of native depth and previous graph control, port
  view, topology, queries and state restoration. The A/B on GPU for two actual pairs is
  positive.
- Diagnosis of fragments ID v3 distinguishes the unoverwritten pixel from the original
  background tag by Sentinel in the second component of the ID target. JSON57 describes for
  each NPC the differences relative to native play, compatibility of the background depth,
  repeatability of differences when moving 63, 64 and 65 pixels in both axes, and the number
  of zeros transferred after DLSS. The meaning of labels and depth tolerances remain
  preserved. The rule does not fill in the defects created by dithering when changing the LOD
  or the temporal image reconstruction.
- The agreed rule for transparent glasses recognizes their visible geometry as part of the NPC
  regardless of transparency. We save separate observations of assigned ranges in the
  Transparency and HologramDepth_and_Distortion groups, the binding and identity of DSV and
  its explicitly state observed. The composition of masks on this basis is not yet confirmed.
  It requires a separate covering, depth and cover test with real DSV banner, proof of
  synchronisation and verification of transfer after DLSS. Distortion with UAV records remains
  beyond replay. The owner's conflict requires a clear status of uncertainty.

#### Material qualification, visibility and life cycle PSO 0.36.24

- Host cvdc.63, API9 mask, API5 renderer ID, API3 and JSON58 prewarm. GBuffer permission
  requires actual masks of recording material RTV targets, compatible with independent or
  shared blind state. Disabled records and the very velocity record do not confirm coverage. A
  run without color and depth records cannot create replay labels. Sharing the tree requires a
  closed range of instances, 1 rates for all per-instance streams and the absence of
  SV_InstanceID semantics.
- The replay class has been extended by a four-target GBuffer with a audited disccard before
  WaveActiveBitOr and a three-target GBuffer without a disccard. The qualification includes
  the actual DXIL, the state of pipeline and the binding of the drawing. It retains the
  original VS/PS, graph, depth identity, and stencil test.
- The Native label map covers all NPCs registered at the time of the weaponry. The animation
  observation has a separate conservative collection, including uncertain, static, and morph
  components. Indeed, the confirmed NPCs outside the map and the unset type of the entity have
  the status of an unknown label. The use of the agency type cache during rendering is
  passive. The budgets of maps, the registration of sources, copies of CPU/GPU and pins are
  also valid for the extended set. The crossing rejects capture.
- The required endorsements apply to the sum of visible NPCs with a replay post and an ID post
  when the appropriate ID mask is selected. In the case of native IDs with annotations, we
  calculate the visibility of the ID post internally. Each positive pixel ID must pass depth
  control. The set provides the download of rigs, export, cover and validation of the full
  pose. No bones required rejects the entire capture.
- Worker independently prepares the analysis of the replay and variants of ID. Retry includes
  the expectation of NPC and the transitional limitations of queues and entries, with the
  current deadline and up to two repetitions. The journal distinguishes between terminal
  causes and expectations. With the required pose, the retry uses a new preliminary
  observation and a skinning era.
- The source PSO has its own generation marker and life observer. The expired entries are
  recovered together with the source copies after the worker has expired, and the objects used
  by the GPU pass through the retire. Reading depth metadata concerns the actually related PSO
  object. The transitional clone limit retains the description of the living source for later
  replay. We do not cut the list of owners or sources after reaching the limit.
- JSON58 retains a label mismatch matrix in raw, resolved and post domains, including
  conflicts of positive owners and ambiguity of replay. The diagnosis of transparent v2
  retains the status of graph, number of nodes, RTV write mask, draw/range flags, scope of
  view and reason for lack of proof of DSV status. Glass composition still requires separate
  D32 proof.


#### Cover depth prepass, watch range and dithering diagnostics 0.36.25

- Host cvdc.64, API10 mask, coverage diagnostic API1 and JSON59. Extension 3RT card +
  WaveActiveBitOr retains DXIL audit and original VS/PS, material RTV records, safe division
  of instances, graph and DSV.
- The `depth_only_class` class allows 0RT, GE, recording the entire depth and known stencil
  ALWAYS operations that do not determine the coverage, while maintaining discard. It requires
  unambiguous DepthPrepass in an approved graph before the native copy, explicitly observed
  status of DEPTH_WRITE subresource, live DSV and its compatibility with the final native
  resource. Confirms geometrical coverage in the depth domain. RGB material proof remains
  independent. The scope of the blended remains diagnostic observation.
- The registration of animation includes the sum of candidates of both approximate frustum,
  clearly visible ID and actual owners of pre-frame drawings. It requires compliance ID and
  generation of registration. With `outside_candidate_observation` it is allowed to repeat
  once again the test with missing identities, with a fresh pre-frame and a new era. PSO
  variants retry retains priority, both mechanisms common limit of two retras and the original
  term. Only the required set of finally visible NPCs with the current skeleton set control
  will be exported.
- `coverage_diagnostics` is found in final attempts with MaskDetails or RendererId. It records
  to 4096 ranges with limit designation, morning, current identity PSO/DSV/RTV, states of
  depth, blend, stencil and result of replay. Dynamic OM values are derived from real COM
  calls, and no observation means null. Reset, ClearState and ExecuteBundle complete the
  previous proof. The blended variants are subject to asynchronous diagnostic qualification,
  without adding their pixels to the mask.
- MaskDetails runs to 32 Dithering evidence based on six carefully audited PS. Copy of the
  actual CBV b0/b7 uses a frame and drawing marker. Optional reading 64×64 t67 requires an
  explicit PSR+NPSR of all potential layers, a live view, a private SRV and a separate marker.
  The revision of the original descriptor applies to readback. The status of the source
  remains preserved. The GPU budget of the copy includes to 4 MiB Committed buffers and one
  pile 64 KiBThe lack of proof is explicit. At the same time RendererId or PostRendererId
  MaskDetails may keep `pre_dlss/npc_renderer_id_raw.dds` as R32G32_UINT (label, bits of
  depth) before resolve. The file enters the budget of images, disk limit and atomic
  publication. Inaccessibility or lack of budget are explicit In JSON.
- D32 banner identifies the actual active RTUseBegin/End, live holder and resource. Four
  optional proofs of deferred status have separate limits, without the use of mandatory slots.
  We also save the reasons for not sharing the proof. The hologram test includes the original
  PS, blend, depth, stencil and RGB. The native/post composition is still dependent on the
  actual binding of D32 domains and color, proof of final veiling and owner conflicts.
  Distortion remains beyond replay.
- Collected evidence A/B are from synthetic GPU scenarios with real-life cache Shaders 2.5.
  Receipts the effectiveness and cost of changes requires user recording in the game.

#### Coverage, t67 and D32 records 0.36.26

- Host cvdc.65, API11 mask, cover API2 and JSON60. Suffix coverage v2 leaves the previous
  layout of v1 structures. Diagnosis distinguishes DeferredDecals and Hair_Opaque with actual
  members of the approved graph. It records the status, the extent of the instance, the full
  owner of the draft, the binding of SRV along with their origin and separate reasons for
  refusal.
- Solid sources and copies of SRV have independent capacity. Maps of living stacks have to 1
  048 576 CPU slots and 2 097 152 shader-visible, 16 B per slot. The number of source noise
  views is up to 4096, material Texture2D/Texture2DArray 65536. The copies share a description
  of the source with its life cycle, maintaining individual revisions. Explicit limits and
  errors are distinguished. The format of t67 R16G16B16A16_UNORMZ is allowed for reading by
  private SRV after checking the actual binding, copying, status, marker and fence. Post-fence
  verification requires an unchanged revision. We do not reproduce labels based on the noise
  pattern.
- All PSO DepthPrepass without PS, also historical, requires structural qualification VS, 0RT,
  real D32S8 GE with depth write ALL, independent stencil ALWAYS and security of division of instances.
  Geometry-only result has a separate status of analysis, possibly private drawing and
  compliance with final DSV. Geometry without material proof is not included in the sparse
  pool label. Later material replay remains a source of coverage. Available diagnostics
  without MaskDetails can report qualification without unnecessary recording of private
  drudge.
- Blended material includes GBuffer metal_base, decal with original white 838, sparse
  emissive, and separate hair basecolor and hair solid classes. DXIL inspection, effective
  write masks, PSO, stencil, clip, discard and t8/t10/t33/t74/t67 readings are distinct from
  proof of actual binding and coverage. We do not activate the replay potentially saving UAV.
- The D32 banner requires the correct `debf0c27`, the accepted RTUseBegin of the same audited
  SetRenderTargetsMain, the correct multiple, the actual callsite OM, the native texture ID,
  the live DSV and the revision, the consistent generation of the list, the holder and the
  range in the graph. Other active tags cannot block the proof themselves. The colour binding
  RTV0 `3d7e6258` is checked separately. The refusals have separate codes.
- In the final capture with MaskDetails, a maximum of four material samples include ROI to
  64×64 (two for decal/post GBuffer, one for hair basecolor, one banner). The actual original
  draw must be clearly assigned to one NPC, leaf, generation and audit call COM. The change of
  PSO/OM, revision, alias, multiple or nested draw blocks the proof. The copies of color
  before and after retain the exact state of RENDER_TARGET and OM; the bit maps of RGB change
  and finished components of RGB half retain the status, marker and Fence. The limit of the
  committed buffs of color is 3 MiB. The limited ROI is proof of the local contribution, does
  not specify the coverage of the entire character.
- D32 banner can have additional reading of the real 64×64 bits before and after the draft. It
  requires live R32_TYPELESS/D32_FLOAT subresource, read-only DSV, open DEPTH_READ and NPSR,
  private SRV, and known possibility of restoring PSO, heats and all known graphics/compute
  root tables. Source remains readable, without barrier. A separate budget for 1 MiB and two
  markers protect an accurate copy. No one step leaves status and no bits. Comparison of D32
  pre/post and native is bit. Post compares existing depth with the same mapping of the
  nearest and `DepthAgrees`Z, only for a consistent native depth. We also save the final
  distribution of labels in the modified ROI pixels.
- The composition of masks for blended materials, intermediate hair, glass and hologram is
  dependent on proven true visibility, owner and later material/colour records. ROI proof, GPU
  equality A/B and bit comparison of depths are the prerequisites for validation, without
  automatic label filling.

#### Linking SRVs to actual heaps in 0.36.27

- Host cvdc.66, API12 mask, cover API2 and JSON61. Suffix host provides independent SRV
  registry counters without changing the size of older API lines.
- When reading t67 and t8/t10/t33/t74 we require real shader-visible stacks with graphics root
  binding, slot address in its range, native COM identity of the list device and compatible
  stack owner. The CPU holder itself without the identity and life cycle of the stack does not
  confirm the view.
- If there is no registration, we can observe the actual stack of CPU pool or 2.5 game ring as
  part of the synchronized, successfully completed `GpuApi::InitDevice`, after verifying the
  instructions and ready flags, the current device, type, flags and capacity. Slots before
  this registration remain unknown until the observation of a write or copy. Budgets and
  viability control are preserved.
- Reading t67 still requires proof of resource status, SRV mapping, markers and revalidation
  of the same living pile, view revision, and sources after fence. Other textures provide
  binding diagnostics for later attempts to cover.
- `coverage_diagnostics.srv_registry` retains the entire session counters at readback. The
  result of the coverage item applies to a particular draft. Session counters do not replace
  this proof.

#### SRV, VRAM and VRS diagnostics 0.36.28 conflicts

- Host cvdc.67, mask API13, cover VRS API1, SRV Registry API2 and JSON62. Old host prefixes,
  cover API2 and camera API11 we retain.
- Record separate live CBV/SRV/UAV objects also when imposing numerical ranges. Slot conflict
  requires string compatibility and the rest of the handle. When creating a GPU, use the
  actual Bound Heap object. The CPU copy has a source from a stack invisible to the shader.
  Unsolved mutation of the common slot invalidates only matching slots. Verify the private
  life cycle marker and the identity of the real device.
- The recording context can be resolved by the confirmed callsites of the 2.5 allocator for
  CreateShaderResourceView and CopyDescriptors, the passive unwind, the current ticket pool
  with InitDevice, the exact records and payload of calls. If the proof is ambiguous, we
  retain a lack of data. We do not reproduce the unobserved data. We preserve a limited
  history of the CPU copy at late discovery of the stacks and cancel uncertain material and
  t67.
- Upon completion of the previous capture (also preliminaries and cancellations) the new
  allocations await passively the confirmed release of GPU resources by retire/reap and
  release of pending palettes. The current timeout applies. The eWarnOutOfVRAM result (39)
  Streamline has explicit status and budget readings; the DLSS certificate still requires the
  success of Evaluate.
- Save 32 dithering attempts with a reserve for depths and material and the observed base foot
  of VRS, combinationrs and image sharing rate status on a specific generation of list. Save
  ignorance after reset/clear/bundle and in the absence of observation. The setting of the
  base foot does not confirm the effective foot on a given pixel.
- The GPU tests showed the equivalence of the ID instrumentation and the discrepancy of the
  prepass/material cover at different VRS levels. Confirm the real t67 and the state with the
  draws in the game. The prepass pixels without evidence of visible material retain an
  uncertain label.

#### Ignored owners, read t67 and image VRS 0.36.29

- The frames with visible character from the audited crowd systems q303 Paradise and inst_club
  are rejected before any record, if NPC masks or pose or their diagnostics are selected.
  Proof requires a live component to be linked to the source of animation and the owner of the
  drawing, correct marker, fence, graph, the same D32 and bit equality of the positive depth
  of the native pixel. The classification is explicit catalog range 2.5. When the evidence is
  missing, the status in JSON reveals the possibility of evaluation; the qualification of the
  remaining unrecognized bodies still belongs to the offline stage.
- For the ID filter you can calculate internally. ID files and other data are saved according
  to the switches. Raw diagnostic tags bit31=1 mean background owners, bit30 indicates
  confirmed crowd class. Bits 0..29 is a local registry identifier; UINT32_MAX means still
  unknown owner. Classic API ID brings background tags to zero.
- Reading the t67 and the VRS image from the current draft requires the confirmed status of
  the whole view, or the audited native tracker of the resource and the resolved submission
  chain. Reading the t67 retains the re-verification of the descriptor and its origin. The VRS
  image is R8_UINT, maximum 32 trial after the 65536 bytes, related to the particular draft,
  including the same generation of list, marker and confirmed function. Record statuses of
  failed evidence; the effective VRS rate and the final mask require additional proof.
- The CPU limit of skinning observations and separate copies of the collector is 1 GiB. The
  GPU limit remains 256 MiB. We maintain overfill control, cancellation, cleanup, timeout and
  retire rules.


#### Prepared bodies, VRS coverage and 0.36.30 class

- If NPC data is selected, capture is rejected also with evidence of the visibility of the
  audited body. The 27 directory of templates requires the exact identity of the template
  resource, the loaded grid, component name, CRUID component and source, unique
  entCorpseComponent root and bindings. Only the original drawing of such a registered component
  with the exact, positive D32 depth at the end of the scene gives the reason for
  ExcludedBody. ExcludedCrowd retains the importance of an on-line crowd. These data have a
  common bit space of tag ownership raw API5, and the type and generation belong to the
  dictionary. Other body classes and decorations are offline.
- The class of the newly accepted shaders is GBuffer with an additional controlled disc and
  Hair_Opaque 3RT with a conservative SV_DepthLessEqual with a raster value. The qualification
  is due to DXIL inspection, PSO status, DSV identity and graph node. EQUAL/KEEP retains the
  original stencil plane, reference and read mask. ALWAYS/REPLACE does not determine
  visibility from the stencil. Private replay does not save stencil or original RT.
- If you have selected a renderer ID mask, the approved GBuffer material run with potentially
  coarse VRS can be further reproduced with the original VS/PS in 1×1 on private DSV. We
  preserve and restore the exact original sharing rate and its combination, without changing
  the VRS image. Sparse stores the independent nearest depth of material and normal replay for
  each NPC/piksela. Resolve displays the proof label only at the exact positive depth of the
  scene, unique owner and the same positive label of normal replay. We only add raw, cleaned
  pixels ID with such proof. This is not evidence of temporal reconstruction or actual colour
  recording in the original coarse draw. Both ID masks use the result with the preservation of
  the existing depth controls after DLSS. Diagnostics save counters, status and optionally
  pre_dlss/npc_id_material_proof.dds.
- Reading t67 can use an independent native first-use tracker when the current entry is
  absent, the list log does not touch the resource, and the resolver and submission string
  confirm the state. The ambiguous holder, the shutdown of the tracker and the only global
  condition have explicit the reasons for refusal.
- Minotaur (68 names of bones) has a separate diagnosis in the diagnosis of pose rejection.
  Check the completeness of 66 required humanoid bones remains active. Do not supplement the
  deficiencies from the reference pose or from a foreign rig.
- Host cvdc.69, mask API15, JSON64. The reception in the game is to confirm the actual
  rejection of visible prepared bodies, reading t67, correctness of both masks, operation of
  new classes and regression of skeletons.

#### Transferred bodies, mechanical NPCs and evidence of 0.36.31 material

- We collect humanoid NPC data. The visible, confirmed drone or moss causes the whole capture
  to be omitted. The type is read from the actual entity, and the recognized mechanical rigs
  provide additional accurate proof. The visibility assessment is based on the final positive
  pixels of the mask. The recognized non-humanoid types do not require the observation of
  their skeletons. RGB-only mode performs the necessary internal native depth/mask according
  to this rule, with the recording of only ordered files.
- When the player picks up, moves, puts down or throws the body, the collector skips the
  captures, leaving the active series. State PlayerStateMachine.BodyCarrying and the mount
  observation are read passively on the game's thread. Changing the status during the
  incomplete capture results in cancelling before atomic publication. The inaccessible state,
  transition stage and visible mechanical NPC have separate statuses in the log. After the
  condition ceases, the series takes the next terms.
- The qualification of Hair_Opaque includes a verified PS structure with four RTs,
  SV_DepthLessEqual with the value of SV_Position.z, discard and stencil EQUAL/KEEP. We retain
  a previously verified class of three RTs. GBuffer runs without disccard have separate
  qualification depending on the inspection of WaveActiveBitOr and the original PSO.
- GPU tests have shown an excess of private replay coverage of 1×1 at another original VRS.
  API material recovery v2 saves independent evidence of material with preserved original VRS
  foot as part of a normal replay. Accurate D32, common owner, lack of ambiguity and pure raw
  ID are still required. The diagnosis also shows the number of replay pixels corresponding to
  raw clear without verified material proof. The incompleteness of other runs prevents
  arbitrary subtraction of labels.
- For t67, in addition to the proof of the state of the resource, we allow independent proof
  of the full upload of the actual texture. It requires accurate source, generation, mapping
  of SRV, correct physical payload, markers and fence of the correct queue, and control of
  subsequent modifications. Read 4096 words float32 retains the real layer and mapping. Both
  types of evidence have separate statuses; the loss of any requirement cancels its payload.
- The empty observation API ID retains actual reading from GPU, marker, fence, graph and D32.
  It requires a stable, full snapshot register and an independent replay mask without visible
  and ambiguous labels, without omitted known NPCs, confirmed observation of owners and graph
  transparency. Unknown refusal with registered NPC candidates remains the reason for lack of
  a certificate. Raw clear, background and unknown have separate counters. The available
  result denotes the observed mask without positive NPCs, retains partial coverage and does
  not alter the DSV proof.
- The observation of the humanoid skinning of the NPC takes into account the additional margin
  of the frustum and subsequent attempts in the agreed time budget. Rejection due to
  incomplete pose retains details of ineffective GPU tests. The requirement of 66 bones and
  control of the source/scale/projection remains valid.
- Host cvdc.70, API16 mask, JSON65. The reception in the game includes scene filters, empty
  masks, hair and beard, t67, VRS, camera pose and uniform RGB during transition. Selected,
  exactly uniform frame RGB can be omitted by mod; overall image quality remains offline
  evaluation.

#### Shader qualification by structure and full catalog 0.36.32

- For the unbleached GBuffer 3/4 RT and covering hair we retain the original program, all
  discard, depth and stencil operations. Additional ID output does not replace material
  outputs. The counter itself or discard location does not exclude normal hair materials and
  class.
- Hair_Opaque requires full declared color output signature and accurate SV_Position.z in
  SV_DepthLessEqual. Writing after branching is allowed with proof that each attainable return
  passes through this recording. Allowed stencil states result from the actual PSO. EQUAL/KEEP
  requires copy of the original plane at private replay. ALWAYS/REPLACE retains original
  stencil records during the original draw instrumentation.
- The WaveActiveBitOr observation retains instructions and all predicates. For private replay
  we reason independently about the extent of rejection of fragments, because split instance
  can change the composition of wave. Runs with unconfirmed independence have the ability to
  instrument the original draw at close state D32/stencil and do not receive new proof of
  replay. We maintain an earlier, tested class of overlay 4RT in its exact PSO contract. Runs
  with UAV, additional wave or uninvited depth require separate proof.
- The qualification directory of all 13 017 non-zero pairs VS/PS with cache 2.5 contains the
  results of the inspection, folding and validation of DXIL and the limitations of the
  individual paths. The catalog serves the audit, and the decision in the game requires the
  current bytecode, real PSO, bindings, owner, graph and D32. We do not publish bytecode games.
  Masks remain independent observations, with immediate depth control and reproduction after
  DLSS.
- Host cvdc.71, mask API16, JSON65. In the existing mask of the PSO diagnostics of the 128,
  256 and 512 values indicate respectively proof of the independence of the wave cover,
  compliance with the earlier overlay class and the exact depth of Hair_Opaque.

#### Independent DepthPrepass evidence and empty-observation retries in 0.36.33

- If a complete observation of the candidate register has become unstable before reading an
  empty ID, the collector may again arm the capture. We require a strict observation
  without positive fragments, an independent available empty mask and a correct owner
  callback. The lack of stability remains the reason for rejection after the current budget
  has exhausted two final attempts or a time limit. We do not weaken the condition unknown
  when there are NPC candidates. Log and JSON record the registration and de-registration
  counters on the weapon and read and bit the cause of the 8 retra.
- The VRS diagnostic requires separate observation of the original DepthPrepass with blank PS
  and disccard. The additional purpose of R32G32_UINT includes the owner's label and bits of
  raw Z raster, we retain the original VS/PS, depth, stencil, VRS and original order of GPU.
  The program certificate requires audited signature and PSO and accurate links with the wood.
  The result may differ from GBuffer when the prepass uses the VRS image, and GBuffer uses 1×1
  and another sample of dithering.
- The supporting proof in a separate sparse buffer retains the nearest depth of the qualified
  prepass for each entry NPC/piksel. Resolve requires uniqueness, bitally equal to positive
  D32 scene and a consistent classic replay label. We combine it with the raw tag of the
  original prepass and identical D32 resource. Various bits of raw Z and D32 raster remain
  explicit. We do not treat this evidence as a GBuffer color record.
- With **Mask and draw-owner details** and the selected mask ID JSON66 saves the diagnosis of
  `depth_owner_observation` and, in the available budget, `pre_dlss/npc_depth_owner_raw.dds`
  and `pre_dlss/npc_depth_owner_proof.dds`. The additional proof is counted independently of
  the existing ID mask and does not change its label. The inclusion of it in the mask requires
  a definition of coverage. Both images are subject to marker and atomic recording control and
  are omitted when the budget for the diagnosis is lacking.
- Host cvdc.72, API17 and JSON66 mask. Hardware results and completeness of actual follow-up
  require separate verification during the usual gameplay.

#### NPC-confirmed ID Supplement 0.36.34

- The user allowed an ID mask covering confirmed NPC surfaces regardless of GBuffer material
  recording. The mechanism with 0.36.33 is activated for final capture when native or
  post ID is selected. Additional images remain dependent on Mask and draw-owner details.
- With the correct original ID and the confirmed D32 resource, we supplement only the raw
  Sentinel clear. We require a positive label of the original DepthPrepass with an
  impenetrable Discard PS, an accurate independent proof of the bit equality of positive depth of
  the scene and an unambiguous classical replay. All three labels must indicate the same NPC.
  The original Z raster may differ from fine-pixel D32, but it must be positive and correct.
  Background, unknown and positive original tags retain the existing behavior. We do not
  accept a substitute mask if the original ID result is unavailable. The material cover has
  priority and is reported separately.
- Complete native pixels are transferred after DLSS in the existing nearest source convention
  and with depth compatibility control. The rejected pixel gets unknown. JSON67 saves native
  complement counters and accepted and rejected DLSS transfers, collectively and for NPC. This
  is not evidence of a temporary RGB reconstruction.
- In case of inaccessible proof, limit or lack of ready-made PSO, we keep the mask and
  explicit reason. The new proof does not change the certificate of empty mask, dataset
  filters or independent replay. Use of the proof belongs to the calculation of the selected
  ID mask, the diagnostic record has a lower priority. Resources remain settled in the
  existing limits and are cleaned after cancellation.
- Host cvdc.73, API mask18, JSON67. Prewar mode with separate 4 bit prepares DepthPrepass
  variants from the PSOs observed during the game only with the selected ID. It retains
  separate limits and priority of the previous queue. It does not introduce additional
  rendering.

#### Composition of transparent materials 0.36.35

- The composition includes both NPC masking methods in native resolution and after DLSS. For
  RGB/depth-only we do not run additional runs. Proof from the final capture is also used when
  the diagnostic is disabled.
- The permission of Shaders is due to the structure of the real DXIL and PSO. Dual-source
  glasses and material from `ONE/INV_SRC_ALPHA` or `ONE/SRC_ALPHA`, D32 read-only, GEQUAL and
  three actual RTV slots with deliberately empty RTV1 are supported. Keep the original VS/PS,
  all the raw material, rejection of fragments and rasterization. Later discard dependent on
  wave, UAV, forced early depth and unexplored states do not receive evidence.
- The visible geometry of the confirmed glass belongs to the NPC also with a zero change of
  RGB. The other classes require an actual complete change of RGB, including the effect of
  zero alpha, and compatibility with the final RGB native. We do not play distortion with UAV
  records. Private D32S8 course retains the original program, prepared with zero-RT after
  qualification. Source D32 is read in the observed state of DEPTH_READ | NPSR, without
  barrier.
- Sources RTV0 and D32 require a genuine holder, confirmed resource identity, revision,
  audited OM and Graph bindings. Copys of descriptors, also empty RTV1, are created at the
  time of the original bindu. We copy RGB before and after the draw, restoring the exact
  status of RTV0. Marker, fence by frame, the exact generation of batchu and component owner
  confirm the attempt. We do not use RGB equality to exclude later writing. A separate graph
  register stores possible later color and UAV records, and invalidates the area of proof at
  unverified recording. Proved RTV carriers with observed scisssor can block only a limited
  rectangle. Scissor is not proof of character coverage. Unknown record blocks the entire
  evidence without limitation. We maintain original comparisons of opaque and ID masks.
- The pixel of the qualified transparent material can replace the background label or the
  closed NPC. We require positive depth of the fragment, bital positive compatibility of the
  observed D32 with the native and GE test. We do not transfer the depth of the banner to the
  saved depth. Various confirmed transparent owners in the same pixel create uncertainty also
  in the absence of the right to promote one of them. The classic mask retains zero for
  uncertainty at the export border. Post DLSS uses the existing point-load and depth control
  of both domains.
- The module budget is up to 20 trials and 1 GiB total commitd allocations GPU/readback. With
  a higher resolution, the capacity may be smaller. All evidence buffers are cleaned by
  retrererere. Reading and internal copies are subject to the collector's current limits, and
  no additional memory does not remove the correct opaque mask. JSON68 reports slot counters,
  owners, refusals, conflicts, pixels and post transfers. We do not change the requirements of
  atomic publication and scene filters.
- Host cvdc.74, API mask19, transparent API1 mask. GPU tests check out the actual programs
  with cache 2.5 and full proof bit reading. Actual availability of D32, evidence of later
  entries and the size of coverage in the game remain to be confirmed after the package has
  been uploaded.

#### State Qualification and Additional Output Transparent 0.36.36

- For RTV0 and D32 priority is the exact local state of COM. A known conflict, incomplete
  history or alias blocks the attempt. In the absence of an actual entry we use a separate
  native tracker certificate of one subresource, with a stable holder identity, confirmed by
  the first and current state, the same recording and actual submission. D32 remains in
  DEPTH_READ|NPSR with optional PSR, RTV0 requires an exact RENDER_TARGET. After drawing, we
  check the identity of both resources and the original certificate. Later reading of the GPU
  requires complete proof of the submission and markers and fence. No proof of any later slot
  keeps it as a potential save of the area.
- Non-dual-source premultiplied and source-alpha can have Target0 or Target0+Target2 output at
  full DXIL and original PSO inspection. We keep all the conditions of the disc and the
  original RTV2 game. The drawing writing only RTV2 does not bring the label; the confirmed
  zero write mask RTV0 allows this specific purpose to be excluded, while maintaining the
  control of potential UAV entries.
- The addition of the owner's proof works independently of the diagnostic switch. The counters
  clear each attempt once, and JSON69 saves separate qualification causes, evidence of states
  from the moment of the draft and final slot status. `Mask and draw-owner details` the full
  test lines are saved and, when the composition occurs, the optional image
  `pre_dlss/npc_transparent_composition.dds` (R32G32B32A32_UINTIt contains a candidate,
  confirmed participant, original replay and ID label. The last two fields refer to pixels
  with resolved composition or conflict. UINT32_MAX candidate means conflict, and the ID
  before the composition is explicitly not available when the base ID mask is missing. The
  copy is subject to budgets and atomic record with other files. Raw images full slots are not
  exported by this option.
- Host cvdc.75 retains the API mask19 and adds the API20 suffix. The 20 slot limit, 1 GiB
  GPU/readback and the current depth control when moving both masks after the DLSS.
  Verification of the availability of proof in the game and independent assessment of the
  completeness of masks does not replace the GPU test outside the game.

#### Transparent OM scope and Streamline depth readback in 0.36.37

- `Transparents` identifies the unique OM setter separately from its contiguous
  `RenderElements` nodes. The scope ends at an unambiguous `EndRenderTargetsMain`
  in the same group and submission rank before the native copy. Freeze all three
  actual RTVs and the DSV at bind time. Require the draw to match the setter scope,
  frame, list, and generation and to have a live holder. Reset, rebind, loss of a
  live binding, or an ambiguous setter or delimiter invalidates the earlier copy.
- If the compute-read state is unknown immediately before `OnlyValidNow` SetTag,
  the host can read back the full texture beside the actual Streamline 2.14.1
  copy. Require the audited EXE and sl.common call sites, the identical resource
  from a known flow, the same list and generation, the full R32 subresource, and
  an observed COPY_SOURCE state. The private readback preserves the state and
  bindings of the game's texture. Retain the frame, generation, and kind markers,
  fence, tag acceptance, Evaluate identity, and all image and producer
  comparisons. Missing copies, duplicates, conflicts, aliasing, and unknown
  states have explicit statuses.
- Camera API12 adds Streamline copy-attempt diagnostics to the end of
  `rg_camera_depth`. The existing prefixes and mask API20 remain compatible.
  JSON70 distinguishes a copy at the original CopyResource (`timing=3`) from
  the existing shader readback. A readback of the actual tag only establishes the
  full ModifyDepth chain when the producer and tag results also match bit for bit.
  The existing limits on post-DLSS mask semantics and offline dataset
  qualification still apply.
