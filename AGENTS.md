# Agent instructions

## Repository language

Use English for all version-controlled content, including documentation, comments,
configuration descriptions, and user-facing text. Local plans and working notes may
use Polish and belong in the ignored directories for those materials. Preserve
proper names, code identifiers, command syntax, and third-party notices.

## Goal and current scope

This research project collects and validates visual data from Cyberpunk 2077.
The repository covers two separate projects, a game mod and an offline Python
application for processing captured data.

The current work concerns the mod during regular gameplay in Cyberpunk 2077 2.5.
The Python application is deferred, and Photo Mode is outside the current scope.
Agree on the rules and implementation specification before starting implementation.

REDGraph is a versioned source dependency in `mod/third_party/REDGraph/`. The build
compiles and distributes it together with the collector. The user authorized host
changes for NPC masks, superseding the earlier requirement to use the official
unmodified DLL. The base is REDGraph 0.6.0 at commit
`29b7799e434101d5d6341eec4a609093bdd76e2a`. The `UPSTREAM.json` manifest specifies
the upstream base, CVDC revision, build identification ABI, instance-owner API
version, and mask API version. Mask API 6 uses one D32S8 scratch buffer and a
128 MiB pool of pixel/NPC entries in place of full-image layers for each candidate.
Eligible hair passes preserve the stencil copied at draw time. The original VS/PS
draw without color targets. Keep the native and upscaled masks.

- Keep the pinned REDGraph and SDK versions. Updating the base requires a separate
  decision, a review of local changes, and an in-game test.
- Maintain a single copy of REDGraph sources. Exclude second checkouts in
  build/_deps, parallel patch sets, and configure-time host downloads.
- Document integration changes in `docs/redgraph-integration.md`. When releasing
  host changes, increment the CVDC revision and update the collector's
  requirements. Update the extension ABI when changing its contract. Preserve
  the upstream license and provenance.
- Keep vendor changes within scope. Preserve the existing style of unrelated
  upstream code.
- Put new integration points verified for game version 2.5 in engine_250.hpp.
  Preserve the name of the historical engine_231.hpp and verify address
  compatibility before relying on it.
- Keep the host API compatible with other mods. Agree on new mask mechanisms
  in advance. Vendoring the host alone leaves those mechanisms unimplemented.
- The Release build uses one CMake graph to build and package both DLLs. Exclude
  user REDGraph.ini files, logs, PDBs, examples, and self-test DLLs from the ZIP.
- Render the mask in a separate pass with the original geometry, animation,
  VS/PS, and a private DSV. Restore the game's PSO and targets after replay.
  Bounds are insufficient for a mask and BlendEnable alone does not establish
  opacity. Verify new shaders. Preserve original discard and SV_Depth and keep
  the original PS. Skip shaders that write UAV or feedback data, are unverified,
  or force early depth, and record the reason. Blending requires an agreed
  coverage rule. A draw can still write UAVs without color targets. Validate
  the frame, view, viewport, resolution, and GPU markers. Report only the tested
  coverage and ground-truth status.
- Allow stencil EQUAL only for verified hair pixel shaders without blending.
  Copy the original stencil plane to private D32S8 at draw time, retain the
  original StencilRef and read mask, and disable stencil writes. Preserve the
  EQUAL comparison. Require descriptor and barrier observations from the same
  recorded list before identifying a DSV resource or its state. Record an
  explicit skip when evidence is missing. Restore the exact source state,
  including combined read flags.
- Verify COM hook slots against the vtable layout in the Windows SDK in use.
  For ID3D12Device, CreateSampler at slot 22 sits between CreateDepthStencilView
  at 21 and CopyDescriptors at 23. CopyDescriptorsSimple is at slot 24. Verify
  actual hook installation, removal, and call forwarding as well as the copy
  function itself.
- The sparse mask stores the closest depth for each NPC at a pixel across
  materials. Retain the per-NPC entries. Compare each entry with that frame's
  native depth during the final resolve. Each dispatch thread handles one pixel,
  and UAV barriers order all draws and merges. The 128 MiB pool has an explicit
  overflow status. Reject the entire capture before publishing files on overflow
  or command-list error.
- After the merge, restore the PSO, OM state, original descriptor heaps, and all
  known graphics root descriptor tables. The graphics root requires its own
  restoration. Reset, ClearState, root signature or heap changes, and
  ExecuteBundle invalidate the relevant binding knowledge. Require known
  bindings. Use a separate CPU-only heap for ClearUAV descriptors.
- Derive mask synchronization from the verified graph submission chain
  (type 1 edges). Type 0 represents CPU tasks and remains a separate graph.
  Accept only unambiguous node instances between clear and copy. Resources must
  exist before graph recording. The post-upscaling snapshot must allow valid
  draws recorded later by the CPU.
- Keep the native mask when reprojection produces a post-DLSS mask. Transfer
  labels without interpolation. Check each positive pixel against the recorded
  post-upscaling depth, and report discrepancies in metadata. The reprojected
  mask describes native geometry on the upscaled grid and has limited agreement
  with the temporal DLSS reconstruction.
- Mask every frustum candidate, including uncertain candidates, and derive
  visible IDs from the final mask pixels. Use 0 for background and labels 1..N
  mapped to session-local NPC IDs in JSON. Treat pixels matching multiple layers
  as ambiguous. With incomplete coverage, a lack of pixels is insufficient to
  establish occlusion.
- Compute resolve changes the root signature, PSO, and heaps. The callback must
  return RG_PASS_TOUCHED_STATE if an error occurs after resolve starts. Retire
  shader-visible heaps and GPU resources on completion, cancellation, and timeout.
  Reject the capture when memory limits are exceeded and retain the full NPC list.
- The collector verifies host identity at startup. Preserve version checks and
  advertise only implemented capabilities.

## Capture validity and dataset qualification

- The mod is responsible for technical capture validity, including the required
  images, GPU readback, buffer limits, frame and view checks, and atomic file
  writes. Reject the entire attempt on a critical capture or write error.
  Preserve existing checks, budgets, and tolerances.
- A technically valid capture is source material for dataset qualification. The
  mod saves available annotations, missing or uncertain statuses, and reasons
  why evidence was rejected. Mark missing or unverified annotations explicitly
  with a status or null. Use only observed annotations.
- The Python application qualifies source material using the agreed completeness
  and consistency criteria. It can re-evaluate existing captures independently
  of the mod build and game session. Exclude rejected samples from dataset
  export with a reason. Keep the source captures for diagnosis and reassessment.
  Agree separately before deleting source material.
- Exclude frames with a visible person or body that lacks required valid
  annotations. This includes scripted bodies and scenery figures outside the
  ordinary NPC system. The mod can save those frames as source material for
  offline qualification. Recognition, masks, and rigs for those objects are
  outside the current mod scope. The agreed 0.36.29 and 0.36.30 exceptions are
  the audited live figures from the q303 and inst_club animated crowd systems
  and scripted bodies with confirmed components from the catalog of 27 corpse
  templates. Reject an entire capture with NPC data selected when an original
  draw from a confirmed crowd or body component writes a positive pixel with
  bit-identical depth in the scene D32. Record missing evidence explicitly and
  leave other bodies and scenery figures to offline qualification.
- Include independent RGB segmentation and compare it with the mod's mask.
  Exclude a sample with a clearly missing label or a material mask omission.
  Refer ambiguous cases to manual review. Set the model and thresholds using
  manually reviewed frames. Attribute an omission to a shader only when draw
  evidence supports it. Limit claims about detection and ground truth to the
  validated scope.
- This split supersedes the earlier rule to reject these frames in the mod before
  saving. The Python application and its filters are pending. Create processor/
  when the agreed implementation begins.

## Static rigs — current stage

- The rig reading is on the game_collector side of the game, only after reading the final mask
  after DLSS and only for NPC with postPixels>0. Do not read the rigs of all frustum
  candidates. Writer receives only its own data copies, without pointers or engine handles.
  Do not force the loading of resources by Load/Fetch.
- Connect the visible NPC by existing npc_id and mask_label, and rig by the actual reference
  of the animated component. Do not guess the rig by root, clothing or bone similarities.
  Unsupported skin bindings mark explicitly.
- Worker transmits to Running update only visible ID. Keep the original NPC handles up to
  readback or cancellation; the result must belong to the same frame. Do not wait on the worker
  without limit. No update of the game thread means explicit rigs missing while maintaining
  the correctly read images, without blocking F8.
- The definition is common within the capture; rig_id is local to it. Keep the full
  available names, parents and reference transformations, without COCO-17. The missing data
  has status and null. Do not present the pose reference as the current pose nor declare the
  connection of components to the rendered frame.
- The rigs/rig_<numer>.json files are part of the atomic record. Include them in the space
  limit and the controlled cleaning of the failed attempt; do not remove foreign files or
  completed captures. The capture.json diagram from the 0.16.0 version: 18.

## Dynamic root pose observation — 0.16.0

- The F8 performs an unrecorded visibility test, captures only unambiguous components of the
  `root` visible ID and then captures the correct frame. Newly visible people do not remove
  from the mask; explicitly save the lack of their position sample.
- The reading is passive, after the original `animAnimNode_Output::Sample` and only for
  registered components. Do not change the graph, pose or root motion. The context is
  shared/pululated: recognize the component on each call.
