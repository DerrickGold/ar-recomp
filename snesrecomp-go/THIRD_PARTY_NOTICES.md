# Third-party notices

## Snaggletooth S-DSP accuracy core

The runner's slot-accurate S-DSP implementation contains code adapted from
[Snaggletooth](https://github.com/etroimcasso/Snaggletooth) by Eric Tomasso,
from commit
[`65668997ed58fe78cfcef1e53c0020bd92d0d287`](https://github.com/etroimcasso/Snaggletooth/commit/65668997ed58fe78cfcef1e53c0020bd92d0d287).
Snaggletooth is licensed under the MIT License, copyright (c) 2026 Eric
Tomasso.

The adapted local files are:

- `runtime/src/snes/accuracy/dsp.cpp`, from upstream `src/dsp.cpp`;
- `runtime/src/snes/accuracy/include/snaggletooth/apu/dsp.h`, from upstream
  `include/snaggletooth/apu/dsp.h`;
- `runtime/src/snes/accuracy/generated/envelope_counter_tables.inc`, from the
  upstream `src/generated/envelope_counter_tables.inc`; and
- `runtime/src/snes/accuracy/generated/gauss_table.inc`, from upstream
  `src/generated/gauss_table.inc`.

The verbatim upstream license is retained at
[`runtime/licenses/Snaggletooth-LICENSE.txt`](runtime/licenses/Snaggletooth-LICENSE.txt)
and is installed with both the source-built and binary runner SDKs.

The runner bridge, five-bank extended-voice topology, gain routing, shared echo
injection, serialization, PCM buffering, resampling, and host-facing APIs were
implemented in this repository and are not represented as Snaggletooth code.

## Snaggletooth uPD77C25 core

The DSP-1 cartridge coprocessor's processor model is code from the same
project, from commit
[`ff6313f23fe32bc1041700ea5331f2c6b4bb4503`](https://github.com/etroimcasso/Snaggletooth/commit/ff6313f23fe32bc1041700ea5331f2c6b4bb4503),
under the same MIT License and copyright. The local files are unmodified
copies:

- `runtime/src/snes/accuracy/upd77c25.cpp`, from upstream `src/upd77c25.cpp`;
  and
- `runtime/src/snes/accuracy/include/snaggletooth/upd77c25/upd77c25.h`, from
  upstream `include/snaggletooth/upd77c25/upd77c25.h`.

The DSP-1 device around it (`runtime/src/snes/dsp1.cpp`: firmware layouts,
the synchronous wait-for-host stepping, and the cartridge ports) was
implemented in this repository. The chip's program is Nintendo's and is not
part of this module: the player supplies it, as with the game ROM.

The ahead-of-time translator (`internal/upd77c25`) and the helpers its output
calls (`runtime/include/snesrecomp/dsp1_program.h`) were written in this
repository against that core's behaviour: the flag, arithmetic and host-port
rules restate the core's, and are covered by the same notice. A translated
program is derived from the player's image and is never part of this module.

## Other compatibility acknowledgements

The runtime provenance record identifies two small engine-neutral designs by
Jrickey used under their MIT OR Apache-2.0 terms: the shadow-verifier design in
`runtime/src/snes/audio_shadow.h` and the present-only color transform in
`runtime/src/snes/color_lut.h`. Their source-level notices are retained.

Historical projects that informed the recompiler ecosystem but whose code is
not distributed as part of this module are credited in
[`ATTRIBUTION.md`](ATTRIBUTION.md).
