/* REDGraph - the render-host API (docs/internals.md). What a CLIENT of the host may do - patch the engine's
 * shaders, hand them data through the engine's own descriptor tables, add RT raygen variants, wrap / remove / add nodes
 * of the engine's render graph, record work on the engine's command lists. The host is its own RED4ext plugin
 * (REDGraph.dll). The SDK's README.md is the guide; `docs/...` below are the internals notes in REDGraph's source
 * repository.
 *
 * Kept as if it were public: plain C, fixed-width fields, function pointers, no STL / RED4ext / D3D12 types.
 * Versioning: rg_host_get(RG_HOST_API_VERSION) returns the table, or NULL when the host is OLDER than the header the
 * client was built with (an older client gets the table: fields are only ever APPENDED, and struct_size tells a client
 * which ones exist).
 *
 * A client plugin (another RED4ext plugin) calls rg_host_when_ready(init, user) in its own Load - in ANY load order:
 * if the host has loaded, init runs at once; if not, init waits in a process-wide rendezvous and the host runs it in
 * ITS Load. A client may also find the host directly: module RG_HOST_MODULE, export RG_HOST_EXPORT_NAME
 * (rg_host_find). rg_host_get returns NULL until the host's own Load has run.
 *
 * Lifetime: every *_register call is accepted only while registration is open - from the host's RED4ext Load until
 * the engine's GpuApi::InitDevice (every plugin's Load runs before it; no PSO or RT state object exists yet), so
 * register inside init. At the window's end the core attaches only the engine hooks the registrations need. Handles
 * are > 0; a negative return is a RG_E_* code. Every call is thread-safe; the ones marked [hot] are cheap enough per
 * draw.
 *
 * Ownership: a handle works only in the module (DLL) that made it - passed by another client it gets RG_E_FOREIGN
 * (the *_stats calls are read-only and take any handle). Clients share a RESOURCE only through the engine's render
 * graph, by name: a transient one client publishes (node_alloc, "<mod>/<name>") another reads with flow_register(name,
 * 0) + node_use - the engine then owns its lifetime, barriers and order. Patches, variants and nodes are not shared:
 * one target, one winner (priority). */
#pragma once

#include <stddef.h>
#include <stdint.h>
#if defined(_WIN32)
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define RG_HOST_API_VERSION 1u
#define RG_HOST_MODULE L"REDGraph.dll"
#define RG_HOST_EXPORT_NAME "rg_host_get"

#if defined(RG_HOST_BUILD)
#define RG_HOST_EXPORT __declspec(dllexport)
#else
#define RG_HOST_EXPORT
#endif

typedef int32_t rg_handle;

enum rg_error {
  RG_E_ARG = -1,          /* bad descriptor */
  RG_E_TAKEN = -2,        /* another client owns this shader / register with a higher or equal priority */
  RG_E_FULL = -3,         /* a host table is full */
  RG_E_UNSUPPORTED = -4,  /* not implemented by this host version */
  RG_E_LATE = -5,         /* registration is closed (after Load) */
  RG_E_BLOB = -6,         /* a blob is not a DXBC container, or does not read what it is registered for */
  RG_E_FOREIGN = -7,      /* a handle another client made (handles work only in the module that made them) */
  RG_E_UNAVAILABLE = -8,  /* a host service is not there on this install (compile_hlsl: no dxcompiler.dll) */
  RG_E_COMPILE = -9       /* compile_hlsl: the compiler said no - the error text says why */
};

/* = the engine's own stage numbering in its descriptor tables (0 VS, 1 PS, 2 CS; RT uses CS).
 * RG_STAGE_GS (patches only, no leases): the blob is a geometry shader ADDED to every engine PSO whose PS has the
 * patch's hash - nothing is replaced. Its input must match the PSO's VS output and its output the PS input, or the
 * clone fails to build and the engine PSO stays (logged). */
enum rg_stage { RG_STAGE_VS = 0, RG_STAGE_PS = 1, RG_STAGE_CS = 2, RG_STAGE_GS = 3 };
enum rg_kind { RG_KIND_CBV = 0, RG_KIND_SRV = 1, RG_KIND_UAV = 2 };
/* RG_LOG_DEBUG: written only with [Diagnostics] VerboseLog (per-object detail: inventories, every clone / bake). */
enum rg_log_level { RG_LOG_INFO = 0, RG_LOG_WARN = 1, RG_LOG_ERROR = 2, RG_LOG_DEBUG = 3 };
/* The engine's own constant blocks the host captures (GpuApi::UpdateBuffer / SetComputeShaderConstsRaw at known call
 * sites) - a cbuffer can be fed from one (rg_host::cbuffer_feed). */
/* The first four entries of the host's catalog of engine constant blocks (engine_block_find, by the engine's name of
 * the writing function) - kept for clients of API v1, always captured. Prefer engine_block_find. */
enum rg_engine_block {
  RG_ENGINE_FOG_B6 = 0,          /* CRenderVolumetricFogManager::Update - the fog CS b6 (SVolFogConstants) */
  RG_ENGINE_CLOUD_BAKE_B6 = 1,   /* the cloud self-shadow bake 53c455b6's b6 */
  RG_ENGINE_CLOUD_WORLD_B6 = 2,  /* the world clouds 3dd31a42's b6 (VolumetricCludsState, 192 B) */
  RG_ENGINE_CB12 = 3             /* cb12, CRenderInterface::CalculateSharedConstants (2512 B; 1584 before 2.5) */
};
/* A state of a patch / lease, as stats report it. */
enum rg_state { RG_STATE_PENDING = 0, RG_STATE_OK = 1, RG_STATE_REFUSED = 2 };

typedef struct rg_blob {
  const void* bytes;
  size_t size;
} rg_blob;

/* compile_hlsl's input. `source` = the HLSL text (`path` then names it in errors and gives the include folder), or
 * NULL = read the file at `path` (UTF-8). defines: "NAME" or "NAME=VALUE". include_dir NULL = the file's folder. */
typedef struct rg_hlsl_desc {
  uint32_t struct_size; /* sizeof(rg_hlsl_desc) - fields are only ever appended */
  const char* source;
  const char* path;
  const char* entry;   /* e.g. "main" */
  const char* profile; /* e.g. "cs_6_0" */
  const char* const* defines;
  uint32_t define_count;
  const char* include_dir;
} rg_hlsl_desc;

/* ---- M1: a shader patch - our bytecode in place of one engine shader, live-switchable between variants ---- */
#define RG_MAX_VARIANTS 4u
typedef struct rg_patch_desc {
  const char* name;           /* for the log */
  uint32_t stage;             /* rg_stage: the stage whose bytecode is replaced */
  uint8_t hash[16];           /* the engine shader's DXIL HASH chunk */
  const rg_blob* variants;   /* 1..RG_MAX_VARIANTS blobs; a clone per variant is built when the engine makes a PSO.
                                 VS / PS: {NULL, 0} = the ENGINE's bytecode stays - a variant that only changes the
                                 pipeline state (rg_host::patch_state); such a variant can hold no lease */
  uint32_t variant_count;
  int32_t initial_variant;    /* -1 = vanilla until rg_host::patch_select */
  int32_t priority;           /* two clients on one shader: the higher one wins, ties go to the first registered */
} rg_patch_desc;

/* ---- M1 (2026-10-10): a variant's PIPELINE STATE beyond the bytecode (rg_host::patch_state), graphics only ----
 * A copy of the engine's own desc is edited at clone time, group by group: only the groups named in `set` change,
 * the rest stays the engine's. Composed patches (one VS + one PS + one GS on a PSO) apply theirs in stage order VS,
 * PS, GS - a later one that sets a group an earlier one set wins (logged). The engine still binds ITS render targets
 * and depth buffer: a format edit must match what it binds, or the draw is invalid - yours to know. */
#define RG_PSO_CULL 1u        /* cull_mode */
#define RG_PSO_FILL 2u        /* fill_mode */
#define RG_PSO_DEPTH_BIAS 4u  /* depth_bias, depth_bias_clamp, slope_scaled_depth_bias */
#define RG_PSO_DEPTH 8u       /* depth_enable, depth_write, depth_func */
#define RG_PSO_BLEND 16u      /* blend, for each render target in rt_mask (write masks untouched) */
#define RG_PSO_WRITE_MASK 32u /* write_mask[i], for each render target i in rt_mask */
#define RG_PSO_FORMATS 64u    /* num_render_targets, rtv_formats, dsv_format */
typedef struct rg_pso_blend {
  uint32_t enable;                    /* 0 / 1 */
  uint32_t src, dst, op;              /* D3D12_BLEND, D3D12_BLEND, D3D12_BLEND_OP */
  uint32_t src_alpha, dst_alpha, op_alpha;
} rg_pso_blend;
typedef struct rg_pso_state {
  uint32_t struct_size;               /* sizeof(rg_pso_state) - fields are only ever appended */
  uint32_t set;                       /* RG_PSO_* */
  uint32_t cull_mode;                 /* D3D12_CULL_MODE: 1 none, 2 front, 3 back */
  uint32_t fill_mode;                 /* D3D12_FILL_MODE: 2 wireframe, 3 solid */
  int32_t depth_bias;
  float depth_bias_clamp, slope_scaled_depth_bias;
  uint32_t depth_enable, depth_write; /* 0 / 1 */
  uint32_t depth_func;                /* D3D12_COMPARISON_FUNC (1..8) */
  uint32_t rt_mask;                   /* bit i = render target i, for RG_PSO_BLEND / RG_PSO_WRITE_MASK */
  rg_pso_blend blend;
  uint8_t write_mask[8];              /* D3D12_COLOR_WRITE_ENABLE bits per render target */
  uint32_t num_render_targets;        /* 0..8 */
  uint32_t rtv_formats[8];            /* DXGI_FORMAT */
  uint32_t dsv_format;
} rg_pso_state;

typedef struct rg_patch_stats {
  uint32_t state;         /* rg_state */
  int32_t variant;        /* the selected one, -1 = vanilla */
  uint32_t engine_psos;   /* engine PSOs created with this shader */
  uint32_t clones;        /* clones built (variants x engine PSOs) */
  uint32_t clone_failed;
  uint32_t last_hr;
  uint64_t engine_hits;   /* binds of an engine PSO carrying this shader */
  uint64_t swaps;         /* ... where a clone went in instead (a companion: its dispatches) */
  uint64_t out_of_scope;  /* M11: binds OUTSIDE the patch's node (patch_scope) - the engine's shader stayed */
} rg_patch_stats;

/* ---- M2: a buffer or texture of ours bound into a register the ENGINE's descriptor tables cover (0 root DWORDs) ----
 * A lease = (stage, kind, register) in space0, scoped to a set of patches and / or companions. Granted only if every
 * variant of every patch (and every companion's blob) reads exactly that register (checked at register time), the
 * vanilla shader does NOT read it (checked when the engine creates its first PSO - a failure REFUSES the patch /
 * companion: it stays vanilla / is never dispatched), and the engine's root-signature definition covers it (checked
 * at the first bind - a failure leaves the patch vanilla and the companion undispatched).
 * What is bound: a CBV lease takes a cbuffer (rg_host::cbuffer_create) or a CBV view; an SRV / UAV lease takes a view -
 * of a buffer the client owns (rg_host::view_create), or of a texture the client owns or the engine's render graph
 * holds by name (rg_host::view_create_texture). The view must be what every owner DECLARES at that register (checked
 * at register time, from the blob's PSV0 / RDAT): a raw view for a ByteAddressBuffer, a structured one for a
 * StructuredBuffer, a texture view of the declared dimension.
 * For a COMPANION the descriptor is staged at every dispatch of the engine's shader it accompanies (the vanilla shader
 * does not read the register, so it is inert there), and the companion is dispatched only if the descriptor sat in
 * the engine's table for that dispatch. A DRAW companion (stage VS / PS, since 0.5.2): the same per draw - staged at
 * every draw of the engine's shader of its stage, drawn only if staged; it needs a shader of its own.
 * Two CLIENTS' leases on one register of one engine shader (stage + hash) are refused: the second one gets RG_E_TAKEN
 * (only one descriptor can be staged there per draw). One client's own leases are not checked against each other.
 * For RT LIBRARIES (stage CS - DispatchRays binds the CS tables): staged at EVERY DispatchRays, whichever state object
 * it uses - an engine RT dispatch carries no shader identity the host could match, and a baked library reads the
 * register at every dispatch. So: every library the ENGINE creates is checked (its RDAT) and must not declare the
 * register - one that does refuses the lease (and the libraries not baked yet stay vanilla); a source that is not ready
 * stages a NULL descriptor (reads 0) instead of leaving whatever the engine's last compute dispatch put there.
 * Hence ONE RT lease per register in the process: a second one (any client) gets RG_E_TAKEN. Leases of shaders share a
 * register freely (staged per draw / dispatch of their own shaders). */
typedef struct rg_lease_desc {
  const char* name;
  uint32_t stage;               /* rg_stage */
  uint32_t kind;                /* rg_kind */
  uint32_t reg;                 /* the register, space0, as the engine's tables cover it (2.31, logged at the first
                                   bind as "native table: XS covers"): b0-b13, u0-u18; SRV t0-t126 for VS / PS,
                                   t0-t92 for CS (and RT) - outside it the owner never runs */
  const rg_handle* patches;   /* a patch / companion may hold several leases (different registers) */
  uint32_t patch_count;
  rg_handle cbuffer;           /* CBV: what is bound there */
  const rg_handle* companions; /* stage CS: rg_host::companion_register handles; stage VS / PS (0.5.2):
                                  rg_host::draw_companion_register handles of that stage */
  uint32_t companion_count;
  rg_handle view;              /* SRV / UAV (or a CBV view): what is bound there */
  const rg_handle* rtlibs;     /* rg_host::rtlib_register handles (stage CS) - see above */
  uint32_t rtlib_count;
} rg_lease_desc;

typedef struct rg_lease_stats {
  uint32_t state;           /* rg_state */
  uint32_t ready;           /* the host's descriptor heap exists (and, for a view, a resource was set) */
  uint32_t heap_kind;       /* 1 UPLOAD, 2 GPU_UPLOAD */
  uint32_t shader_refs;     /* engine ShaderRef ids learned for the lease's patches / companions */
  int32_t staging_index;    /* the register's index in the engine's staging array, -1 = not resolved yet */
  uint32_t pad;
  uint64_t stages;          /* our descriptor written into a context's staging slot */
  uint64_t restores;        /* the engine's descriptor given back */
  uint64_t lost;            /* too many contexts at once - not staged */
  uint64_t not_staged;      /* companion dispatches dropped: our descriptor was not in the engine's table */
  uint64_t null_stages;     /* RT: a NULL descriptor staged (the source was not ready) */
  uint64_t static_skips;    /* SRV: not staged - the engine's table for that register was a STATIC one at the time */
  uint32_t rt_checked;      /* RT: engine libraries checked against the register (none may declare it) */
  uint32_t rt_baked;        /* RT: owner libraries baked so far */
} rg_lease_stats;

/* M3: where a library went. A library WITH raygen variants is ADDED next to the engine's (exports: its variants); one
 * without is SWAPPED in place of the engine's (the highest priority on that engine library) - at bake time, no live
 * switch. Both edit only the creating thread's subobject list; the engine's own blob is never written. */
typedef struct rg_rtlib_stats {
  uint32_t state;    /* rg_state: OK once in a state object, REFUSED (a lease, a name, a higher-priority swap) */
  uint32_t swapped;  /* state objects built with it in place of the engine's library */
  uint32_t added;    /* ... with it next to the engine's library */
  uint32_t failed;   /* creations that failed with it - rebuilt vanilla */
} rg_rtlib_stats;

/* ---- M4: work on the engine's command list ----
 * fn runs on the recording thread with the engine's ID3D12GraphicsCommandList*. Return RG_PASS_TOUCHED_STATE when it
 * changed the root signature / PSO / heaps - the host then restores the engine's state (GpuApi::Hacks::RestoreState). */
#define RG_PASS_TOUCHED_STATE 1u
typedef uint32_t (*rg_pass_fn)(void* user, void* cmdlist);

/* ---- M4c: dispatch subscriptions, the device ---- */
#define RG_DISPATCH_INDIRECT 1u /* rg_dispatch_info.flags: an ExecuteIndirect - the group counts are on the GPU (0 here) */
typedef struct rg_dispatch_info {
  uint32_t gx, gy, gz; /* the engine's group counts; 0 for an indirect dispatch */
  uint32_t flags;      /* RG_DISPATCH_* */
} rg_dispatch_info;
typedef void (*rg_dispatch_fn)(void* user, const rg_dispatch_info* info);

/* ---- M4, the graphics wing (2026-10-10): draw subscriptions, draw companions, passes after a draw ----
 * rg_draw_info.kind: which GpuApi draw recorded it - the D3D12 call it made. */
enum rg_draw_kind {
  RG_DRAW_INSTANCED = 0,         /* DrawInstanced(count, instances, start, start_instance) */
  RG_DRAW_INDEXED = 1,           /* DrawIndexedInstanced(count, instances, start, base_vertex, start_instance) */
  RG_DRAW_INDIRECT = 2,          /* ExecuteIndirect of one draw - the counts are on the GPU (0 here) */
  RG_DRAW_INDEXED_INDIRECT = 3   /* ... of one indexed draw */
};
#define RG_DRAW_SYSTEM 1u /* rg_draw_info.flags: vertices the engine uploaded for this draw (GpuApi::DrawSystem*: the
                             visible sky's bottom layer, UI, debug primitives); start / base_vertex are 0 */
typedef struct rg_draw_info {
  uint32_t kind;  /* rg_draw_kind */
  uint32_t flags; /* RG_DRAW_* */
  uint32_t count, instances, start;  /* vertices / indices per instance, instances, the first vertex / index */
  int32_t base_vertex;               /* indexed */
  uint32_t start_instance;
} rg_draw_info;
typedef void (*rg_draw_fn)(void* user, const rg_draw_info* info);
typedef void (*rg_device_fn)(void* user, void* d3d12_device);

/* CVDC owner ranges: borrowed only during the callback. Raw pointers are join
 * keys, never persistent IDs. A complete OWNER map does not prove visibility.
 * first_instance is an absolute index including draw.start_instance. */
typedef struct rg_instance_owner {
  uint32_t first_instance, instance_count;
  rg_handle proxy;
  uint32_t status; /* 0=unknown, 1=live component-backed owner (skinned or static) */
  const void* entity;
  const void* component;
  uint64_t mesh_hash;
  uint64_t owner_generation; /* independent of the limited mesh-proxy registry */
  const void* proxy_address; /* callback join key only */
} rg_instance_owner;
enum rg_instance_map_flags {
  RG_IM_NO_BATCH = 1u, RG_IM_COUNT_MISMATCH = 2u, RG_IM_UNKNOWN_OWNER = 4u,
  RG_IM_VIEW_UNKNOWN = 8u, RG_IM_STALE = 16u, RG_IM_OVERFLOW = 32u,
  RG_IM_INDIRECT = 64u, RG_IM_READ_FAILURE = 128u,
  RG_IM_CAPTURE_ERROR = 256u, RG_IM_UNAVAILABLE = 512u
};
typedef struct rg_owned_draw {
  uint32_t struct_size, flags;
  uint64_t host_frame, draw_id, batch_generation, node_hash;
  uint32_t engine_frame, view; /* view UINT32_MAX = unavailable */
  rg_draw_info draw;
  uint32_t range_count, mapped_instances;
  const rg_instance_owner* ranges;
} rg_owned_draw;
typedef void (*rg_instance_owner_fn)(void* user, const rg_owned_draw* draw);

/* CVDC skinning API 3. Observed CPU skinning output, joined at batch append.
 * This does NOT certify the GPU palette version. Bones are named through the
 * verified CMesh source identity, freshness tokens and copied matrix content. Borrowed arrays
 * live only until the owner callback returns; never retain engine pointers. */
typedef struct rg_skinning_bone {
  uint64_t name_hash;
  uint32_t source_index, mesh_bone, palette_index;
  float model_position[3];
  float palette[12];
  float model_transform[12]; /* source QS: translation4, quaternion ijkr4, scale4 */
} rg_skinning_bone;
/* Skinning API 3: completed GPU evidence for a specific draw + CPU sequence.
 * No borrowed resources or addresses are exported. 1 means ALL palette bytes
 * and the actual instance transform match; unsupported/pending are never true. */
/* API 5: every attempted draw remains visible, including rejected attempts.
 * reason distinguishes the exact failed admission check; 0 means copy recorded. */
typedef enum rg_skinning_copy_reason {
  RG_SKIN_COPY_RECORDED=0,
  RG_SKIN_COPY_NO_CONTEXT=1,
  RG_SKIN_COPY_INVALID_COUNT=2,
  RG_SKIN_COPY_NOT_SINGLE_INSTANCE=3,
  RG_SKIN_COPY_NOT_INDEXED=4,
  RG_SKIN_COPY_NO_COMMAND_LIST=5,
  RG_SKIN_COPY_PSO_NOT_OBSERVED=6,
  RG_SKIN_COPY_VS_NOT_AUDITED=7,
  RG_SKIN_COPY_UNSUPPORTED_LAYOUT=8,
  RG_SKIN_COPY_UNKNOWN_ROOT_OR_HEAPS=9,
  RG_SKIN_COPY_UNVERIFIED_SUBMISSION=10,
  RG_SKIN_COPY_INSTANCE_VB_NOT_BOUND=11,
  RG_SKIN_COPY_NO_FRAME_DEFINITION=12,
  RG_SKIN_COPY_UNKNOWN_T10_TABLE=13,
  RG_SKIN_COPY_T10_BEFORE_TABLE_BASE=14,
  RG_SKIN_COPY_NO_DEVICE=15,
  RG_SKIN_COPY_T10_OUTSIDE_HEAP=16,
  RG_SKIN_COPY_STRIDE_NOT_64=17,
  RG_SKIN_COPY_INSTANCE_OUTSIDE_VB=18,
  RG_SKIN_COPY_INSTANCE_RESOURCE_UNKNOWN=19,
  RG_SKIN_COPY_INSTANCE_HEAP_UNKNOWN=20,
  RG_SKIN_COPY_INSTANCE_STATE_UNVERIFIED=21,
  RG_SKIN_COPY_PIPELINE_UNAVAILABLE=22,
  RG_SKIN_COPY_INITIALIZATION_FAILED=23,
  RG_SKIN_COPY_TRANSFORM_LAYOUT=24,
  RG_SKIN_COPY_NO_SKINNING_SEMANTIC=25,
  RG_SKIN_COPY_SKINNING_FORMAT=26,
  RG_SKIN_COPY_SKINNING_OFFSET=27,
  RG_SKIN_COPY_SKINNING_STREAM=28,
  RG_SKIN_COPY_SKINNING_STEP=29,
  RG_SKIN_COPY_SLOT_OUT_OF_RANGE=30,
  RG_SKIN_COPY_GPU_ALLOCATION_FAILED=31,
  RG_SKIN_COPY_READBACK_ALLOCATION_FAILED=32,
  RG_SKIN_COPY_READBACK_MAP_FAILED=33,
  RG_SKIN_COPY_WORLD_CHANGED=34,
  RG_SKIN_COPY_VS_HASH_UNAVAILABLE=35,
  RG_SKIN_COPY_GPU_BUDGET_EXHAUSTED=36,
  RG_SKIN_COPY_ALLOCATION_INFO_FAILED=37,
  RG_SKIN_COPY_READBACK_RESULT_MAP_FAILED=38,
} rg_skinning_copy_reason;
typedef struct rg_skinning_attempt {
  uint64_t draw_id;
  uint32_t status,reason,instance_slot,instance_stride;
  uint8_t vs_hash[16];
  /* API 9: world observation at THIS attempted draw, including failed copies. */
  uint32_t world_status,world_observation_status,world_update_path,world_binding_kind;
  uint32_t attachment_flags,attachment_flags_observed;
  uint64_t world_publication_sequence,world_consumption_sequence;
} rg_skinning_attempt;
typedef struct rg_skinning_gpu {
  uint32_t struct_size,status,matrix_count,different_words;
  uint32_t palette_offset,palette_stride,instance_world_matches,reserved;
  uint64_t frame,draw_id,sequence;
  double max_absolute_error;
  uint8_t vs_hash[16];
  /* API 4: exact content reconciliation, never a time-nearest candidate. */
  uint64_t resolved_sequence;
  uint32_t candidate_versions,matching_versions,append_different_words,reserved_versions;
  double append_max_absolute_error;
  /* Borrowed until watch cancellation, queried only after owner window stops.
   * draw_id is the ACTUAL evidence draw, not the original lookup draw. */
  const rg_skinning_attempt* attempts;
  uint32_t attempt_count,copy_reason;
} rg_skinning_gpu;

