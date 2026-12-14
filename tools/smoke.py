#!/usr/bin/env python3
"""smoke.py - every Windows program in a library, started in a boot of its
own, photographed, and its log read: a morning's worth of bug reports.

    python3 tools/smoke.py DIR [DIR ...] [--seconds 20] [--only NAME]
                           [--limit N] [--out build/smoke] [--trace MODULE]

**THE BUGS WERE BEING FOUND ONE PROGRAM AT A TIME**, by hand: start it,
read the log, photograph it. This does that for a whole library while
nobody watches. The folders named are packed into a FAT32 image labelled
LIBRARY and attached as a disk; every NE program in them that is not a
library gets one boot, under -snapshot so nothing it writes survives,
started by the kernel's own `opt/mullion/autorun` once the desktop is up.
After `--seconds` the screen is dumped and the boot ends.

From the log, from the moment the program was started, it keeps what a
person reading it would look for: entry points the module wants and this
kernel lacks, faults, message boxes the program put up, the system's own
refusals, how many windows were made, and whether the task ended. The
report ranks the refusals and missing entry points by how many programs
hit each one - which is the order to fix them in.

Runs in WSL with QEMU, mtools and dosfstools, on the ISO `make iso` left
and the test disks. The library is somebody's own and is never in this
tree; build/smoke is ignored by git.
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KEEP = False      # --keep: what a program writes stays on the test disks
KEYS = []        # --keys: monitor key names sent after the settle


def ne_kind(path):
    """'app' or 'lib' for an NE module, None for anything else."""
    try:
        with open(path, 'rb') as f:
            head = f.read(0x40)
            if len(head) < 0x40 or head[:2] != b'MZ':
                return None
            off = struct.unpack('<I', head[0x3C:0x40])[0]
            f.seek(off)
            ne = f.read(0x10)
    except OSError:
        return None
    if len(ne) < 0x10 or ne[:2] != b'NE':
        return None
    flags = struct.unpack('<H', ne[0x0C:0x0E])[0]
    return 'lib' if flags & 0x8000 else 'app'


def sh(cmd, **kw):
    return subprocess.run(cmd, shell=isinstance(cmd, str), check=True, **kw)


def build_library(dirs, img):
    """The folders, each under a short name of its own, on one image."""
    total = 0
    for d in dirs:
        for base, _, files in os.walk(d):
            for f in files:
                total += os.path.getsize(os.path.join(base, f))
    mb = max(64, int(total * 1.3 / 1048576) + 32)
    if os.path.exists(img):
        os.remove(img)
    sh(['truncate', '-s', '%dM' % mb, img])
    # One FAT32 partition from 1 MB, in an MBR written here: the kernel
    # mounts partitions, and a whole-disk filesystem is not one.
    sectors = mb * 2048 - 2048
    entry = struct.pack('<B3sB3sII', 0, b'\xfe\xff\xff', 0x0C,
                        b'\xfe\xff\xff', 2048, sectors)
    with open(img, 'r+b') as f:
        f.seek(446)
        f.write(entry + b'\0' * 48 + b'\x55\xaa')
    sh(['mkfs.vfat', '-F', '32', '-n', 'LIBRARY', '--offset', '2048', img,
        str(sectors // 2)], stdout=subprocess.DEVNULL)
    vol = '%s@@%d' % (img, 2048 * 512)
    tops = []
    for i, d in enumerate(dirs):
        top = 'LIB%02d' % (i + 1)
        sh(['mmd', '-i', vol, '::/' + top])
        for entry in sorted(os.listdir(d)):
            sh(['mcopy', '-s', '-n', '-i', vol, os.path.join(d, entry),
                '::/%s/' % top], stdout=subprocess.DEVNULL)
        tops.append((top, d))
    return tops, mb


def find_programs(tops):
    progs = []
    for top, d in tops:
        for base, _, files in os.walk(d):
            for f in sorted(files):
                p = os.path.join(base, f)
                if ne_kind(p) == 'app':
                    rel = os.path.relpath(p, d).replace('/', '\\')
                    progs.append(('%s\\%s' % (top, rel), p))
    return progs


def qemu_cmd(out, log, extra):
    return ['qemu-system-x86_64', '-vga', 'std'] + ([] if KEEP else ['-snapshot']) + [
            '-cdrom', os.path.join(ROOT, 'mullion.iso'),
            '-drive', 'file=%s,format=raw,if=ide,index=0'
            % os.path.join(ROOT, 'build/disk.img'),
            '-drive', 'file=%s,format=raw,if=ide,index=1'
            % os.path.join(ROOT, 'build/gpt.img'),
            '-drive', 'file=%s,format=raw,if=ide,index=3'
            % os.path.join(out, 'library.img'),
            '-boot', 'd',
            '-audiodev', 'none,id=snd0', '-device', 'AC97,audiodev=snd0',
            '-netdev', 'user,id=n0', '-device', 'e1000,netdev=n0',
            '-serial', 'file:' + log, '-serial', 'null',
            '-monitor', 'stdio', '-display', 'none',
            '-m', '512M', '-no-reboot'] + extra


def wait_for(log, pattern, seconds):
    end = time.time() + seconds
    rx = re.compile(pattern)
    while time.time() < end:
        try:
            with open(log, 'rb') as f:
                if rx.search(f.read().decode('latin1')):
                    return True
        except OSError:
            pass
        time.sleep(0.5)
    return False


def boot(out, log, extra, until, settle, ppm=None):
    """One boot: wait for `until` in the log, `settle` seconds more, a
    screendump if asked, and quit. Answers whether `until` was seen."""
    if os.path.exists(log):
        os.remove(log)
    q = subprocess.Popen(qemu_cmd(out, log, extra), stdin=subprocess.PIPE,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    seen = wait_for(log, until, 180)
    if seen:
        time.sleep(settle)
    try:
        n = 0
        for k in (KEYS if ppm else []):
            if k.startswith('wait='):
                time.sleep(float(k[5:]))
            elif k == 'shot':
                n += 1
                q.stdin.write(('screendump %s-%d.ppm\n' % (ppm[:-4], n)).encode())
                q.stdin.flush()
                time.sleep(2)
            elif k.startswith('mouse='):
                # a RELATIVE move, which is all the monitor's mouse is
                dx, dy = k[6:].split(',')
                q.stdin.write(('mouse_move %s %s\n' % (dx, dy)).encode())
                q.stdin.flush()
                time.sleep(1)
            elif k in ('click', 'dblclick'):
                for _ in range(2 if k == 'dblclick' else 1):
                    q.stdin.write(b'mouse_button 1\n')
                    q.stdin.flush()
                    time.sleep(0.05)
                    q.stdin.write(b'mouse_button 0\n')
                    q.stdin.flush()
                    time.sleep(0.1)
                time.sleep(1.5)
            else:
                q.stdin.write(('sendkey %s\n' % k).encode())
                q.stdin.flush()
                time.sleep(1.5)
        if ppm:
            q.stdin.write(('screendump %s\n' % ppm).encode())
            q.stdin.flush()
            time.sleep(2)
        q.stdin.write(b'quit\n')
        q.stdin.flush()
        q.wait(timeout=20)
    except (BrokenPipeError, subprocess.TimeoutExpired):
        q.kill()
    return seen


def library_letter(out):
    log = os.path.join(out, 'probe.log')
    boot(out, log, [], r'msg: entering message loop', 2)
    text = open(log, 'rb').read().decode('latin1')
    m = re.search(r'vfs: ([A-Z]): is LIBRARY on', text)
    return m.group(1) if m else None


NUM = re.compile(r'0x[0-9a-fA-F]+|\b\d+\b')
REFUSAL = re.compile(r'not here|refused|is not one|not implemented|cannot |'
                     r'no such|not yet|not decoded|is not supported|unknown')


def read_run(log):
    text = open(log, 'rb').read().decode('latin1').replace('\r', '')
    i = text.find('autorun: "')
    after = text[i:] if i >= 0 else ''
    r = {'started': False, 'answer': None, 'missing': [], 'faults': [],
         'boxes': [], 'refusals': [], 'windows': 0, 'ended': False}
    m = re.search(r'autorun: WinExec answered (-?\d+)', after)
    if m:
        r['answer'] = int(m.group(1))
        r['started'] = r['answer'] >= 32
    lines = after.split('\n')
    in_missing = False
    for ln in lines:
        if re.match(r'w16: ".*" wants \d+ entry points', ln):
            in_missing = True
            continue
        if in_missing:
            mm = re.match(r'w16:   (\S+)', ln)
            if mm:
                r['missing'].append(mm.group(1).rstrip(','))
                continue
            in_missing = False
        if 'FAULT' in ln:
            r['faults'].append(ln.strip())
        elif ln.startswith('dlg: MessageBox'):
            r['boxes'].append(ln[len('dlg: MessageBox '):].strip())
        elif ln.startswith('usr: window '):
            r['windows'] += 1
        elif re.search(r'task: context \d+ finished', ln):
            r['ended'] = True
        if REFUSAL.search(ln) and not ln.startswith('autorun'):
            r['refusals'].append(NUM.sub('#', ln.strip())[:140])
    r['refusals'] = sorted(set(r['refusals']))
    return r


def status(r):
    if r['answer'] is None:
        return 'NO START'
    if r['faults']:
        return 'FAULT'
    if not r['started']:
        return 'REFUSED' if r['missing'] else 'NOT RUN'
    if r['boxes']:
        return 'MESSAGE'
    if r['ended'] and not r['windows']:
        return 'ENDED'
    return 'RUNNING'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('dirs', nargs='+')
    ap.add_argument('--seconds', type=int, default=20)
    ap.add_argument('--only')
    ap.add_argument('--limit', type=int, default=0)
    ap.add_argument('--out', default=os.path.join(ROOT, 'build/smoke'))
    ap.add_argument('--trace', help='a module to trace call by call')
    ap.add_argument('--tracecalls', help='only these calls, comma separated')
    ap.add_argument('--watch', help='MODULE:OFFSET, a DGROUP word watched for writes')
    ap.add_argument('--fwcfg', action='append', default=[],
                    help='NAME=VALUE, another opt/mullion/NAME for the kernel')
    ap.add_argument('--keys', default='', help='monitor keys after the settle; '
                    'wait=N pauses, shot takes a picture')
    ap.add_argument('--keep', action='store_true',
                    help='keep what the program writes on the test disks')
    ap.add_argument('--args', default='', help='appended to the command line')
    ap.add_argument('--cmd', help='run this one command line instead of the '
                    "library's programs - one already installed, say")
    a = ap.parse_args()
    global KEEP, KEYS
    KEEP, KEYS = a.keep, a.keys.split()
    out = os.path.abspath(a.out)
    os.makedirs(os.path.join(out, 'log'), exist_ok=True)
    os.makedirs(os.path.join(out, 'png'), exist_ok=True)

    tops, mb = build_library([os.path.abspath(d) for d in a.dirs],
                             os.path.join(out, 'library.img'))
    progs = find_programs(tops)
    if a.only:
        progs = [p for p in progs if a.only.lower() in p[0].lower()]
    if a.limit:
        progs = progs[:a.limit]
    if a.cmd:
        progs = [(None, a.cmd)]
    letter = library_letter(out)
    print('smoke: %d programs, a %d MB library on %s:' % (len(progs), mb,
                                                       letter or '?'))
    if not letter:
        print('smoke: the LIBRARY volume was not mounted; see probe.log')
        return 1

    results = []
    for n, (dos, host) in enumerate(progs, 1):
        cmdline = (a.cmd if dos is None else '%s:\\%s' % (letter, dos)) \
            + (' ' + a.args if a.args else '')
        log = os.path.join(out, 'log', '%03d.log' % n)
        ppm = os.path.join(out, 'png', '%03d.ppm' % n)
        t0 = time.time()
        extra = ['-fw_cfg', 'name=opt/mullion/autorun,string='
                 + cmdline.replace(',', ',,')]
        if a.trace:
            extra += ['-fw_cfg', 'name=opt/mullion/trace,string=' + a.trace]
        if a.tracecalls:
            extra += ['-fw_cfg', 'name=opt/mullion/tracecalls,string=' + a.tracecalls.replace(',', ',,')]
        if a.watch:
            extra += ['-fw_cfg', 'name=opt/mullion/watch,string=' + a.watch]
        for kv in a.fwcfg:
            k, v = kv.split('=', 1)
            extra += ['-fw_cfg', 'name=opt/mullion/%s,string=%s' % (k, v.replace(',', ',,'))]
        boot(out, log, extra,
             r'autorun: WinExec answered', a.seconds, ppm)
        png = ppm[:-4] + '.png'
        for extra_ppm in sorted(f for f in os.listdir(os.path.dirname(ppm))
                                if f.startswith(os.path.basename(ppm)[:-4] + '-')
                                and f.endswith('.ppm')):
            ep = os.path.join(os.path.dirname(ppm), extra_ppm)
            subprocess.run([sys.executable, '-I',
                            os.path.join(ROOT, 'tools/ppm2png.py'), ep,
                            ep[:-4] + '.png'], stdout=subprocess.DEVNULL)
            os.remove(ep)
        if os.path.exists(ppm):
            subprocess.run([sys.executable, '-I',
                            os.path.join(ROOT, 'tools/ppm2png.py'), ppm, png],
                           stdout=subprocess.DEVNULL)
            os.remove(ppm)
        r = read_run(log)
        r.update(n=n, dos=cmdline, host=host, status=status(r),
                 png=os.path.basename(png), secs=int(time.time() - t0))
        results.append(r)
        print('%3d/%d %-8s %s (%d s)' % (n, len(progs), r['status'], cmdline,
                                         r['secs']), flush=True)
        report(out, results, letter)
    return 0


def report(out, results, letter):
    by = {}
    for r in results:
        by.setdefault(r['status'], []).append(r)
    miss, refu = {}, {}
    for r in results:
        for m in set(r['missing']):
            miss.setdefault(m, []).append(r['n'])
        for f in r['refusals']:
            refu.setdefault(f, []).append(r['n'])
    w = []
    w.append('# Smoke test, %s\n' % time.strftime('%Y-%m-%d %H:%M'))
    w.append('%d programs from the LIBRARY volume on %s:. ' % (len(results),
                                                              letter))
    w.append(', '.join('%s %d' % (k, len(v)) for k, v in
                       sorted(by.items())) + '.\n')
    w.append('\n## Missing entry points, by how many programs want them\n')
    for m, ns in sorted(miss.items(), key=lambda x: -len(x[1]))[:60]:
        w.append('- **%s** - %d: %s' % (m, len(ns), ' '.join(map(str, ns[:20]))))
    w.append('\n## Refusals in the log, by how many programs hit them\n')
    for f, ns in sorted(refu.items(), key=lambda x: -len(x[1]))[:80]:
        w.append('- %d: `%s` (%s)' % (len(ns), f, ' '.join(map(str, ns[:12]))))
    w.append('\n## Every program\n')
    w.append('| # | status | program | windows | message boxes, faults | picture |')
    w.append('|---|---|---|---|---|---|')
    for r in results:
        note = '; '.join((r['boxes'] + r['faults'])[:2]).replace('|', '/')
        w.append('| %d | %s | `%s` | %d | %s | [png](png/%s) |' % (
            r['n'], r['status'], r['dos'], r['windows'], note[:160], r['png']))
    with open(os.path.join(out, 'report.md'), 'w') as f:
        f.write('\n'.join(w) + '\n')


if __name__ == '__main__':
    sys.exit(main())
