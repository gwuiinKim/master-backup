# Research backup

Two independent working snapshots: `nif/` and `vectordb/`. They include NVMeVirt and SPTAG source, selected custom SPDK code, scripts, notes, and small analysis results.

Original upstream repositories and local base commits (both snapshots):

- NVMeVirt: https://github.com/snu-csl/nvmevirt.git — `d7b0a74407e344feb60315f272c6d5d680e0c428`
- SPTAG: https://github.com/microsoft/SPTAG — `b9a742f709bc64eafbadd1e58fac5d2acd0819fc`
- SPDK: https://github.com/spdk/spdk — `9955c495081610fedc3e1cb07d7ec79c40a0a1fb`

The source files include local changes and selected previous versions; Git history is not included. SPDK is partial and must be obtained separately to build. Boost, binaries, archives, generated build directories, and text files over 5 MiB (including large vector/posting tables) are excluded. The source snapshots do not guarantee a self-contained or reproducible build.