/* binding_reason is independent of later mapping/palette validation_stage. */
typedef enum rg_skin_binding_reason {
  RG_SKIN_BINDING_OK=0,
  RG_SKIN_UNSUPPORTED_CREATOR_OR_OVERRIDE=1,
  RG_SKIN_SOURCE_UNAVAILABLE=2,
  RG_SKIN_SOURCE_ASSET_MISMATCH=3,
  RG_SKIN_STALE_BINDING=4,
  RG_SKIN_SOURCE_ARRAYS_UNSUPPORTED=5,
  RG_SKIN_SOURCE_FINGERPRINT_MISMATCH=6,
  RG_SKIN_MATRIX_COPY_MISMATCH=7,
  RG_SKIN_SOURCE_CHANGED=8,
  RG_SKIN_SOURCE_BUDGET=9,
  RG_SKIN_ACTUAL_SOURCE_UNAVAILABLE=10
} rg_skin_binding_reason;
typedef struct rg_skinning_source {
  const void* component; const void* rig; /* pinned on game thread until watch ends and API 12 readers retire */
  uint64_t component_id,rig_path_hash;
} rg_skinning_source;
/* API 12: registration results are per source, with conflicting pointers excluded. */
typedef enum rg_skinning_registration {
  RG_SKIN_REG_UNAVAILABLE=0, RG_SKIN_REG_ACCEPTED=1, RG_SKIN_REG_INVALID=2,
  RG_SKIN_REG_CONFLICT=3, RG_SKIN_REG_DUPLICATE=4
} rg_skinning_registration;
typedef struct rg_skinning_watch_state {
  uint32_t struct_size, watching, gathering, readers;
  uint64_t watch_epoch;
  uint32_t overflow, error;
  /* API 13 suffix. Independent budgets and the reason recorded in this epoch. */
  uint64_t cpu_bytes, gpu_bytes, cpu_limit, gpu_limit;
  uint32_t overflow_reasons, reserved;
  /* API 14: resident palette allocations and their deferred retirement. */
  uint64_t gpu_retiring_bytes;
  uint64_t gpu_allocation_failures, readback_allocation_failures, readback_map_failures;
  uint64_t allocation_info_failures, pipeline_setup_failures;
  uint64_t first_gpu_failure_frame, first_gpu_failure_draw;
  uint32_t first_gpu_failure_reason;
  int32_t first_gpu_failure_hresult;
} rg_skinning_watch_state;
enum {
  RG_SKIN_OVERFLOW_CPU_BUDGET=1, RG_SKIN_OVERFLOW_GPU_BUDGET=2,
  RG_SKIN_OVERFLOW_ALLOCATION_OR_LIMIT=4
};
#define RG_SKINNING_CPU_BUDGET_BYTES (1024ull * 1024 * 1024)
#define RG_SKINNING_GPU_BUDGET_BYTES (256ull * 1024 * 1024)
/* Source world is independent of the per-mesh instance world. Status 1 requires
   native binding composition -> publication -> renderer consumption -> append.
   The existing GPU instance/palette proof is additionally required by clients. */
typedef struct rg_skinning_world {
  uint32_t status, observation_status; /* final result / original receipt reason */
  uint64_t publication_sequence, consumption_sequence, source_component_id, source_rig_path_hash;
  double source_world[12];
  int32_t source_position_fixed[3], local_position_fixed[3];
  float source_rotation[4], local_rotation[4];
  /* API 8: 1=recursive child, 2=root child, 3=scheduled binding,
     4/5=immediate binding, 6/7=outlined binding, 8=explicit world, 0=unknown.
     Binding kind: 1=verified direct layout, 2=slot, 3=unknown layout. */
  uint32_t update_path, binding_kind;
  /* API 9: lifecycle flags are observations, not an activity certificate.
     evidence_draw_id is set only when a GPU copy has actually been recorded. */
  uint32_t attachment_flags,attachment_flags_observed;
  uint64_t evidence_draw_id;
} rg_skinning_world;

/* Skinning API 11. The model-space input can contain more joints than this
 * draw's palette. A pose is exposed only for a resolved, unambiguous version;
 * only the separate rg_skinning_bone records were checked against GPU matrices. */
typedef enum rg_skinning_source_pose_status {
  RG_SKIN_POSE_NOT_RESOLVED=0, RG_SKIN_POSE_MATCHED=1,
  RG_SKIN_POSE_DISPATCH_UNSUPPORTED=2, RG_SKIN_POSE_LAYOUT_UNSUPPORTED=3,
  RG_SKIN_POSE_INPUT_CHANGED=4, RG_SKIN_POSE_AMBIGUOUS=5
} rg_skinning_source_pose_status;
typedef struct rg_skinning_pose_joint {
  uint64_t name_hash, parent_name_hash; /* 0 is a root, no borrowed engine data */
  float model_transform[12];
} rg_skinning_pose_joint;

typedef struct rg_skinning_sample {
  uint32_t struct_size, status; /* 1=copied; other values unavailable */
  uint64_t sequence, qpc, watch_epoch, component_id;
  uint32_t update_engine_frame, palette_count, bone_count, validation_stage;
  double world[12]; /* row-major affine 3x4, from the proxy at batch append */
  const rg_skinning_bone* bones;
  uint32_t binding_reason, binding_checks; /* 1=asset,2=tokens,4=hash,8=matrix bytes,16=stable */
  uint32_t source_matrix_count, binding_matrix_count;
  uint64_t source_component_id,source_rig_path_hash;
  uint32_t source_rig_matches_pin,source_variant;
  uint32_t pose_palette_consistent,reserved_pose;
  double pose_palette_max_error;
  rg_skinning_world skeleton_world;
  uint32_t source_pose_status, source_pose_count;
  const rg_skinning_pose_joint* source_pose; /* same lifetime as resolved bones */
} rg_skinning_sample;

/* ---- 2026-10-26: the A/B profile ([Diagnostics] ABProfile, Game.RG_AB) ---- */
/* A client's switch: the runner sets it OFF (A) and ON (B) from its own thread - apply live, do not persist. */
typedef void (*rg_ab_set_fn)(void* user, uint32_t on);
typedef uint32_t (*rg_ab_get_fn)(void* user);  /* 1 = on now (restored at the end of a run) */

/* ---- 2026-10-31: the engine's mesh render proxies (docs/plan-mesh-proxy.md) ----
 * A proxy = one mesh as one component (of one entity) puts it into the scene. Its chunks carry a render mask
 * (EMeshChunkFlags, the mesh's renderChunkInfos[].renderMask, a copy PER PROXY): a pass collects a chunk only when the
 * mask has the bit it asks for. */
#define RG_MCF_RENDER_IN_SCENE 1u   /* every scene pass (G-buffer, hair, forward, ...) */
#define RG_MCF_RENDER_IN_SHADOWS 2u /* the shadow passes */
/* Not an engine bit: the whole proxy (any chunk in chunk_bits) out of the RAY-TRACED scene - its TLAS instance mask is
 * 0 from the engine's next instance update (every frame), so no ray (RT / PT shadows, reflections, GI) hits it. Per
 * proxy, not per chunk: the instance holds every chunk of its LOD. */
#define RG_MCF_OUT_OF_BVH 0x80000000u
/* mesh_proxy_subscribe_flags (2026-11-03): what a subscription needs beyond the CREATED / DESTROYED events.
 * RG_MPF_NEEDS_BVH: the TLAS instance descs of its proxies (RG_MCF_OUT_OF_BVH, mesh_proxy_bvh_swap, mesh_proxy_bvh_desc,
 * and rg_hit_records.engine_high, which is measured there). The host edits every instance desc of the scene each frame
 * (~78k calls) to serve those, so a client that only hides chunks leaves the hook off with mesh_proxy_subscribe (the
 * older call = no flags): its RG_MCF_OUT_OF_BVH hides then apply to nothing and answer RG_E_UNAVAILABLE. */
#define RG_MPF_NEEDS_BVH 1u
enum rg_mesh_proxy_event { RG_MESH_PROXY_CREATED = 0, RG_MESH_PROXY_DESTROYED = 1 };
typedef struct rg_mesh_proxy_info {
  uint32_t struct_size;  /* sizeof(rg_mesh_proxy_info) - fields are only ever appended */
  rg_handle proxy;       /* valid from CREATED until DESTROYED */
  uint64_t mesh_hash;    /* FNV-1a 64 of the .mesh path (the component's `mesh`) */
  const void* component; /* the entity component that set the proxy up (an entSkinnedMeshComponent / entMeshComponent) */
  const void* entity;    /* that component's owner entity, NULL = none - whose proxy it is */
  uint32_t chunk_count;  /* entries of the proxy's chunk table (every LOD) - the size mesh_proxy_chunks wants */
  uint32_t skinned;      /* 1 = set up by a skinned mesh component (or a garment) */
} rg_mesh_proxy_info;
/* CREATED: on the thread that made the proxy (a job thread too), the proxy built, before its first frame.
 * DESTROYED: before the engine frees it - the handle is already dead (calls on it answer RG_E_ARG). */
typedef void (*rg_mesh_proxy_fn)(void* user, uint32_t event, const rg_mesh_proxy_info* info);
typedef struct rg_mesh_chunk_info {
  uint32_t chunk;       /* the mesh chunk index (renderChunkInfos[], every LOD's own) - its bit in chunk_bits */
  uint32_t lod;
  uint32_t render_mask; /* EMeshChunkFlags as the ENGINE has it for this proxy (without any client's hide) */
  uint32_t pad;
  uint64_t material;    /* the chunk material's name - its template's short name as a CName: "hair",
                           "mesh_decal_gradientmap_recolor" (FNV-1a 64 of the name) */
} rg_mesh_chunk_info;
typedef struct rg_mesh_proxy_frame {
  uint32_t struct_size;       /* the caller sets sizeof(rg_mesh_proxy_frame) */
  uint32_t frame;             /* the engine's render frame counter now */
  uint32_t collected_frame;   /* the render frame of the proxy's last SCENE collection (0 = never) */
  uint32_t collected_views;   /* in that frame, a bit per collection it was in (the engine's collection index & 31) -
                                 a proxy whose scene chunks a client hid is still collected */
  uint32_t local_to_world[12]; /* the proxy's LocalToWorld as the engine copies it into the instance buffer:
                                  3 float4 columns, .w = the translation as int32, 2^-17 m */
} rg_mesh_proxy_frame;
/* struct_size of the 2026-10-31 layout (everything above without local_to_world): mesh_proxy_frame accepts it and
 * writes no transform - a caller built before the field was appended keeps working. */
#define RG_MESH_PROXY_FRAME_V1 16u

/* buffer_create flags */
#define RG_BUFFER_UAV 1u  /* D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS */
/* vram_stats (2026-10-31). The DXGI figures are the PROCESS's (IDXGIAdapter3::QueryVideoMemoryInfo of the engine's
 * adapter), 0 when DXGI did not answer; the buffer figures are buffer_create's. */
typedef struct rg_vram_stats {
  uint32_t struct_size;            /* the caller sets sizeof(rg_vram_stats) */
  uint32_t buffers;                /* buffer_create buffers alive, all clients */
  uint64_t local_budget, local_usage;        /* DXGI_MEMORY_SEGMENT_GROUP_LOCAL (VRAM) */
  uint64_t nonlocal_budget, nonlocal_usage;  /* ... NON_LOCAL (system memory the GPU reads) */
  uint64_t bytes;                  /* buffer_create buffers alive, all clients */
  uint64_t own_bytes;              /* ... of the calling client's module */
  uint32_t own_buffers;
  uint32_t uploads_pending;        /* copies not submitted yet (the next frames') */
  uint64_t upload_pending_bytes;
  uint32_t retire_pending;         /* resources waiting for their fence (retire + the copies' staging), a BLAS held for a
                                      live swap's mesh_proxy_bvh_retire included */
  uint32_t pad;
  uint64_t frame;                  /* the host's frame (one per graph execution) */
  uint64_t fence_completed;        /* the host's fence on the direct queue: the last frame the GPU finished */
} rg_vram_stats;

typedef struct rg_host_stats {
  uint32_t pso_hooks;          /* 1 = the PSO hooks are attached */
  uint32_t mapped;             /* engine PSOs mapped to clones / companions */
  uint64_t compute_creates, graphics_creates, creates_unhashed;
  uint64_t compute_binds, compute_bind_cycles;    /* our code inside ComputePSO::CreatePSO (rdtsc, per 256 calls) */
  uint64_t graphics_binds, graphics_bind_cycles;
} rg_host_stats;

/* ---- M5: engine RenderFlow resources by name (docs/internals.md) ---- */
typedef struct rg_flow_stats {
  uint32_t attached;     /* 1 = the node-context hook is live */
  uint32_t last_id;      /* the GpuApi texture id of the last hit */
  uint64_t hits;         /* resolved to a live texture */
  uint64_t misses;       /* asked inside a node, but the name did not resolve (not alive at this point) */
  uint64_t outside;      /* asked outside a node's Process, or in the declaration pass */
  uint64_t id_changes;   /* the resolved id differed from the previous hit (a transient: once per frame) */
} rg_flow_stats;

/* ---- M6: a node of ours in the engine's render graph (docs/internals.md) ---- */
typedef struct rg_node_info {
  uint32_t declare;  /* always 0: fn runs only in the real pass; the host declares the node's resources itself */
  uint32_t view;     /* the node context's view index */
  void* cmdlist;     /* ID3D12GraphicsCommandList* of the group the node records into */
} rg_node_info;
/* Return RG_PASS_TOUCHED_STATE when fn changed root signature / PSO / heaps - the host restores the engine's state. */
typedef uint32_t (*rg_node_fn)(void* user, const rg_node_info* info);
typedef struct rg_node_stats {
  uint32_t attached;          /* 1 = the graph-builder hook is live */
  uint32_t inserted;          /* times the node went into a built graph (once per graph build) */
  uint32_t skipped_toplevel;  /* the anchor was a top-level node - not inserted */
  uint32_t pad;
  uint64_t executes, declares, no_cmdlist, restores;
  uint64_t requests;          /* RenderFlow requests the host issued for the node, both passes */
} rg_node_stats;
/* node_use access bits (the engine's RTUseBegin mask) */
#define RG_FLOW_READ 1u
#define RG_FLOW_WRITE 2u
#define RG_FLOW_KEEP 4u /* the contents are kept: without it a transient's first use is discarded by the engine */
/* ---- M8: an ENGINE node's Execute, wrapped (docs/internals.md "Wrapping an engine node") ---- */
typedef struct rg_wrap_stats {
  uint32_t attached;  /* 1 = the graph-builder hook is live */
  uint32_t wrapped;   /* 1 = the target's class vtable carries the host's Execute */
  uint32_t shared;    /* 1 = that vtable is shared by several names (a command-list GROUP): matched by name per call */
  uint32_t pad;
  uint64_t executes;  /* real runs of the target (before / after called) */
  uint64_t declares;  /* declaration runs (the original only) */
  uint64_t no_cmdlist, restores;
  uint64_t jobs;      /* real runs where the node uses the job builder: its jobs record AFTER `after` */
  uint64_t rebinds;   /* `after` found no list bound (a group unbinds it) - the host bound the node's flow-thread list */
} rg_wrap_stats;

/* ---- M12: RT raygen variants ---- */
typedef struct rg_rt_variant_stats {
  uint64_t swapped;      /* DispatchRays that ran the variant */
  uint64_t out_of_scope; /* ... of the raygen, in a state object carrying the library, outside the node (vanilla ran) */
  uint64_t off;          /* ... while switched off (vanilla ran) */
  uint64_t missing;      /* the state object has no such export (not baked with the library?) - vanilla ran */
  uint32_t on;
  uint32_t pad;
} rg_rt_variant_stats;

/* ---- 2026-11-01: a client's HIT GROUP in the engine's hit-group COLLECTIONS ----
 * The engine keeps its closest-hit / any-hit shaders in a few COLLECTIONS (state objects every RT pipeline links), one
 * per ray payload format. A client's hit group goes into every collection whose payload has payload_bytes: its library
 * (only the named exports, renamed per collection) and a TRIANGLES hit group after the engine's; the collection's
 * shader config and global / local root signatures apply to it by default. So the client's shaders declare the ENGINE's
 * registers - the local ones (cb0 space200: 4 u32; t0 / t1 space200: raw buffers at the record's two addresses) and
 * any global ones the engine's hit shaders use (t3 HairProfilesGradients, t12 materialParamBuffer, cb6 ...) - and the
 * payload of that format. */
#define RG_HIT_GROUP_LSS 1u /* rg_rt_hit_group_desc.flags: the group's geometry is NVAPI linear swept spheres - the
                               host asks the driver for LSS support in every RT pipeline the engine creates
                               (rg_rt_hit_group_stats.lss: whether it took) */
typedef struct rg_rt_hit_group_desc {
  uint32_t struct_size;    /* sizeof(rg_rt_hit_group_desc) */
  uint32_t payload_bytes;  /* the target: every engine collection whose ray payload is this many bytes */
  uint32_t flags;          /* RG_HIT_GROUP_* */
  uint32_t pad;
  const char* closest_hit; /* an export of `library` (the unmangled function name), NULL = none */
  const char* any_hit;     /* NULL = none */
  rg_blob library;         /* a DXIL library (lib_6_3 or later); only the two exports above are taken */
} rg_rt_hit_group_desc;
typedef struct rg_rt_hit_group_stats {
  uint32_t state;        /* rg_state: OK once in a collection, REFUSED */
  uint32_t collections;  /* collection creations with it */
  uint32_t failed;       /* collection creations that failed with it - rebuilt vanilla (without it) */
  uint32_t pipelines;    /* RT pipeline creations that link a collection with it (its identifier read there) */
  uint32_t identifiers;  /* engine hit-group identifiers mapped to one of ours (rt_hit_group_identifier) */
  uint32_t mismatches;   /* an engine identifier seen with two different identifiers of ours - should stay 0 */
  uint32_t lss;          /* 1 = the driver took LSS support for the engine's RT pipelines (any RG_HIT_GROUP_LSS) */
  uint32_t uncovered;    /* 2026-11-03: RT pipeline creations that link a collection with payload_bytes WITHOUT the
                            group (it was not added there, or was rebuilt out) - a ray of such a pipeline that hits a
                            record with the group's identifier runs no shader of it; should stay 0 */
} rg_rt_hit_group_stats;
/* rt_hit_group_pairs: one mapped pair - an ENGINE hit group's identifier and the client group's from the same
 * collection. */
typedef struct rg_rt_hit_group_pair {
  uint8_t engine[32];
  uint8_t ours[32];
} rg_rt_hit_group_pair;

/* ---- 2026-11-03: a client's own RECORDS in the engine's HIT TABLES (rt_hit_records) ----
 * The engine keeps the records its hit shaders read in three tables of 64-byte entries (the buffers bound at a hit
 * group's t0 / t1 space200), indexed by an instance's InstanceContributionToHitGroupIndex + the ray's own
 * RayContributionToHitGroupIndex (0..2). A client that shades its own geometry writes records of its own there and
 * points a swapped instance's contribution at them - and until 2026-11-03 every such client picked the indices ITSELF
 * (`199999 - 2i` in the first one), so two RT clients in one game overwrite each other with no word. This entry hands
 * the indices out: from the TOP of the tables downwards, one range per call, never twice, and remembers whose each range
 * is - `mesh_proxy_bvh_swap` refuses a contribution inside ANOTHER client's range (RG_E_TAKEN).
 * `capacity`: how many records the tables have (game 2.5: 200001), which the CALLER read off the engine (GetDimensions
 * of the table buffers it is bound to, in its own shader) - the host never reads the engine's tables and does not guess
 * them; a call naming another capacity than the first one is refused. */
typedef struct rg_hit_records {
  uint32_t struct_size;  /* the caller sets sizeof(rg_hit_records) */
  uint32_t base;         /* the range's FIRST record index; the last is base + count - 1 */
  uint32_t count;        /* records in the range, as asked */
  uint32_t engine_high;  /* the highest contribution the ENGINE's own instance descs carried (0 = not looked: the
                            instance desc hook is not attached) - a client's records belong above it */
  uint32_t frame;        /* the render frame engine_high was read in (0 = never) */
  uint32_t pad;
} rg_hit_records;

/* ---- 2026-11-01: a proxy's TLAS INSTANCE with the client's geometry (mesh_proxy_bvh_swap) ----
 * The engine writes every instance desc of the scene on the CPU, every frame (D3D12_RAYTRACING_INSTANCE_DESC). A swap
 * edits the proxy's desc after the engine wrote it: its BLAS, its hit-group contribution (the first record of the
 * hit tables a ray that hits it runs), its instance flags, optionally its InstanceMask. Transform and InstanceID stay
 * the engine's - so the client's BLAS is in the proxy's own object space (rg_bvh_desc.transform says which that is). */
typedef struct rg_bvh_swap {
  uint32_t struct_size;   /* sizeof(rg_bvh_swap) */
  uint32_t contribution;  /* InstanceContributionToHitGroupIndex (24 bits) */
  uint32_t flags_set;     /* D3D12_RAYTRACING_INSTANCE_FLAGS to set (8 bits; 4 = FORCE_OPAQUE) ... */
  uint32_t flags_clear;   /* ... and to clear (8 = FORCE_NON_OPAQUE) */
  uint64_t blas;          /* the BLAS GPU address (a client's, in its RAYTRACING_ACCELERATION_STRUCTURE state) */
  uint32_t mask;          /* 2026-11-01: 0 = the engine's InstanceMask; RG_BVH_MASK | m = InstanceMask m (0..0xff) */
  uint32_t reserved;
} rg_bvh_swap;
#define RG_BVH_MASK 0x100u
/* mesh_proxy_bvh_desc: the proxy's instance desc as the ENGINE last wrote it (before any swap or hide). */
typedef struct rg_bvh_desc {
  uint32_t struct_size;   /* the caller sets sizeof(rg_bvh_desc) */
  uint32_t frame;         /* the render frame it was written in (0 = never seen since asked) */
  uint32_t instance_id;   /* 24 bits */
  uint32_t mask;          /* InstanceMask */
  uint32_t contribution;  /* InstanceContributionToHitGroupIndex */
  uint32_t flags;         /* D3D12_RAYTRACING_INSTANCE_FLAGS */
  float transform[12];    /* 3x4, row-major, as the desc has it */
  uint64_t blas;
  uint64_t swapped;       /* descs written with a swap of this proxy so far */
  uint32_t applied_mask;  /* 2026-11-03: the InstanceMask the host WRITES into the running desc - `mask` above after a
                             swap's RG_BVH_MASK override, and 0 while the proxy is OUT OF THE BVH
                             (RG_MCF_OUT_OF_BVH, which a live swap's own mask overrides). `mask` stays the ENGINE's, as
                             it always was: a client that swaps needs the engine's to keep it. The OBSERVABLE of both
                             mechanisms without a GPU readback. */
  uint32_t applied_flags; /* 2026-11-03: the D3D12_RAYTRACING_INSTANCE_FLAGS the host WRITES into the running desc -
                             `flags` above with a live swap's flags_set / flags_clear applied (2.5's own 0x02 |
                             FORCE_OPAQUE, say), and the ENGINE's while no swap is on (out of the BVH the flags stay:
                             only the mask is zeroed). `flags` stays the ENGINE's, as `mask` does. It was `pad`, so the
                             layout is unchanged and no client's offsets move (BvhSwapTest reads it). */
} rg_bvh_desc;
/* struct_size of the 2026-11-01 layout (everything above without `swapped`): mesh_proxy_bvh_desc accepts it and writes
 * up to what the caller's size holds, so appending a field never breaks an older client. */
