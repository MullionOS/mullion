# Indeo Video 3 (IV31, IV32): what the decoder reads

Working notes, December 2026. Read off Intel's own decompressor,
IR32.DLL 3.22.01.43 from the Video for Windows 1.1 runtime (151,040
bytes), by disassembly - decided by the person whose project this is on
14 December 2026, as an amendment to decision 8 for non-Microsoft codec
binaries. Every statement here names the code it was read from as
`segment:offset` in IR32.DLL. Nothing of the DLL is copied into the
tree: the tables are computed from the rules below, and what no rule
found is read at run time from the machine's own IR32.DLL.

## The way in

- DriverProc is export 2, seg6:0000. ICM_DECOMPRESS (0x400D) reaches
  seg7:0714, with a far pointer to the ICDECOMPRESS block at [bp+0Ah]
  and the driver's state, a near pointer in its DGROUP, at [bp+0Eh].
- seg7:0714 reads `lpInput` (ICDECOMPRESS + 8) and checks the FRAME
  HEADER, sixteen bytes at the start of the compressed frame:

      +0   dword   frame number (compared with state+457h at seg5:071E)
      +4   dword   (part of the checksum)
      +8   dword   check: must equal d[+0] ^ d[+4] ^ d[+0Ch] ^ 46524D48h
      +0Ch dword   size; must be greater than 10h

  A failed check answers ICERR_ERROR (-100).
- After a skip test (seg7:08C0) it far-calls seg5:06C8 with the state,
  the ICDECOMPRESS pointer and the call's flags. That is the decoder.

## The frame data (at lpInput + 10h), from seg5:06C8

      +0   word    version: must be 20h (32), else the frame is refused
      +2   word    flags
                   bit 1 (2):  nothing to decode (seg5:0784)
                   bits 0,2 (5): tested with the frame number (seg5:0738)
                   bit 4 (10h), bit 5 (20h): how motion vectors are
                     halved, see below
      +3   byte    bit 0 tested at seg5:074E; bit 1 written by the
                   decoder from state+42Ch (seg5:07CD)
      +4   dword   compared with 80h (seg5:0790, 07F0): a frame whose
                   value is 80h takes another path - not yet read
      +8   byte    passed (sign-extended) to seg3:0505 with +20h's
                   address and a table in the state's work block
      +18h dword   offset, from the frame data, of the MOTION VECTOR
                   table (seg5:07FD)
      +20h ...     what seg3:0505 is handed (not yet read)

## Motion vectors (seg5:07FD to 0960)

At frame data + dword[+18h]: a word COUNT, then COUNT pairs of signed
bytes, the first read as `a` and the second as `b`. Each becomes a
dword in the work block at state+452h:

    offset = (a' * 176 + b') * 4 + 2 * (b' & 1) + (a' & 1)

where a' and b' are a and b halved (arithmetic shift) or not by the
flags word: bits 4 and 5 both set halve both (seg5:0841); bit 4 alone
halves only `b` (seg5:08EC); bit 5 alone halves only `a` (seg5:096B);
the fourth case is at seg5:09E2, not yet read. The low bits are taken
AFTER the halving. What 176 and the factor of four mean is not yet
known - the work block's layout has to be read first.

## The planes (seg5:07D9 to 0ACC)

The decoder walks a pointer down from frame data + 18h in steps of four
while a counter runs 2, 1, 0: so **+10h, +14h and +18h are three
dwords, the offsets of planes 0, 1 and 2** from the start of the frame
data. Each plane's data begins with the motion vector table above (its
own count and pairs), and what follows the pairs is the plane's
bitstream (seg5:08C7 keeps that position).

Each plane has two buffers in the work block. Byte +3 bit 1 chooses
which is drawn into and which is the reference: set, the plane's own
index is current and index + 3 the reference; clear, the other way
round (seg5:0A60).

Each plane is handed to seg3:0610 (seg5:0ABD), with: the motion vector
table built above (work + 400h for planes 1 and 2, + 1A00h for plane
0 - to be checked against which plane is which), the bitstream, the
two buffer indices and the plane index.

## seg3 is 32-bit code, copied and patched