- The method is selected by RTTI and PE/prologu control, not just a signature search. The
  animation system in `engine_250.hpp` is marked as the candidate for validation in the game.
  Do not present it as confirmed by the compilation itself.
- Copy completed sample before recording the first pair of RGB/depth. Keep the sample_id, QPC
  and engine counter observations; none of them proves the wear of the pose by the renderer.
  Do not assign the later sample back to the image.
- Connecting to the final rig_id requires the same clipped component and rig resource. Root
  name serves the selection of the component, not guessing the definition of the rig. Keep a
  full declared stack of pose, also additional transformations. Rig mapping requires unique
  names hashy, parent compatibility and re-checking of the final rig. Do not assume mapping
  and→i nor cut the buffer.
- We allow a partial skeleton if each declared sample bone has a unique name and a compatible
  parent. Mapping has a domain full of rigs: no bones = UINT32_MAX internally, null and
  unavailable_in_sample in JSON. Do not play the shortcomings by reference pose, IK,
  interpolation or guessing. Do not connect the child by missing parent and don't promote
  auxiliary stack entries to the bones of the body.
- With the same sample, copy the declared counters, names, parents and available reference LS
  metadata stack. Control the sum of the counters, copy limits, header/plate stability and
  hierarchy. Missing metadata blocks mapping and the overlay, but does not remove the copied full stack
  from the diagnostic record correctly.
- Names CName solve on the game thread after copying a hash. Callback Samples and writer
  cannot cause ToString on the engine objects. Do not export pointer addresses or any captures
  memory. Do not guess the function of additional entries from their number; save the observed
  nazwy/rodzic and statuses.
- The engine handles release on the game thread. The observation window and the warning have
  timeout; no sample does not block correct images. Cancellation ends observation.
- `pose_check.dds` is a separate control overlay on a RGB copy after DLSS, without changing
  the source images. It does not prove the final pose after IK/fizyce, the order of the bone
  or accurate synchronisation.

## Skinning observation and comparison after DLSS — 0.24.2

- The main reference is RGB and the mask after DLSS. Native images remain valid. Do not
  identify compatibility with the source frame with accurate compatibility of temporal
  reconstruction of DLSS.
- Skinning API 9 hosta cvdc.24 watches UpdateSkinning and mapping palettes. From 0.36.17 we
  observe NPC clipped from the sum of frustum candidates (also uncertain and obscured) from
  weapons of pre-test and current reading at registration. Raw root graph still applies to
  pre-visible IDs, and static rigs and bone exports only ultimately visible IDs. The 2.5
  layout at engine_250.hpp has the status of a static candidate requiring runtime.
- Palette Reading Directory includes 2369 statically verified HASH-chunk VS IDs from both cache
  games 2.5Origin, total cache and directory saves UPSTREAM.json/skinning_shader_audit. This
  is a VS code qualification, not runtime proof and not a whiteist mask. The directory is
  sorted for binary_searchDo not write hashy on the basis of the name of the clothes, the same
  input semantics, or the similarity of the shader. New variants require audit of reading raw
  t10 by current base/stride and three float4 lines used by SV_Position. Do not identify the
  previous base skin.z with current skin.x. After the cache update you need to re-audit; do
  not load automatically unknown VS. Do not distribute bytecode games or work deassembles.
  CPU/GPU They're still in force.
- Runtime binding has its own copy of inverse-bind: do not require equal addresses of her
  board with CMesh. The usual path is recognized by source methods and constructors in
  engine_250.hpp. Require the current component binding, identical resource reference and
  controller weak/strong, both markers engine validity, source fingerprint and full
  compatibility of bytes and matrix numbers in the original order. Fingerprint does not
  replace resource identity or content comparison.
- We support the recognized path of the normal SkinnedMesh and the specific variant of
  MorphTargetSkinnedMeshComponent with engine_250.hpp. In morph, the source is loaded with
  MorphTargetMesh.baseMesh by the existing token; the +2f8 matrix replaces the base both in
  fingerprint and comparison of the binding copy. Other constructors and unrecognized systems
  have explicit binding_reason in JSON; do not interpret the MorphTargetMesh holder as CMesh.
  Do not remove the origin control to get more samples. Re-check the headers, markers and the
  full copied payload source; copy to the 64 MiB limit.
- Decode the actual source/grid/palet mapping; do not assume i→i. Entries replaced by the
  engine with a reference remain inaccessible as living outside.
- A copy of the CPU palette and input skinning positions is frozen at the instance application,
  carried by a specific batch to the drawings and copied by the client. Do not read the
  subsequent proxy state in the client callback. Stop observation before releasing NPC handles
  on the game thread. The 64 MiB copy limit does not shorten the list; the overflow rejects
  the capture.
- GPU confirmation refers to a particular drawing and sample: read by the actually bound VS
  t10 and IA INSTANCE_SKINNING_DATA.xy, not by a guessed offset from a CPU object. Allow only
  audited VS hashes and instance layout 64 B. Marker, fence and approved graph must confirm
  the execution of the copy before writing. Compare all palette bytes and the actual
  transformation of the instance. Separately check that the QS copied play the palette by the
  model * selected inverse-bind, in the CMesh column convention and the palette rows. Tolerance
  results from the error of the float arithmetic, not from the visual distance. Do not confirm
  the pose by the Palette compatibility itself. CPU/GPUif the copied QS do not play it. None
  zasobu/stanu, unsupported shader or difference is not GPU confirmation. Flags
  gpu_palette_consumption_verified i root_skin_source_verified can only be true for the full
  declared range of exported samples with proof. Do not extend this to all materials, other
  engine paths or DLSS temporal.
- The latest complete CPU update is not a proof of the version used by the GPU. Keep the
  versions in the CPU budget; the app will freeze the unchanged string of the already
  completed copies. The matching requires the identity of the entire GPU payload and the same
  actual component, an epoch, a tight rig and a binding source. The transitory position buffer
  address is not an identity of the resource. Never include later updates, do not select after
  QPC or the smallest error. Many equal palettes are allowed only with identical QS and
  mapping; otherwise explicit status of inconclusiveness. Writer and cover must receive a full
  copy of the matching version, not only the revised GPU flag. Keep append_sequence,
  resolved_sequence, candidate counters and original differences. Do not remove the primary
  try errors in metadata.
- The source of the pose identifies the actual dispatch ISkinableComponent to runtime binding,
  with TLS behavior at nesting. Record and fasten the loaded animated components and their
  body rigs/head on the game thread; check the resource again for sampling and final
  inventory. Do not guess the source from the component names.
- The CPU evidence budget is 64 MiB, GPU separate 64 MiB, counted with equalization of commitd
  buffers allocation. The overflow rejects the capture. Release GPU buffers and references by
  retire, also after cancellation. IA reading requires a well-known resource and proper
  condition: GENERIC_READ for UPLOAD/GPU_UPLOAD or observed NPSR.
- GPU proof group through frame, append_sequence i owner_generationRejected draw does not
  close the group: try another draw of the same instance until you record the correct copy. Do
  not change the frozen history of the CPU or world with the append. Keep every attempt and
  accurate reason and VS hash before controlling the whitelist. evidence_draw_id must indicate
  the actual drawing of the copy, not the first one rejected. Recorded copy still requires a
  fence, marker, full compatibility of the palette and QS. Do not try another drawing after
  recording the correct copy to hide the difference of bytes. 64 MiB; at the overflow reject
  the entire capture.
- On pose_check.dds cyan means only skinning confirmed by GPU, white hood contour after DLSS.
  CPU and graph remain recorded as raw observations; do not draw from them Fallback and do not
  mix with confirmed bones. Confirmed samples of the same NPC/source_component_id/rigu must
  have full QS common bones and meet the current world control. A conflict between confirmed
  samples excludes this bone and has explicit status conflicting_gpu_confirmed_samples. Do not
  average or increase tolerance. Each source component retains its own rig_id and hierarchy.
  Connect body and head by npc_id and the actual source_component_id. Do not stick rigs by
  similar names or replace missing bones with missing pose. JSON retains full rig domain, null
  for missing and available QS model-space.
- The native features require audit of the live registers in callers, not only the correct C++
  signature. The game compiler can keep volatile records above the Windows ABI. In 32d3bc R10
  stores trading via call 32d400; a simple C++ detour of the constructor causes crash. Hook
  the entire 32d3bc sender, leaving 32d400 unchanged. Do not hook the common leaf Compose
  32a758; use its pure mathematics on your own copies and check the actual dziecka/publikacji.
  score to check the prologs and callsites of unhooked helpers. The new code cannot spoil the
  path without an active capture, also when running the game.
- Receiving a world of regular queue updates: 32daa0, call 32dbc6 by Mesh vtable+88 -> 29aa60
  -> 32be4c. Method +90 and its helper 2e78c20 is a different path; it does not replace
  watching the update of the queue. The receiver has three arguments (proxy, bounces,
  descriptor) and returns the bool that we transmit without interpretation as read success.
  Check callsite, vtable and save string, not only the fact that the function stores the
  matrix somewhere. In addition to the confirmed caller save explicit lack of service
  (including synthetic multi-instance world). observation_status preserves the reason for the
  original receipt. No reception can not turn into conflict by comparing the empty ID with the
  correct sample of the palette. Source controls identity/append/resolve concern only the
  correct evidence so far; previous rejections retain their own cause and the missing ID/event
  They're null.