#define RG_BVH_DESC_V1 80u
/* ---- M9: an ENGINE node's work, removed (docs/internals.md "Removing an engine node") ---- */
typedef struct rg_remove_stats {
  uint32_t attached;  /* 1 = the graph-builder hook is live */
  uint32_t wrapped;   /* 1 = the target's class vtable carries the host's Execute */
  uint32_t on;        /* the switch as last set */
  uint32_t pad;
  uint64_t removed;   /* real runs replaced by the replay of the node's declared requests */
  uint64_t ran;       /* real runs of the original (switch off when the frame was declared) */
  uint64_t replayed;  /* RenderFlow requests replayed */
  uint64_t overflows; /* the declaration run issued more requests than the host records - the original ran */
  uint64_t refused;   /* calls on a group or a job-builder node - never removed, the original ran */
} rg_remove_stats;
/* node_alloc: our own transient. The engine's desc, as far as it is decoded (docs/internals.md "Requests"). */
typedef struct rg_flow_desc {
  uint32_t width, height;
  uint8_t engine_format; /* the engine's texture format, NOT DXGI: 5 = R8G8B8A8_UNORM (t64's) */
  uint8_t engine_flags;  /* t64's = 0x39 (render target + UAV) */
  uint8_t pad[2];
} rg_flow_desc;

/* ---- M2 (2026-10-10): a TEXTURE view as a lease's source (rg_host::view_create_texture) ----
 * The dimension = the DXIL ResourceKind the shader declares (Texture2D -> RG_TEX_2D, RWTexture3D -> RG_TEX_3D ...):
 * lease_register refuses an owner whose declaration of the register is another kind. UAV: 1D, 1D_ARRAY, 2D, 2D_ARRAY,
 * 3D only. */
enum rg_tex_dim {
  RG_TEX_1D = 1,
  RG_TEX_2D = 2,
  RG_TEX_2DMS = 3,
  RG_TEX_3D = 4,
  RG_TEX_CUBE = 5,
  RG_TEX_1D_ARRAY = 6,
  RG_TEX_2D_ARRAY = 7,
  RG_TEX_2DMS_ARRAY = 8,
  RG_TEX_CUBE_ARRAY = 9
};
typedef struct rg_texture_view_desc {
  uint32_t dimension;   /* rg_tex_dim */
  uint32_t format;      /* DXGI_FORMAT of the view; 0 = the resource's own (which then must not be TYPELESS) */
  uint32_t mip;         /* SRV: the most detailed mip; UAV: the mip slice */
  uint32_t mip_count;   /* SRV: 0 = every mip from `mip` on; UAV: unused */
  uint32_t first_slice; /* arrays: the first slice (a cube array: the first 2D face); 3D UAV: the first W slice */
  uint32_t slice_count; /* 0 = every slice from first_slice on (a cube array: whole cubes) */
  uint32_t plane;       /* 2D / 2D_ARRAY: the plane slice */
  rg_handle flow;       /* 0 = a texture the client owns (view_set_resource); > 0 = an ENGINE RenderFlow texture
                           (flow_register handle), resolved at every stage - see view_create_texture */
} rg_texture_view_desc;

/* ---- M10: shader-visible descriptors from the ENGINE's per-frame ring (docs/internals.md "Descriptors") ---- */
typedef struct rg_descriptors {
  uint64_t cpu;       /* D3D12_CPU_DESCRIPTOR_HANDLE.ptr of the first: write views here (CreateShaderResourceView ...) */
  uint64_t gpu;       /* D3D12_GPU_DESCRIPTOR_HANDLE.ptr of the first: SetGraphics/ComputeRootDescriptorTable */
  uint32_t increment; /* bytes between two descriptors */
  uint32_t count;
} rg_descriptors;

/* CVDC mask API 6: reusable D32S8 scratch + bounded sparse pixel lists, borrowed resources until mask_cancel.
 * Skip records identify shader/mesh, not an inferred material template name. */
typedef struct rg_mask_target { const void* entity; uint32_t label; } rg_mask_target;
typedef struct rg_mask_pso_state {
  uint32_t depth_enabled, depth_func, stencil_enabled, stencil_front_func, stencil_back_func;
  uint32_t sample_count, sample_mask, alpha_to_coverage, fill_mode, forced_samples, conservative_raster;
  int32_t depth_bias; float slope_bias;
  uint32_t blend_enabled, logic_op_enabled;
} rg_mask_pso_state;
typedef struct rg_mask_skip {
  uint64_t draw_id, mesh_hash;
  uint8_t ps_hash[16], vs_hash[16];
  uint32_t reason, instances, npc_label;
  rg_mask_pso_state state;
} rg_mask_skip;
enum rg_mask_reason {
  RG_MASK_UNKNOWN_PSO=1, RG_MASK_UNKNOWN_SHADER, RG_MASK_UAV_WRITES,
  RG_MASK_STATE, RG_MASK_GEOMETRY, RG_MASK_PSO_FAILURE, RG_MASK_BUDGET,
  RG_MASK_BINDINGS, RG_MASK_OWNER_FLAGS, RG_MASK_QUERY, RG_MASK_PASS_OUTSIDE_SNAPSHOT,
  RG_MASK_EARLY_DEPTH, RG_MASK_BLEND, RG_MASK_STENCIL_DESCRIPTOR, RG_MASK_STENCIL_STATE,
  RG_MASK_PREDICATION, RG_MASK_SHADER_BYTECODE, RG_MASK_REASON_COUNT
};
enum rg_mask_shader_qualification {
  RG_MASK_SHADER_LEGACY=1, RG_MASK_SHADER_OBSERVED_PAIR, RG_MASK_SHADER_CACHE_PAIR, RG_MASK_SHADER_OPAQUE_WAVE_CLASS, RG_MASK_SHADER_DEPTH_CLASS,
  RG_MASK_SHADER_DEPTH_VS_ONLY, RG_MASK_SHADER_HAIR_SOLID_CLASS, RG_MASK_SHADER_OPAQUE_SOLID_CLASS
};
enum { RG_MASK_DRAW_DIAGNOSTIC_CAPACITY = 4096 };
/* Recorded draw + sparse merge in the validated graph, not pixel attribution.
 * The ranges are limited to owned draws considered for this capture's mask. */
typedef struct rg_mask_replay {
  rg_mask_skip draw; /* reason is zero */
  uint32_t first_instance, shader_qualification, pixel_shader_features, stencil_copied;
} rg_mask_replay;
typedef struct rg_mask_draw_diagnostics {
  uint32_t struct_size, replays_count, replays_truncated, reserved;
  uint64_t omissions_by_reason[RG_MASK_REASON_COUNT]; /* index 0: unmapped reason */
} rg_mask_draw_diagnostics;
typedef struct rg_mask_info {
  uint32_t struct_size, status; /* 0 idle, 1 armed, 2 recording, 3 GPU snapshot recorded, 4 failed */
  uint64_t frame, replayed_ranges, skipped_ranges;
  uint32_t width, height, skips_count, skips_truncated;
  void* labels; /* ID3D12Resource R32_UINT, COPY_SOURCE; UINT_MAX = ambiguous, caller exports 0 */
  uint32_t target_count;
  uint64_t working_depth_bytes, sparse_pool_bytes, gpu_resource_bytes;
  uint32_t sparse_entry_capacity;
  void* sparse_status; /* 16-byte GPU buffer in COPY_SOURCE: uint32 allocation attempts, flags, reserved[2]. */
  uint64_t merge_dispatches;
  uint32_t scene_copy_recorded;
  uint64_t graph_signature;
  uint32_t graph_validated, clear_recorded, allowed_nodes, copy_recorded;
  uint64_t original_ps_ranges, no_ps_ranges, discard_ranges, shader_depth_ranges;
  uint64_t stencil_copied_ranges;
} rg_mask_info;
/* Independent qualified material replay with the observed original VRS, never the original MRT tag.
 * Resource is borrowed from the mask attempt until cancellation/retirement. */
#define RG_MASK_MATERIAL_RECOVERY_VERSION 2u
enum { RG_MATERIAL_RECOVERY_NOT_REQUESTED, RG_MATERIAL_RECOVERY_RECORDED,
       RG_MATERIAL_RECOVERY_DSV_MISMATCH, RG_MATERIAL_RECOVERY_NO_DRAWS, RG_MATERIAL_RECOVERY_UNAVAILABLE };
typedef struct rg_mask_material_recovery_info {
  uint32_t struct_size,version,status,width,height,reserved;
  uint64_t frame,draw_dsv_id,scene_dsv_id,recorded_ranges,unknown_rate_ranges,unsafe_binding_ranges;
  void* labels;
} rg_mask_material_recovery_info;

/* Independent exact-depth evidence from the original-rate, nonempty-PS
 * DepthPrepass replay. Never a certificate of a material colour write. */
#define RG_MASK_DEPTH_OWNER_REPLAY_VERSION 1u
enum { RG_DEPTH_OWNER_REPLAY_NOT_REQUESTED, RG_DEPTH_OWNER_REPLAY_RECORDED,
       RG_DEPTH_OWNER_REPLAY_DSV_MISMATCH, RG_DEPTH_OWNER_REPLAY_NO_DRAWS, RG_DEPTH_OWNER_REPLAY_UNAVAILABLE };
typedef struct rg_mask_depth_owner_replay_info {
  uint32_t struct_size,version,status,width,height,reserved;
  uint64_t frame,draw_dsv_id,scene_dsv_id,recorded_ranges,unknown_rate_ranges,unsafe_binding_ranges;
  void* labels;
} rg_mask_depth_owner_replay_info;

/* CVDC camera API 1. Owned POD snapshots, no engine or GPU pointers.
 * status: 0=no audited draw, 1=recorded, 2=completed; failure_reason remains
 * nonzero for unavailable bindings. A completed copy is NOT matrix validation.
 * camera_vs contains b1 rows 0..39; audited current projection uses rows
 * 28..31 and current integer origin row38 (not previous origin row37). */
typedef struct rg_camera_evidence {
  uint32_t struct_size, status, failure_reason, view;
  uint64_t frame, draw_id, cpu_write;
  uint32_t cpu_buffer_ref, bytes;
  float viewport[6];
  uint8_t vs_hash[16];
  float cb12[628], camera_vs[160];
} rg_camera_evidence;
enum rg_streamline_token_status {
  RG_SL_TOKEN_NOT_OBSERVED=0, RG_SL_TOKEN_VERIFIED=1, RG_SL_TOKEN_FACTORY_FAILED=2,
  RG_SL_TOKEN_INDEX_UNAVAILABLE=3, RG_SL_TOKEN_OVERLAP=4, RG_SL_TOKEN_REUSED=5,
  RG_SL_TOKEN_POINTER_MISMATCH=6, RG_SL_TOKEN_WINDOW_CHANGED=7, RG_SL_TOKEN_TRACKING_LIMIT=8
};
enum rg_streamline_evaluation_reason {
  RG_SL_EVAL_NOT_OBSERVED=0, RG_SL_EVAL_VERIFIED=1, RG_SL_EVAL_MULTIPLE=2,
  RG_SL_EVAL_CONSTANTS_UNAVAILABLE=3, RG_SL_EVAL_VIEWPORT_UNVERIFIED=4,
  RG_SL_EVAL_VIEWPORT_MISMATCH=5, RG_SL_EVAL_SET_TOKEN_UNVERIFIED=6,
  RG_SL_EVAL_TOKEN_UNVERIFIED=7, RG_SL_EVAL_FRAME_INDEX_MISMATCH=8,
  RG_SL_EVAL_TAGS_UNAVAILABLE=9, RG_SL_EVAL_ORIGINAL_FAILED=10,
  RG_SL_EVAL_OBSERVATION_CHANGED=11, RG_SL_EVAL_COMMAND_LIST_MISMATCH=12,
  RG_SL_EVAL_PENDING=13, RG_SL_EVAL_MUTATION_IN_FLIGHT=14,
  RG_SL_EVAL_MUTATION_CONFLICT=15, RG_SL_EVAL_MUTATED_DURING=16
};
typedef struct rg_camera_streamline {
  uint32_t struct_size, status, view, version;
  uint64_t frame, calls, node_hash, evaluate_node_hash;
  uint32_t viewport_id, evaluation_verified, evaluated_feature, depth_inverted, reset, orthographic;
  uint32_t resource_identity_matches, resource_known_mask, resource_match_mask, evaluation_list_matches, resource_extent[3][4];
  float projection[16], inverse_projection[16], jitter[2], position[3];
  float up[3], right[3], forward[3], near_far_fov_aspect[4];
  /* Camera API 11: explicit frame indices from successful observed factory
   * calls. The old prefix is unchanged. No token addresses are published. */
  uint32_t evaluation_reason, evaluation_attempts;
  uint32_t set_token_status, evaluate_token_status;
  uint32_t set_frame_index, evaluate_frame_index, token_pointer_matches;
  int32_t evaluation_result;
} rg_camera_streamline;

enum rg_depth_audit_reason {
  RG_DEPTH_AUDIT_OK=0,
  RG_DEPTH_AUDIT_NO_PRODUCER=100,
  RG_DEPTH_AUDIT_AMBIGUOUS_PRODUCER=101,
  RG_DEPTH_AUDIT_UNVERIFIED_NODE=102,
  RG_DEPTH_AUDIT_UNSUPPORTED_DRAW=103,
  RG_DEPTH_AUDIT_UNVERIFIED_PSO=104,
  RG_DEPTH_AUDIT_UNVERIFIED_LIST_CONTEXT=105,
  RG_DEPTH_AUDIT_UNSAFE_DYNAMIC_STATE=106,
  RG_DEPTH_AUDIT_NO_ROOT_DEFINITION=107,
  RG_DEPTH_AUDIT_UNKNOWN_DESCRIPTOR_TABLE=108,
  RG_DEPTH_AUDIT_UNKNOWN_TEXTURE_DESCRIPTOR=109,
  RG_DEPTH_AUDIT_UNSUPPORTED_VIEW=110,
  RG_DEPTH_AUDIT_UNSUPPORTED_EXTENT=111,
  RG_DEPTH_AUDIT_UNVERIFIED_RESOURCE_STATE=112,
  RG_DEPTH_AUDIT_SETUP_FAILED=113,
  RG_DEPTH_AUDIT_CPU_FAILURE=119,
  RG_DEPTH_AUDIT_TRACKER_OVERFLOW=120,
  RG_DEPTH_AUDIT_INPUT_MAP_FAILED=121,
  RG_DEPTH_AUDIT_OUTPUT_MAP_FAILED=122,
  RG_DEPTH_AUDIT_REPLAY_MAP_FAILED=123,
  RG_DEPTH_AUDIT_INPUT_MARKER_FAILED=125,
  RG_DEPTH_AUDIT_OUTPUT_MARKER_FAILED=126,
  RG_DEPTH_AUDIT_REPLAY_MARKER_FAILED=127,
  RG_DEPTH_AUDIT_CONSTANTS_MAP_FAILED=128,
  RG_DEPTH_AUDIT_CONSTANTS_MARKER_FAILED=129,
  RG_DEPTH_AUDIT_SAVED_EXTENT_MISMATCH=130,
  RG_DEPTH_AUDIT_TAG_MAP_FAILED=131,
  RG_DEPTH_AUDIT_GEOMETRY_INPUT_MISMATCH=132,
  RG_DEPTH_AUDIT_REPLAY_OUTPUT_MISMATCH=133,
  RG_DEPTH_AUDIT_PRODUCER_TAG_MISMATCH=134,
  RG_DEPTH_AUDIT_TAG_EVALUATION_UNVERIFIED=135,
  RG_DEPTH_AUDIT_CAMERA_CONSTANTS_MISMATCH=136,
  RG_DEPTH_AUDIT_PIXEL_MAPPING_UNVERIFIED=137,
  RG_DEPTH_AUDIT_NO_RECORDING_GENERATION=140,
  RG_DEPTH_AUDIT_OM_UNKNOWN=141,
  RG_DEPTH_AUDIT_NO_DEPTH_TARGET=142,
  RG_DEPTH_AUDIT_COLOR_TARGETS_BOUND=143,
  RG_DEPTH_AUDIT_ROOT_UNKNOWN=144,
  RG_DEPTH_AUDIT_ROOT_PSO_MISMATCH=145,
  RG_DEPTH_AUDIT_HEAPS_UNKNOWN=146,
  RG_DEPTH_AUDIT_VIEWPORT_UNKNOWN=147,
  RG_DEPTH_AUDIT_SCISSOR_UNKNOWN=148,
  RG_DEPTH_AUDIT_PREDICATION_UNKNOWN=149,
  RG_DEPTH_AUDIT_PREDICATION_ACTIVE=150,
  RG_DEPTH_AUDIT_QUERY_SCOPE_UNKNOWN=151,
  RG_DEPTH_AUDIT_QUERY_SCOPE_ACTIVE=152,
  RG_DEPTH_AUDIT_NATIVE_ROOT_UNKNOWN=153,
  RG_DEPTH_AUDIT_NATIVE_ROOT_MISMATCH=154,
  RG_DEPTH_AUDIT_NATIVE_ROOT_CACHE_MISMATCH=155,
  RG_DEPTH_AUDIT_T0_TABLE_UNKNOWN=156,
  RG_DEPTH_AUDIT_B0_TABLE_UNKNOWN=157,
  RG_DEPTH_AUDIT_B1_TABLE_UNKNOWN=158,
  RG_DEPTH_AUDIT_B6_TABLE_UNKNOWN=159,
  RG_DEPTH_AUDIT_B12_TABLE_UNKNOWN=160,
  RG_DEPTH_AUDIT_DSV_DESCRIPTOR_UNKNOWN=161,
  RG_DEPTH_AUDIT_T0_DESCRIPTOR_UNKNOWN=162,
  RG_DEPTH_AUDIT_INPUT_STATE_UNKNOWN=163,
  RG_DEPTH_AUDIT_INPUT_NOT_PIXEL_READABLE=164,
  RG_DEPTH_AUDIT_OUTPUT_STATE_UNKNOWN=165,
  RG_DEPTH_AUDIT_OUTPUT_NOT_DEPTH_WRITABLE=166,
  RG_DEPTH_AUDIT_LIST_REGISTRY_FULL=167,
  RG_DEPTH_AUDIT_LIST_RESOURCE_LIMIT=168,
  RG_DEPTH_AUDIT_GLOBAL_STATE_LIMIT=169,
  RG_DEPTH_AUDIT_STATE_ALLOCATION_FAILED=170,
  RG_DEPTH_AUDIT_SUBRESOURCE_LIMIT=171,
  RG_DEPTH_AUDIT_NATIVE_PROOF_OVERFLOW=172,
  RG_DEPTH_AUDIT_NATIVE_STATE_UNVERIFIED=173,
  RG_DEPTH_AUDIT_READ_SHADER_STATE_UNAVAILABLE=174,
  RG_DEPTH_AUDIT_TAG_SNAPSHOT_UNAVAILABLE=175,
  RG_DEPTH_AUDIT_REPLAY_TOPOLOGY_UNVERIFIED=176,
  RG_DEPTH_AUDIT_REPLAY_PIPELINE_MISMATCH=177,
  RG_DEPTH_AUDIT_INPUT_RESOURCE_MISMATCH=178,
  RG_DEPTH_AUDIT_PRODUCER_INVALID_DEPTH=179,
};

/* Camera API 2: exact GPU snapshot of depth actually tagged for Evaluate.
 * status 0=unavailable,1=recorded,2=completed,3=ambiguous evaluation source.
 * Native depth is NOT relabelled as the modified depth used by DLSS. */
/* Camera API 5: native first-use evidence. 0=unavailable,1=pending,
 * 2=verified native resolution + ordered direct-queue submission,3=rejected.
 * state_source 1=explicit barrier,2=native deferred first use,
 * 3=observed native alias/reseed (API6). No pointers. */
typedef struct rg_depth_state_proof {
  uint64_t proof_id,recording_generation;
  uint32_t status,reason,state_source,local_state,first_state,resolved_state;
  uint32_t resolution_edges,submission_verified;
  uint32_t anchor_source; /* 1=observed barrier,2=native global resolution,3=native alias/reseed */
} rg_depth_state_proof;

/* API7: all applicable preflight conditions are evaluated before commands.
 * Bits use the stable binding reason IDs (1..22); absent bits are not required.
 * Masks=0 means not attempted, NOT successful. No engine pointers. */
typedef struct rg_depth_read_conditions {
  uint64_t evaluated,failed,source_width;
  uint32_t source_height,source_format,source_flags,mip_levels,array_size,sample_count,source_state;
} rg_depth_read_conditions;

/* Camera API12. OnlyValidNow can be observed at the SDK's original clone
 * copy when the native texture tracker has not established a read state yet. */
enum rg_tag_depth_copy_status {
  RG_TAG_DEPTH_COPY_NOT_ATTEMPTED=0, RG_TAG_DEPTH_COPY_ARMED, RG_TAG_DEPTH_COPY_RECORDED,
  RG_TAG_DEPTH_COPY_NOT_OBSERVED, RG_TAG_DEPTH_COPY_SCOPE, RG_TAG_DEPTH_COPY_CALLSITE,
  RG_TAG_DEPTH_COPY_STATE, RG_TAG_DEPTH_COPY_RESOURCE, RG_TAG_DEPTH_COPY_BUDGET,
  RG_TAG_DEPTH_COPY_SETUP, RG_TAG_DEPTH_COPY_AMBIGUOUS
};

typedef struct rg_camera_depth {
  uint32_t struct_size,status,reason,width,height,format,source_matches,weapon_shader_observed;
  uint64_t frame,compared_pixels,different_pixels,nonweapon_different_pixels,invalid_pixels;
  uint64_t readback_bytes;
  /* Camera API 3 suffix. Lifecycle: 0=OnlyValidNow,1=UntilPresent,2=UntilEvaluate.
   * Snapshot timing 1=before original SetTag for OnlyValidNow,2=before Evaluate
   * for UntilPresent/UntilEvaluate,3=inside the SDK's original clone copy
   * for OnlyValidNow; expired resources are never dereferenced. Producer target identity alone is NOT correction proof. */
  uint32_t lifecycle,snapshot_timing,tag_accepted,evaluation_linked;
  uint32_t producer_target_matches,correction_verified;
  uint64_t producer_draw_id;
  /* Camera API 4: independent original-shader replay and full payload links.
   * producer_status: 0=unavailable,1=recorded,2=completed,3=ambiguous.
   * producer_draw_id is local to the depth audit, not an NPC draw owner ID. */
  uint32_t producer_status,producer_reason,producer_input_matches_geometry;
  uint32_t producer_replay_verified,producer_output_matches_tag,constants_verified;
  uint32_t audit_readback_failed,producer_width,producer_height,producer_draw_count;
  uint64_t producer_recording_generation,producer_input_differences,replay_differences;
  uint64_t producer_tag_differences,producer_compared_pixels,weapon_input_pixels,constants_hash;
  uint32_t snapshot_row_pitch,snapshot_footprint_format;
  uint32_t producer_camera_constants_match,producer_pixel_mapping_verified;
  uint32_t shared_camera_different_words,shared_camera_used_word_mismatches;
  /* Camera API 5 suffix: geometry input, producer target, tagged DLSS depth. */
  rg_depth_state_proof state_proofs[3];
  uint32_t state_proofs_verified,state_proof_overflow,source_read_shader;
  /* Camera API 6: last attempted setup step and exact binding gate (0=none). */
  uint32_t producer_binding_reason,dlss_binding_reason,producer_setup_step,dlss_setup_step;
  /* API7 suffix: producer input and Streamline input, respectively. */
  rg_depth_read_conditions read_conditions[2];
  uint32_t producer_tag_comparison_performed;
  /* Camera API9: certify the frozen producer input -> replay -> Evaluate
   * independently of a LATER geometry snapshot. Legacy correction_verified
   * still requires equality with that later snapshot. Relations:
   * 0 unavailable, 1 same resource/equal bits, 2 same resource/changed,
   * 3 different resource. A change does not identify its writer. */
  uint32_t producer_input_resource_matches,producer_input_snapshot_verified;
  uint32_t producer_chain_verified,producer_chain_reason,geometry_snapshot_relation;
  uint64_t producer_invalid_pixels;

  /* Camera API12 suffix, snapshot_timing=3 for a snapshot adjacent to the
   * original SDK CopyResource inside SetTag. No source barriers are added. */
  uint32_t tag_copy_status,tag_copy_attempts,tag_copy_initial_reason,tag_copy_initial_state_reason;

} rg_camera_depth;

