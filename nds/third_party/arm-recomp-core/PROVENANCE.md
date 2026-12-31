# Provenance

Initial contents were extracted from `mstan/ndsrecomp`'s
`recompiler/armv4t` directory.

The ARM/Thumb decode, IR, interpretation and C code emission are written for
this project, except where a section below says otherwise. Platform runtimes and
generated game code are intentionally outside this repository.

## Emulators

mGBA (MPL-2.0) and melonDS (GPL-3.0-or-later) served as oracles: the
interpreter's results were compared with theirs. Where a behaviour has no other
basis than such a comparison, a comment at that place says so. Where a public
document gives the rule, the comment names the document.

An audit on 2026-12-30 found two passages that follow the source code of these
projects:

- DS cycle costs in `profiles/armv5te_nds/arm_codegen.cpp`, from melonDS:
  which instructions pay for a code fetch, data accesses and internal cycles,
  how these are combined, and the internal cycles of some instructions. They
  were removed on 2026-12-30, because the MIT label was wrong for them and
  because costs of one console do not belong here. The code generator now asks
  a policy that the consumer supplies (`include/arm_recomp/cost_policy.hpp`).
  ndsrecomp carries the DS costs, under GPL-3.0-or-later.
- `mul_wait_cycles` in `common/arm_ir.cpp` and `profiles/armv4t_gba/arm_ir.cpp`,
  from the multiply wait macros in mGBA's `isa-inlines.h` (Copyright Jeffrey
  Pfau), which are under the
  [Mozilla Public License 2.0](https://mozilla.org/MPL/2.0/). It was replaced on
  2026-12-30 by `include/arm_recomp/multiply_cycles.hpp`, written from ARM DDI
  0210C, 6.20, and, for the unsigned long multiplies, GBATEK. Its author (Claude
  Opus 5.6) worked from a description in prose and those documents, and opened
  neither the old function nor an emulator's source.

Earlier revisions in this repository's history still contain both passages
under a label that says MIT. That label did not apply to them.

## Contributors

All commits are by Matthew Stanley, except:

- Fabio Celeste: `a8802bb` (2026-09-13), `profiles/armv4t_gba/arm_codegen.cpp`
- James Doyle: `451580e` (2026-10-11), `profiles/armv4t_gba/arm_codegen.cpp`
  and `.h`
- DarthM: `9ae42c6` (2026-11-05), `common/interpreter_impl.h`

The repository was under the MIT License when they contributed. The section on
the AArch64 profile names the authors of that code.

## ALU primitives

The reusable ALU primitives derive from this core's existing common and GBA
instruction helpers. The portable sign-extension, instruction-operand shift and unsigned arithmetic-shift
forms also retain Matthew Stanley's 3dsrecomp helper contract at
`be2179f592ea730d44f93c53be94dd0e46c94816`. Instruction descriptor tables,
privileged state, memory systems and device behavior remain consumer-owned.

## Archived extraction candidate

Candidate: mstan/arm-recomp-core-candidate-20261124.
Root snapshot: b6057633532380f5718bc8a9fdf3f6b34c91e17a.

The candidate is fully absorbed or superseded as of bfcb8c8c29be4bed739f50876378ad08a1153dbe.
The historical extraction qualification is retained in QUALIFICATION.md.
Current implementation and licence/provenance statements supersede the
candidate snapshot; existing licence grants and third-party notices are
unchanged.
Both armv4t_gba and armv5te_nds retain standalone static-library targets in
CMakeLists.txt; the candidate requires no build restoration.

## AArch64 profile

`profiles/armv8a_aarch64` comes from LASRecomp (MIT, (c) 2026 Peiikai, `LICENSE.LASRecomp` there), revision
`f637469b2d36ad392f7299983702b102fd54ba86`: `tools/lifter.py`, `tools/simd_c.py`, `runtime/cpu.h`,
`runtime/simd.h`, `runtime/simd_fp.h`. The movable guest window in `lifter.py` (`DYN_BASE`) came to it from
LASRecompAndroid by mamcjr (MIT).