- The publication of the world register for both senders: 32d3bc (four arguments) and 3dbbdc
  (six, including two skinning references). Both use the same source control and strict payload
  world/scale. The second road is not a synthetic world of many instances; normal active
  body/clothes use it. References of skinning transfer to the original without changing and
  without storing them in the writer. Keep native possession of resources by
  message and queue. Attachment, rollback, and detachment must include the same set of hooks.
- Sender creates only a private attempt to publish. The proof of acceptance is created in the
  queue trader 32c058 only for the unequivocal NEW entry 128 B. True score is not enough (also
  includes deduplication without entry). Require permanent headers bufora/licznikand full
  compliance proxy/world/scale/bounds/referencji/ flags, without overlapping calls for the
  same proxy. Do not serialize the original engine functions with your own mutex. Do not match
  the reception by searching for all equal payloads: known caller +88 indicates a specific
  queue entry by descriptor-20h. The entry has a controlled life cycle and marker consumption;
  the same similarity of the address after reuse of the buffer is not proof. I copy the record
  and the generation of the world freeze before the original receiver; then reject the result
  on the generation change. Generation grows at every register zero, also skinning_sources,
  regardless of watch_epoch palettes. After zeroing, wait passively for the natural output of
  the earlier callback queues, without blocking the thread gry/workerthis. Applying collection
  or publication means explicit lack of proof, never choosing another or later record.
- The World Binding read from runtime ITransformAttachment, not parentTransform +90 (this is
  the definition of binding). Native 405ab8/4056c8 selects incoming attachments in [0,
  incomingCount +80) from the array +70. Control headers, RTTI, week source +30/+38 and
  destination +40/+48. Select attachment to the actual call; duplicate entry reject.
- Watch the entire update 93a638 and 329890. The second publishes PRE-propagator 32a844. Do
  not limit the source to the TLS parent propagator. The identity of the actually induced
  attachment and source requires audited callsite and passive RtlVirtualUnwind: compare
  nonvolatile rejestry/lokale caller and result buffer address, not only world. No
  unwind/kontekstu has status; do not guess RBP/RSP.
- HardAttachment (3614618, resolver 32b100) copy source world. SlotAttachment
  (3030580/329a20), unknown variants, explicit world with 2456f8c and root update 329555
  without resolver remain unconfirmed. The equal slot score does not prove direct binding. Do
  not hook a common resolver or Compose.
- JSON28 retains update_path, binding_kind and the exact status of 14..50, instead of
  publication_outside_verified_binding_path. Generation and passive extinction include update,
  both senders,queue and retriever. Do not save indicators in JSON.
- The runningtime attachment flags +50 are a life cycle observation, not a universal proof of
  activity. The bit3/bit1 filter from the 403fd4 cache build does not invalidate the actual
  resolver. Allowance requires a known callsite, identity of attachment/source/child/output
  and all source/rig/Compote/publication/GPU controls.
- The final proof of the world freeze from the application of the draft that recorded a copy
  of the GPU; its evidence_draw_id must agree with the GPU proof. Do not leave the world the
  first rejected attempt and do not swap the history of the CPU or the world grid. The trial
  register retains the original status of world/observation, flags, path/kind and
  publication/receive. Everything count by sizeof to the current budget. After recording the
  copy, do not select another draw to hide the error. The conflicts between the confirmed
  source/local certificates are permanent; the lack of proof is no conflict and cannot replace
  the certificate of the recorded copy.
- JSON28 separates sample_collection_incomplete, exported_samples_world_verification and
  skeleton_output_status. None of them declare a complete skeleton or all NPC/materiaZZZ based
  on the samples available.
- sample_collection_incomplete only applies to the set of IDs transferred to WatchNpcSkinning
  After testing for visibility. Do not ask questions skinning_snapshot for other frustum
  candidates and do not treat their expected absence as an error. Keep the registration errors
  and the lack of samples inside the observed harvest. Newly visible NPCs outside this set
  still have explicit no pose, without removing them from the mask. Keep the range by reading,
  zero at stop/anulowaniucopy to frame result. JSON28 saves sample_collection_npc_ids,
  watch_registration_result and skipped_out_of_scope_rangesJSON51 also retains a separate ID
  of the premask, frame Do not replace the scope with a later visibility. Do not require
  updating all blocked candidates before the end frame is armed. Keep existing CPU and GPU
  budgets. When 2D or 3D is selected, no required bone in the NPC visible in the final mask
  rejects capture before recording, also with the new NPC outside the watch range.
- The skeletal world comes from a real source of animation, separate from the GPU grid world.
  Watch the native parent binding, the child's local transformation, the Compose result,
  payload publication and the actual wear in the rendering setter. Freeze the proof on the
  append, regardless of the choice of the CPU palette version. Without inverse-fit, permanent
  offset, the choice of the body by name or later world. Allow direct binding to the attached
  source, single scale and known publication path. Other variants have explicit status and
  null; do not draw a fallback from the world grid. Equal payloadas only allow at the same
  source, source world and child-local; ambiguity blocks the canonical world.
  publikacji/odbiorcount the CPU 64 MiB and clean on cancellation. The publication number is
  the local identifier of the equivalent proof, not the engine queue ID. The CPU proof itself
  does not replace the Exact-world GPU/fence/grafu.
- The graph stack remains exclusively a comparison base recorded in JSON. A point outside the
  NPC label does not mean error or veil in itself; the joints lie inside the body and may be
  invisible.
- Capture.json schema: 28; ABI build identification 2, 6 API mask and own 1 API preserved. Do
  not declare ending skinning validation without trying to play.

## GPU camera and DLSS input — 0.26.2

- Host cvdc.30 / camera API 4 / JSON32. New fields are added at the end of the API, keeping
  the old prefix. Collector checks the version and the exact build host.
- cb12 is a CPU observation. The proof is derived from the actually related VS b1 at one
  audited GBuffer main drawing: ditches 28..31 and insert original row 38 / 131072. The
  catalog 1501 VS and hash are in the manifest. Do not extend the proof of this material to
  all materials, shaders or views.
- Require known CBV tables/heaps/viewportu, graph, frame/draw marker and function. Play
  accurate graphics root, heats, tables, and PSO. Two commit buffers reserve 128 KiB;
  resources and pipeline release by retire. Recorded copy without correct markera/readback
  rejects capture. Lack of audited draw means no certificate, without pretending to be
  correct.
- Public slSetConstants/slSetTag/slEvaluateFeature watch passively, only for the selected
  frame. Check GUID/wersje, callsite, context node/view, token, viewport, command list and
  actual resources and extensions RGB/depth. SR=0, RR=1001; Frame Generation does not confirm
  upscaling. Do not call up the FrameToken methods, do not export the indicators and do not
  hold the mutex through the original.
- Constants/tags freeze before Evaluate, control their version on return. The next frames
  cannot overwrite the observations while waiting for GPU. Cancellations and rearms finish the
  old window. Do not attach any later data to the previous test.
- Native retains jitter and W-Z. Post RGB uses observed projection without jitter only after
  full control. Do not zero off-center, do not adjust offset or sign to result. Float
  arithmetic budgets do not change skinning tolerance.
- Post depth and mask still come from native mapping, and RGB is temporal. Do not declare the
  exact segmentation of each DLSS pixel. camera_check is on RGB after DLSS; ruch/odspubes do
  not prove camera error. No certificate is explicit incomplete annotation for offline
  qualification. Compilation and appearance of the cover do not replace the rehearsal in the
  game.

### DLSS depth link — 0.26.2

- Host cvdc.30 / camera API 4 / JSON32. The camera and the processing of depth have
  independent results. The compatibility of depth requires full equality of the float32
  or full proof of the producer: the input is written geometry depth, the
  original shader repeated on the private DSV plays the result, and the result is the actual
  entrance of Evaluate. Each comparison includes all pixels, without epsilon and fit. Sam hash
  PS/VS, equal to DSV or range >=0.9 does not entitle you to confirm.
- ModifyDepth must be the unambiguous node of the approved submission type string 1 between
  clear and copy, such as RenderElementsA separate imager does not depend on the range of NPC
  owners. Only audited fullscreen draw is allowed 3x1 (also RG_DRAW_SYSTEM), main view, known
  VS/PS z engine_250.hpp, compatible root signature and cache root engine, full
  viewport/scissor i explicitly read t0 from actually bound piles. CBV b0/b1/b6/b12 recognize
  by the current root definition of the engine.
- Replay retains the original VS/PS and all its bindings; saves only to its own DSV of a
  compatible format. Requires the ALWAYS/write ALL, the lack of stencil, color, predication
  and aktywnych/nieznanychqueries. The predication status is observed by the 55
  GraphicsCommandList slot, scisssors by 22. Timestamp EndQuery cannot close another query.
  ClearState preserves the resource status history and active queries; Reset begins a new
  generation of the recording.