/* Skinning API10: applicability is a CPU observation of THIS draw, never GPU
 * pose verification. Legacy skinning_snapshot and its struct remain unchanged. */
enum rg_skinning_draw_class { RG_SKIN_DRAW_UNKNOWN=0, RG_SKIN_DRAW_PALETTE=1, RG_SKIN_DRAW_NO_PALETTE=2 };
enum rg_skinning_draw_reason {
  RG_SKIN_DRAW_AUDITED=0, RG_SKIN_DRAW_PSO_UNKNOWN=1, RG_SKIN_DRAW_SHADER_UNKNOWN=2,
  RG_SKIN_DRAW_GEOMETRY_STAGE=3, RG_SKIN_DRAW_LAYOUT=4, RG_SKIN_DRAW_CONTEXT=5,
  RG_SKIN_DRAW_INSTANCE_STREAM=6, RG_SKIN_DRAW_SCOPE=7
};
typedef struct rg_skinning_draw_status {
  uint32_t struct_size,classification,reason,instance_slot,instance_stride;
  uint64_t frame,draw_id,recording_generation,watch_epoch,owner_generation,mesh_hash;
  uint8_t vs_hash[16];
} rg_skinning_draw_status;

/* Capture-owned diagnostic journal. Entries describe recorded commands, not
 * proof that a draw changed a pixel. Ordering comes from type-1 graph ranks;
 * CPU record_id is never a GPU execution ordinal. No engine addresses escape. */
typedef struct rg_depth_write_event {
  uint64_t record_id, list_id, recording_generation, node_hash;
  uint32_t kind, graph_node, submission_rank, member_order, view;
  uint32_t depth_write, depth_func, subresource, detail, between_snapshots;
  uint32_t viewport_known, scissor_known, target_matches;
  float viewport[6]; int32_t scissor[4];
  uint8_t vs_hash[16], ps_hash[16];
  uint32_t shader_hash_known_mask; /* bit0 VS, bit1 PS; unknown/absent is not a hash. */
} rg_depth_write_event;
typedef struct rg_depth_trace_node {
  uint32_t node_id, graph_node, submission_rank, member_order, unique;
  char name[128];
} rg_depth_trace_node;
typedef struct rg_depth_trace_info {
  uint32_t struct_size, available, overflow, coverage_unknown;
  uint64_t frame, graph_signature, producer_record, snapshot_record;
  uint32_t event_count, node_count, constants_words, source_allows_uav;
  uint32_t input_format, input_footprint_format, input_row_pitch;
} rg_depth_trace_info;

enum rg_capture_work {
  RG_CAPTURE_MASK = 1u << 0, RG_CAPTURE_CAMERA = 1u << 1,
  RG_CAPTURE_DLSS_INPUT = 1u << 2, RG_CAPTURE_DEPTH_AUDIT = 1u << 3,
  RG_CAPTURE_DEPTH_JOURNAL = 1u << 4, RG_CAPTURE_PROJECTION = 1u << 5,
  RG_CAPTURE_MASK_DETAILS = 1u << 6, RG_CAPTURE_RENDERER_ID = 1u << 7,
  RG_CAPTURE_COVERAGE_DIAGNOSTICS = 1u << 8, RG_CAPTURE_EXCLUDED_CROWD = 1u << 9,
  RG_CAPTURE_MATERIAL_RECOVERY = 1u << 10,
  RG_CAPTURE_DEPTH_OWNER_DIAGNOSTICS = 1u << 11,
  RG_CAPTURE_TRANSPARENT_MASK = 1u << 12
};
/* Original-draw census. IDs are local to the host session. This reports
 * bindings, not a resource's contents or per-pixel attribution. */
#define RG_RENDERER_PROBE_VERSION 1u
#define RG_RENDERER_PROBE_DRAW_CAPACITY 4096u
#define RG_RENDERER_PROBE_REED_MESH_COUNT 2u
typedef struct rg_renderer_probe_view {
  uint64_t resource_id, width;
  uint32_t height, format, samples, dimension;
  uint32_t mip, first_slice, slices, plane; /* UINT32_MAX = unknown */
} rg_renderer_probe_view;
typedef struct rg_renderer_probe_mesh {
  uint64_t mesh_hash, setups, constructors, registered_owners;
} rg_renderer_probe_mesh;
typedef struct rg_renderer_probe_draw {
  uint64_t draw_id, node_hash, batch_generation;
  uint32_t kind, flags, owner_flags, instances, mapped_instances, range_count;
  uint32_t graph_node, submission_rank, member_order; /* UINT32_MAX = unknown */
  uint32_t pso_known, pso_target_count, pso_formats[8], pso_depth_format;
  uint8_t vs_hash[16], ps_hash[16];
  rg_mask_pso_state pso_state;
  uint32_t binding_kind, bound_target_count, known_target_mask, has_bound_depth; /* 0 unknown, 1 OM, 2 render pass */
  rg_renderer_probe_view targets[8], depth;
} rg_renderer_probe_draw;
typedef struct rg_renderer_probe_info {
  uint32_t struct_size, version;
  uint64_t frame, graph_signature, observed_draws, dropped_draws;
  uint32_t draw_count, graph_nodes_available, descriptor_tracking_limited;
  rg_renderer_probe_mesh reed_meshes[RG_RENDERER_PROBE_REED_MESH_COUNT];
} rg_renderer_probe_info;

enum rg_renderer_hair_reason {
  RG_HAIR_OK = 0, RG_HAIR_DRAW_NOT_OBSERVED, RG_HAIR_NODE_UNVERIFIED, RG_HAIR_AMBIGUOUS_DRAW,
  RG_HAIR_LIST_UNVERIFIED, RG_HAIR_BINDINGS_UNVERIFIED, RG_HAIR_T0_TABLE_UNKNOWN,
  RG_HAIR_T0_VIEW_UNKNOWN, RG_HAIR_T0_UNSUPPORTED, RG_HAIR_T0_STATE_UNKNOWN, RG_HAIR_T0_NOT_COMPUTE_READABLE,
  RG_HAIR_STATE_RESTORE_UNVERIFIED, RG_HAIR_ALLOCATION_FAILED, RG_HAIR_FENCE_UNVERIFIED,
  RG_HAIR_SUBMISSION_UNVERIFIED, RG_HAIR_MARKER_UNVERIFIED, RG_HAIR_CPU_READ_FAILED
};
typedef struct rg_renderer_hair_source {
  uint32_t struct_size, reason, verified, attempts;
  uint64_t frame, draw_id;
  uint32_t width, height, source_format, srv_format, source_state;
  uint32_t recording_state_source, state_proof_reason;
  uint32_t native_scene_resource_match; /* 0 unobserved, 1 same, 2 different */
} rg_renderer_hair_source;

#define RG_RENDERER_ID_MASK_VERSION 1u
#define RG_RENDERER_ID_FRAGMENT_VERSION 2u
#define RG_RENDERER_ID_FRAGMENT_RAW_VERSION 3u
#define RG_RENDERER_ID_OWNER_RAW_VERSION 5u
/* Optional raw diagnostic namespace. Positive dataset labels never use this
 * bit; UINT32_MAX remains the unknown sentinel. Old APIs normalize tags. */
#define RG_RENDERER_ID_BACKGROUND_TAG_BIT 0x80000000u
#define RG_RENDERER_ID_CROWD_TAG_BIT 0x40000000u /* legacy name */
#define RG_RENDERER_ID_EXCLUDED_BODY_TAG_BIT RG_RENDERER_ID_CROWD_TAG_BIT
#define RG_RENDERER_ID_OWNER_TAG_ID_MASK 0x3fffffffu
#define RG_RENDERER_ID_CLEAR_DEPTH_BITS 0x40000000u /* float32 2.0, outside valid raster depth. */
enum {
  RG_RENDERER_ID_PARTIAL = 1, RG_RENDERER_ID_UNKNOWN_OWNER = 2,
  RG_RENDERER_ID_SKIPPED_DRAW = 4, RG_RENDERER_ID_CAPACITY_LIMIT = 8
};
enum {
  RG_RENDERER_ID_NONE = 0, RG_RENDERER_ID_GRAPH = 1, RG_RENDERER_ID_ALLOC = 2,
  RG_RENDERER_ID_COPY = 3, RG_RENDERER_ID_NO_TAGGED_DRAW = 4,
  RG_RENDERER_ID_VARIANTS_PENDING = 5, RG_RENDERER_ID_COMPILER_UNAVAILABLE = 6,
  RG_RENDERER_ID_VARIANT_UNSUPPORTED = 7, RG_RENDERER_ID_MISSED_FRAME = 8,
  RG_RENDERER_ID_DEPTH_SOURCE_UNVERIFIED = 9
};
typedef struct rg_renderer_id_mask_info {
  uint32_t struct_size, version, status, reason, width, height;
  uint64_t frame;
  uint32_t tagged_draws, background_draws, skipped_draws, flags;
} rg_renderer_id_mask_info;
/* Version 2 readback: bits of the original fragment's float32 raster depth
   are written alongside its label in a single MRT. Validation against the
   native scene depth of the same captured frame is the client's responsibility. */
typedef struct rg_renderer_id_fragment {
  uint32_t label, depth_bits;
} rg_renderer_id_fragment;

/* Renderer ID API 3: resource identities are session-local IDs, never pointers. */
#define RG_RENDERER_ID_DEPTH_PROOF_VERSION 1u
enum {
  RG_RENDERER_ID_DEPTH_OK = 0, RG_RENDERER_ID_DEPTH_GRAPH = 1,
  RG_RENDERER_ID_DEPTH_SOURCE_MISSING = 2, RG_RENDERER_ID_DEPTH_SOURCE_UNKNOWN = 3,
  RG_RENDERER_ID_DEPTH_NO_DRAW = 4, RG_RENDERER_ID_DEPTH_MULTIPLE_DSV = 5,
  RG_RENDERER_ID_DEPTH_DSV_MISMATCH = 6, RG_RENDERER_ID_DEPTH_SOURCE_CONFLICT = 7,
  RG_RENDERER_ID_DEPTH_READBACK_UNVERIFIED = 8, RG_RENDERER_ID_DEPTH_SOURCE_CONTEXT = 9,
  RG_RENDERER_ID_DEPTH_SOURCE_LAYOUT = 10
};
typedef struct rg_renderer_id_depth_proof {
  uint32_t struct_size, version, verified, reason;
  uint64_t frame, scene_resource_id, draw_resource_id;
  uint64_t instrumented_draws, differing_dsv_draws;
  uint32_t pre_graph_verified, source_observed;
} rg_renderer_id_depth_proof;

/* A separate readback certificate for a frame with no tagged NPC draw.
 * It describes the raw observation and never extends the legacy draw/DSV
 * certificate. Clear and unknown pixels do not imply ground truth. */
#define RG_RENDERER_ID_EMPTY_OBSERVATION_VERSION 1u
enum {
  RG_ID_EMPTY_NOT_EVALUATED, RG_ID_EMPTY_OBSERVED, RG_ID_EMPTY_UNAVAILABLE
};
enum {
  RG_ID_EMPTY_NONE, RG_ID_EMPTY_NO_READBACK, RG_ID_EMPTY_TAGGED_DRAW,
  RG_ID_EMPTY_DEPTH_UNVERIFIED, RG_ID_EMPTY_DIAGNOSTICS_UNVERIFIED,
  RG_ID_EMPTY_INVALID_FRAGMENT, RG_ID_EMPTY_POSITIVE_FRAGMENT
};
typedef struct rg_renderer_id_empty_observation {
  uint32_t struct_size, version, status, reason;
  uint64_t frame, scene_resource_id, draw_resource_id, instrumented_draws;
  uint32_t width, height, pre_graph_verified, source_observed, owner_raw, reserved;
  uint64_t clear_pixels, background_pixels, unknown_pixels, positive_pixels;
  uint64_t npc_skipped_draws, unknown_skipped_draws;
} rg_renderer_id_empty_observation;

/* Diagnostic owner labels from nonempty-PS, depth-writing DepthPrepass draws.
 * Distinct from the material MRT and its empty-mask certificate. */
#define RG_RENDERER_ID_DEPTH_OWNER_VERSION 1u
enum { RG_ID_DEPTH_OWNER_NOT_EVALUATED, RG_ID_DEPTH_OWNER_OBSERVED, RG_ID_DEPTH_OWNER_UNAVAILABLE };
enum { RG_ID_DEPTH_OWNER_NONE, RG_ID_DEPTH_OWNER_NOT_REQUESTED, RG_ID_DEPTH_OWNER_ALLOC,
       RG_ID_DEPTH_OWNER_NO_READBACK, RG_ID_DEPTH_OWNER_GRAPH, RG_ID_DEPTH_OWNER_SOURCE_MISSING,
       RG_ID_DEPTH_OWNER_SOURCE_CONFLICT, RG_ID_DEPTH_OWNER_NO_DRAW, RG_ID_DEPTH_OWNER_MULTIPLE_DSV,
       RG_ID_DEPTH_OWNER_DSV_MISMATCH, RG_ID_DEPTH_OWNER_INVALID_FRAGMENT, RG_ID_DEPTH_OWNER_LIMIT };
typedef struct rg_renderer_id_depth_owner_observation {
  uint32_t struct_size,version,status,reason,width,height,graph_verified,reserved;
  uint64_t frame,draw_resource_id,scene_resource_id,instrumented_draws,npc_tagged_draws,skipped_draws,unknown_owner_draws;
} rg_renderer_id_depth_owner_observation;

/* V19: full-frame evidence for original, owned transparent draws. The
 * geometry and source depth are separate from the captured opaque D32. */
#define RG_TRANSPARENT_MASK_VERSION 1u
#define RG_TRANSPARENT_MASK_CAPACITY 20u
#define RG_TRANSPARENT_MASK_BUDGET_BYTES (1024ull*1024*1024)
enum { RG_TRANSPARENT_MASK_NOT_REQUESTED, RG_TRANSPARENT_MASK_AVAILABLE, RG_TRANSPARENT_MASK_UNAVAILABLE };
enum { RG_TRANSPARENT_MASK_REASON_NONE, RG_TRANSPARENT_MASK_REASON_ALLOC, RG_TRANSPARENT_MASK_REASON_GRAPH,
       RG_TRANSPARENT_MASK_REASON_COLOR, RG_TRANSPARENT_MASK_REASON_WRITER_LIMIT, RG_TRANSPARENT_MASK_REASON_NO_DRAW };
enum { RG_TRANSPARENT_MASK_GLASS=6, RG_TRANSPARENT_MASK_PREMULTIPLIED=7, RG_TRANSPARENT_MASK_SOURCE_ALPHA=8 };
typedef struct rg_transparent_mask_info {
  uint32_t struct_size,version,status,reason,width,height,slot_count,capacity;
  uint64_t frame,color_resource_id,bytes;
  uint32_t attempted,recorded,budget_rejections,invalid_rejections;
} rg_transparent_mask_info;
typedef struct rg_transparent_mask_slot {
  uint64_t frame,draw_id,generation;
  uint32_t width,height,label,material_class,status,owner_verified,composition_allowed;
  uint32_t blocked_left,blocked_top,blocked_right,blocked_bottom;
} rg_transparent_mask_slot;
typedef struct rg_transparent_mask_pixel {
  uint32_t fragment_depth_bits,scene_depth_bits,before_rg,before_ba,after_rg,after_ba;
} rg_transparent_mask_pixel;

/* V20: bounded trace of every owned transparent attempt, independent of
 * optional coverage diagnostics. Existing V19 records retain their layout. */
#define RG_TRANSPARENT_MASK_DIAGNOSTIC_VERSION 1u
#define RG_TRANSPARENT_MASK_DIAGNOSTIC_CAPACITY 2048u
enum {
  RG_TRANSPARENT_ATTEMPT_JOINED, RG_TRANSPARENT_ATTEMPT_PENDING,
  RG_TRANSPARENT_ATTEMPT_BINDING_SNAPSHOT, RG_TRANSPARENT_ATTEMPT_PSO_SOURCE,
  RG_TRANSPARENT_ATTEMPT_SHADER_ANALYSIS, RG_TRANSPARENT_ATTEMPT_FROZEN_OM,
  RG_TRANSPARENT_ATTEMPT_RECORDING, RG_TRANSPARENT_ATTEMPT_ROOT,
  RG_TRANSPARENT_ATTEMPT_RASTER, RG_TRANSPARENT_ATTEMPT_TARGETS,
  RG_TRANSPARENT_ATTEMPT_FLOW_IDENTITY, RG_TRANSPARENT_ATTEMPT_VRS,
  RG_TRANSPARENT_ATTEMPT_COLOR_STATE, RG_TRANSPARENT_ATTEMPT_DEPTH_STATE,
  RG_TRANSPARENT_ATTEMPT_COMPUTE_BINDINGS, RG_TRANSPARENT_ATTEMPT_CLONE,
  RG_TRANSPARENT_ATTEMPT_WRITER, RG_TRANSPARENT_ATTEMPT_SLOT_BUDGET,
  RG_TRANSPARENT_ATTEMPT_GPU_RESOURCE, RG_TRANSPARENT_ATTEMPT_AFTER_BINDING,
  RG_TRANSPARENT_ATTEMPT_AFTER_COLOR_STATE, RG_TRANSPARENT_ATTEMPT_AFTER_DEPTH_STATE,
  RG_TRANSPARENT_ATTEMPT_AFTER_COPY, RG_TRANSPARENT_ATTEMPT_OWNER_JOIN,
  RG_TRANSPARENT_ATTEMPT_REASON_COUNT
};
enum {
  RG_TRANSPARENT_SLOT_PROOF_NONE, RG_TRANSPARENT_SLOT_PROOF_VERIFIED,
  RG_TRANSPARENT_SLOT_PROOF_MARKER, RG_TRANSPARENT_SLOT_PROOF_OWNER,
  RG_TRANSPARENT_SLOT_PROOF_COLOR_STATE, RG_TRANSPARENT_SLOT_PROOF_DEPTH_STATE,
  RG_TRANSPARENT_SLOT_PROOF_LATER_WRITER, RG_TRANSPARENT_SLOT_PROOF_FULL_SCISSOR
};
enum {
  RG_TRANSPARENT_WRITER_NONE, RG_TRANSPARENT_WRITER_RTV_SCISSOR,
  RG_TRANSPARENT_WRITER_UNKNOWN_RESOURCE, RG_TRANSPARENT_WRITER_POSSIBLE_UAV,
  RG_TRANSPARENT_WRITER_UNBOUNDED, RG_TRANSPARENT_WRITER_UNVERIFIED_SLOT
};
typedef struct rg_transparent_mask_attempt {
  uint64_t draw_id,generation,writer_id,depth_resource_id,color_resource_id;
  uint32_t label,reason,analysis_status,slot,slot_proof,material_class;
  uint32_t later_writer_rank,later_writer_kind;
  uint32_t depth_resource_format,color_resource_format;
  rg_depth_state_proof color_state,depth_state;
  rg_depth_state_proof after_color_state,after_depth_state;
} rg_transparent_mask_attempt;
typedef struct rg_transparent_mask_diagnostics {
  uint32_t struct_size,version,row_count,unlisted_attempts;
  uint64_t frame;
  uint32_t counts[RG_TRANSPARENT_ATTEMPT_REASON_COUNT];
} rg_transparent_mask_diagnostics;

