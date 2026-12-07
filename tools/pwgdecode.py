"""Decode PWG Raster with CUPS's own reader and compare with a .pgm.

    python3 -I tools/pwgdecode.py FILE.pwg [FILE.pgm | FILE.png]

libcups2 reads a "RaS2" file through cupsRasterOpen and returns each
page's header in a cups_page_header2_t - the same fields as the file, in
host order - and the decoded rows through cupsRasterReadPixels. So this
is a decoder written by somebody else, which is the point: a check of
pwg.c against this project's own reading of the standard could only say
the two readings agree.

Without a .pgm it prints the header and the ink; with one it compares
every pixel and exits non-zero on the first difference; with a .png it
writes the first page there at a quarter of its size, to look at.
"""
import ctypes, ctypes.util, os, struct, sys

lib = ctypes.CDLL(ctypes.util.find_library('cups') or 'libcups.so.2')
lib.cupsRasterOpen.restype = ctypes.c_void_p
lib.cupsRasterOpen.argtypes = [ctypes.c_int, ctypes.c_int]
lib.cupsRasterReadHeader2.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
lib.cupsRasterReadPixels.restype = ctypes.c_uint
lib.cupsRasterReadPixels.argtypes = [ctypes.c_void_p, ctypes.c_char_p,
                                     ctypes.c_uint]
lib.cupsRasterClose.argtypes = [ctypes.c_void_p]

fd = os.open(sys.argv[1], os.O_RDONLY)
r = lib.cupsRasterOpen(fd, 0)              # CUPS_RASTER_READ
if not r:
    sys.exit('cupsRasterOpen refused the file')
want = png = None
if len(sys.argv) > 2 and sys.argv[2].endswith('.png'):
    png = sys.argv[2]
elif len(sys.argv) > 2:
    raw = open(sys.argv[2], 'rb').read()
    head, _, pix = raw.partition(b'255\n')
    ww, hh = map(int, head.split()[1:3])
    want = (ww, hh, pix)

hdr = ctypes.create_string_buffer(4096)
page, bad = 0, 0
while lib.cupsRasterReadHeader2(r, hdr):
    page += 1
    f = lambda off: struct.unpack('=I', hdr.raw[off:off + 4])[0]
    w, h, bpl = f(372), f(376), f(392)
    print('page %d: %dx%d at %dx%d dpi, %d bits, colour space %d, '
          'bytes/line %d, page %dx%d pt, %s' % (
              page, w, h, f(276), f(280), f(388), f(400), bpl, f(352),
              f(356), hdr.raw[1732:1796].split(b'\0')[0].decode()))
    if f(272):
        s = lambda off: struct.unpack('=i', hdr.raw[off:off + 4])[0]
        print('  duplex, tumble %d, cross-feed %d, feed %d' % (
            f(368), s(456), s(460)))
    line = ctypes.create_string_buffer(bpl)
    rows = []
    for y in range(h):
        if lib.cupsRasterReadPixels(r, line, bpl) != bpl:
            sys.exit('short read at row %d' % y)
        rows.append(line.raw)
    pix = b''.join(rows)
    print('  ink %d dark pixels' % sum(1 for b in pix if b < 128))
    if png and page == 1:
        from PIL import Image
        im = Image.frombytes('L', (w, h), pix)
        im.reduce(4).save(png)
        print('  written to %s at a quarter size' % png)
    if want and page == 1:
        if (w, h) != want[:2]:
            sys.exit('size %dx%d, expected %dx%d' % (w, h, want[0], want[1]))
        if pix != want[2]:
            i = next(i for i in range(len(pix)) if pix[i] != want[2][i])
            sys.exit('pixel %d,%d is %d, expected %d' % (
                i % w, i // w, pix[i], want[2][i]))
        print('  identical to %s' % sys.argv[2])
lib.cupsRasterClose(r)
if page == 0:
    sys.exit('no page')
