# RadeonGL

RadeonGL is a `minigl.library` 29.1 for the ATI Radeon R200 family (Radeon
8500, 9000, 9100, 9200, 9250) on Picasso96, for AmigaOS 3.x. It draws with
the Radeon's own 3D engine and needs no Warp3D. It also has the dispatch
interface of the current MiniGL SDK, so programs built with that SDK run on
it unchanged, like on any other `minigl.library` 29.

## Source Code

RadeonGL is developed in its own repository:

[RadeonGL source repository](https://github.com/bubbob42/RadeonGL)

This branch links that repository as a Git submodule, `RadeonGL/`, pinned
to the latest release (0.6). To check out the branch with the source:

    git clone --branch Radeon --recurse-submodules https://github.com/SteffenHaeuser/MiniGL_Library_68k.git

You will find the build instructions, the full feature list and the GLQuake
benchmarks in the README of the RadeonGL repository.

## Download

The binary package, `RadeonGL.lha`, is on the
[releases page](https://github.com/bubbob42/RadeonGL/releases) of the
RadeonGL repository. It contains an Installer, manuals in English and
German, a card test, demos and the source.

## Status

Release 0.6. RadeonGL implements 100 of the 205 functions of
`minigl.library` 29.1: everything GLQuake uses, and more. Lighting, fog,
display lists, and contexts in a window or a bitmap are not implemented
yet. The RadeonGL README lists everything that is missing.

## Requirements

- A Radeon 8500, 9000, 9100, 9200 or 9250, driven by Picasso96 3.6 or
  newer with its Radeon driver (`Radeon.card`).
- A 68040 or 68060 with FPU, or a 68020 or 68030 with a 68881 or 68882
  (a second build). The Installer picks the right one.
- AmigaOS 3.1 or newer (tested on 3.2).

## Licence

RadeonGL's `minigl.library` contains MiniGL (the library shell and the 29.1
programming interface), so it is under the Hyperion MiniGL Open Source
License. RadeonGL's own code is also available under the MIT licence. The
details are in the RadeonGL repository's `LICENSE`.

## Made with AI

RadeonGL was made with the help of AI. Claude, an AI model by Anthropic,
wrote most of its code, its tests and its documentation, working under the
direction of Marcus Gerards, who made the design decisions. Every release
was tested on real hardware.

## Author

Marcus Gerards. Thanks to Steffen Häuser for `minigl.library` 29.1, its
dispatch interface and its SDK, and to Thomas Richter for Picasso96 3 and
its Radeon driver.