#define RG_RENDERER_ID_DIAGNOSTIC_VERSION 3u
#define RG_RENDERER_ID_VARIANT_CAPACITY 2048u
enum {
  RG_RENDERER_ID_OWNER_NPC = 1, RG_RENDERER_ID_OWNER_BACKGROUND = 2,
  RG_RENDERER_ID_OWNER_UNKNOWN = 4, RG_RENDERER_ID_OWNER_COMBINATIONS = 8
};
enum {
  RG_RENDERER_ID_SKIP_NONE = 0,
  RG_RENDERER_ID_SKIP_DRAW_KIND,
  RG_RENDERER_ID_SKIP_DRAW_UNMATCHED,
  RG_RENDERER_ID_SKIP_COMMAND_LIST,
  RG_RENDERER_ID_SKIP_BINDING,
  RG_RENDERER_ID_SKIP_RECORDING_STATE,
  RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT,
  RG_RENDERER_ID_SKIP_TARGET_BINDING_LIMIT,
  RG_RENDERER_ID_SKIP_PIPELINE_UNKNOWN,
  RG_RENDERER_ID_SKIP_PIPELINE_UNSUPPORTED,
  RG_RENDERER_ID_SKIP_PIPELINE_IDENTITY,
  RG_RENDERER_ID_SKIP_VIEWPORT,
  RG_RENDERER_ID_SKIP_TARGET_MISMATCH,
  RG_RENDERER_ID_SKIP_VARIANT_QUEUED,
  RG_RENDERER_ID_SKIP_VARIANT_COMPILING,
  RG_RENDERER_ID_SKIP_VARIANT_QUEUE_LIMIT,
  RG_RENDERER_ID_SKIP_COMPILER_UNAVAILABLE,
  RG_RENDERER_ID_SKIP_SHADER_UNSUPPORTED,
  RG_RENDERER_ID_SKIP_SHADER_REWRITE_FAILED,
  RG_RENDERER_ID_SKIP_VARIANT_PIPELINE_FAILED,
  RG_RENDERER_ID_SKIP_VARIANT_PIPELINE_UNSUPPORTED,
  RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT,
  RG_RENDERER_ID_SKIP_DRAW_INSTANCE_LIMIT,
  RG_RENDERER_ID_SKIP_INSTANCE_UPLOAD_LIMIT,
  RG_RENDERER_ID_SKIP_PREPARATION_FAILED,
  RG_RENDERER_ID_SKIP_NO_INSTANCES,
  RG_RENDERER_ID_SKIP_VERTEX_SLOT,
  RG_RENDERER_ID_SKIP_TOPOLOGY,
  RG_RENDERER_ID_SKIP_PREDICATION,
  RG_RENDERER_ID_SKIP_QUERY,
  RG_RENDERER_ID_SKIP_ROOT,
  RG_RENDERER_ID_SKIP_COUNT
};
enum {
  RG_RENDERER_ID_LIMIT_PIPELINE_ENTRIES = 0,
  RG_RENDERER_ID_LIMIT_PIPELINE_BYTES,
  RG_RENDERER_ID_LIMIT_VARIANT_QUEUE,
  RG_RENDERER_ID_LIMIT_TARGET_BINDINGS,
  RG_RENDERER_ID_LIMIT_DRAW_INSTANCES,
  RG_RENDERER_ID_LIMIT_INSTANCE_UPLOAD,
  RG_RENDERER_ID_LIMIT_RESOURCE_BYTES,
  RG_RENDERER_ID_LIMIT_VARIANT_RECORDS,
  RG_RENDERER_ID_LIMIT_DIAGNOSTIC_BYTES,
  RG_RENDERER_ID_LIMIT_COUNT
};
typedef struct rg_renderer_id_skip_variant {
  uint64_t pipeline_id; /* Session-local identity of the observed PSO. */
  uint64_t npc_instances, background_instances, unknown_instances;
  uint32_t reason, owner_mask, shader_mask, draws;
  uint32_t uncounted_instance_draws; /* Indirect commands with no verified instance count. */
  uint8_t vs_hash[16], ps_hash[16];
} rg_renderer_id_skip_variant;
/* Bit indices in failed_checks. The common checks precede DXIL inspection. */
enum {
  RG_RENDERER_ID_PSO_DEVICE,
  RG_RENDERER_ID_PSO_ROOT_SIGNATURE,
  RG_RENDERER_ID_PSO_SAMPLE_COUNT,
  RG_RENDERER_ID_PSO_SAMPLE_QUALITY,
  RG_RENDERER_ID_PSO_FORCED_SAMPLE_COUNT,
  RG_RENDERER_ID_PSO_ALPHA_TO_COVERAGE,
  RG_RENDERER_ID_PSO_DEPTH_DISABLED,
  RG_RENDERER_ID_PSO_DEPTH_FORMAT,
  RG_RENDERER_ID_PSO_TOPOLOGY,
  RG_RENDERER_ID_PSO_ADDITIONAL_SHADER_STAGES,
  RG_RENDERER_ID_PSO_STREAM_OUTPUT,
  RG_RENDERER_ID_PSO_LABEL_SLOT,
  RG_RENDERER_ID_PSO_INPUT_LAYOUT,
  RG_RENDERER_ID_PSO_INPUT_ELEMENT_COUNT,
  RG_RENDERER_ID_PSO_GBUFFER_TARGETS,
  RG_RENDERER_ID_PSO_BLEND,
  RG_RENDERER_ID_PSO_LOGIC_OP,
  RG_RENDERER_ID_PSO_LABEL_SLOT_IN_USE,
  RG_RENDERER_ID_PSO_INPUT_SEMANTIC_MISSING,
  RG_RENDERER_ID_PSO_LABEL_SEMANTIC_IN_USE,
  RG_RENDERER_ID_PSO_HAIR_DEPTH_FORMAT,
  RG_RENDERER_ID_PSO_HAIR_SAMPLE_MASK,
  RG_RENDERER_ID_PSO_HAIR_FILL_MODE,
  RG_RENDERER_ID_PSO_HAIR_CONSERVATIVE_RASTER,
  RG_RENDERER_ID_PSO_HAIR_DEPTH_BIAS,
  RG_RENDERER_ID_PSO_HAIR_DEPTH_FUNC,
  RG_RENDERER_ID_PSO_HAIR_STENCIL_DISABLED,
  RG_RENDERER_ID_PSO_HAIR_STENCIL_READ_MASK,
  RG_RENDERER_ID_PSO_HAIR_CLIP_DISTANCE_MISSING,
  RG_RENDERER_ID_PSO_HAIR_FRONT_STENCIL_FUNC,
  RG_RENDERER_ID_PSO_HAIR_BACK_STENCIL_FUNC,
  RG_RENDERER_ID_PSO_HAIR_FRONT_STENCIL_WRITE,
  RG_RENDERER_ID_PSO_HAIR_BACK_STENCIL_WRITE,
  RG_RENDERER_ID_PSO_GRAPH_CLASS_MISMATCH,
  RG_RENDERER_ID_PSO_MATERIAL_WRITES,
  RG_RENDERER_ID_PSO_CHECK_COUNT
};
typedef struct rg_renderer_id_stencil_face {
  uint32_t comparison, fail_op, depth_fail_op, pass_op; /* Raw D3D12 enum values. */
} rg_renderer_id_stencil_face;
typedef struct rg_renderer_id_pipeline_evidence {
  uint64_t failed_checks; /* Zero means no rejection evidence was recorded for this row. */
  uint32_t sample_quality, input_elements;
  uint32_t stencil_enabled, stencil_read_mask, stencil_write_mask;
  rg_renderer_id_stencil_face front, back;
} rg_renderer_id_pipeline_evidence;
typedef struct rg_renderer_id_skip_variant_v3 {
  rg_renderer_id_skip_variant variant;
  rg_renderer_id_pipeline_evidence pipeline;
} rg_renderer_id_skip_variant_v3;
#define RG_RENDERER_ID_DIAGNOSTIC_V4_VERSION 4u
typedef struct rg_renderer_id_skip_variant_v4 {
  rg_renderer_id_skip_variant_v3 legacy;
  uint32_t write_masks_known; /* bit per observed GBuffer RTV */
  uint32_t write_masks[4]; /* Effective D3D12_RENDER_TARGET_BLEND_DESC masks. */
} rg_renderer_id_skip_variant_v4;
typedef struct rg_renderer_id_diagnostic_info {
  uint32_t struct_size, version, variant_count, unlisted_draws;
  uint64_t frame;
  /* Exact draw counts indexed by reason and nonzero owner bitmask. */
  uint32_t skips[RG_RENDERER_ID_SKIP_COUNT][RG_RENDERER_ID_OWNER_COMBINATIONS];
  uint32_t limit_hits[RG_RENDERER_ID_LIMIT_COUNT]; /* Observations at each limit's own reporting site. */
  uint64_t limits[RG_RENDERER_ID_LIMIT_COUNT];
  /* v2 suffix. The v1 prefix remains supported by struct_size. */
  uint64_t instance_prefix_bytes_avoided; /* Sum of skipped IA prefixes for staged draws. */
  uint64_t max_instance_prefix_bytes; /* Largest prefix among draws that reached the upload check. */
  uint32_t instance_label_bytes; /* Actual upload payload for staged draws. */
  uint32_t oversized_instance_views; /* Draws whose view could not fit even in an empty buffer. */
} rg_renderer_id_diagnostic_info;

#define RG_RENDERER_ID_BINDING_DIAGNOSTIC_VERSION 2u
enum {
  RG_ID_BINDING_LIST_UNTRACKED, RG_ID_BINDING_OM_UNKNOWN, RG_ID_BINDING_DSV_UNBOUND,
  RG_ID_BINDING_RTV_COUNT, RG_ID_BINDING_WRONG_FRAME, RG_ID_BINDING_GRAPH_UNVERIFIED,
  RG_ID_BINDING_RENDER_PASS, RG_ID_BINDING_RTV_RANGE_UNKNOWN,
  RG_ID_BINDING_RTV0_UNOBSERVED, RG_ID_BINDING_RTV1_UNOBSERVED,
  RG_ID_BINDING_RTV2_UNOBSERVED, RG_ID_BINDING_RTV3_UNOBSERVED,
  RG_ID_BINDING_RTV0_HEAP_UNKNOWN, RG_ID_BINDING_RTV1_HEAP_UNKNOWN,
  RG_ID_BINDING_RTV2_HEAP_UNKNOWN, RG_ID_BINDING_RTV3_HEAP_UNKNOWN,
  RG_ID_BINDING_DSV_UNOBSERVED, RG_ID_BINDING_DSV_HEAP_UNKNOWN,
  RG_ID_BINDING_RTV_FORMAT, RG_ID_BINDING_RTV_EXTENT, RG_ID_BINDING_RTV_SUBRESOURCE,
  RG_ID_BINDING_DSV_FORMAT, RG_ID_BINDING_DSV_EXTENT, RG_ID_BINDING_DSV_SUBRESOURCE,
  RG_ID_BINDING_SNAPSHOT_UNAVAILABLE, RG_ID_BINDING_TARGET_LIMIT,
  RG_ID_BINDING_COUNT
};
typedef struct rg_renderer_id_descriptor_counts {
  uint64_t heaps_observed, heaps_retired, heap_errors, heap_limit;
  uint64_t writes, entry_limit, untracked_heap_writes, resource_identity_errors;
  uint64_t unknown_copy_sources, observation_errors;
  uint32_t live_heaps, live_entries, peak_entries;
  union { uint32_t reserved; uint32_t allocated_slots; }; /* v2: total slots of live observed heaps */
} rg_renderer_id_descriptor_counts;
enum {
  RG_ID_DEVICE_DISPATCH_NOT_ATTEMPTED, RG_ID_DEVICE_DISPATCH_UNVERIFIED,
  RG_ID_DEVICE_DISPATCH_UNRESOLVED, RG_ID_DEVICE_DISPATCH_EXPORT_MISMATCH,
  RG_ID_DEVICE_DISPATCH_WRITE_FAILED, RG_ID_DEVICE_DISPATCH_INSTALLED
};
typedef struct rg_renderer_id_descriptor_stats {
  uint32_t entry_capacity, heap_capacity, early_device_observed, device_hooks_ready;
  uint32_t device_dispatch_status, device_hook_tables, device_hook_failures, reserved;
  rg_renderer_id_descriptor_counts rtv, dsv;
} rg_renderer_id_descriptor_stats;
typedef struct rg_renderer_id_binding_diagnostics {
  uint32_t struct_size, version;
  uint64_t frame;
  /* Exact draw counts indexed by check and nonzero owner bitmask. Checks can overlap. */
  uint32_t skips[RG_ID_BINDING_COUNT][RG_RENDERER_ID_OWNER_COMBINATIONS];
  rg_renderer_id_descriptor_stats at_arm, at_seal;
} rg_renderer_id_binding_diagnostics;

/* Preparation observations at actual calls to stage(), keyed by the original
 * session PSO stamp. A ready observation alone is not a recorded draw. */
#define RG_RENDERER_ID_PREPARATION_VERSION 1u
enum {
  RG_ID_REQUEST_NONE, RG_ID_REQUEST_CREATION, RG_ID_REQUEST_HAIR,
  RG_ID_REQUEST_GBUFFER, RG_ID_REQUEST_CAPTURE
};
enum {
  RG_ID_PREWARM_NONE, RG_ID_PREWARM_ACCEPTED, RG_ID_PREWARM_LOCK_BUSY,
  RG_ID_PREWARM_FRAME_LIMIT, RG_ID_PREWARM_QUEUE_LIMIT, RG_ID_PREWARM_CACHE_LIMIT,
  RG_ID_PREWARM_FAILED, RG_ID_PREWARM_BACKLOG_LIMIT, RG_ID_PREWARM_RESULT_COUNT
};
enum {
  RG_ID_SHADER_INSPECTED = 1u, RG_ID_SHADER_DISCARD = 2u, RG_ID_SHADER_WAVE = 4u,
  RG_ID_SHADER_CLIP_DISTANCE = 8u, RG_ID_SHADER_OPAQUE_REPLAY = 16u, RG_ID_SHADER_INSTANCE_ID = 32u, RG_ID_SHADER_HAIR_SOLID = 64u,
  RG_ID_SHADER_WAVE_COVERAGE_INDEPENDENT = 128u, RG_ID_SHADER_WAVE_OVERLAY_COMPATIBILITY = 256u,
  RG_ID_SHADER_HAIR_EXACT_DEPTH = 512u,
  RG_ID_SHADER_FEATURE_MASK = RG_ID_SHADER_INSPECTED | RG_ID_SHADER_DISCARD | RG_ID_SHADER_WAVE |
      RG_ID_SHADER_CLIP_DISTANCE | RG_ID_SHADER_OPAQUE_REPLAY | RG_ID_SHADER_INSTANCE_ID | RG_ID_SHADER_HAIR_SOLID |
      RG_ID_SHADER_WAVE_COVERAGE_INDEPENDENT | RG_ID_SHADER_WAVE_OVERLAY_COMPATIBILITY | RG_ID_SHADER_HAIR_EXACT_DEPTH
};
typedef struct rg_renderer_id_preparation_row {
  uint64_t pipeline_id, created_frame, first_observed_frame, last_observed_frame;
  uint64_t request_frame, queued_ms, compile_started_ms, compile_finished_ms;
  uint32_t first_state, last_state; /* Skip enum or RG_RENDERER_ID_SKIP_COUNT (ready). */
  uint32_t request_origin, prewarm_result, prewarm_attempts, queue_depth_at_request;
  uint64_t last_prewarm_frame;
  uint32_t last_prewarm_origin, creation_eligible, creation_backlog_recorded;
  uint32_t prewarm_results[RG_ID_PREWARM_RESULT_COUNT];
  uint32_t evictions, promotions, stage_draws, ready_draws, staged_draws, tagged_draws;
  uint32_t shader_mask, shader_features;
  uint8_t vs_hash[16], ps_hash[16];
} rg_renderer_id_preparation_row;
#define RG_RENDERER_ID_PREPARATION_V2_VERSION 2u
typedef struct rg_renderer_id_preparation_row_v2 {
  rg_renderer_id_preparation_row legacy;
  uint32_t write_masks_known;
  uint32_t write_masks[4];
} rg_renderer_id_preparation_row_v2;
typedef struct rg_renderer_id_preparation_info {
  uint32_t struct_size, version, row_count, unlisted_stage_draws;
  uint64_t frame;
} rg_renderer_id_preparation_info;

enum { RG_PREWARM_ID = 1u, RG_PREWARM_REPLAY = 2u, RG_PREWARM_DEPTH_OWNER = 4u };
#define RG_RENDERER_ID_SCHEDULER_VERSION 1u
typedef struct rg_renderer_id_scheduler_info {
  uint32_t struct_size, version;
  uint64_t frame;
  uint64_t source_bytes, source_budget, source_blobs, active_variants;
  uint64_t queued_id, queued_replay, compiling_id, compiling_replay, orphaned_compiling;
  uint64_t id_waiting[RG_RENDERER_ID_OWNER_COMBINATIONS], id_source_limit[RG_RENDERER_ID_OWNER_COMBINATIONS];
  uint64_t replay_pending_ranges, replay_queue_limit_ranges, replay_unsupported_ranges, replay_failed_ranges, replay_source_limit_ranges;
  uint64_t registered_psos, retired_source_psos, registry_limit_hits, lifetime_tracking_failures;
  uint64_t outside_candidate_npc_ranges, outside_candidate_unknown_ranges;
  uint64_t replay_material_write_rejected_ranges, replay_split_rejected_ranges;
  uint32_t prewarm_modes, reserved;
} rg_renderer_id_scheduler_info;

/* Cached client-side entity classification. The callback never calls into
 * the engine and returns UNKNOWN on a missing or contended identity. */
enum { RG_ENTITY_KIND_UNKNOWN, RG_ENTITY_KIND_NON_NPC, RG_ENTITY_KIND_NPC };
typedef uint32_t (*rg_entity_kind_fn)(const void* entity);
/* Client-proven excluded owner, using the exact component/mesh/identity of a draw. */
typedef uint32_t (*rg_background_owner_tag_fn)(const rg_instance_owner* owner);

#define RG_RENDERER_ID_TRANSPARENT_VERSION 1u
#define RG_RENDERER_ID_TRANSPARENT_CAPACITY 4096u
enum { RG_ID_GLASS_DISTORTION = 1, RG_ID_GLASS_TRANSPARENT = 2 };
typedef struct rg_renderer_id_transparent_row {
  uint64_t draw_id, mesh_hash, depth_resource_id, recording_generation;
  uint32_t npc_label, instances, pass, submission_rank;
  uint32_t before_native_copy; /* 0 unknown, 1 before, 2 after/same rank */
  uint32_t pso_known, depth_write_mask, depth_func, blend_enabled;
  uint32_t depth_format, depth_width, depth_height, depth_view_flags;
  uint32_t depth_state_known, depth_state, binding_kind, rtv_count, known_rtv_mask;
  uint32_t shader_mask;
  uint8_t vs_hash[16], ps_hash[16];
} rg_renderer_id_transparent_row;
typedef struct rg_renderer_id_transparent_info {
  uint32_t struct_size, version, row_count, unlisted_ranges;
  uint64_t frame;
} rg_renderer_id_transparent_info;
#define RG_RENDERER_ID_TRANSPARENT_V2_VERSION 2u
enum { RG_ID_TRANSPARENT_GRAPH_UNAVAILABLE, RG_ID_TRANSPARENT_GRAPH_OBSERVED, RG_ID_TRANSPARENT_GRAPH_FAILED };
enum {
  RG_ID_TRANSPARENT_DEPTH_UNKNOWN, RG_ID_TRANSPARENT_DEPTH_OBSERVED, RG_ID_TRANSPARENT_DEPTH_NO_PSO,
  RG_ID_TRANSPARENT_DEPTH_NO_BINDING, RG_ID_TRANSPARENT_DEPTH_NO_LIVE_VIEW, RG_ID_TRANSPARENT_DEPTH_SUBRESOURCE,
  RG_ID_TRANSPARENT_DEPTH_STATE_UNVERIFIED
};
typedef struct rg_renderer_id_transparent_info_v2 {
  rg_renderer_id_transparent_info legacy;
  uint32_t graph_status, transparent_nodes, distortion_nodes, reserved;
} rg_renderer_id_transparent_info_v2;
typedef struct rg_renderer_id_transparent_row_v2 {
  rg_renderer_id_transparent_row legacy;
  uint32_t depth_enabled, depth_mip, depth_first_slice, depth_slices, depth_samples, depth_dimension;
  uint32_t depth_state_reason, draw_kind, draw_flags, owner_flags, first_instance, write_masks_known;
  uint32_t write_masks[8];
} rg_renderer_id_transparent_row_v2;

/* Optional, bounded draw diagnostics. Existing mask and renderer-ID APIs retain their strides. */
#define RG_COVERAGE_DIAGNOSTIC_CAPACITY 4096u
#define RG_DITHER_EVIDENCE_CAPACITY 32u
#define RG_DITHER_NOISE_WORDS 4096u
#define RG_COVERAGE_DIAGNOSTIC_VERSION 1u
#define RG_COVERAGE_DIAGNOSTIC_V2_VERSION 2u
enum { RG_COVERAGE_PREPASS=1, RG_COVERAGE_GBUFFER, RG_COVERAGE_POST_GBUFFER,
       RG_COVERAGE_TRANSPARENT, RG_COVERAGE_DISTORTION, RG_COVERAGE_DEFERRED_DECALS, RG_COVERAGE_HAIR_OPAQUE };
enum { RG_DITHER_NOT_AUDITED, RG_DITHER_PREFLIGHT_FAILED, RG_DITHER_BUDGET,
       RG_DITHER_RECORDED, RG_DITHER_COMPLETED, RG_DITHER_MARKER_FAILED };
enum { RG_DITHER_NOISE_NO_TABLE, RG_DITHER_NOISE_NO_VIEW, RG_DITHER_NOISE_STATE_UNKNOWN,
       RG_DITHER_NOISE_UNSUPPORTED, RG_DITHER_NOISE_RECORDED, RG_DITHER_NOISE_COMPLETED, RG_DITHER_NOISE_DESCRIPTOR_CHANGED, RG_DITHER_NOISE_MARKER_FAILED,
       RG_DITHER_NOISE_DEVICE_UNKNOWN, RG_DITHER_NOISE_HEAP_UNKNOWN, RG_DITHER_NOISE_SLOT_UNOBSERVED,
       RG_DITHER_NOISE_VIEW_REJECTED, RG_DITHER_NOISE_COPY_SOURCE_UNKNOWN, RG_DITHER_NOISE_RESOURCE_DEAD,
       RG_DITHER_NOISE_REGISTRY_LIMIT, RG_DITHER_NOISE_IDENTITY_FAILED };
typedef struct rg_coverage_blend_target {
  uint8_t enabled, logic_enabled, src, dst, op, src_alpha, dst_alpha, op_alpha, logic_op, write_mask;
} rg_coverage_blend_target;
typedef struct rg_coverage_draw_row {
  uint64_t draw_id, mesh_hash, recording_generation, depth_resource_id;
  uint64_t color_resource_ids[8];
  uint32_t color_formats[8];
  uint32_t npc_label, first_instance, instances, pass, submission_rank;
  uint32_t pso_known, draw_kind, draw_flags, owner_flags, bound_target_count, known_target_mask;
  uint32_t depth_format, depth_view_flags, depth_state_known, depth_state, depth_write_mask;
  uint32_t depth_width, depth_height, depth_dimension, depth_mip, depth_first_slice, depth_slices, depth_samples;
  uint32_t binding_kind, depth_state_reason;
  uint32_t target_count, independent_blend, alpha_to_coverage, shader_mask, blended_material_candidate;
  uint32_t blended_material_analysis, blended_material_features; /* 0 unrequested, 1 ready, 2 pending, 3 queue, 4 source, 5 unsupported, 6 failed */
  uint32_t dither_audited, replay_status, replay_reason, replay_qualification;
  uint32_t dither_evidence_index; /* UINT32_MAX means no evidence row. */
  uint32_t depth_flow_tag, depth_flow_status;
  uint8_t vs_hash[16], ps_hash[16];
  rg_mask_pso_state state;
  uint32_t stencil_read_mask, stencil_write_mask, stencil_ref_known, stencil_front_ref, stencil_back_ref;
  uint32_t blend_factor_known, blend_factor_bits[4];
  rg_renderer_id_stencil_face stencil_front, stencil_back;
  rg_coverage_blend_target blend[8];
  rg_depth_state_proof depth_flow_proof;
} rg_coverage_draw_row;
typedef struct rg_dither_evidence {
  uint64_t frame, draw_id, recording_generation, noise_resource_id;
  uint32_t status, noise_status, noise_format, noise_first_slice, noise_slices, noise_mip;
  uint32_t cb0_row30_y_bits, cb7_row0_z_bits, cb7_row0_w_bits, noise_words;
  uint32_t noise[RG_DITHER_NOISE_WORDS]; /* raw float32 bits of Load(...).x; row-major */
} rg_dither_evidence;
/* Separate diagnostic proof rows correspond to dither evidence indices in
 * coverage_diagnostics_v2. Earlier dither records retain their layout. */
#define RG_DITHER_STATE_VERSION 2u
enum { RG_DITHER_STATE_NOT_ATTEMPTED, RG_DITHER_STATE_EXPLICIT, RG_DITHER_STATE_HISTORY_INVALID,
       RG_DITHER_STATE_WILDCARD_ALIAS, RG_DITHER_STATE_RESOURCE_UNTRACKED, RG_DITHER_STATE_RESOURCE_ALIAS,
       RG_DITHER_STATE_SPLIT_UNKNOWN, RG_DITHER_STATE_RANGE_INVALID, RG_DITHER_STATE_SLICE_UNKNOWN,
       RG_DITHER_STATE_READ_FLAGS_MISSING, RG_DITHER_STATE_FLAGS_INCOMPATIBLE,
       RG_DITHER_STATE_FORMAT_LOAD_UNSUPPORTED, RG_DITHER_STATE_DEFERRED_PENDING,
       RG_DITHER_STATE_DEFERRED_VERIFIED, RG_DITHER_STATE_DEFERRED_REJECTED,
       RG_DITHER_STATE_PROVENANCE_REVOKED, RG_DITHER_STATE_UPLOAD_VERIFIED, RG_DITHER_STATE_UPLOAD_REJECTED };
typedef struct rg_dither_state_row {
  uint64_t frame, draw_id, recording_generation, resource_id;
  uint32_t status, direct_reason, required_slices, known_slices, compatible_slices,
           first_unknown_slice, first_incompatible_slice, observed_flags_or, observed_flags_and,
           resource_flags, mip_levels, array_size;
  rg_depth_state_proof native_proof;
} rg_dither_state_row;
typedef struct rg_dither_state_info {
  uint32_t struct_size, version, row_count, reserved;
  uint64_t frame;
} rg_dither_state_info;
/* Provenance of an independent observation of the original texture upload.
 * This certificate does not describe the texture's draw-time resource state. */
#define RG_DITHER_UPLOAD_VERSION 1u
enum { RG_DITHER_UPLOAD_NOT_ATTEMPTED, RG_DITHER_UPLOAD_UNAVAILABLE, RG_DITHER_UPLOAD_RECORDING,
       RG_DITHER_UPLOAD_SUBMITTED, RG_DITHER_UPLOAD_VERIFIED, RG_DITHER_UPLOAD_REVOKED };
