# Project status

**Version awaiting in-game validation** — 0.36.37 for Cyberpunk 2077 2.5 on Windows x64, with REDGraph cvdc.76 and `capture.json` schema 70. The Release build and the standalone GPU tests passed. The latest verified in-game recording used 0.36.36.

## Feature readiness

| Area | Status |
| --- | --- |
| Collector controls | The mod provides a settings menu, configurable capture output, F8 for a single capture, F10 for interval recording, F11 for cancellation, a storage limit, and atomic publication. The user tested the toggles and completed longer recordings. |
| RGB and scene depth | Completeness and synchronization were checked for both RGB and depth pairs across 144 captures from 0.36.36. Saved post-DLSS depth is a spatial reprojection of native depth. |
| NPC masks and IDs | Both methods save masks at native and post-DLSS resolution. In 0.36.36, both missed parts of eyewear and holograms. The `frozen_om` fix in 0.36.37 passed GPU tests and awaits in-game validation. |
| Actual DLSS input depth | The `ModifyDepth` audit worked in 0.36.36. Version 0.36.37 adds a readback beside the original Streamline copy. Bitwise verification passed on an RTX 4070 Ti and WARP. In-game capture and its association with `Evaluate` are pending. |
| Camera and NPC animation | Camera parameters were verified in all 144 frames from 0.36.36. Accepted skeletons contained all 66 required joints. The saved matrices reproduced the post-DLSS 2D projection without differences. The 3D coordinates use the game world's coordinate system. |
| Offline dataset qualification | The approach is agreed. Work starts after in-game validation of the mod. The Python application will assess capture consistency and completeness, retain source captures, and export accepted frames. |

## Next steps

1. **Validate 0.36.37 in game.** Record close-ups of eyewear and a hologram against a background, plus NPCs partially occluded by vehicles. Enable both replay masks, both `Experimental renderer ID` options, and `Mask and draw-owner details`. Confirm that transparency samples are recorded and accepted, then compare their pixels with RGB at both resolutions.
2. **Verify the actual DLSS input.** Enable `DLSS input depth`, `ModifyDepth audit`, `Depth operations journal`, and `Raw renderer camera data`. Check `pre_dlss/dlss_input_depth.dds`, tag acceptance, its association with `Evaluate`, and the full bitwise comparison with the producer output. The JSON identifies the Streamline copy with `snapshot_timing=3` and `tag_copy_status=recorded`. Investigate any difference from the producer output before confirming the chain.
3. **Complete collector validation.** Repeat a longer session with RGB, depth, both mask methods, 2D and 3D skeletons, and camera and skinning diagnostics. Summarize completeness, synchronization, and reasons for rejection. Document the verified scope of each data modality for the paper.
4. **Agree on and implement offline qualification.** Compare the mod masks with independent RGB segmentation on manually reviewed frames, then set thresholds and rules for ambiguous figures. Exclude entire samples with missing or invalid required annotations from the dataset export and record the reason. Agree on joint mapping and the export format before preparing the dataset.

Agreement between the two masks measures agreement in observed coverage. A full *ground truth* claim requires evaluating omissions shared by both methods. Post-DLSS labels describe native-frame geometry on the output grid, subject to the limitations of temporal RGB reconstruction.

Update this file after each release and acceptance test. Keep detailed reports, logs, and experiment artifacts in local `reports/`. The [mod specification](docs/mod-specification.md) and [REDGraph integration notes](docs/redgraph-integration.md) define the technical contracts.