- The history of states is continuous and belongs to listy/generacji, not a thread or a cache
  of eight entries. The COM attachment protects against re-use of the address. Limits: 256
  letter, 1024 resources per list, 64 subresources per resource and 131072 state entries globally.
  Missing, split, or aliased state means an unknown state. Overflow during capture rejects the
  attempt; besides it lost history cannot create evidence. Do not guess COMMON or the state
  with the Streamline wrapper. 512 MiB GPU budget with equalization of committed allocations;
  your own resources slow down by retire.
- ResourceLifecycle: OnlyValidNow=0 we copy before the original SetTag; UntilPresent=1 and
  UntilEvaluate=2 before Evaluate. Do not dereference the 0 tag later. The 2 tag also expires
  after Evaluate on error. Unknown lifecycle, extensions, duplicates and ephemeral RGB cannot
  create a certificate. SetTag, frame/view/token/viewport/lista and Evaluate must pass the
  previous checks.
- The output/replay copies have separate frame/draw/kind markers, and the GPU copy CBV own
  marker. The b12 GPU must be bit with the camera components used by PS (rows 21..24.xyz,
  27.zw); the differences of other words are retained separately. GPU b6 must confirm the
  addressing of the same pixels without matching offsets. Check all after Fence, also with the
  missing other audit episode. The recorded error of kopii/Map/markera rejects the capture.
  Many draw or Evaluate producers are ambiguous, do not select the result.
- producer_draw_id is a local ID for the audit of depths, not the ID of the NPC owners.
  correction_verified requires the entire chain; do not extend the result to other shaders,
  views, materials or temporal reconstruction of DLSS. Do not change the historical
  resource_match_mask nor the tolerance of skinning/world.
- pre_dlss/dlss_input_depth.dds retains the actual DLSS input snapshot as R32_FLOAT in
  internal resolution. It is part of the atomic recording, disk budget and explicit in the
  cleaning list. It has no status and null in JSON. The existing depth.dds remains raw: the
  player's weapons/arms can have special coding; do not undesign it as a regular scene. Do not
  call it depth after temporal reconstruction or ready-to-read distance map in meters.
- API 4 adds rg_camera_depth fields and functions at the end of rg_host. Senior
  camera_depth_snapshot respects struct_size client. Compilation and logic checks on
  zapisanych/modelowych data do not replace F8 reception in the game.

- The 256 registry cannot keep all objects throughout the session. Before the arm and before
  the lack of space, release only entries for which our pin COM is the last owner. Live
  stories and generations we retain; the final release must be performed outside of the mutex
  register. Exactly 256 correct entries is not overflow; the error only means the failed
  registration of the next list. We do not add a hook Release; we apply the existing host
  property pattern.
- The first tracking error in the sample remains to its end. The reasons for 167..170
  separates the lack of list space, list resource limit, global state limit and allocation
  error. Release of the entry no longer heals the rejected attempt.