enum { RG_DITHER_UPLOAD_NONE, RG_DITHER_UPLOAD_OBSERVER_UNAVAILABLE, RG_DITHER_UPLOAD_CREATION_UNOBSERVED,
       RG_DITHER_UPLOAD_GENERATION_MISMATCH, RG_DITHER_UPLOAD_COPY_UNOBSERVED, RG_DITHER_UPLOAD_INCOMPLETE,
       RG_DITHER_UPLOAD_INVALID_FOOTPRINT, RG_DITHER_UPLOAD_RECORDING_CHANGED, RG_DITHER_UPLOAD_SUBMISSION_UNVERIFIED,
       RG_DITHER_UPLOAD_FENCE_PENDING, RG_DITHER_UPLOAD_MARKER_MISMATCH, RG_DITHER_UPLOAD_WRITTEN_AFTER,
       RG_DITHER_UPLOAD_UNSUPPORTED_VIEW, RG_DITHER_UPLOAD_SOURCE_CHANGED, RG_DITHER_UPLOAD_BUDGET,
       RG_DITHER_UPLOAD_NATIVE_PATH_UNVERIFIED, RG_DITHER_UPLOAD_HOOKS_INCOMPLETE, RG_DITHER_UPLOAD_DUPLICATE_SUBMISSION,
       RG_DITHER_UPLOAD_FENCE_FAILED, RG_DITHER_UPLOAD_REFERENCE_MISMATCH, RG_DITHER_UPLOAD_ALIAS_OR_DISCARD,
       RG_DITHER_UPLOAD_DEVICE_UNVERIFIED };
typedef struct rg_dither_upload_info {
  uint32_t struct_size, version, row_count, reserved;
  uint64_t frame;
} rg_dither_upload_info;
typedef struct rg_dither_upload_row {
  uint64_t frame, draw_id, resource_id, upload_generation, list_generation, submission_id, fence_value;
  uint32_t status, reason, copied_slices, payload_bytes, component_mapping, reserved;
} rg_dither_upload_row;
typedef struct rg_coverage_diagnostic_info {
  uint32_t struct_size, version, row_count, unlisted_ranges, dither_count, dither_overflow, graph_status, reserved;
  uint64_t frame;
} rg_coverage_diagnostic_info;

/* Session counters for explicit CBV/SRV/UAV descriptor provenance. No handles
 * or engine addresses are exported. Independent of coverage v1/v2 layout. */
#define RG_SRV_REGISTRY_DIAGNOSTIC_VERSION 1u
enum { RG_SRV_POOL_NOT_ATTEMPTED, RG_SRV_POOL_LAYOUT_UNVERIFIED, RG_SRV_POOL_INIT_NOT_READY,
       RG_SRV_POOL_DEVICE_UNAVAILABLE, RG_SRV_POOL_HEAP_UNAVAILABLE, RG_SRV_POOL_HEAP_INTERFACE,
       RG_SRV_POOL_DESCRIPTION, RG_SRV_POOL_READY, RG_SRV_POOL_REGISTRY_LIMIT,
       RG_SRV_POOL_IDENTITY_FAILED, RG_SRV_POOL_DEVICE_UNKNOWN, RG_SRV_POOL_HEAP_UNKNOWN };
typedef struct rg_srv_registry_stats {
  uint32_t struct_size, version, engine_layout_verified, reserved;
  uint32_t engine_pool_status[2]; /* CPU, shader-visible, most recent successful InitDevice boundary */
  uint64_t registration_attempts[3]; /* CreateDescriptorHeap, engine pool, bound heap */
  uint64_t heaps_registered[3], existing_heaps[3];
  uint64_t registration_invalid, registration_device_unknown, registration_owner_mismatch;
  uint64_t registration_identity_failed, registration_overlap, registration_heap_limit;
  uint64_t registration_slot_limit, registration_observer_failed, registration_allocation_failed;
  uint64_t heaps_retired, slots_recovered;
  uint64_t cpu_heaps, visible_heaps, cpu_slots, visible_slots, noise_views, material_views;
  uint64_t srv_writes, untracked_srv_writes, srv_writes_ready, invalidating_writes, untracked_invalidations;
  uint64_t copied_slots, copy_sources_unknown, copy_destinations_unknown, copied_slots_ready, copy_device_unknown;
  uint64_t copy_source_status[9];
  uint64_t lookup_status[9]; /* matches material_descriptor_status_codes */
} rg_srv_registry_stats;

/* v2 retains the exact v1 counters. Range overlap is an observation, not a
 * registration refusal. Pair records contain only session-local heap IDs and
 * relative geometry; no descriptor addresses or COM pointers. */
#define RG_SRV_REGISTRY_DIAGNOSTIC_V2_VERSION 2u
#define RG_SRV_OVERLAP_PAIR_CAPACITY 64u
typedef struct rg_srv_overlap_pair {
  uint64_t existing_heap_id, new_heap_id;
  uint64_t relative_start_distance, interval_overlap_bytes, shared_slots;
  uint32_t existing_slots, new_slots, stride, existing_residue, new_residue;
  uint32_t existing_visible, new_visible, new_starts_after_existing;
} rg_srv_overlap_pair;
typedef struct rg_srv_registry_stats_v2 {
  uint32_t struct_size, version, pair_count, reserved;
  rg_srv_registry_stats legacy;
  uint64_t overlapping_range_pairs, disjoint_slot_pairs, shared_slot_pairs, shared_slots;
  uint64_t overlap_invalidated_slots, ambiguous_writes, ambiguous_copy_sources, ambiguous_copy_destinations;
  uint64_t ambiguous_unbound_lookups, heap_identity_changes, stride_mismatches, untrackable_overlaps;
  uint64_t late_conflict_records_invalidated, provenance_history_limited;
  uint64_t heap_marker_aliases;
  uint64_t verified_write_destinations, verified_copy_destinations, provenance_epoch;
  uint32_t provenance_incomplete, reserved2;
  uint64_t dropped_pairs;
  rg_srv_overlap_pair pairs[RG_SRV_OVERLAP_PAIR_CAPACITY];
  uint64_t depth_views, depth_view_limit, depth_view_limit_hits;
} rg_srv_registry_stats_v2;

/* Coverage v2 adds draw/range identity, graph member order and independently
 * observed material SRVs. A binding is diagnostic, not material coverage. */
enum { RG_COVERAGE_MATERIAL_NONE, RG_COVERAGE_MATERIAL_GBUFFER_BLEND, RG_COVERAGE_MATERIAL_DECAL_BIAS,
       RG_COVERAGE_MATERIAL_EMISSIVE, RG_COVERAGE_MATERIAL_HAIR_BASECOLOR, RG_COVERAGE_MATERIAL_HAIR_SOLID };
enum { RG_COVERAGE_SRV_NOT_ATTEMPTED, RG_COVERAGE_SRV_TABLE_UNKNOWN, RG_COVERAGE_SRV_VIEW_UNKNOWN,
       RG_COVERAGE_SRV_OBSERVED, RG_COVERAGE_SRV_COPY_UNVERIFIED };
enum { RG_COVERAGE_SRV_FLOW_NOT_ATTEMPTED, RG_COVERAGE_SRV_FLOW_MATCHED,
       RG_COVERAGE_SRV_FLOW_UNAVAILABLE, RG_COVERAGE_SRV_FLOW_DIFFERENT };
enum { RG_COVERAGE_REPLAY_NONE, RG_COVERAGE_REPLAY_RECORDED, RG_COVERAGE_REPLAY_SKIPPED,
       RG_COVERAGE_REPLAY_GEOMETRY_ONLY };
enum { RG_COVERAGE_GEOMETRY_SCENE_NOT_ATTEMPTED, RG_COVERAGE_GEOMETRY_SCENE_MATCHED,
       RG_COVERAGE_GEOMETRY_SCENE_UNAVAILABLE, RG_COVERAGE_GEOMETRY_SCENE_DIFFERENT };
#define RG_COVERAGE_MATERIAL_BINDING_CAPACITY 4u
#define RG_COVERAGE_MATERIAL_PROBE_CAPACITY 4u
#define RG_COVERAGE_MATERIAL_PROBE_EXTENT 64u
enum { RG_COVERAGE_PROBE_NOT_ATTEMPTED, RG_COVERAGE_PROBE_BEFORE_RECORDED, RG_COVERAGE_PROBE_BOTH_RECORDED,
       RG_COVERAGE_PROBE_COMPLETED, RG_COVERAGE_PROBE_BUDGET, RG_COVERAGE_PROBE_INVALID_REQUEST,
       RG_COVERAGE_PROBE_BINDING_UNKNOWN, RG_COVERAGE_PROBE_DESCRIPTOR_CHANGED, RG_COVERAGE_PROBE_STATE_UNKNOWN,
       RG_COVERAGE_PROBE_UNSUPPORTED_VIEW, RG_COVERAGE_PROBE_READBACK_FAILED, RG_COVERAGE_PROBE_MARKER_FAILED,
       RG_COVERAGE_PROBE_FENCE_PENDING };
enum { RG_COVERAGE_DEPTH_ROI_NOT_REQUESTED, RG_COVERAGE_DEPTH_ROI_BEFORE_RECORDED, RG_COVERAGE_DEPTH_ROI_BOTH_RECORDED,
       RG_COVERAGE_DEPTH_ROI_COMPLETED, RG_COVERAGE_DEPTH_ROI_BUDGET, RG_COVERAGE_DEPTH_ROI_BINDING_UNKNOWN,
       RG_COVERAGE_DEPTH_ROI_DESCRIPTOR_CHANGED, RG_COVERAGE_DEPTH_ROI_STATE_UNKNOWN, RG_COVERAGE_DEPTH_ROI_UNSUPPORTED_VIEW,
       RG_COVERAGE_DEPTH_ROI_RESTORE_UNKNOWN, RG_COVERAGE_DEPTH_ROI_READBACK_FAILED, RG_COVERAGE_DEPTH_ROI_MARKER_FAILED,
       RG_COVERAGE_DEPTH_ROI_FENCE_PENDING };
typedef struct rg_coverage_material_binding {
  uint64_t resource_id, revision, source_revision;
  uint32_t shader_register, status, descriptor_status, format, dimension;
  uint32_t mip, mip_count, first_slice, slices, plane, component_mapping, copy_observed;
  uint32_t flow_tag, flow_relation, state_known, state;
} rg_coverage_material_binding;
typedef struct rg_coverage_draw_row_v2 {
  rg_coverage_draw_row legacy;
  uint32_t member_order, draw_instances, draw_start_instance, mapped_instances, source_range_count, full_draw_single_owner;
  uint32_t material_class, material_register_mask, material_binding_count, depth_replay_analysis;
  uint32_t geometry_recorded, geometry_scene_status;
  rg_coverage_material_binding material_bindings[RG_COVERAGE_MATERIAL_BINDING_CAPACITY];
  uint64_t dither_noise_revision, dither_noise_source_revision;
  uint32_t dither_noise_component_mapping, dither_noise_copy_observed;
  uint32_t depth_flow_reason, depth_flow_use_count, depth_flow_native_id;
  uint32_t depth_flow_color_reason, depth_flow_color_native_id, depth_flow_color_use_count;
  uint64_t material_probe_token;
  uint32_t material_probe_status, material_probe_reserved;
} rg_coverage_draw_row_v2;

/* Recording-local VRS setter observations. The image's contents and the
 * effective per-pixel shading rate are not certified by this report. */
#define RG_COVERAGE_VRS_VERSION 1u
enum { RG_VRS_HOOK_UNAVAILABLE, RG_VRS_BINDING_UNKNOWN, RG_VRS_STATE_PARTIAL,
       RG_VRS_NO_IMAGE, RG_VRS_IMAGE_UNREAD, RG_VRS_IMAGE_ID_UNKNOWN };
enum { RG_VRS_RATE_KNOWN=1u, RG_VRS_COMBINERS_KNOWN=2u, RG_VRS_IMAGE_KNOWN=4u, RG_VRS_IMAGE_PRESENT=8u };
typedef struct rg_coverage_vrs_row {
  uint64_t draw_id, recording_generation, image_resource_id;
  uint32_t status, flags, base_rate, combiners[2];
  uint32_t reserved;
} rg_coverage_vrs_row;
typedef struct rg_coverage_vrs_info {
  uint32_t struct_size, version, row_count, reserved;
  uint64_t frame;
} rg_coverage_vrs_info;

/* Full bound image bytes at individually sampled main-view draw calls. The
 * image contributes to VRS; these bytes do not certify the effective rate. */
#define RG_COVERAGE_VRS_MAP_VERSION 1u
#define RG_COVERAGE_VRS_MAP_CAPACITY 32u
#define RG_COVERAGE_VRS_MAP_BYTES 65536u
enum { RG_VRS_MAP_NOT_ATTEMPTED, RG_VRS_MAP_NO_IMAGE, RG_VRS_MAP_BINDING_UNKNOWN,
       RG_VRS_MAP_STATE_UNKNOWN, RG_VRS_MAP_STATE_MISMATCH, RG_VRS_MAP_UNSAFE_CONTEXT,
       RG_VRS_MAP_UNSUPPORTED_IMAGE, RG_VRS_MAP_BUDGET, RG_VRS_MAP_RECORDING,
       RG_VRS_MAP_COMPLETED, RG_VRS_MAP_FENCE_PENDING, RG_VRS_MAP_MARKER_FAILED,
       RG_VRS_MAP_READBACK_FAILED, RG_VRS_MAP_INVALID_RATE, RG_VRS_MAP_DRAW_UNMATCHED,
       RG_VRS_MAP_ALIAS_UNKNOWN };
typedef struct rg_coverage_vrs_map_link {
  uint64_t draw_id, recording_generation, image_resource_id;
  uint32_t status, evidence_index;
} rg_coverage_vrs_map_link;
typedef struct rg_coverage_vrs_map_evidence {
  uint64_t frame, draw_id, recording_generation, image_resource_id;
  uint32_t status, pass, submission_rank, member_order, view, tile_size, width, height,
           viewport_width, viewport_height, source_state, bytes;
  uint8_t rates[RG_COVERAGE_VRS_MAP_BYTES];
  uint32_t state_source; /* 1=recording-local barrier, 2=native deferred first use. */
  rg_depth_state_proof state_proof; /* Native proof only; zero for explicit barrier. */
} rg_coverage_vrs_map_evidence;
typedef struct rg_coverage_vrs_map_info {
  uint32_t struct_size, version, row_count, evidence_count;
  uint64_t frame;
} rg_coverage_vrs_map_info;
typedef struct rg_coverage_material_probe_target {
  uint64_t resource_id, revision;
  uint32_t format, bytes_per_pixel, compared_pixels, bitwise_changed_pixels;
  uint32_t finite_half_rgb_pixels, finite_half_rgb_changed_pixels, nonfinite_half_rgb_pixels;
} rg_coverage_material_probe_target;
typedef struct rg_coverage_material_probe_summary {
  uint64_t frame, draw_id, probe_token, recording_generation;
  uint32_t npc_label, pass, member_order, status;
  uint32_t left, top, width, height, target_mask, changed_union_pixels;
  uint32_t depth_before, depth_after, depth_before_state, depth_after_state;
  rg_coverage_material_probe_target targets[8];
  uint64_t changed_union_rows[RG_COVERAGE_MATERIAL_PROBE_EXTENT];
  uint64_t target0_finite_rgb_delta_rows[RG_COVERAGE_MATERIAL_PROBE_EXTENT];
  uint64_t depth_roi_resource_id, depth_roi_revision;
  uint32_t depth_roi_status, depth_roi_compared_pixels, depth_roi_changed_pixels;
  uint32_t depth_pre_bits[RG_COVERAGE_MATERIAL_PROBE_EXTENT*RG_COVERAGE_MATERIAL_PROBE_EXTENT];
  uint32_t depth_post_bits[RG_COVERAGE_MATERIAL_PROBE_EXTENT*RG_COVERAGE_MATERIAL_PROBE_EXTENT];
  uint64_t depth_roi_changed_rows[RG_COVERAGE_MATERIAL_PROBE_EXTENT];
} rg_coverage_material_probe_summary;