seg5:0106 copies seg3 into a new global block and makes a code alias
(KERNEL.171), and the routines in it start `66 33 C0 B8 CC CC CC CC`:
32-bit code (disassemble with `-m i386`) whose `CC` placeholders are
filled at setup. Constants seen in the template - the row pitch 0B0h
below - may therefore be patched; the setup has to be read before any
constant in seg3 is trusted.

## The plane decoder, seg3:0610 (first reading)

- **Bits** come from the bitstream a byte at a time, most significant
  first, through the usual sentinel: BL starts 80h, `add bl,bl` shifts
  a bit out into the carry, and when the byte is used up the next is
  loaded and shifted with a 1 behind it (seg3:0760 to 0782). The second
  bit of a pair is read without a refill check (seg3:076A), so **codes
  are two bits and never straddle a byte**.
- **A cell tree**: 00 and 01 split the current cell (one doubles CL,
  the other CH: the two directions), and a leading 1 ends the split
  (seg3:0784). ECX carries the cell's size, EDI a node number, ESI
  which tree is being read.
- **A leaf reads a motion vector index**, a byte, scaled by four into
  the table seg5 built (seg3:079A).
- **Pixels are seven bits, four to a dword**: every averaged result is
  masked with 7F7F7F7Fh (seg3:0943). Copies run in bands of four rows
  whose rows are 0B0h bytes apart in the template (seg3:08B2); the
  variant at seg3:0900 averages two rows - a half-pixel vertical move.

## Strips, and what the output is (seg3:4F40, the IF09 converter)

- There are only nine `CC CC CC CC` placeholders in seg3, one at the
  start of each routine (0000, 0360, 0505, 0610 and the five
  converters), and no table anywhere in the module lists the sites of
  the 0B0h constants. So **0B0h (176) really is the row pitch** of a
  decode buffer, not a value patched at setup.
- Both the decoder (seg3:0632 to 06E5) and the converter (seg3:4F70)
  walk a zero-terminated LIST of selectors, one buffer each. So a plane
  is held as vertical STRIPS, each in its own segment with rows 176
  bytes apart. My reading is 160 pixels wide plus margins - to confirm
  against a film wider than one strip.
- A strip's height and width are at DGROUP offsets 0DC80h and 0DC84h of
  the plane code's data (seg3:506D, 5068).
- IF09 out (seg3:507B): each stored dword is shifted left once, so
  **the decoder's seven-bit pixels become eight-bit output by
  doubling**; the luma rows are copied, then the chroma at a quarter of
  the height and width (seg3:509E, 50AB).

## Cell geometry (seg14:0000, called from seg5:04A1 to 05D2)

Built once per plane, and again for a plane's last, narrower strip:

    seg14:0000(table, height, stripw, pitch, width, stripw, flag)

luma: strip width 160 (0A0h), pitch 176 (0B0h); chroma: 40 (28h)
wide, pitch 176, and the chroma plane is `((w / 4) + 3) & ~3` by
`((h / 4) + 3) & ~3`. The last strip of a plane is
`(width - 1) % strip + 1` wide (seg5:0509, 05B7). `flag` is set for a
luma width of 321 to 480 and makes three strips count as two below
(seg14:007D, 00DE) - an edge case the films on hand do not reach.

A cell is named by two binary-heap indices, one per direction: CH
across, CL down. Index 1 is the whole extent; a split of index n gives
2n and 2n+1. The table holds, per index:

    +000h  byte   height in rows / 4        (CL)
    +100h  byte   width in pixels / 4       (CH)
    +200h  byte   which strip               (CH)
    +300h  dword  y offset, rows * pitch    (CL)
    +700h  dword  x offset in pixels        (CH)

A size under 4 is marked 63h (99) and its offset 0F423Fh: never a
valid cell. Sizes split by one rule in both directions (seg14:0165):

    size > 8:  first = ((size + 8) / 16) * 8, second = size - first
    else:      second = size / 2,             first = size - second

Horizontally, the first levels of the tree divide the width among the
strips: with S strips and P the power of two at or above S, indices P
to 2P-1 are the strips, each the strip width, and indices below P have
no size. An offset that reaches the full extent wraps to nought, which
is what makes each level start again at the left (seg14:0228).