- Limit 64 the sub-resources is the limit in force, also when the next barrier rebuilds the
  state. 65. a separate subsave during the capture sets a permanent reason=171
  (subresource_limitThe re-entry of the existing sub-stock does not exceed the limit.
- evaluation_linked Approve only upon return from Evaluate and complete control
  frame/view/token/viewport/listy and constants and tags. Each subsequent Evaluate invalidates
  the previous proof. The internal ending token identifies a specific call; its series will
  not zero at the warning. anulowania/rearm either starsze/nakThe loading call cannot approve
  another attempt. The original trigger without our mutexes; do not nest g_slMutex and muxu
  masks. Lifecycle 0/1/2 They keep their windows.
- When critically rejected, copy the bug detail before canceling host: request/faza,
  frame/fence, API score, status, and named reason of both audits, drawings and generation.
  The success log in the writer does not replace the error path log. Do not attribute to the
  historical general message the reason he did not save.

## Deferred resource states, aliasing, and depth readback — 0.29.0

- Current host cvdc.33 / camera API 7 / JSON35. Keep the prefixes API4/API5/API6.
- Native first-use is not explicit barrier. The certificate requires a source TextureRef/COM,
  kontekstu/generacji before and after resolver, actual pass or no-op and order prefix/body z
  ExecuteCommandListsDon't guess COMMON, don't substitute for CPU submission or later global
  observation.
- Scaling can extend read flags after body recording. Never insert local -> COPY_SOURCE ->
  local on the original texture only based on local first-use. The common compute Load/asuint
  saves to private UAV R32_UINT. Original reading textures do not change the state; require a
  known NPSR.
- Restore also the compute descriptor tables: changing heaps invalidates both domains.
  Graphics root limited to the confirmed root game 2.5, containing only tables (both creators
  in engine_250.hpp). Another layout do not guess.
- Claim and proof sections count into 131072 entries; do not raise the limits of 256 list,
  1024 resource/list, 64 subsource, or 512 MiB GPU. Overfill rejects attempt. Loss of history,
  split and aliasing are not fixed by reading native maps alone.
- correction_verified requires three state_proofss and all previous
  comparisons/markers/fence/camera/Evaluate. Equal pixels do not replace proof. Statuses and
  named reasons for saving explicitly. WARP/modelowe check is not proof of operation of this
  road in the game. Do not declare receipt without a new F8.

- The condition after aliasing requires actually performed native resed, control
  TextureRef/COM, kontekstu/listy/generacji and observed barrier. Native zero score is
  observation of the performed function, never default COMMON.
- The origin of the alias requires an index in the pending array, full payload, current
  ptr/count, the same COM/generacji and caller flush3E3BDB. Use the entry once; callback
  barriers invalidate the remaining slot certificates of this list. Ledger resources/list
  remains in the existing budgets. Unqualified wildcard continues to invalidate the entire
  history. The source qualification does not prove a heap nonoverlap.
- Known native texture aliases and buffers invalidate the status of the specified ID. Do not
  delete the status of another texture solely by such verified alias. Continue to require its
  own TextureRef, state, graph, frame and GPU proof.
- No plane0 entry with the known plane1 is not split plane0. Split and loss of plane0 history
  remain a lock; 65. entry also on the preserve0 path must reject the attempt. Empty native
  map(count=0) has no valid old pickets.
- In-place resolution is an anchor in the recording, never self-edge submission DAG. Require a
  global source, an earlier transfer edge, a consistent result, and bariery/no-op and a
  submission. A later prefix state cannot invalidate body requirements. Do not certify the
  barrier added after snapshot on the same list.
- Private dispatch camera/palette/constants/merge play accurate compute root and tables by
  heats. Allow native tables-only root device+1410640 (creatory108C954/2FA4C28); another
  layout do not guess. Keep a separate Binding copy before observed calls; the reference will
  be overwritten. Direct playback does not change the native cache root of the engine.
- ExecuteBundle also invalidates the knowledge of PSO/topologii/heaps/compute; re-binding
  graphics root does not heal the remaining fields. Budget512MiB includes actual committed
  allocation sizes also base mask resources.

## Shared compute depth readback — 0.29.0

- One CS implementation supports the producer's input and the actual DLSS input. Do not
  restore the former technical VS/PS as a fallback. The original ModifyDepth replay continues
  to use game shaders and retain separate graphics controls, including actual TRIANGLELIST
  topology and PSO compatibility with the drawing.
- Compute does not require IA topology/viewport/scissor/OM and does not change them. Changes
  PSO, compute root and heads: play them and the known GS/CS tables. Allow only audited
  tables-only CS root or explicitly observed unset after Reset/ClearState. Lack of knowledge
  after Bundle is not unset. Predication and activequeries block reading.
- Preflight evaluates all correct reader conditions before the first command; API7/JSON35
  retains evaluated/failed and the resource description separately for both inputs.
  evaluated=0 stands for not_attempted. Do not confuse the lack of snapshot with the pixel
  difference: producer_tag_comparison_performed=false requires null for the number of
  differences in JSON.
- Private UAV goes to COPY_SOURCE and returns to UAV; source status remains unchanged. Full
  comparisons of bits, state origin, graph, fence, markers, budgets and tolerances remain
  mandatory. GPU test outside the game does not end reception.

## Palette observer applicability — 0.30.0

- Host cvdc.34, skinning API10, camera API7, JSON36. New request skinning_draw_status is added
  to the end of rg_host. Legacy skinning_snapshot and size rg_skinning_sample remain
  unchanged; the old client does not get a seemingly correct sample. Collector requires the
  exact identity of the host.
- Not all NPC-owned draws reads a bone palette. Expected lack of sample can have
  not_applicable_to_palette_observer status ONLY with a separate certificate of current
  draw: original PSO, audited VS, IA/layout and bound stream, missing GS/HS/DS/SO, proper
  instance of graph node, frame/view/list/generation. Classification arises before private runs
  and does not come from the append.
- The current narrow directory includes two verified MeshStatic VS saved in the manifest. Do
  not extend it by clothing name, no record or no hash in the skinning directory itself.
  Unknown paths remain explicitly uncertain.
- Do not use the mask whiteist reason as a palette qualification: the mask control can end with
  the PS before checking geometry. Classification is independent of it; this change does not
  allow new materials to the mask.
- Only RG_E_UNAVAILABLE and the correct certificate can mean the expected missing. FULL/ARG, a
  foreign client, invalid callback/indeks/epoch, registration errors, conflicts and
  deficiencies of the required samples remain errors. The existing records are preserved and
  controlled also with scratches without reading the palette.
- Ice freeze at the beginning of callback, before classification. Re-arm/anulowanie cannot
  assign an old drawing to a new era. Do not remove earlier rejections after a successful
  resolve of GPU. Not_applicable is not proof of a GPU pose, lack of a rig or lack of prior
  compute processing.
- collection_events saves NPC/draw/generation/mesh, request result, certificate VS/layout and
  original status/stage/sequence. Lack of export value as null. The journal includes an
  observed collection, including persons outside the end mask. Vector capacity counts for
  CPU64MiB.
- The qualification amendment does not solve the exhaustion of the native BufferRef pool. Do
  not declare repair of the failure or reception in the game based on tests outside the
  engine.

## Agreements before implementation

- Discuss the approach, architecture, technology, directory layout, and file
  names in scope with the user before implementation.
- Work within the accepted agreements. Reuse earlier decisions when the
  circumstances are unchanged.
- Discuss changes to those agreements and any expansion of scope in advance.
- Ask a specific question when an important decision is unclear.
- Discuss decisions in order and keep questions brief enough for the user to
  respond to them individually.
- Related tasks may proceed together within the agreed scope and approach.

## Repository layout

- `mod/` contains the collector, combined build, and the `third_party/REDGraph/` dependency.
- `processor/` is reserved for the future offline Python application.
- `docs/` contains the specification, documentation, and agreed project decisions.
- `STATUS.md` records feature readiness, verified scope, and next steps.
- `reports/` holds local experiment reports and outputs outside Git.
- `AGENTS.md` records agent instructions for the repository.
- `.gitignore` excludes local and generated files.

Keep the mod and the Python application separate. Create folders and files when
work requires them. Create `processor/` when work on that application begins.
Discuss additional layout and file names first. Agree on any move of an existing
document before making it.

## Prototype code style

- Keep the code simple and readable for a research prototype. Add architecture
  when an agreed task requires it.
- Prefer focused functions and direct data flow.
- Use classes to organize state, resource lifetime, or responsibilities.
  Introduce abstractions only when they help explain the code.
- Use clear section comments where they aid navigation. Split a file when there
  is a concrete benefit.
- Explain purpose, important assumptions, surprising operations, and game
  integration points in comments. Leave straightforward code self-explanatory.
- Handle errors, resource lifetimes, and engine reads correctly. Record missing
  data explicitly and preserve the distinction between observed and inferred values.

## Verification and tests

- Add an automated test for an agreed risk or behavior that needs coverage.
- When proposing a test, identify that risk or behavior and agree on the test
  with the user first. Prefer tests that exercise observable behavior.
- Build and verify the mod in game as appropriate to the change. Track build
  verification and runtime verification separately.
- State what was tested, the result, and any pending verification. Record an
  in-game test only after it has actually run.

## Repository and Git hygiene

- When replacing an approach, remove obsolete code, configuration, files, and
  generated artifacts from that approach. Update the documentation and links.
  Multiple implementations require explicit agreement. Before closing the task,
  also check the ignored work directories. Limit cleanup to the replaced work
  and preserve user data and unrelated changes.
- Remove temporary scripts, working files, and other work artifacts. Tools kept
  in the project need an agreed purpose and location.
- Keep builds, logs, captures, and processing outputs outside Git. Maintain
  `.gitignore` based on the paths and tools actually in use.
- Update `STATUS.md` in place after a release or acceptance test. Distinguish
  standalone test results, in-game validation, and dataset qualification. Store
  individual experiment details in local `reports/`.
- Use path-specific ignore rules for data formats. JSON, PNG, and BIN files can
  contain required configuration or agreed examples.
- Track dependency manifests and lockfiles for the tools in use.
- Preserve unrelated user changes. Limit cleanup and refactoring to agreed work.
- Check the diff and Git status before finishing. Summarize changed files,
  completed verification, and outstanding limitations.

## Input recording ModifyDepth and depth log — 0.31.0

- Host cvdc.35 / camera API8 / JSON37. The new API functions are added at the end of
  `rg_host`; the old prefix and controls, budgets and tolerances remain preserved.
- `modify_depth_input.dds` retains the bits of the existing, verified compute copy of the
  producer's input. `modify_depth_difference.dds` to R32_UINT 0/1 from the comparison of
  all float32 words to the written geometry. The counter must agree with the full audit; no
  epsilon, no float conversion and matching. The frozen b0/b1/b6/b12 words come from the GPU
  copy of the same sample.
- The journal works for the ultimately selected frame, from weaponry before graph, covering
  all workers, regardless of the range of NPC owners. Do not start collecting only in the
  callback of ModifyDepth and do not finish it by CPU order. Own replays are excluded from
  observation; hooks convey original arguments.
- Resources have single COM pins, released by retire. The journal is limited to 4MiB entries,
  1024 resources and 8192 nodes. Capacities, second working copy of the graph map and customer
  copies count to existing CPU64MiB. Overflow rejects the entire attempt, without cutting the
  log. Files are subject to atomic recording, checking the free space and safe cleaning the
  failed attempt.
- The order of the GPU results from the approved edges of type 1. Within one group it is
  allowed to use the order of commands only on the same non-zero generation of the list.
  `member_order` is a description of the group structure, not proof of the order of the
  workers. Never sort different lists through the CPU record_id. Do not export addresses.
- A related DSV and a draw is a potential record, not proof of a pixel change. Unknown
  DSV/PSO, bundle, alias or render pass remain explicit in coverage/statusach.
  `target_matches` true/null distinguishes a specific resource from an unknown target. Do not
  consider the log to be a full GPU causality certificate. Previous markers and sexes confirm
  images; do not extend this to the execution of each entry. Reason132 and correction_verified
  remain independent of the diagnosis.

## Separate depth domains and canonical position — 0.32.0

- Host cvdc.36 / camera API9 / JSON38. New fields rg_camera_depth are suffix; wrapper
  finalizes a new cause on all previous outputs, also Map/marker/extent/overflow. Do not
  change the prefix or the old API.
- producer_chain_verified refers to the frozen input actually associated with ModifyDepth,
  original play and Evaluate input. Require full comparisons, markers/fence, frame/view/grafu,
  source identity, known states, one producer, constant/cams/maps and correct depth values.
  Collector camera confirms its own producer_chain_gpu_link_verified only after all control of
  GPU/SL, axis, position, projection and jitter.
- Keep the meaning of correction_verified and gpu_link_verified: a different later snapshot is
  still not confirmed. The new flag of the previous domain does not replace the flag of the
  later geometry. Relacja0/1/2/3 and the full differences remain explicit. The difference is
  not evidence of a specific writing draft; do not create exceptions for the hash of the
  weapon, the location of the weapon, the range 0.9 or the name of the node. Another resource
  remains unconfirmed (reason178); do not guess its origin.
- Canonical position: audited current GPU b1 row38, int32 -> float32 * 2^-17, exactly like
  native SetStreamlineConstants7ee736..773 and public payload. Require equality without
  epsilon; even the difference1ULP does not pass. The source camera still binds full checks of
  projekcji/cb12/osi/frame/draw. Reverse matrix translation and the old limit are diagnostics,
  not a source of canonical position. Save all errors before the decision; NaN/Inf have null
  and no confirmation.
- Shaders.h zero, but zeros alone are not proof of the known stage. Propagate has; not
  kopiuj/eksportuj hasha without a bit of presence. shader_hash_known_mask occupies the former
  padding events x64; sizeof160 and offset156 are checked statically. Do not increase the
  strip of the old API or use null as whitelist.
- None of these certificates demonstrate accurate temporal compatibility of DLSS or later
  materials with earlier depths. The images and masks are raw; do not match their pixels,
  values or offsets to the audit result.

## ID validation with VRS and Streamline tokens — 0.36.21

- Host cvdc.60, camera API11, JSON55. Do not change the shadowing of the game or depth
  tolerance to circumvent the VRS effect. A positive tag ID with important depths can only be
  kept in incompatibility if the native GPU resolve replay confirms in the same pixel the
  exact same label and frame. The absence or conflict of proof and incorrect depths retain the
  status uncertain. Replay is an internal ID dependencies regardless of the file save option.
  Native→post, DSV proof, graph, markers and limits are still valid.
- Passive calls token factory on two audited callsite 2.5 confirm explicit Set and Evaluate
  frame index and actual object transfer. Token address itself can change for the same index
  or be reused. Require a stable generation of slot, index, viewport, and window; do not
  create methods FrameToken or read a private layout. Save the previous API prefix and all
  camera controls GPU/SL.
- The in-flight meters of the original Set/Tag include a change of window. Changing the
  observation during Evaluate or an ambiguous record of constants or tags blocks the proof. Do
  not maintain your own lock by the original. Unobserved Set or Tag can only be considered
  independent with a confirmed other frame or viewport number before and after the original
  call. Do not overwrite the results of the eras completed with subsequent observations. Log
  and JSON retain the reason, test counter and confirmed indexes without indicators.

## Descriptor registry and static owners — 0.36.22

- Host cvdc.61, owner API2, binding diagnostics ID v2, JSON56. Book slots according to the
  declared volume of observed stacks RTV/DSV; 1 048 576 to type and 4096 to stack together.
  The sterty/zasobu life watcher does not have a reference to the D3D object. The copies share
  the marker to life of the resource. The release of the resource invalidates every
  description, and the release of the stack recovers its capacity. Do not guess the metadata
  from the CPU holder and do not remove the running entries just because the session is long.
- With OM, freeze DSV and review entries under the same lock as the actual operation and
  descriptor writes and copies. Restore private ID handles only for the active frame or prove
  invariability of the revision of all original handles by private replay and restore. Hair
  stencil and audit ModifyDepth use frozen, live DSV. Do not restore the retargeted handle.
- Record the static component by audited `entMeshComponent::CreateRenderingProxy`, observed
  setup and the identity of the thread, component and init on the stack recovered by
  RtlVirtualUnwind. Later checks of the owner require the same generation of proxy and the
  current kernel of the component. Do not select the equipment or hashu by name. Skinning
  observations and world evidence remain for verified skinned sources. The range of static
  components requires reception in the game.

## PSO preparation and equipment coverage — 0.36.23

- Host cvdc.62, API8 mask, renderer ID API4, JSON57. The preparation of the variant from the
  registration of the source has a limited queue and cost. The skinning instance system serves
  only priorityization. Do not compile the ID variant on the thread of normal drawing. The
  cold variant can only be removed from cache and after the finished Fence, keeping the
  priority of the active capture. State diagnosis does not attribute later readiness to the
  earlier drudge.
- Renew no more than two capturess with a pending pipeline NPC candidate, at the same frame
  selection date. If you collect a pose, require a fresh pre-test and observation period after
  the previous sources have been extinguished. Do not reuse the old range of watch, GPU copy,
  images or post graph result.
- The opaque_wave_class class is based on the actual DXIL and PSO, with the audited clip
  distance, WaveActiveBitOr, full GBuffer layout and the lack of disc, UAV, blend and shader
  depth. Keep the original VS/PS and the replay budget. Require a node before native copy, the
  actual related DSV views and identity also proven on the final readback. Verification of two
  pairs outside the game does not prove cover all the shaders.
- Raw fragment API3 distinguishes the unwritten clear from the background tag by Sentinel
  outside the important depth range. The API2 Legacy retains the previous clear value. The
  differences and dithering period counters describe observations. Do not change the pixel
  labels, the original discard or depth tolerance on this basis.
- The user has agreed that the visible geometry of transparent glasses belongs to the NPC
  regardless of the cover. The transparent course requires separate proof of binding, depth
  (uses another DSV in 2.5), covering and synchronisation with native/post. Do not repeat the
  distortion recording UAV, do not transfer the label from the supposed geometry, or
  arbitrarily resolve the owner's conflict. The current edition watches the ranges of banner
  passively, with explicit the status of lack of mask composition.

## Material qualification, visibility, and PSO lifetime — 0.36.24

- Host cvdc.63, mask API9, renderer ID API5, prewarm API3, and JSON58. Allow
  GBuffer WaveActiveBitOr with 3/4 render targets according to observed code and
  state. Audited discard before the wave operation is allowed only for 4RT.
  Require material RTV writes, including with IndependentBlendEnable. Velocity
  alone and disabled writes are insufficient evidence of coverage. Reject runs
  without color or depth writes. Preserve original VS/PS, DSV, rank, and graph
  checks. Splitting a draw requires rate 1 for every per-instance stream and no
  SV_InstanceID.
- The label map covers all registered NPCs. Keep the animation set separate and
  conservatively account for static or morph components and uncertain motion.
  With no owner in the map, use zero only for a confirmed non-NPC type. Get the
  type from the game-thread cache. Missing, conflicting, or contended evidence
  yields unknown. Count label maps, pinned handles, and source registrations
  toward the limits.
- The required annotation set is the union of positive post-DLSS replay labels
  and depth-verified post-DLSS IDs when an ID mask is selected. Native ID with a
  pose requires an internal post-DLSS resolve. Use one NPC set for rigs,
  skeletons, overlays, and completeness. Retain pixel-conflict diagnostics and
  preserve source labels.
- Replay-analysis prewarm never compiles ID variants during replay. Temporary
  queue or cache pressure can trigger up to two retries within the original
  deadline. For pose captures, restart the preliminary capture and watch.
  Report permanent source failures separately from qualification failures.
- Identify each source PSO with a marker on the actual object and a lifetime
  observer that holds no reference to the source. Pin the host module before
  installing the COM object. Reclaim expired entries while preserving worker
  ownership and GPU retirement. At a temporary clone limit, keep the live source
  descriptor for later replay. Use actual PSO metadata for depth-write evidence
  because an old census entry can refer to a freed address.
- JSON58 distinguishes raw zero clear, background, unknown, and positive labels,
  plus conflicts and ambiguity in native and post-DLSS data. Transparent v2
  retains graph status, node counts, actual write masks, draw and owner flags,
  and more complete DSV state. The visible-glass rule is agreed. Mask composition
  awaits separate D32 evidence and in-game validation in a long session.

## Depth prepass coverage, watch scope, and dithering diagnostics — 0.36.25

- Host cvdc.64, mask API10, coverage diagnostic API1, and JSON59. Allow 3RT
  GBuffer with audited discard before WaveActiveBitOr. Qualify masks structurally
  from DXIL, PSO, and actual bindings.
- The depth-only class requires 0RT, GE with depth write ALL, a strict VS/PS
  audit, safe draw splitting, stencil that does not decide coverage, an actual
  live DSV bound in explicit DEPTH_WRITE, an unambiguous DepthPrepass before the
  native copy, and identity with the final depth resource. Geometric evidence
  does not establish independent RGB material coverage. Blended draws remain
  diagnostic and require independent material evidence for mask composition.
- Add actual preliminary draw owners from the main view to the watch set when
  their NPC identity and registration generation are known. Keep maps at each
  stage. If a final visible ID was not observed, one retry can include the
  missing identity in a new preliminary capture and epoch. Retain the common
  two-retry limit, pending PSO priority, and deadline. Check completeness and
  save poses only for NPCs visible in the final mask.
- Use Coverage API1 only for the final capture with the required diagnostics or
  ID enabled. Limit it to 4096 ranges. Enable GPU dither only with MaskDetails,
  up to 32 attempts, 4 MiB of committed buffers, and a 64 KiB heap. Use the exact
  audited PS only to observe actual b0/b7/t67. Reading t67 requires PSR+NPSR for
  all potential layers, a live view, a privately recreated SRV, a pinned resource,
  two markers, and the same source revision through readback. Preserve states,
  graphics and compute tables, PSO, and discard. Keep the noise texture as
  evidence and leave coverage pixels unchanged. With MaskDetails and ID both
  enabled, save original raw fragments before resolve in R32G32_UINT, within the
  existing image and atomic-write budgets.
- Limit the t67 registry to 4096 potential views and 4096 heaps. Preserve the
  lifetime marker and revision after writes and copies, and reclaim expired
  entries. OM SetBlendFactor, SetStencilRef, and same-pointer List8
  FrontAndBackStencilRef use SDK slots 23, 24, and 81. Reset, ClearState, and
  ExecuteBundle invalidate dynamic observations. Missing evidence is null.
- Transparent D32 evidence requires an actual active RTUse request and two
  consistent identifications of the holder with a live DSV. Four optional
  deferred-state proofs have separate slots. Retain rejection reasons even
  without an evidence ID. Graph observation and hologram GPU A/B results leave
  final mask composition unverified. Validate D32, color, conflicts, and transfer
  to post-DLSS at runtime.

## Materials, t67 and D32 — 0.36.26

- Host cvdc.65, API11 mask, coverage API2, JSON60. Require accurate build compatibility.
  Coverage v2 is a separate suffix behind the preserved API1. Dither v1 preserves only indexes
  and counters for old groups.
- The t67/materialnych Texture2D and Texture2Darray register has limited compact records of
  copies in live stacks, 1M CPU + 2M visible slots. Noise sources and other material SRVs have
  separate budgets 4096 and 65536. Do not delete a live copy due to a long session; each copy
  has its own revision, the identifier of the original view and life cycle. DXGI11 allow with
  real SRV mapping, correct copy and state of all layers. Without proof, leave the same
  constant and reason.
- All empty PS in DepthPrepass, also historical legacies, are subject to structural inspection
  signed VS. Geometry-only results do not change material labels. Keep the status of local
  drawing and the final identity of DSV. Avoid additional replay without MaskDetails, do not
  retry capture just because optional geometry is not available.
- DeferredDecals and Hair_Opaque recognize by the actual approved graph, not by the material
  name. Diagnostic blend/bias/emissive/hair classes require real DXIL, PSO, bindings and write
  masks. Do not turn on the mask of indirect hair accumulation.
- D32 requires an accepted RTUseBegin specific SetRenderTargetsMain (`debf0c27`) with proven
  native callsite and context, active holder plus actual OM and its revision. Passive unwind
  requires consistent PE, instructions and data unwind. The duplicated legal requests of
  another tag do not determine the D32 proof. Color confirm separately.
- ROI material only in the final MaskDetails, up to four attempts, 64×64, on the original
  draft and in explicitZ the target condition. Require audited single COM draw and full owner,
  and an accurate joint with the owner callback, frame/list/generation/graph/PSO/OM/revisions.
  Markers and fence confirm both copies. Do not use ROI as a mask.
- D32 ROI requires actual R32_TYPELESS/D32_FLOAT, read-only, DEPTH_READ and NPSR, known
  root/PSO/heaps and guaranteed restaurant raw setters. Do not conduct the original steph
  barrier for the trial. Keep accurate bits before and after the drudge, and incomplete proof
  of the explicitly reject. Native/post compare only in the appropriate domains, retaining
  existing tolerances and clear0 as a separate observation. Proof of local contribution and
  equality of the steph requires still proof of final visibility and of the owner before
  composing new labels.

## Linking SRVs to actual heaps — 0.36.27

- Host cvdc.66, API12 mask, cover API2, JSON61. The register for SRV retains the current
  budgets, the original revision of the view, the revision of the copy and the life cycle
  observer. The reading on the drafts binds to the actual shader-visible pile object, the
  native identity of the list device and the compatible COM owner.
- Complete the registration of the CPU/ring 2.5 pool is based on verified instructions for
  initialization and creation, the current device, the actual COM object, type, flags and
  exact capacity. Watch these objects only synchronously after successful `GpuApi::InitDevice`
  and the readiness flag. Do not read the global stack holders in normal mutation hooks. Do
  not assign a backend description to slots after later discovery of the stack. Require
  updates of markers and keep missing or conflicting evidence as explicit status.
- Suffix `srv_registry_diagnostics` has a separate ABI v1. Session counters from readback
  include the origin of registration and refusal, budget usage, records, copies and readout
  results. Do not publish device addresses, stacks or resources. Reading t67 still requires
  proven status of all layers, GPU markers, fence and the same living stack, view revision and
  source. Do not change the Shaders or labels on the basis of the same texture reading.

## Conflicts between SRV, VRAM and VRS — 0.36.28

- Host cvdc.67, mask API13, JSON62. Registry v2, retirement and coverage VRS are separate
  suffixes, without changing previous ABIs.
- The CPU ranges of descriptors are numerical compartments of opaque handles. Record each
  living stack separately. Distinguish the application of compartments from the collision of
  actual slots with the same stride and others. Confirm the owner of COM, the life cycle
  marker and the actually bound pile. When copies require a CPU-only source. When the target
  stack is confirmed, update only its slot. When it is not settled, invalidate all matching
  slots while keeping the remaining ones.
- We also allow a narrowly-audited context of actual callsites CreateShaderResourceView and
  CopyDescriptors games 2.5. Passive unwind confirms the specific frame of the allocator,
  registers, active payload and compliance with the unticket of the actual pool with
  InitDevice. Reading the local holder only serves the comparison of identity. Do not call COM
  methods on a raw Holder or read the global pool during any mutation. The loss of the ticket
  does not allow you to replace it with another stack of equal grip.
- The limited history of the CPU source and its copy allows after late registration to cancel
  uncertain evidence. When it is not possible to track live scope, the registry ceases to
  confirm SRV. Snapshot epoch and common lock include t67 and material evidence, including
  API1. Do not change labels on their basis. ModifyDepth and HairFullscreen use the same exact
  t0 register with a separate budget of the views of depth. Defend historical compilation
  after SIZE_T itself, keep epoch on the final confirmation of the source.
- After the previous capture, the allocation waits passively for the actual recovery of
  the GPU resources after the Fence. When cancelled, also keep the screening control of the
  palette readers. The gate has timeout and explicit status. Streamline 39 (eWarnOutOfOfVRAM)
  does not give the projection certificate. Require the success of Evaluate; log warning and
  budget readings.
- The pool of 32 dither attempts have a reserve of eight per prepass and for the remaining runs.
  Observation of VRS sets on the real COM List5 saves the base rate, combiners, and the status
  of the shading rate image at the feed. Reset/ClearState/ExecuteBundle invalidate knowledge.
  No image reading means no full proof of the effective foot; do not change the VRS state of
  the game. A/B 0.36.28 confirms the diverging coverage at different prepass and GBuffer
  rates, without proof of the actual VRS configuration in the sample 0.36.27Do not fill out
  labels on the basis of yourself geometry-only/depth.

## Identification of the animated crowd, t67 and VRS — 0.36.29

- Host cvdc.68, API14 mask, JSON63. Raw tag ownership raw API4, different state API1 and VRS
  maps API1 constitute separate suffixes without changing previous ABIs.
- Rejecting the entire capture before publication requires a real component from the audited
  directory of the animated crowd and the original tag with full proof of the graph, markers
  and fence, identical to D32 and exactly equal to the positive depth of the pixel. Piny end on
  the game thread. Basic labels retain 0 for background and UINT32_MAX for unknown. No proof
  of visibility does not confirm lack of body.
- The t67 and VRS states can come from an audited native tracker when the living resource is
  explicitly bound to the current context of the list, known the first and current state of
  all the required subresources, the real prefixie submission and the absence of unknown
  aliasu/split/enhanced barrier. The loss of proof cancels the payload. Resources remain by
  retire. The VRS comparisons do not change the original foot or masks.
- The CPU budget of the host and a copy of the collector is after 1 GiB (1 073 741 824 B). GPU
  256 MiB. Keep checks on limits, epoch, cancellations and completeness.

## Delayed crash diagnosis — User decision

- The user has postponed the recognition of the crash analyzed on trasie/misji Motorbreath. Do
  not treat it as an end lock for PoC or service. Do not prepare test packages, additional
  hooks or attempts to isolate this problem without reasserting.
- We keep reports so far; the cause remains inconclusive. Do not mark the failure as fixed or
  the fault of kolektora/REDGraph as proven.


## Prepared bodies and recovery of VRS coverage — 0.36.30

- Host cvdc.69, API15 and JSON64 mask. Owner raw API5 extends the bit30 to the prepared
  bodies. Require a consistent snapshot of identity/generation, an accurate directory
  (template, mesh, name, component CRUID, source CRUID) and a unique source of
  entCorpseComponent root. The Loot class itself does not prove the body. Detect only positive
  pixels of the D32 from the original tree confirmed owner, before the atomic record of all
  files.
- In the private pass of the VRS material, keep the original VS/PS binaries, DXIL
  qualification, nonblended PSO, DSV and graph node. Use 1×1 with two PASSTHROUGH only with
  known previous installments and combiners, then restore the exact status. Do not change the
  VRS image. Private DrawIndexedInstanced calls bypass the diagnostics of the original draft.
- In a sparse save separate depth of material, do not replace the depth of normal replay. The
  complement pixel native ID requires zero/clear raves, compatible positive labels, uniqueness
  and bits equal to the positive depth of the scene, the known identity of DSV and
  marker/fence. Proof API fields do not prove the actual colour record in the original coarse
  draw or full coverage. The additional buffer is settled in the budget and released by
  retire.
- For t67, do not replace the unknown state with a global state or default C0. Independent
  first-use tracker requires a confirmed lack of current entry and intact list log, holder
  identity, full state and verified submission. No proof is explicit.
- Mechanical rig Minotaura identify only after the resource hash and complete ordered list of
  68 names. This is the reason for rejecting an inhumanoid pose. Do not change the requirement
  of 66 humanoid bones.

## Dataset filters and proof of original VRS — 0.36.31

- Host cvdc.70, API16 mask, JSON65. Drones and mochas confirmed by the type of actual NPC or
  the exact audited rig are excluded from the dataset. Record their identity in the mask, skip
  their skinning observation. A positive pixel in the final mask rejects full capture.
  Frustum or the presence of an entity on the map are not enough. Do not relax the 66 profile
  of bones.
- State BodyCarrying and mount player read passively through controlled RTTI. Active condition
  podnoszenia/przenoszenia/odkThe loading of the body stops rehearsals, cancels the pending
  publication and gives a separate reason. The series retains the possibility to resume. Do
  not add dependence on mods using the same public game interfaces. Do not delete alien files.
- We replace the 1×1 counterfactual mechanism with 0.36.30. Shared replay on the original VRS
  alloy saves the independent depth of the material only for verified GBuffer, accurate DSV,
  VRS and graph state. Do not force the foot or read the pixel prepass as material cover.
  Material recovery v2 requires previous D32 controls and owner. Raw clear without proof
  remains explicit. Without completeness, do not remove replay labels on the basis of lack of
  proof.
- Hair_Opaque 4RT EQUAL/KEEP let with audited DXIL retaining SV_Position.z in
  SV_DepthLessEqual and actual disccard, after A/B GPU. Keep the exact stencil plane and old
  3RT play rules.
- The proof of t67 upload is separated from the native certificate of the current state.
  Require the current generation of the resource and SRV, full data of all layers, confirmed
  original copying, markers and fence of the upload queue and control of later entries. Do not
  force the status of the original, do not use the texture from the archive as a substitute
  proof of runtime. Own upload observation resources have a safe retirement independent of
  fence rendering. Keep the existing native tracker reason.
- The empty observed ID result has a separate certificate in the API suffix, clear status and
  explicit unknown/clear. require a full, stable NPC register, a correct independent mask, and
  the absence of omitted drawings known as NPC. Also require a real observation of the owners
  of this frame and the transparency graph. Unknown omitted draw does not allow you to confirm
  an empty mask when there are NPC candidates in the register. Do not generate replacement
  zeros for the failed capture. APIs do not receive a new positive DSV certificate
  without real draw.

## Structural qualification and shader catalog — 0.36.32

- Host cvdc.71, API16 mask, JSON65. Qualification of hair-covering 3/4 RT and normal
  non-blended materials is based on actual DXIL, original PSO and bindings. Keep all the
  instructions of the disccard; their number is not a proof of safety. Hair_Opaque requires an
  exact Z breeder in SV_DepthLessEqual and full material outputs. If the depth recording is
  not in the input block, confirm the dominance of a single return by the actual CFG block. No
  proof blocks the variant. Stencil EQUAL/KEEP and ALWAYS/REPLACE check with PSO, do not
  remove it from the number of discards. Keep all controls and copies of the original stencil
  when necessary.
- In the case of a single WaveActiveBitOr separate the instrumentation of the original draft
  and the qualification of split replay. Check the coverage against wave by the ability to
  discard and SSA dependencies. Differentiate the previously audited class overlay 4RT from
  independent proof. Wave variant without proof does not extend the permissions of private
  replay. Do not allow external records, additional wave, forced early depth and shaders with
  unconfirmed depth semantics.
- The previous qualification of the legacy does not block the new inspection with the
  compatible real PSO and the refusal of the old state filter. Do not replace UAV, blending,
  changed bytecode, geometry errors or budgets. Keep separate ID and replay results. The
  offline directory is not a runtime or hashy list required by the new qualification.
- In the `shader_features` mask, the diagnosis of PSO preparation bits 128, 256 and 512 extend
  the existing bits without changing the size of the structures. Collector and host use a
  common definition of the known flag mask.

## DepthPrepass owner diagnostics and empty-ID retries — 0.36.33

- Host cvdc.72, API mask17, JSON66. The API suffixes of the owner DepthPrepass and the proof
  of the DepthPrepass replay retain the previous contracts.
- Empty ID with a complete snapshot, but unstable register, may receive a new attempt in the
  same budget of the two final re-elections and the current frame selection date. Require a
  proper independent observation of the empty result and owner callback. Do not change the
  acceptance criteria. Save register change counters at both ends of the window.
- Diagnostic tag of the owner DepthPrepass comes from the original non-empty PS discard at
  strict PSO status, observed VRS, actual D32S8 and confirmed graph and original draw. Use
  separate buffer, GPU markers and budgets. Restore exact OM, PSO and IA slot. Do not replace
  PS and do not switch VRS. No proof, graph conflict or DSV block image usage. Save partial
  coverage.
- A separate 4 B buffer on the sparse entry allows you to confirm a bit positive D32 from the
  private original DepthPrepass. Do not reduce the basic 128 MiB pool or mix the proof with
  the material. The proof requires maintaining the original installment, a consistent label of
  classical replay and a lack of ambiguity. Comparison with the raw tag reveals the
  differences with the coarse rasterization, without assuming the cause of all discrepancies.
  Do not promote it automatically to the material ID mask.
- The images of the new diagnosis have a lower priority than the already existing images and
  masks, are accounted for in limits and cleaning up the atomic record. New evidence requires
  a test in the game after checking outside the game.

## Supplementing the ID mask with confirmed NPC surfaces — 0.36.34

- This is an extension of the existing ID definition, maintaining a separate diagnostic
  material covering. Host cvdc.73, API mask18, JSON67. Available material tag remains the
  first source of ID, and material recovery has priority over DepthPrepass. Keep all existing
  filters and budgets.
- When correctly read the main ID mask, complete only the raw zero/clear. Require a positive,
  non-ambiguous classic replay label, the original DepthPrepass owner tag and the same label
  in independent proof of accurate positive depth. All the evidence must come from the same
  frame and graph and D32 resource. Do not require equality between the coarse raster Z with
  fine-pixel D32 when the exact private replay confirms the D32, but require correct positive
  values of both depths. Do not supplement the background with the actual record, unknown,
  conflict of labels or rejected positive tags.
- Move only the final native mask of the existing point-load to DLSS. Require compatible depth
  of both images and do not interpolate labels. Report the number of recovered pixels natively
  and accepted and rejected after DLSS broken down into NPC. Do not declare the accuracy of
  temporal reconstruction.
- Run the final proof for each selected ID mask, also without Mask and draw-owner details.
  Internal processing images do not force them to be stored on the disk. Optional files retain
  existing controls and lower priority. No proof leaves explicit missing.
- Prewarm bit 4 applies to DepthPrepass and is enabled only with the selected ID. Prepare the
  variants passively, asynchronously and in a separate cache, with priority of the previous
  tasks and demands of the actual frame.

## Transparent material composition — 0.36.35

- Host cvdc.74, API19 mask, transparent API1 mask, JSON68. The appropriate composition is
  included for the final capture with NPC data, regardless of the diagnostic switch. Keep
  original images and comparisons of opaque cover, their hot paths and rejection conditions.
- The approved Shader Classes result from the actual inspection of DXIL/PSO. Dual-source
  cannot receive an additional color target. Private zero-RT D32S8 retains VS/PS, discard,
  full range of lumber and raster. Do not repeat dangerous distortion, UAV or forced early
  depth.
- Full-length evidence requires audited native bindu D32 and RTV0, their actual states, copied
  at the OM descriptors binda (also null RTV1), accurate batch generation and ownership
  generation and identity of komponentu/proxy before the draw and in callback. Do not apply
  strict stateRead overload to the typical offset zero. Source D32 remains in DEPTH_READ|NPSR,
  restore the exact state of RTV0 and all known roots, stacks and tables. Fence frame+1 and
  markers are mandatory.
- A full-type register-1 of the chain distinguishes potential pre- and after native copy
  records, even when CPU records letters in a different order. Loss of order proof, possible
  UAVs and later unverified record block promotion. A known scissor only limits the area of
  possible later RTV recording, without positive use as a mask.
- Visible glass can have a zero RGB change. The remaining banner accept only with the actual
  completed RGB change and consistent with the final colour. Frag depth must pass the actual
  GE and bitally consistent positive native scene. Different transparent owners mean as
  uncertainty, also when single proof does not allow promotion. Keep the basic proof and
  mechanical filters of the NPC. Post DLSS retains point-load and depth control, without
  declaration of temporal RGB reconstruction.
- The limit of 20 slots and 1 GiB includes a separate commitable memory of GPU/readback and
  stacks. Do not exceed the existing limits of CPU/readback collector. Release resources by
  retire. Lack of visibility and budget explicitly save in JSON68. GPU tests outside the game
  do not confirm full availability of proof in the gameplay graph.

## Verified transparency states and composition evidence — 0.36.36

- Host cvdc.75, API20 mask, JSON69. API19 remains available. In the 0.36.35 video all 1371
  attempts have been rejected. The new track uses the audited native tracker only in the
  absence of a local entry of a single subresource status. Do not replace the conflict,
  unknown map, alias or split barrier. RTV0 must have the exact RENDER_TARGET, D32
  DEPTH_READ|NPSR with an optional PSR. The original local certificate re-check after drawing,
  and the native certificate requires the same generation, first and current state, and
  submission confirmation. Do not use the data rejected or pending evidence also when
  excluding potential later entries. Freeze the recording rating before performing the queue,
  take into account only existing edges and retain the existing checks on overlapping calls.
- Non-dual-source permits only exactly Target0 or Target0+Target2 at the current DXIL
  inspection, PSO control, lack of UAV and early depth and discard behaviour. Dual-source
  glass retains the original two outputs. Zero write mask to RTV0 disables only observation of
  a specific color target, a separate potential UAV remains in the register.
- Include the owner's proof also without Mask and draw-owner details. Account separately for
  causes, budgets, qualification after the draw and status of the final slot. Optional lines
  and the composition image are accounted for in memory, disk limit and atomic cleaning. The
  image contains a candidate, confirmed participant and basic labels in complement/conflict
  pixels. Value unknown and lack of base ID are explicit status. Distinguish from the
  independent capture raw GPU data for each transparent slot. Point transfer after DLSS and
  the current evidence of depth and NPC filter remain valid.

## Transparent setter-to-draw scope and depth tag copy — 0.36.37

- Host cvdc.76, mask API20, camera API12, and JSON70. In `Transparents`,
  identify the setter separately from draw calls. Accept only the contiguous
  range of a unique SetRenderTargetsMain, unique RenderElements nodes, and
  EndRenderTargetsMain in the same group and rank before the native copy.
  Freeze the state at the audited OM binding. Draws must use the same setter,
  frame, list, and generation, with a live holder and all prior checks passing.
- The 2.5 OnlyValidNow path calls SetTag before TransitionTexture. An additional
  readback beside the full SDK copy is allowed only within the TLS scope of the
  audited SetTag and the audited CopyResource in sl.common 2.14.1. Require the
  actual flow resource, matching extents, R32 format, the same list and
  generation, and an observed local COPY_SOURCE state with a known history.
  Use observed state as evidence and leave the source depth bindings and resource
  state intact. Require the frame and generation marker, fence, unambiguous Tag
  and Evaluate acceptance, and bitwise comparisons with both the producer and tag.
  Missing evidence, duplicate copies, and overlapping calls have separate statuses.