typedef struct rg_host {
  uint32_t version;
  uint32_t struct_size;

  void (*log)(uint32_t level, const char* message);

  /* M1 */
  rg_handle (*patch_register)(const rg_patch_desc* desc);
  void (*patch_select)(rg_handle patch, int32_t variant); /* [hot] -1 = vanilla; lands at the next state change */
  void (*patch_stats)(rg_handle patch, rg_patch_stats* out);

  /* M2 */
  /* bytes: multiple of 256. initial NULL = NOT READY until the first write / feed: a patch leasing it stays vanilla
   * until then (a shader never reads a cbuffer nobody filled). */
  rg_handle (*cbuffer_create)(uint32_t bytes, uint32_t ring, const void* initial);
  void (*cbuffer_write)(rg_handle cbuffer, uint32_t offset, const void* data, uint32_t size); /* new ring version */
  rg_handle (*lease_register)(const rg_lease_desc* desc);
  void (*lease_stats)(rg_handle lease, rg_lease_stats* out);

  /* M3: an RT library baked into the engine's state object at creation - swapped in, or added with its variants
   * (rg_rtlib_stats) */
  rg_handle (*rtlib_register)(const char* name, const uint8_t* hash16, rg_blob library, int32_t priority);

  /* M4a: a COMPANION - a second PSO built from the engine's desc with our CS, dispatched right after the engine's own
   * dispatch with every root argument still bound. companion_request: from inside that dispatch, on its recording
   * thread; 1 = accepted. */
  rg_handle (*companion_register)(const char* name, const uint8_t* hash16, rg_blob cs);
  uint32_t (*companion_request)(rg_handle companion, uint32_t gx, uint32_t gy, uint32_t gz);
  void (*companion_stats)(rg_handle companion, rg_patch_stats* out);

  /* M4b: after the compute dispatch now being recorded on this thread (after any companion), call fn. 1 = accepted. */
  rg_handle (*pass_register)(const char* name);
  uint32_t (*pass_after_dispatch)(rg_handle pass, rg_pass_fn fn, void* user);

  /* 1 = some client holds this shader / RT library and the host's hooks for it are live */
  uint32_t (*shader_claimed)(const uint8_t* hash16);
  void (*host_stats)(rg_host_stats* out);

  /* M2: every time the engine writes block `which` (rg_engine_block), its first `size` bytes are copied into the
   * cbuffer at `offset` as a new ring version - fresh per engine write, no polling. Register-time only. */
  int32_t (*cbuffer_feed)(rg_handle cbuffer, uint32_t which, uint32_t offset, uint32_t size);

  /* M2, SRV / UAV / CBV: a view of a client-owned D3D12 BUFFER (ID3D12Resource*, passed as void*) - structured when
   * stride > 0 (NumElements = bytes / stride), raw (R32_TYPELESS) when stride = 0; a CBV view (stride 0) covers the
   * first `bytes` rounded up to 256, at most 65536 and within the buffer. view_create at registration (kind
   * RG_KIND_SRV / UAV / CBV; ring = descriptor slots for resource changes, 1..8). NOT READY until view_set_resource - its
   * leases stage nothing until then. view_set_resource may be called at any time, from any thread; the host AddRefs
   * the resource and releases the previous one; NULL = not ready again. Its state transitions stay the client's.
   * A view_create_texture view of a client texture takes the texture here, bytes 0. */
  rg_handle (*view_create)(uint32_t kind, uint32_t stride, uint32_t ring);
  int32_t (*view_set_resource)(rg_handle view, void* d3d12_resource, uint64_t bytes);

  /* M4c (2026-10-06): a SUBSCRIPTION to an engine compute shader - the client decides per dispatch, no outside event.
   * fn runs right after every GpuApi::DispatchCompute - and, since 2026-10-08, every DispatchIndirectCompute
   * (info->flags RG_DISPATCH_INDIRECT, counts 0: a companion requested there names its own counts) - whose engine PSO
   * carries the shader (DXIL HASH), on the recording thread, inside the host's hook, the engine's Dispatch already
   * recorded. From inside fn the client may
   * call companion_request, pass_after_dispatch and cbuffer_write; a companion / pass requested there is recorded
   * right after fn returns (companion first). A cbuffer written there reaches the NEXT dispatch (this one's tables
   * were copied before it). Several subscriptions on one shader run in registration order. Register-time only. */
  rg_handle (*dispatch_subscribe)(const char* name, const uint8_t* hash16, rg_dispatch_fn fn, void* user);
  /* The engine's ID3D12Device* (as void*; ReShade's proxy when ReShade is loaded - what the engine itself calls), NULL
   * before it exists. Anything a client creates for the engine's command lists lives on THIS device. */
  void* (*device)(void);
  /* fn runs ONCE, on the thread of the engine's first PSO creation (startup, seconds before the first frame), with
   * device() valid - where a client creates its resources and pipelines. Register-time only. */
  int32_t (*device_ready)(rg_device_fn fn, void* user);
  /* The latest copy of an engine block (rg_engine_block): returns its write counter (0 = never written); copies
   * min(size, max_bytes) bytes into out and the engine's byte count into *size when they are non-NULL. [hot] */
  uint64_t (*engine_block)(uint32_t which, void* out, uint32_t max_bytes, uint32_t* size);
  /* 1 = RG_LOG_DEBUG lines are written from now on (most of them come at startup: set it before the first PSO). */
  void (*log_set_verbose)(uint32_t on);

  /* M5 (2026-10-07): an engine RenderFlow resource BY NAME - `name_hash` is the constant the engine's node code
   * declares it under (view 0; t64, the cloud shadow map, = 0x583c0f7f; a [Diagnostics] RenderGraphDump
   * census lists them: render-graph/graph-NNN-resources.txt). Register-time only. */
  rg_handle (*flow_register)(const char* name, uint32_t name_hash);
  /* name_hash 0: `name` is a transient another client PUBLISHES with node_alloc ("<mod>/<name>"); the host hashes it.
   * Load order does not matter; a name nobody publishes is logged at attach and never resolves. */
  /* The texture's ID3D12Resource* (no AddRef) as the node recording on THIS thread sees it now - call it from a
   * dispatch subscription or an after-dispatch pass; NULL outside a render-graph node, in the declaration pass, or
   * when the resource is not alive at this point of the frame. A transient is a different resource every frame:
   * never keep the pointer past this recording. *gpuapi_id (optional) = the engine's texture id, 0 on NULL. [hot] */
  void* (*flow_texture)(rg_handle res, uint32_t* gpuapi_id);
  void (*flow_stats)(rg_handle res, rg_flow_stats* out);

  /* M6 (2026-10-07): OUR NODE in the engine's render graph - inserted when the engine builds a graph, right after the
   * node whose class name is `after` (e.g. "CRenderNode_VolumetricFog"), in the same group, and run by the engine in
   * its turn: fn gets the group's command list on the recording thread; flow_texture works inside it. Only after a
   * group MEMBER (the SDK's reference/nodes.md lists the groups and their members). `name` becomes the node's class
   * name in the graph (GetName): unique among every client's nodes (RG_E_TAKEN). Register-time only. */
  rg_handle (*node_register)(const char* name, const char* after, rg_node_fn fn, void* user);
  void (*node_stats)(rg_handle node, rg_node_stats* out);

  /* M7 (2026-10-07): the node's RenderFlow DECLARATIONS - what the engine's own nodes ask in the graph's declaration
   * run, so the engine keeps a resource alive across the node and places the aliasing barrier / discard / retire of a
   * transient on it. Declared at registration, issued BY THE HOST, identically in both runs around fn (the engine
   * matches the real run's requests to the declaration's by their index on the thread - a request issued in one run
   * only would shift every later node of the group). Register-time only.
   * node_use: an engine resource (flow_register) with RG_FLOW_* access. 0 = ok. */
  int32_t (*node_use)(rg_handle node, rg_handle flow, uint32_t access);
  /* node_alloc: OUR transient, alive (and aliased by the engine) only inside the node; a flow handle for
   * flow_texture from inside fn. Written first by the node: its contents are undefined at each fn. `name` =
   * "<mod>/<name>" (your mod's tag, printable ASCII, no blanks) - the transient is PUBLISHED under it: other clients'
   * nodes read it with flow_register(name, 0) + node_use. One publisher per name (RG_E_TAKEN). */
  rg_handle (*node_alloc)(rg_handle node, const char* name, const rg_flow_desc* desc);
  /* A transient lives from its node_alloc node to the LAST node that node_use's it, in frame order (the engine's
   * group order: Lighting before Transparents before PostFX ...). A user that runs BEFORE the alloc node is ignored by
   * the engine (flow_texture there: NULL).
   * flow_transition: put a RenderFlow texture into a D3D12_RESOURCE_STATES through the ENGINE's state tracker (its
   * TransitionTexture + FlushPendingBarriers on this thread's command list), so raw D3D12 work on it stays coherent
   * with the engine's own later binds. Same context rules as flow_texture. 1 = recorded. [hot] */
  uint32_t (*flow_transition)(rg_handle res, uint32_t d3d12_state);

  /* M8 (2026-10-07): WRAP an engine node - `before` / `after` (either may be NULL, not both) run around the Execute of
   * every node named `target`: a class name ("CRenderNode_VolumetricFog") or a top-level command-list group's name
   * ("Lighting"), on the command list the engine bound for that node, real run only (never in the declaration run),
   * so flow_texture / flow_transition work inside them as in a node of ours. The host patches slot [1] of the class
   * vtable the first time the engine registers such a node. A group's Execute leaves no list bound - for `after` the
   * host binds the list its members record into (rg_wrap_stats.rebinds); it ends after its members' jobs, a plain
   * node's job-builder work records after `after` (rg_wrap_stats.jobs). A resource the wrapped node does not keep
   * alive: declare it with node_wrap_use. Register-time only. */
  rg_handle (*node_wrap)(const char* target, rg_node_fn before, rg_node_fn after, void* user);
  void (*node_wrap_stats)(rg_handle wrap, rg_wrap_stats* out);

  /* M9 (2026-10-07): REMOVE the work of every node of class `target` while the switch is on. The node stays in the
   * graph: in the declaration run its original runs (it records nothing, it declares) and the host records its
   * RenderFlow requests; in the real run the host replays exactly those requests instead of running it - every
   * resource keeps its allocation, lifetime, barriers and the engine's per-thread request indices; only the node's GPU
   * work is gone (what it would have written keeps old / undefined contents - whoever reads it gets that). Wraps on
   * the same class still run their before / after around it (= a replacement). ONE removal per node: a second
   * node_remove of the same class (any client) gets RG_E_TAKEN. The switch is latched per frame at
   * the declaration run. Not for a group or a job-builder node (rg_remove_stats.refused). Register-time;
   * node_remove_set any time [hot]. */
  rg_handle (*node_remove)(const char* target, uint32_t on);
  void (*node_remove_set)(rg_handle remove, uint32_t on);
  void (*node_remove_stats)(rg_handle remove, rg_remove_stats* out);

  /* M10 (2026-10-07): `count` CBV/SRV/UAV descriptors from the engine's own per-frame ring, in the shader-visible heap
   * the engine keeps bound on its command lists - the way the engine builds its own tables. Valid for what is
   * recorded THIS frame (the ring is reclaimed by the frame's fence): allocate per use, never keep. Call it on a
   * recording thread (a node / wrap fn, a dispatch subscription, an after-dispatch pass), BEFORE setting your own
   * root signature: it first binds the engine's heaps on the list (the engine's RestoreState - which also re-sets the
   * engine's root signatures and static tables); a list the engine has not drawn on yet has no heap bound. Return
   * RG_PASS_TOUCHED_STATE from your fn as usual. 1 = *out filled. [hot] */
  uint32_t (*gpu_descriptors)(uint32_t count, rg_descriptors* out);

  /* M11 (2026-10-08): "in node X, instead of shader Y run Z" - the patch swaps only where the engine binds its shader
   * INSIDE a node named `node` (GetName: a class, e.g. "CRenderNode_RenderSkyScattering", or a group, e.g. "Lighting";
   * the innermost node recording on the binding thread). A bind elsewhere keeps the engine's shader and counts in
   * rg_patch_stats.out_of_scope. Work a node hands to a JOB is the node's (every job it submits carries it,
   * docs/internals.md "Jobs carry their node"). Register-time; called again, it adds a node (up to 4: the patch
   * swaps inside ANY of them). */
  int32_t (*patch_scope)(rg_handle patch, const char* node);

  /* M12 (2026-10-08): an RT RAYGEN VARIANT - "in node X, instead of raygen Y run Z", switchable LIVE. `lib`
   * (rtlib_register) must carry the engine library's own code PLUS an extra raygen export `variant`
   * (sdk/tools/rt_raygen_variant.py): the engine adds a library with no export list, so the extra raygen is in the very
   * state object the library bakes into. Every DispatchRays whose state object carries `lib` and whose raygen group is
   * named `raygen` (unmangled export names, e.g. "rgs_shadow_main"), recorded inside node `node` (GetName, as for
   * patch_scope; NULL = everywhere), gets the variant's shader identifier in its raygen record - the miss / hit tables,
   * the root signature and every other export stay the engine's. Off = the engine's raygen. Register-time; returns
   * the variant handle. rt_variant_set at any time, from any thread.
   * Several clients may add variants to one engine library, but an export name is ONE function per state object: a
   * variant name another client's library already uses on the same engine library gets RG_E_TAKEN, and its library is
   * refused with it. Prefix your variant exports with your mod's tag ("mymod_rgs_shadow"). */
  rg_handle (*rt_variant)(rg_handle lib, const char* raygen, const char* variant, const char* node);
  int32_t (*rt_variant_set)(rg_handle variant, uint32_t on);
  void (*rt_variant_stats)(rg_handle variant, rg_rt_variant_stats* out);

  /* M11 for a COMPANION (2026-10-08): "in node X, after shader Y run Z" - companion_request is accepted only inside a
   * node named `node` (GetName, as for patch_scope); elsewhere it returns 0 and counts in rg_patch_stats.out_of_scope.
   * Register-time; up to 4 nodes, as patch_scope. */
  int32_t (*companion_scope)(rg_handle companion, const char* node);

  /* M3 (2026-10-10): where an RT library went (rg_rtlib_stats). [hot] */
  void (*rtlib_stats)(rg_handle lib, rg_rtlib_stats* out);

  /* M2 (2026-10-10): a TEXTURE view for a lease (kind RG_KIND_SRV / UAV; ring = descriptor slots, 1..8). Register-time.
   * desc->flow = 0: a texture the client owns, set with view_set_resource(view, resource, 0) as for a buffer view - its
   * D3D12 dimension must fit desc->dimension (a 2DMS / 2DMS_ARRAY one multisampled, the others not; a cube's array a
   * multiple of 6), its state transitions stay the client's.
   * desc->flow > 0: an ENGINE texture by name (flow_register; your handle). Nothing to set: at every draw / dispatch a
   * lease of it stages for, the host resolves it on the recording thread exactly as flow_texture would and writes a view
   * of what it finds (once per resource per frame). Where it does not resolve - outside a node, or not alive at that
   * point of the frame - the lease does not stage: the patch stays vanilla for that draw, the companion is not
   * dispatched, an RT lease stages a NULL descriptor of the view's dimension (reads 0). The engine knows nothing of the
   * read: scope the lease's owners (patch_scope / companion_scope) to nodes where the texture is alive - or make it
   * alive there: node_wrap + node_wrap_use on that node - and put it in a state your shader may read it in
   * (flow_transition in a node_wrap `before`) unless the engine already left it so.
   * view_set_resource on such a view is RG_E_ARG. */
  rg_handle (*view_create_texture)(uint32_t kind, const rg_texture_view_desc* desc, uint32_t ring);

  /* M1 (2026-10-10): variant `variant` of a VS / PS / GS patch also changes the engine PSO's pipeline state
   * (rg_pso_state). Register-time; once per variant (a second call replaces the first). 0 = ok. */
  int32_t (*patch_state)(rg_handle patch, uint32_t variant, const rg_pso_state* state);

  /* M8 (2026-10-10): node_use for a WRAP - the wrapped node also declares `flow` (flow_register; an engine name or a
   * name another client publishes) with RG_FLOW_* access, as a node of ours does: the host issues an RTUseBegin per
   * resource before the wraps' `before` and the node's own work, and an RTUseEnd after the `after`s, in BOTH runs of
   * the graph, identically. The engine then keeps the resource alive (and its memory un-aliased) through the node - a
   * transient reaches the node even when its last engine user ran earlier - so flow_texture / flow_transition in
   * before / after and a lease of it (view_create_texture) scoped to the node (patch_scope / companion_scope) see it
   * with no lifetime of their own to manage. A transient's ALLOC must run before the node in frame order (a use before
   * it is ignored by the engine). Up to 8 per wrap; declarations of several wraps on one node add up, in registration
   * order. Not for a GROUP target ("Lighting"): its Execute leaves no list bound - the declarations are not issued
   * there (logged when the target turns out to be a group). Register-time. 0 = ok. */
  int32_t (*node_wrap_use)(rg_handle wrap, rg_handle flow, uint32_t access);

  /* M4, the graphics wing (2026-10-10). A DRAW SUBSCRIPTION: fn runs right after every draw of an engine PSO whose
   * `stage` shader (RG_STAGE_VS or RG_STAGE_PS) has the DXIL HASH - every GpuApi draw entry: DrawIndexedPrimitive (the
   * world's meshes, decals, skinned), DrawPrimitive, DrawPrimitiveNoBuffers (full-screen passes), the three indirect
   * draws (terrain auto-spawn grass, the clouds, distant lights) and the system-primitive draws - on the recording thread,
   * the engine's draw already recorded, with what it drew (rg_draw_info). A draw the engine skipped (its PSO still
   * compiling, a debug shader skip) is not reported. Also when a patch swapped that PSO for a clone: the hash is the
   * ENGINE's shader. From inside fn: draw_companion_request, pass_after_draw, cbuffer_write (reaches the NEXT draw).
   * Several subscriptions on one shader run in registration order. Unsubscribed draws cost one thread-local load.
   * Register-time only. */
  rg_handle (*draw_subscribe)(const char* name, uint32_t stage, const uint8_t* hash16, rg_draw_fn fn, void* user);
  /* A DRAW COMPANION: a second graphics PSO built from the engine's desc of every PSO whose `stage` (VS / PS) shader
   * has the hash - `shader` in that stage ({NULL, 0} = the engine's bytecode stays) and `state` (rg_pso_state, NULL =
   * none) applied, as a patch variant would. Issued by draw_companion_request from inside a draw subscription of the same
   * engine PSO: the host records the SAME draw again (the same counts / indirect arguments) with the companion PSO, every
   * root argument, render target, viewport and vertex / index buffer still the engine's, then sets back the PSO the
   * engine drew with. It reads what the engine's draw has bound, plus its own leases (rg_lease_desc.companions with
   * stage VS / PS, since 0.5.2 - an older host answers RG_E_ARG): staged at every draw of the engine's shader, the
   * companion drawn only when they sat in that draw's table. A state-only companion cannot hold one. Up to 32 draw
   * companions in all, shared by every client (RG_E_FULL past that); one engine PSO carries at most 8 of them.
   * Register-time only. */
  rg_handle (*draw_companion_register)(const char* name, uint32_t stage, const uint8_t* hash16, rg_blob shader,
                                       const rg_pso_state* state);
  /* From inside a draw subscription: 1 = the companion is recorded right after the subscriptions return (before any
   * pass_after_draw). 0 = not this draw's PSO, out of scope, or its build failed. [hot] */
  uint32_t (*draw_companion_request)(rg_handle companion);
  /* M11 for a draw companion: requested only inside a node named `node` (as patch_scope; up to 4). Register-time. */
  int32_t (*draw_companion_scope)(rg_handle companion, const char* node);
  /* engine_psos, clones (built), clone_failed, swaps = companion draws recorded, out_of_scope. [hot] */
  void (*draw_companion_stats)(rg_handle companion, rg_patch_stats* out);
  /* From inside a draw subscription: fn(user, cmdlist) runs after the draw (and after a companion). Returning
   * RG_PASS_TOUCHED_STATE makes the host restore the engine's root signatures, heaps and PSO and re-set the topology
   * at the next draw. Render targets, viewports, scissors, vertex / index buffers, stencil ref and blend factor are NOT
   * restored - the engine's NEXT draw may be in the same batch and re-sets none of them: leave them as you found them.
   * 1 = accepted. [hot] */
  uint32_t (*pass_after_draw)(rg_handle pass, rg_pass_fn fn, void* user);

  /* HLSL compiled by the host (2026-10-11; dxcompiler.dll + dxil.dll from next to REDGraph.dll - an optional part of
   * the install). Synchronous, on the CPU, no device needed: call it in init and register the blob as any other. The
   * blob is the host's and lives for the process (the engine keeps pointers into bytecode). Profiles cs_6_x, vs_6_x,
   * ps_6_x (RG_E_UNSUPPORTED otherwise); -O3. The registers must be the engine's layout (free space0 registers - see
   * the SDK guide): its root signatures are global, the DXIL's own one is never read. 0 = ok; RG_E_UNAVAILABLE = the
   * compiler is not installed; RG_E_COMPILE = errors in `error` (NUL-terminated, cut to error_size; may be NULL).
   * Warnings of a successful compile are logged. Thread-safe (one compile at a time). */
  int32_t (*compile_hlsl)(const rg_hlsl_desc* desc, rg_blob* out, char* error, uint32_t error_size);

  /* M9: what a REMOVED node leaves in its outputs (2026-10-11). Without this they keep old / undefined contents (a
   * transient: aliased memory - flicker). With it, in the node's place in the frame, each texture the node DECLARED it
   * writes (RTUseBegin with write access - its own declarations, nothing guessed) that matches `name_hash` (the
   * engine's RenderFlow name hash, as flow_register) is cleared, mip 0 and every slice. name_hash 0 = only the textures
   * the node ALLOCATES itself (its own outputs, nobody else fills them); a SHARED target it only writes into (scene
   * colour, which e.g. the clouds composite onto) is cleared only when named - clearing it wipes the frame:
   * a render target to value[0..3] (RGBA), a depth target to depth value[0] and stencil value[1]. Which value is
   * neutral is the CLIENT's call (motion vectors 0, a mask 0 or 1, depth per the engine's Z convention). A member of
   * a command-list group (graph dump: an `m` line) declares nothing itself - its group does: name its texture, and a
   * named rule that met no write in the node's own declarations is cleared at the node's place if that texture is live
   * there (0.3.2); name_hash 0 finds nothing on a member (logged once). Not cleared
   * (logged once, counted): UAV-only textures, buffers, 1D. The first matching rule wins, in registration order; up to
   * 4 per removal. Register-time. 0 = ok. */
  int32_t (*node_remove_clear)(rg_handle remove, uint32_t name_hash, const float value[4]);

  /* 2026-10-17: the BLAS census's watch list ([Diagnostics] BlasCensus - is a mesh in the ray-traced BVH, does it
   * move there). stage RG_STAGE_VS: every indexed draw of that vertex shader is joined to the BLAS geometries the
   * engine built (STATIC / DYNAMIC / NONE in the host's log); RG_STAGE_CS: its dispatches are counted, and inside which
   * deform-pool writes (CRenderMesh::EvaluatePositions) - for the engine's BVH pool writers, m_computeSkinning_*. A
   * watch is a host subscription (it shares their tables with every client). Up to 32 per stage, all clients together.
   * 0 = watched; RG_E_UNAVAILABLE = the census is off this session (nothing done - call it unconditionally); RG_E_LATE
   * after registration. NVIDIA only (the census reads the NvAPI BLAS builds). Register-time. */
  int32_t (*census_watch)(uint32_t stage, const uint8_t* hash16, const char* name);

  /* 2026-10-17: an engine constant block from the host's CATALOG, by the engine's name of the function that writes it
   * (e.g. "CRenderInterface::CalculateSharedConstants" = cb12, "CRenderVolumetricFogManager::Update" = the fog CS b6;
   * the list: the SDK guide / docs/internals.md "Engine constant blocks"). Returns its id - the `which` of
   * engine_block / cbuffer_feed - and from then on the host captures it (a writer's hook goes on only when one of its
   * blocks is asked for). RG_E_ARG = no such entry (the catalog grows by appending; an id never changes); RG_E_LATE
   * after registration. Register-time. */
  int32_t (*engine_block_find)(const char* name);

  /* 2026-10-26: the A/B PROFILE ([Diagnostics] ABProfile at the start; Game.RG_AB in the CET console). A run switches
   * the named switches OFF / ON in interleaved blocks and reports what the frame, the GPU (per engine node, per item of
   * ours) and the CPU (per engine node, the host, every client callback by its registration name) cost in B against A.
   * ab_switch: one per feature, `name` unique among the clients ("<Mod>.<Feature>"); set / get as above. Any time;
   * a handle, RG_E_ARG (no name / fn, taken), RG_E_FULL. The string must live for the process. */
  rg_handle (*ab_switch)(const char* name, rg_ab_set_fn set, rg_ab_get_fn get, void* user);
  /* [hot] 1 = an A/B run measures now: time your own code (an engine hook of yours) and hand it to prof_add. */
  uint32_t (*prof_active)(void);
  /* [hot] `tsc_cycles` (__rdtsc) of YOUR code under `name` - a string that lives for the process, keyed by its
   * pointer. Leave out the engine's original your hook calls. Call it on the thread that ran the code: an engine
   * node's CPU time on that thread is reported without it. */
  void (*prof_add)(const char* name, uint64_t tsc_cycles);

  /* 2026-10-30: an ENGINE BUFFER by its GpuApi id (a BufferRef's u32 - the id a client read off an engine object of
   * its own knowledge) -> its ID3D12Resource, NULL = no such live buffer; *bytes (optional) = its size. Not AddRef'd:
   * use it within this frame's recording (bind its GPU address); the engine may release a buffer between frames. A
   * client checks struct_size before calling (older hosts end before it). [hot] */
  void* (*engine_buffer)(uint32_t gpuapi_id, uint64_t* bytes);
  /* 2026-10-30: the GPU VIRTUAL ADDRESS of a GpuApi buffer - where the engine binds it from. A GpuApi buffer may be a
   * sub-allocation of a larger ID3D12Resource (material constants share pools of 256 KB): engine_buffer's resource
   * starts elsewhere. *bytes (optional) = from the address to the end of its resource (an upper bound). 0 = no such
   * live buffer. Same lifetime rule as engine_buffer; check struct_size. [hot] */
  uint64_t (*engine_buffer_va)(uint32_t gpuapi_id, uint64_t* bytes);

  /* 2026-10-31: MESH PROXIES - the engine's mesh render proxies as components set them up (rg_mesh_proxy_info).
   * mesh_proxy_subscribe: fn gets CREATED / DESTROYED for every proxy of these meshes (path hashes, copied; count 0 =
   * every mesh - thousands at a save load). Proxies a component does not set up (heads' morph targets, the distant
   * crowd, world meshes, foliage) are not reported. A handle (the subscription), RG_E_ARG, RG_E_FULL (16 in all),
   * RG_E_LATE after registration. Register-time. Check struct_size before calling any of the three. */
  rg_handle (*mesh_proxy_subscribe)(const char* name, const uint64_t* mesh_hashes, uint32_t count, rg_mesh_proxy_fn fn,
                                    void* user);
  /* The proxy's chunk table, every LOD (rg_mesh_chunk_info): fills up to max, returns the count (call with max 0 for
   * it), RG_E_ARG = not a live proxy. Any thread, any time. */
  int32_t (*mesh_proxy_chunks)(rg_handle proxy, rg_mesh_chunk_info* out, uint32_t max);
  /* Takes `flags` (RG_MCF_*) out of the render masks of the chunks in chunk_bits (bit = rg_mesh_chunk_info.chunk) of a
   * proxy your subscription was told about; 0 bits or 0 flags = back to the engine's own. Per subscription: the
   * proxy's masks = the engine's minus every subscription's flags on its chunks. Lands at the proxy's next
   * collection (the next frame); kept until changed or the proxy dies. RG_MCF_OUT_OF_BVH: the whole proxy out of the
   * ray-traced scene while any subscription has it on any chunk (RG_E_UNAVAILABLE when that hook is not attached -
   * the render-mask flags still apply). Any thread. 0 = ok, RG_E_ARG (not a live proxy of yours), RG_E_FOREIGN. [hot] */
  int32_t (*mesh_proxy_hide)(rg_handle subscription, rg_handle proxy, uint64_t chunk_bits, uint32_t flags);
  /* The proxy NOW (rg_mesh_proxy_frame): its transform and whether / in which collections the engine took it into the
   * scene this frame - per frame, without drawing it. struct_size RG_MESH_PROXY_FRAME_V1 (or anything up to the current
   * size) is accepted: the fields it does not cover are left unwritten, so a client built before a field was appended
   * keeps working. 0 = ok, RG_E_ARG (not a live proxy, struct_size below RG_MESH_PROXY_FRAME_V1). Any thread. [hot] */
  int32_t (*mesh_proxy_frame)(rg_handle proxy, rg_mesh_proxy_frame* out);

  /* 2026-10-31: a client's own ASSETS in VRAM, and their lifetime by a GPU fence. The host keeps a fence on the
   * engine's direct queue, signalled at the start of every graph execution (the frame). Check struct_size before
   * calling any of these four.
   * buffer_create: a DEFAULT-heap buffer of `bytes` (flags RG_BUFFER_*), filled with `data` by a copy the host submits
   * on the direct queue at the start of a frame, before the graph - `data` is copied at the call (into an UPLOAD
   * staging buffer the host owns), the caller may free it at once; data NULL = no copy (contents undefined, ready at
   * once). Created in COMMON: no barriers are needed - the copy promotes it, the end of the host's list decays it, a
   * client's read promotes it again (the buffer rules). Copies are budgeted (64 MB a frame, at least one): a burst
   * spreads over frames. Any thread. Returns the ID3D12Resource* - the client's reference: give it back with retire,
   * never Release it; NULL = failed (logged).
   * buffer_ready: 1 = the data is on the GPU (the copy's fence passed) - bind it from now on, on any queue; 0 = not
   * yet; RG_E_ARG = not a live buffer_create buffer. Any thread. [hot]
   * retire: hands a resource (an ID3D12Pageable the client holds one reference to - a buffer_create buffer or one of
   * its own) to the host, which Releases it once the GPU finished the frame it was retired in and the next one (the
   * engine records a frame while the GPU runs the last). The reference is the host's from the call on. Any thread;
   * NULL is ignored.
   * vram_stats: the budget / usage and the host's buffers (rg_vram_stats; out->struct_size set by the caller). 0 = ok,
   * RG_E_ARG (struct_size too small). Any thread; DXGI is asked per call - not per draw. */
  void* (*buffer_create)(uint64_t bytes, uint32_t flags, const void* data);
  int32_t (*buffer_ready)(void* d3d12_resource);
  void (*retire)(void* d3d12_resource);
  int32_t (*vram_stats)(rg_vram_stats* out);

  /* 2026-10-31: a proxy chunk's MATERIAL as the proxy has it NOW - its chunk table entry's CRenderMaterial* (*material)
   * and CRenderMaterialParameters* (*params), either may be NULL. An appearance's material override swaps them in
   * place, so this follows what the engine draws, hidden chunks too. `chunk` / `lod` as rg_mesh_chunk_info has them.
   * Not AddRef'd: read them at once and guarded (the engine releases a swapped-out material between frames). 0 = ok,
   * RG_E_ARG (not a live proxy, no such chunk), RG_E_UNAVAILABLE. Any thread. Check struct_size. [hot] */
  int32_t (*mesh_proxy_material)(rg_handle proxy, uint32_t chunk, uint32_t lod, void** material, void** params);

  /* 2026-11-01: a client's HIT GROUP in the engine's collections (rg_rt_hit_group_desc). `name`: the group's export
   * name - "<mod>_<name>", ASCII letters, digits and '_', up to 40; the host appends the collection's tag. A handle,
   * RG_E_ARG, RG_E_FULL (8 in all), RG_E_TAKEN (the name), RG_E_LATE after registration. Register-time. Check
   * struct_size before calling any of the three.
   * rt_hit_group_identifier: the 32-byte shader identifier of the group, from the collection that holds the ENGINE
   * hit group whose identifier is `engine_identifier` (32 bytes - e.g. read off the engine's hit tables): what to write
   * into a record the engine filled with that identifier. Identifiers of a collection's exports are the same in every
   * pipeline that links it (the host counts a mismatch). 0 = *out written; RG_E_ARG; RG_E_UNAVAILABLE = no pipeline
   * linking such a collection was created yet (or the group is not in it). Any thread. [hot] */
  rg_handle (*rt_hit_group)(const char* name, const rg_rt_hit_group_desc* desc);
  int32_t (*rt_hit_group_identifier)(rg_handle group, const void* engine_identifier, void* out);
  void (*rt_hit_group_stats)(rg_handle group, rg_rt_hit_group_stats* out);

  /* 2026-11-01: every (engine identifier, ours) pair mapped for the group so far (rg_rt_hit_group_pair): fills up to
   * max, returns the count (max 0 = just the count); RG_E_ARG. Grows as the engine creates pipelines - a client that
   * hands the pairs to the GPU (to recognise the engine's records there) re-reads when the count changed. Any thread.
   * Check struct_size before calling any of the three below. */
  int32_t (*rt_hit_group_pairs)(rg_handle group, rg_rt_hit_group_pair* out, uint32_t max);
  /* The proxy's TLAS instance with the client's BLAS (rg_bvh_swap) from the engine's next instance update (every
   * frame), until called with NULL or the proxy dies; wins over RG_MCF_OUT_OF_BVH. BLAS, contribution, flags and mask
   * go into a desc together, never one call's BLAS with another's records. The client keeps the BLAS built, and the
   * records at the contribution valid, while the swap is on - a ray that hits the BLAS runs whatever is there - AND
   * after it: a swap ended (NULL, another BLAS, the proxy's death) is still in the TLAS of the frames already recorded,
   * so free a BLAS, and anything its records point at, only through mesh_proxy_bvh_retire. One swap per proxy: the
   * subscription that set it owns it until it ends it (its own calls replace it); another subscription's gets
   * RG_E_TAKEN. Any thread. 0 = ok, RG_E_ARG (not a live proxy of your subscription, struct_size too small),
   * RG_E_TAKEN, RG_E_UNAVAILABLE (the instance desc hook is not attached), RG_E_FOREIGN. [hot] */
  int32_t (*mesh_proxy_bvh_swap)(rg_handle subscription, rg_handle proxy, const rg_bvh_swap* swap);
  /* The proxy's instance desc as the engine last wrote it (rg_bvh_desc). The first call starts recording it (frame 0
   * until the next update). struct_size RG_BVH_DESC_V1 or larger is accepted and only the fields the caller's size holds
   * are written (an older client gets no `swapped`). 0 = ok, RG_E_ARG (not a live proxy, struct_size below
   * RG_BVH_DESC_V1), RG_E_UNAVAILABLE. Any thread. [hot] */
  int32_t (*mesh_proxy_bvh_desc)(rg_handle proxy, rg_bvh_desc* out);

  /* 2026-11-03: retire (as `retire` above: the reference is the host's from the call on) a resource a TLAS instance
   * may still carry - a BLAS whose mesh_proxy_bvh_swap ended, the buffers its hit records read. The engine rewrites
   * every instance desc each render frame; the host hands the resource to the fence retire once a full frame of descs
   * was written after the call (none of them carries a swap ended before it), so no TLAS built since or still on the
   * GPU references it. A buffer that is still some live swap's BLAS is held (and logged) until that swap ends - end the
   * swap first; the buffers a hit record reads the host cannot see, so their swap must end first too. While no desc is
   * written (ray tracing off) it waits. Any thread; NULL is ignored. Check struct_size. */
  void (*mesh_proxy_bvh_retire)(void* d3d12_resource);

  /* 2026-11-03: THIS client's own range of hit-table records (rg_hit_records) - the indices its records may live at,
   * handed out so two RT clients cannot pick the same ones (the region above the engine's own contributions is shared
   * by every client that shades its own geometry). One range per call, from the top of the tables downwards, kept for
   * the session; how a client lays its records out in it (one per geometry, a pair per pool slot, ...) is its own.
   * `capacity` the caller's own reading of the tables (see rg_hit_records). Any thread, any time (a call after the
   * device sees rg_hit_records.engine_high; a client asks once). 0 = ok, RG_E_ARG (count 0, bad out, a capacity other
   * than the first call's, a caller the host cannot name), RG_E_FULL (no room left). */
  int32_t (*rt_hit_records)(uint32_t count, uint32_t capacity, rg_hit_records* out);

  /* 2026-11-03: as mesh_proxy_subscribe, plus what the subscription NEEDS (RG_MPF_*) - the older call is this one with
   * flags 0. RG_MPF_NEEDS_BVH is what attaches the instance-desc hook: without it RG_MCF_OUT_OF_BVH hides apply to
   * nothing, mesh_proxy_bvh_swap / _desc answer RG_E_UNAVAILABLE and rg_hit_records.engine_high stays 0. Same returns
   * and rules as mesh_proxy_subscribe; an unknown flag bit is RG_E_ARG. Register-time. */
  rg_handle (*mesh_proxy_subscribe_flags)(const char* name, const uint64_t* mesh_hashes, uint32_t count,
                                          rg_mesh_proxy_fn fn, void* user, uint32_t flags);
  /* CVDC owner API 2: one subscriber for this prototype. Register during Load.
   * window(sub,1) arms from the NEXT host frame and returns that frame; 0 means
   * hooks unavailable. window(sub,0) stops. Does not hide or draw anything. */
  rg_handle (*instance_owner_subscribe)(const char* name, rg_instance_owner_fn fn, void* user);
  uint64_t (*instance_owner_window)(rg_handle subscription, uint32_t enabled);
  uint32_t (*instance_owner_status)(rg_handle subscription);
  /* Mask API 4: targets have contiguous labels 1..count. arm owns a copy.
   * begin clears depth slices; mask_scene_copy snapshots the exact pre-pair
   * depth. seal GPU-resolves against that private snapshot and returns labels in
   * COPY_SOURCE. seal changes compute PSO/root/heaps: caller returns
   * RG_PASS_TOUCHED_STATE from its node callback even on a failed resolve.
   * CPU recording of preceding GPU draws remains allowed until completion. */
  int32_t (*mask_enable)(void);
  int32_t (*mask_arm)(const rg_mask_target* targets, uint32_t count, uint64_t first_frame);
  int32_t (*mask_begin)(uint64_t frame, uint32_t width, uint32_t height, void* cmdlist);
  int32_t (*mask_seal)(uint64_t frame, uint32_t width, uint32_t height, void* cmdlist, rg_mask_info* out);
  int32_t (*mask_snapshot)(rg_mask_info* out, rg_mask_skip* skips, uint32_t capacity);
  void (*mask_cancel)(void);
  /* API 4: source is native depth in COPY_SOURCE at the pre-pair copy.
   * Snapshot remains private and is used by post-upscaling resolve. */
  int32_t (*mask_scene_copy)(uint64_t frame, void* cmdlist, void* source);
  /* Main game thread: replace the watched, pinned entity identities. count=0
   * cancels. snapshot is legal ONLY inside the owner callback; range_index
   * addresses that callback's ranges, not the mutable current proxy state. */
  int32_t (*skinning_watch)(const void* const* entities, uint32_t count);
  int32_t (*skinning_snapshot)(uint32_t range_index, rg_skinning_sample* out);
  int32_t (*skinning_gpu)(uint64_t frame,uint64_t draw_id,uint64_t sequence,rg_skinning_gpu* out);
  int32_t (*skinning_sources)(const rg_skinning_source* sources,uint32_t count);
  /* API 4: after successful skinning_gpu, borrow the unique/equivalent exact
   * version frozen before append. Deep-copy before watch cancellation. */
  int32_t (*skinning_resolve)(uint64_t frame,uint64_t draw_id,uint64_t observed_sequence,rg_skinning_sample* out);
  /* Camera API 1: snapshot maps GPU data only after the host fence. */
  int32_t (*camera_snapshot)(uint64_t frame, rg_camera_evidence* out);
  int32_t (*camera_streamline)(uint64_t frame, uint32_t view, void* evaluation_list, const void* const* captured_resources, rg_camera_streamline* out);
  int32_t (*camera_depth_snapshot)(uint64_t frame,const void* expected_source,const void* native_depth,uint64_t native_bytes,uint32_t width,uint32_t height,rg_camera_depth* out);
  /* Camera API 4: fields appended; older snapshot calls retain their ABI. */
  int32_t (*camera_depth_audit_snapshot)(uint64_t frame,const void* geometry_source,const void* modified_source,const void* native_depth,uint64_t bytes,uint32_t width,uint32_t height,rg_camera_depth* out);
  int32_t (*camera_depth_pixels)(uint64_t frame,void* output,uint64_t bytes);
  /* API10 suffix; only during an owned-draw callback, for a valid range. */
  int32_t (*skinning_draw_status)(uint32_t range_index,rg_skinning_draw_status* out);
  int32_t (*camera_depth_input_pixels)(uint64_t frame,void* output,uint64_t bytes,uint32_t* constants,uint32_t words);
  int32_t (*camera_depth_trace)(uint64_t frame,rg_depth_trace_info* info,rg_depth_write_event* events,uint32_t event_capacity,rg_depth_trace_node* nodes,uint32_t node_capacity);
  /* Selective capture suffix. Legacy mask_arm retains the complete profile. */
  int32_t (*capture_arm)(const rg_mask_target* targets, uint32_t count, uint64_t first_frame, uint32_t work);
  int32_t (*camera_depth_input_info)(uint64_t frame, rg_depth_trace_info* info);
  int32_t (*camera_depth_tag_info)(uint64_t frame, rg_camera_depth* info);
  void (*depth_trace_native_point)(uint64_t frame, void* list, void* source);
  /* Mask API 7. Called after the capture fence. Both arrays and counters are
   * copied under one lock from a single frame, without engine pointers. */
  int32_t (*mask_draw_diagnostics)(uint64_t frame, rg_mask_info* mask, rg_mask_draw_diagnostics* info,
      rg_mask_skip* skips, uint32_t skip_capacity, rg_mask_replay* replays, uint32_t replay_capacity);
  int32_t (*renderer_id_probe)(uint64_t frame, rg_renderer_probe_info* info,
      rg_renderer_probe_draw* draws, uint32_t capacity);
  /* Metadata only when pixels is NULL. Pixels are tight row-major asuint of the
   * matched float t0 Load, published only after state, fence and marker proof. */
  int32_t (*renderer_hair_source)(uint64_t frame, rg_renderer_hair_source* info, void* pixels, uint64_t bytes);
  /* Experimental native GBuffer labels. 0 is clear/noncandidate, UINT32_MAX is unclassified. */
  int32_t (*renderer_id_mask)(uint64_t frame, rg_renderer_id_mask_info* info, void* pixels, uint64_t bytes);
  int32_t (*renderer_id_seal)(uint64_t frame, uint32_t width, uint32_t height, void* cmdlist);
  int32_t (*renderer_id_diagnostics)(uint64_t frame, rg_renderer_id_diagnostic_info* info,
      rg_renderer_id_skip_variant* variants, uint32_t capacity);
  /* v3 rows with PSO rejection evidence. The legacy callback keeps its old row stride. */
  int32_t (*renderer_id_diagnostics_v3)(uint64_t frame, rg_renderer_id_diagnostic_info* info,
      rg_renderer_id_skip_variant_v3* variants, uint32_t capacity);
  /* Prewarm API 1. Observe ordinary gameplay draws while either ID output is selected. */
  void (*renderer_id_prewarm)(uint32_t enabled);
  int32_t (*renderer_id_binding_diagnostics)(uint64_t frame, rg_renderer_id_binding_diagnostics* info);
  /* Skinning API 12: exact owner/epoch lookup and source pin retirement. */
  int32_t (*skinning_watch_state)(rg_skinning_watch_state* state);
  int32_t (*skinning_gpu_owned)(uint64_t frame,uint64_t draw_id,uint64_t sequence,uint64_t owner_generation,uint64_t watch_epoch,rg_skinning_gpu* out);
  int32_t (*skinning_resolve_owned)(uint64_t frame,uint64_t draw_id,uint64_t sequence,uint64_t owner_generation,uint64_t watch_epoch,rg_skinning_sample* out);
  int32_t (*skinning_sources_partial)(const rg_skinning_source* sources,uint32_t count,uint32_t* results,uint32_t capacity);
  /* Renderer ID API 2: read raw label/depth pairs with the same frame markers. */
  int32_t (*renderer_id_fragments)(uint64_t frame, rg_renderer_id_mask_info* info, rg_renderer_id_fragment* pixels, uint64_t bytes);
  /* API 3: record the actual native depth at the pre-upscaling copy and
   * inspect the identity proof after the ordinary ID readback fence/markers. */
  int32_t (*renderer_id_scene_depth)(uint64_t frame, void* cmdlist, void* source);
  int32_t (*renderer_id_depth_proof)(uint64_t frame, rg_renderer_id_depth_proof* proof);
  int32_t (*renderer_id_preparation)(uint64_t frame, rg_renderer_id_preparation_info* info,
      rg_renderer_id_preparation_row* rows, uint32_t capacity);
  /* v3 distinguishes an untouched clear from an observed label-zero fragment.
   * Legacy v2 fragments retain their previous zero depth at clear pixels. */
  int32_t (*renderer_id_fragments_raw)(uint64_t frame, rg_renderer_id_mask_info* info,
      rg_renderer_id_fragment* pixels, uint64_t bytes);
  int32_t (*renderer_id_transparent_diagnostics)(uint64_t frame, rg_renderer_id_transparent_info* info,
      rg_renderer_id_transparent_row* rows, uint32_t capacity);
  /* V5 suffix. Existing row strides and callback prefixes remain supported. */
  void (*renderer_id_prewarm_mode)(uint32_t modes);
  int32_t (*renderer_id_scheduler)(uint64_t frame, rg_renderer_id_scheduler_info* info);
  int32_t (*renderer_id_diagnostics_v4)(uint64_t frame, rg_renderer_id_diagnostic_info* info,
      rg_renderer_id_skip_variant_v4* rows, uint32_t capacity);
  int32_t (*renderer_id_preparation_v2)(uint64_t frame, rg_renderer_id_preparation_info* info,
      rg_renderer_id_preparation_row_v2* rows, uint32_t capacity);
  int32_t (*renderer_id_transparent_v2)(uint64_t frame, rg_renderer_id_transparent_info_v2* info,
      rg_renderer_id_transparent_row_v2* rows, uint32_t capacity);
  int32_t (*renderer_id_set_entity_kind)(rg_entity_kind_fn callback);
  /* V6 suffix: draw-state and bounded GPU dither evidence. */
  int32_t (*coverage_diagnostics)(uint64_t frame, rg_coverage_diagnostic_info* info,
      rg_coverage_draw_row* rows, uint32_t row_capacity, rg_dither_evidence* dither, uint32_t dither_capacity);
  /* V7 suffix. Coverage v1 row layout and diagnostics remain available. */
  int32_t (*coverage_diagnostics_v2)(uint64_t frame, rg_coverage_diagnostic_info* info,
      rg_coverage_draw_row_v2* rows, uint32_t row_capacity, rg_dither_evidence* dither, uint32_t dither_capacity,
      rg_coverage_material_probe_summary* material_probes, uint32_t material_probe_capacity);
  /* V8 suffix. Only cumulative diagnostic counters, no changes to draw rows. */
  int32_t (*srv_registry_diagnostics)(rg_srv_registry_stats* stats);
  /* V9 suffix. The v1 entry remains available with its original size. */
  int32_t (*srv_registry_diagnostics_v2)(rg_srv_registry_stats_v2* stats);
  /* Actual post-reap watermark, for a bounded subsequent capture rearm.
   * UINT64_MAX retire_after means device loss or an exhausted timeline;
   * reaped remains the last actual reap, never a synthetic completion. */
  void (*gpu_retirement_status)(uint64_t* retire_after, uint64_t* reaped);
  int32_t (*coverage_vrs_diagnostics)(uint64_t frame, rg_coverage_vrs_info* info,
      rg_coverage_vrs_row* rows, uint32_t capacity);
  int32_t (*coverage_vrs_maps)(uint64_t frame, rg_coverage_vrs_map_info* info,
      rg_coverage_vrs_map_link* links, uint32_t link_capacity,
      rg_coverage_vrs_map_evidence* evidence, uint32_t evidence_capacity);
  int32_t (*coverage_dither_states)(uint64_t frame, rg_dither_state_info* info,
      rg_dither_state_row* rows, uint32_t capacity);
  int32_t (*renderer_id_set_background_tag)(rg_background_owner_tag_fn callback);
  int32_t (*renderer_id_fragments_owner_raw)(uint64_t frame, rg_renderer_id_mask_info* info,
      rg_renderer_id_fragment* pixels, uint64_t bytes);
  int32_t (*renderer_id_owner_raw_depth_proof)(uint64_t frame, rg_renderer_id_depth_proof* proof);
  int32_t (*mask_material_recovery)(uint64_t frame, rg_mask_material_recovery_info* info);
  int32_t (*renderer_id_empty_observation)(uint64_t frame, rg_renderer_id_empty_observation* info,
                                           rg_renderer_id_fragment* pixels, uint64_t bytes);
  int32_t (*coverage_dither_uploads)(uint64_t frame, rg_dither_upload_info* info,
      rg_dither_upload_row* rows, uint32_t capacity);
  /* V17 suffix. Original depth-writing discard draws, separately from material ID. */
  int32_t (*renderer_id_depth_owner_observation)(uint64_t frame, rg_renderer_id_depth_owner_observation* info,
      rg_renderer_id_fragment* pixels, uint64_t bytes);
  int32_t (*mask_depth_owner_replay)(uint64_t frame, rg_mask_depth_owner_replay_info* info);
  /* V19 suffix. Native colour identity and bounded independent evidence. */
  int32_t (*transparent_mask_native_color)(uint64_t frame, void* cmdlist, void* color);
  int32_t (*transparent_mask_read)(uint64_t frame, rg_transparent_mask_info* info, uint32_t slot,
      rg_transparent_mask_slot* row, rg_transparent_mask_pixel* pixels, uint64_t bytes);
  /* V20 suffix. Attempt reasons and exact-state proofs. */
  int32_t (*transparent_mask_diagnostics)(uint64_t frame,rg_transparent_mask_diagnostics* info,
      rg_transparent_mask_attempt* rows,uint32_t capacity);
} rg_host;

