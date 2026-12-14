# Indeo Video 2.1 (RT21): what the decoder reads

Working notes, December 2026. Read off Intel's own decompressor,
IR21_R.DLL (77,664 bytes, SHA-256 fb4fe1e3...f8218), by disassembly,
under decision 8's second amendment. Every statement names the code it
was read from as `segment:offset` in IR21_R.DLL. Nothing of the DLL is
in the tree: what no rule makes is read at run time from the machine's
own copy (`rt21_tables`).

## The way in

- DriverProc is export 2, seg1:0010; messages 4005h on go through a
  jump table at seg1:006A, and ICM_DECOMPRESS (400Dh) reaches seg1:0C8A.
- The first message the driver handles calls seg1:0385, which turns
  segment 2 into 32-bit code through DPMI (seg1:0354) and builds the
  tables (seg1:204E).

## The frame (seg1:0C8A)

A 30h-byte header, then the bitstream:

    00  dword  frame number
    04  dword  a word at 6 is sometimes 1
    08  dword  check: d[0] ^ d[4] ^ d[0C] ^ "HMRF" (seg1:0D0D)
    0C  dword  bytes of data
    12  word   flags; bit 2 a key frame
    14  dword  bits of data
    22  word   the delta table, 0 to 3
    26  word   a version, 1 in the film on hand

**A frame whose check fails is refused** with -100 (seg1:137C) and
nothing decoded. The film on hand has two, frames 36 and 38, whose word
at 6 is 1 and left out of the check; ffmpeg decodes them, the driver
does not.

## The planes (seg1:1958)

Y at the picture's size, then V, then U at a quarter each way, one
after the other in the bitstream - each plane continuing from the bit
the last ended at. Y uses delta table `index`, V and U table
`index / 2` (seg1:19F1, 1A13).

## The bitstream and the code (seg2:0032, seg1:1D9A)

Read least significant bit first. A symbol is k one bits, a zero, then
n[k] bits of index read most significant first; it is entry
`cum[k-1] + index` of a list of 143 symbols. The class widths n, the
cumulative counts and the code lengths (k + 1 + n[k], at most 14) are
eight words each in the data segment, and the symbols follow, doubled.
The driver turns them into a 16K lookup on fourteen bits (seg1:1D9A)
and a table of lengths (seg1:1ECE); this decoder reads the bits one at
a time, which is the same code.

A symbol of 1 to 127 is a pair of deltas from the delta table; 129 to
144 is a run of 1 to 16 pairs.

## A plane (seg2:0000 key, seg2:0129 inter)

Pixels are taken in pairs along the rows, whatever the row length.

- **Key frame, first row**: a pair is the table's two values as pixels,
  80h plus the delta; a run is that many pairs of 80h.
- **Key frame, later rows**: each pixel is the one above it plus the
  delta, clamped to 0..255; a run copies from above. "Above" is the
  distance the first row's loop ended at (seg2:0089), which is the
  row's width unless a run carried it over.
- **Inter frame**: each pixel is itself plus the inter delta, clamped;
  a run leaves its pairs alone.

Both loops decode a symbol before testing the end.

## The tables (seg1:204E)

- The clamp (seg1:1F9C): clamp(v) for v from -128 to 383.
- The four key-frame delta tables are segments 3 to 6: 128 pairs of
  words, each 80h plus a delta; the first and last pairs zero, and
  between them the four-fold symmetric groups Indeo 3's codebooks have.
- **The inter tables are computed**, into segments 7 to 10 (seg1:1FE6):
  each delta d becomes `(3 * d) / 4`, truncated toward zero - `cwd`,
  `and dx, 3`, `add`, `sar 2`, a compiler's signed division by four.
  **ffmpeg rounds this down**, so on inter frames the two decode
  differently, and the difference carries until the next key frame.

## What the tables are

Worked out from the driver's own:

- **Tables 1 to 3 are table 0's base at three more scales**: one set of
  real values B, table k = B * 2^(k/4) truncated toward zero, 127 where
  that would pass it. No other scale fits; this fits all 256 values.
- **The base itself is not a rule.** It is seeded from the same
  hexagonal lattice as Indeo 3 - its shells have that lattice's
  membership, and its first points come in that lattice's order - but
  the off-axis points sit 1 to 3 degrees from their lattice directions,
  irregularly, which no radial stretch, per-coordinate stretch in either
  frame, or shared set of levels reproduces. It looks trained.
- **The order of the 143 symbols** keeps the pairs in table order and
  the runs in length order, with the runs among the pairs at positions
  2, 5, 8, 9, 12, 19, 22, 23, 28, ... - a frequency ranking.
- **The class widths** are 8 numbers of the code's design.

So `rt21_tables` takes those from the machine's IR21_R.DLL, finding the
code by its shape (every width, count, length and the symbol set
consistent) and the four tables by theirs (symmetric groups, one base at
four scales), and refuses a DLL where either is not exactly one.

## Checked

`tools/rt21check.sh`, against ffmpeg's yuv410p of the film on hand
(INDEO_TM.AVI, 160x120, 104 frames): decoding as ffmpeg does - deltas
rounded down, the header not checked - all 103 frames that are not an
empty repeat are identical, which says the bit reading, the code, the
runs and the tables are right. Decoding as the driver does, all 7 key
frames are identical and the rest differ by the rounding and the two
refused frames. The boot check decodes a made-up driver image and an 8
by 8 picture worked out on paper, 255 of 255.

## Open

- Two bits in the driver's own state, at 61h and 62h, that halve the
  planes' sizes (seg1:19A4, 19B6); what sets them is not read, and the
  film on hand does not need them.
- The driver's YVU9 to RGB converters; BT.601 stands in.