## The trees (seg3:0760 to 07B9, and 0C19 to 0C6A)

Two-bit codes, two trees nested:

- MC tree (ESI = 0): `00` splits down (CL), `01` splits across (CH);
  `10` is a leaf with no motion vector, `11` a leaf followed by a BYTE
  indexing the plane's motion vector table (seg3:079A). A leaf starts
  a VQ tree over the same cell.
- VQ tree (ESI > 0): `00` and `01` split the same way; a code starting
  `1` is a leaf, handled at seg3:07BB.
- The path is two bits a level in EDI: a split appends 00 (across) or
  10 (down) and doubles that index; finishing a first child sets the
  low bit and steps the index to its sibling; finishing a second child
  pops two bits and halves the index back. Entering a VQ tree pushes
  `01` and sets ESI to 1, which doubles per VQ level and halves back;
  popping that marker at ESI = 1 returns to the MC tree. The plane
  ends when the path is empty (seg3:0C71).

## A VQ leaf (seg3:07BB)

- The cell's strip buffer is chosen through +200h; its position is
  +300h[CL] + +700h[CH]; a cell on the top row is flagged
  (seg3:0819), because there is no row above it to predict from.
- With a motion vector, the cell is first COPIED from the reference
  buffer at the vector's offset: whole-pixel (seg3:08B2), half-pixel
  down (seg3:0900, averaging rows) or across (seg3:09D8); without one
  (seg3:0B8A), not yet read.
- Then the leaf's second bit (seg3:09B0): `1` means VQ data follows
  (seg3:0D90); `0` reads one more pair, of which `01` marks the cell's
  rows in a per-row map (seg3:0BE6) and `00` ends the cell.
- After the whole plane, strip edges are copied into each other's
  margins (seg3:0C71 to 0D73) so that a vector can reach past a
  strip's edge.

## VQ data (seg3:0D90)

One byte: the high nibble is the MODE, the low nibble the CODEBOOK.
The codebook is 2048 bytes into a table area (`cb << 11`, seg3:0DA5):
two tables of 256 dwords, at +000h and +400h, each dword four deltas,
one per pixel of a four-pixel row. Two jump tables by mode, one taken
when the codebook's bit 3 is set (seg3:0DB8) and one when it is clear
(seg3:0E30):

    mode   cb < 8    cb >= 8
    0      0E7B      0DF0 then 0E7B? (to read)
    1      0E68      0E68
    3      143F      0DF0
    4      142C      142C
    10     1BB1      0DF0
    11     1868      1868
    12     1855      1855
    other  1BB0, the error path

Modes 0 and 1 differ only in which table set they add (seg3:0E6E and
0E7B: ESI += 0E1D0h or 0E1B4h, FS chosen with it).

### Modes 0 and 1 (seg3:0E8C to 1189)

- A cell is done in bands of four rows; across a band, one four-pixel
  column at a time (CL counts them).
- Each row of a column takes ONE BYTE. Below F8h it indexes the
  codebook: rows 0 and 2 the table at +400h (seg3:0FF5, 10D3), rows 1
  and 3 the one at +000h (seg3:1064, 1140?). The dword is ADDED to the
  prediction, four pixels at once.
- The prediction: with no motion vector, the row above (seg3:0E9C,
  `[edi-0B0h]`), so row 0 from the band above and each row from the
  one before; with a vector, the copied pixels of that row
  (seg3:118E, `[edi]`).
- **The escape**: if the sum's bit 31 is set, the entry was a half
  entry - the next byte indexes again and its word at +402h (+002h for
  the odd rows) is added to the low two pixels, after XOR 80008000h
  takes the marker bits off (seg3:0FFD to 1011). So an entry with the
  top bit of its bytes 1 and 3 set means "two pixels; the other two
  come from the next byte".
- F8h and above are eight special codes, through a table per row
  (seg3:0EB4 for row 0: F8 263E, F9 0ED4, FA 0EDA, FB 0F00, FC 0FC2,
  FD 0FD0, FE 112C, FF 10C6) - not yet read.
- After a band: the per-row map pointer moves on a row (seg3:116A) and
  EDI to the next band; after the last band, the next cell (seg3:0C19).

## Where the codebooks come from