RG_HOST_EXPORT const rg_host* rg_host_get(uint32_t version);
typedef const rg_host* (*rg_host_get_fn)(uint32_t version);

/* CVDC: separate build-identity export; rg_host and its API v1 ABI stay unchanged.
 * Strings and the record are read-only, valid for this module's lifetime.
 * mask_api_version = 0 means instance masks are NOT implemented. */
typedef struct rg_cvdc_build {
  uint32_t struct_size;
  uint32_t abi_version;
  const char* build_id;
  const char* upstream_commit;
  uint32_t integration_revision;
  uint32_t mask_api_version;
  uint32_t skinning_api_version;
  uint32_t camera_api_version;
} rg_cvdc_build;
#define RG_CVDC_BUILD_EXPORT "rg_cvdc_get_build"
typedef const rg_cvdc_build* (*rg_cvdc_get_build_fn)(uint32_t abi_version);
RG_HOST_EXPORT const rg_cvdc_build* rg_cvdc_get_build(uint32_t abi_version);


/* The rendezvous: a process-wide queue (a named file mapping + a named mutex, both per process id) where clients that
 * load BEFORE the host leave their init; the host drains it in its Load. Laid out as plain C - the host and every
 * client must agree on it, so RG_RENDEZVOUS_VERSION changes with any layout change. */
typedef void (*rg_client_init_fn)(const rg_host* host, void* user);
#define RG_RENDEZVOUS_VERSION 1u
#define RG_RENDEZVOUS_MAX 32u
typedef struct rg_rendezvous {
  uint32_t version;  /* 0 = fresh (zero-filled by the system), then RG_RENDEZVOUS_VERSION */
  uint32_t count;    /* entries waiting in pending[] */
  uint32_t drained;  /* 1 = the host ran its Load - nothing waits after that */
  uint32_t pad;
  struct {
    rg_client_init_fn fn;
    void* user;
    uint32_t api_version;  /* the client's RG_HOST_API_VERSION */
    uint32_t pad;
  } pending[RG_RENDEZVOUS_MAX];
} rg_rendezvous;

#if defined(_WIN32)
/* The view and the handles live for the process (never closed). */
static inline rg_rendezvous* rg_rendezvous_open(HANDLE* lock) {
  wchar_t name[96];
  const DWORD pid = GetCurrentProcessId();
  HANDLE m;
  rg_rendezvous* r;
  swprintf(name, 96, L"Local\\REDGraph.rendezvous.%lu", (unsigned long)pid);
  m = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, (DWORD)sizeof(rg_rendezvous), name);
  if (!m) return NULL;
  r = (rg_rendezvous*)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(rg_rendezvous));
  swprintf(name, 96, L"Local\\REDGraph.rendezvous.lock.%lu", (unsigned long)pid);
  *lock = CreateMutexW(NULL, FALSE, name);
  if (!r || !*lock) return NULL;
  WaitForSingleObject(*lock, INFINITE);
  if (r->version == 0) r->version = RG_RENDEZVOUS_VERSION;
  if (r->version != RG_RENDEZVOUS_VERSION) {
    ReleaseMutex(*lock);
    return NULL;
  }
  return r; /* LOCKED - the caller releases *lock */
}
#endif

#if defined(_WIN32) && !defined(RG_HOST_BUILD)
/* The host's table, or NULL (not loaded, its Load not run yet, or older than this header). */
static inline const rg_host* rg_host_find(void) {
  HMODULE m = GetModuleHandleW(RG_HOST_MODULE);
  rg_host_get_fn get = m ? (rg_host_get_fn)(void*)GetProcAddress(m, RG_HOST_EXPORT_NAME) : NULL;
  return get ? get(RG_HOST_API_VERSION) : NULL;
}

/* For a client plugin, in its RED4ext Load: `init(host, user)` runs once the host is there - now (returns 1) or in
 * the host's Load (returns 0). Returns -1 when it cannot wait (no rendezvous, the queue full, or the host already
 * drained it and is not reachable - absent or older than this header): init never runs. */
static inline int rg_host_when_ready(rg_client_init_fn init, void* user) {
  HANDLE lock = NULL;
  rg_rendezvous* r = rg_rendezvous_open(&lock);
  const rg_host* h;
  int ret = -1;
  if (!r) {
    h = rg_host_find();
    if (!h) return -1;
    init(h, user);
    return 1;
  }
  h = rg_host_find();
  if (!h && !r->drained && r->count < RG_RENDEZVOUS_MAX) {
    r->pending[r->count].fn = init;
    r->pending[r->count].user = user;
    r->pending[r->count].api_version = RG_HOST_API_VERSION;
    r->count++;
    ret = 0;
  }
  ReleaseMutex(lock);
  if (h) {
    init(h, user);
    ret = 1;
  }
  return ret;
}
#endif

#ifdef __cplusplus
}
#endif
