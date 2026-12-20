# Third-party notices

The Wwise stand-in (libAkSoundEngine.so) contains or adapts the following works. Their notices
must stay with any copy of the library or its sources.

## portmaster-unity-toolkit (MIT)

https://github.com/Producdevity/portmaster-unity-toolkit — the HIRC / STMG / WEM layouts of
`src/bank.c` are ported from `setup-rs/crates/wwise/src/{hirc,bnk,wem}.rs`, and the playback model
of `src/engine.c` (voices with a chain of nodes, continuous containers, music players walking
decision trees, playlists and entry/exit cues) follows `runtime/host/wwplay.c`.

```
MIT License

Copyright (c) 2026 wild1walker

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## ww2ogg (BSD-3-Clause)

https://github.com/hcs64/ww2ogg — the Wwise Vorbis to Vorbis method (setup header and packet
rebuild) reimplemented in `src/wvorbis.c`, and the packed aoTuV 6.03 codebook library
(`third_party/ww2ogg/packed_codebooks_aoTuV_603.bin`, embedded as `gen/codebooks_aotuv603.c`).
Full text: `third_party/ww2ogg/COPYING`.

```
Copyright (c) 2002, Xiph.org Foundation
Copyright (c) 2009-2016, Adam Gashlin
(BSD 3-clause: redistributions must retain this notice, the list of conditions and the
disclaimer; the names of the Xiph.org Foundation and contributors may not be used to endorse
derived products. See third_party/ww2ogg/COPYING.)
```

## stb_vorbis (public domain / MIT, dual-licensed)

https://github.com/nothings/stb — `third_party/stb/stb_vorbis.c`, Ogg Vorbis decoder by Sean
Barrett, used unmodified through its pushdata API (license text at the end of that file).

## Used for testing only (not part of the library)

- vgmstream-cli (ISC-style license) is downloaded by the developer to compare decodes
  (`test/compare_vgmstream.py`); nothing of it is in this repository.
- wwiser (no license) was read for knowledge of the bank format only; no code was taken.
- Wwise itself: nothing of Audiokinetic's code or data is in this repository. The export list and
  C prototypes (`gen/`) are generated from the game's P/Invoke declarations (names and types only).