**Generated once (seg3:0360) from definitions in seg42 at 12h**, 24
of them, 1482h bytes in all, ending with a zero byte at seg42:1494:

    n            count of pairs
    n * (a, b)   signed bytes
    m            signed: |m| first pairs make the quads; negative swaps
                 which pair is the outer loop (seg3:0476)

For codebook c, at 800h * c in the generated block (two halves at +000h
and +400h holding the same entries; a parallel set at +C000h feeds the
modes that double pixels):

- entries 0 to n-1, the HALF entries: the dword
  `(sext(a) + (b << 8)) << 16`, with 80h XORed into byte 3 as the
  marker (seg3:03B4 to 03C9) - a delta for the two pixels in the high
  word, which an escape completes;
- entries n onward, the WHOLE entries: for each pair i and j of the
  first |m| (i outer if m > 0, j outer if not), the low word of half
  entry i and the high word of half entry j summed as dwords, markers
  off (seg3:041B to 0438);
- the +C000h set holds pixel-doubled forms (seg3:03D1 to 03FB): a, a,
  b, b in the bytes, marker on bit 31 of the escape form.

**Per frame (seg3:0505)** the 16 bytes at frame data + 20h build 16
slots: byte k's high nibble names the codebook whose +000h half goes
to slot k's +000h, its low nibble the one whose half goes to +400h; a
zero byte leaves the slot as it was. Mode 1 reads these slots. Mode 0
reads the generated codebooks directly, from frame byte +8 times 800h
on (seg3:054C).

Deltas are ADDED AS WHOLE DWORDS to packed seven-bit pixels; the
decoder here does the same arithmetic, which makes it bit-exact by
construction rather than by care.

## Checked against ffmpeg (14 December 2026)

A Python prototype written from the above decodes the first 30 frames
of `iv32_mplayer.avi` (320x240, IV32) **identical to ffmpeg's yuv410p,
all three planes, every pixel**, with output = stored seven-bit value
times two. What that settled or corrected:

- Plane 0 at +10h is Y, plane 1 at +14h is V, plane 2 at +18h is U.
- The motion vector table starts at plane data + 4 (a dword count).
- Byte +3 bit 1 set: draw into buffer B, reference buffer A; clear: the
  other way round. Frames whose byte +3 bit 0 is clear are never used
  as references - the buffer they drew into is drawn over next.
- A vector is (rows, pixels); halving per the flags as above; the
  dword offset's bits 0 and 1 are the half-pixel flags.
- Special codes are emulated exactly as the driver keeps them: a row's
  code at `[p + row]` from the column's start, escapes moving p, FC and
  F9 toggling a bit and leaving their byte for the next block, and the
  column's p advancing by four only when all four rows were coded.
- FE at row r: rows r to 2 as predicted, row 3 coded from the next
  byte. FF at row 0: rows 0 and 1 as predicted, rows 2 and 3 coded.
  FD/FC/FB at rows 1 to 3: the rest as predicted.
- Mode 10 (8x8): pair k's code gives rows 2k+1 (new) and 2k (the
  average with the row before, except the picture's first row); inter,
  the code's delta is added to BOTH rows of the pair over the motion
  copy. Its special codes mirror mode 0's per pair.
- With a vector, "as predicted" means the buffer is left as the copy.

Not yet seen in the film, so not yet checked: modes 1, 3, 4, 11, 12,
code F8, and half-pixel motion.

## The decoder written from this

`src/kernel/iv3.c`, over the driver's own memory: one segment per
strip, laid out as seg3:0000 lays it out - a guard row of 40h, the four
chroma buffers side by side 44 bytes apart, four rows of gap, and each
luma buffer behind a guard row of its own, 8 bytes of margin each side
- so a vector is applied as the driver applies it, a byte offset into
the strip. After each plane, seg3:0C71's margins: each strip's
neighbours' four edge pixels into its own, and the luma's outer edges
one pixel wider. `tools/iv3check.sh` compares it with ffmpeg: all 1479
frames of `iv32_mplayer.avi` identical, all three planes.

Two things the prototype had to learn before that:

- **Entries past a codebook's last are not empty.** The driver writes
  every dword of its 18000h-byte block with its own offset before
  generating (seg3:03A3), and a frame does index them.
