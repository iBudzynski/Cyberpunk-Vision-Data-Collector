# Cyberpunk Vision Data Collector

A research project for collecting and validating visual data from Cyberpunk 2077 2.5.

The mod saves selected RGB images, scene depth, and NPC masks at native or
post-DLSS resolution. It also saves available annotations of current animated NPC
poses. Mask generation preserves pixel discard and depth behavior for verified
shaders. The capture JSON records skipped draws. Transparent materials are
composited using separate evidence of geometry, ownership, depth, and final color.

## Project status

[STATUS.md](STATUS.md) tracks feature readiness, validation results, and next
steps. The [mod specification](docs/mod-specification.md) and
[REDGraph integration notes](docs/redgraph-integration.md) describe the technical
contract.

## License

The collector code is licensed under the
[PolyForm Noncommercial License 1.0.0](LICENSE). REDGraph and RED4ext.SDK retain
their respective MIT licenses.

## Citation

If you publish a dataset collected with this tool or report results based on such
a dataset, please cite **Cyberpunk Vision Data Collector** and identify the version
you used. Citation details are available in [CITATION.cff](CITATION.cff) and under
**Cite this repository** on GitHub.