- **The re-quantisation tables are indexed as one 1024-byte block**, so
  a pixel above 127 reads into the next codebook's table.

## What the tables are (14 December 2026)

The driver's 6.3 KB of tables, read as data, follow rules, worked out
one question at a time; `tools/mkiv3tab.py` computes them now:

- **Re-quantisation, table t, step s = t + 2**: round x to the nearest
  multiple of s, ties up, and take the level 64 + k*s inside that bin,
  clamped to 0..127. 1020 of 1024 bytes; the four that are not are t = 1
  at x = 7, 119, 120 and t = 4 at x = 8.
- **Books 8 to 15** are books 0 to 7 with every coordinate rounded to a
  multiple of the step, ties toward zero; book 8 alone clamps at 118.
- **Books 0 to 7**: each pair (a, b) stands for four entries, (a, b),
  (-a, -b), (b, a) and (-b, -a), so a book is a list of generators in the
  45 to 135 degree sector. Every generator is a point of a HEXAGONAL
  LATTICE - unit vectors at 45 and 105 degrees - at its own angle, with
  its distance N replaced by

      R(N) = sqrt(2) * (N + c * (N^4 - N)),   c = 0.016427

  then multiplied by the step, rounded, and kept if both coordinates are
  within 127. Any c in 0.0164242..0.0164298 gives the same bytes. That
  makes all 52, 42, 36, 31, 28, 26, 24 and 21 points of the eight books,
  none missing and none extra. R(1) is sqrt(2) exactly, so the inner
  ring is (1, 1) times the step.
- **Four extra diagonal points** (d, d) follow, at d = 6.1, 11.5, 21 and
  one value in 36.25..36.5 (36.4 will do), times the step, rounded half
  to even - which 11.5 at odd steps shows - and kept while d * step is
  at most 109 to 125 (not narrower than that from these books).
- **Books 20 to 23** are one book: (d, d) for d = 2, 6, 12, 20, 32 and 46,
  then zero pairs.

- **The order**: a book's generators are sorted by x*x - x*y + y*y of
  their ROUNDED coordinates at that step - the hexagonal lattice's own
  norm, which is also what a correlated pair of pixel differences
  (rho = 1/2) ranks them by. No two keys tie in any book, and the three
  places where books 1 and 2 differ from book 0's order are rounding
  moving a key past its neighbour's. The four diagonal extras follow the
  sorted list.
- **m**, the byte after the pairs: the largest m with n + m*m <= F8h -
  the whole entries come after the n half entries, and a code from F8h
  up is a special code. Books 16 to 23 store it negated.

With those rules `tools/mkiv3tab.py` reproduces books 0 to 15 and 20
to 23 byte for byte, 20 of the 24, the only special case in them book
8's clamp at 118 - and `--check IR32.DLL` lists the driver's
differences, which are exactly books 8 and 16 to 19 and the four
re-quantisation bytes.

Not explained: books 16 to 19. They are trained-looking - the inner
points have the full symmetry and the outer ones only point inversion,
the coordinates are even (multiples of 4 in book 19), and a point on
its own mirror line appears twice. A frame reaches books 16 to 23 only
through a non-zero byte at frame data + 8; the IV32 film on hand has
zero there in all 1479 frames.

**So the run time takes them from the machine.** `iv3_tables` is handed
an image of IR32.DLL - mciavi.c looks in the system directory when an
Indeo 3 film is opened - finds codebook 0 and re-quantisation table 0
by their rule bytes, and keeps the driver's tables only if every
codebook but 16 to 19 is the rules' (book 8 allowed its 118) and the
re-quantisation tables differ in at most eight places, each a level
of its table within a step. With no DLL, a frame that reaches codebooks
16 to 19 is refused and the eight values are the rules'.

## Open

- IR32's YUV to RGB converters (seg3:2800 to 4F40): tables built at
  setup, code patched with the output pitch. BT.601 stands in.
- Modes 3, 4, 11 and 12, and code F8: no film on hand uses them;
  refused by name. Mode 1 and half-pixel motion are decoded and
  unchecked.
- The frame-number check at seg5:071E and the skip test at seg7:08C0,
  which matter only to frames decoded out of order.
