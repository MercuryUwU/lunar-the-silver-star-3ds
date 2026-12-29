# Drives the PC build from Python: from play import Play; p = Play(host, cue); p.load(..); p.run(60, 'R'); p.shot('x.png')
import os, subprocess, struct
class Play:
    def __init__(s, host, cue, *opt):
        s.p = subprocess.Popen([host, cue, '1', '-serve', *opt], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    def cmd(s, l):
        s.p.stdin.write(l + '\n'); s.p.stdin.flush(); r = s.p.stdout.readline()
        if not r: raise RuntimeError('host stopped at: ' + l)
        return r.strip()
    def run(s, n=1, b='-'): r = s.cmd(f'r {n} {b}').split(); s.frame, s.mpc, s.spc = int(r[0]), int(r[1], 16), int(r[2], 16); s.sp, s.talk, s.skipping = int(r[3], 16), int(r[4]), int(r[5]); return s
    def tap(s, b, hold=4, wait=20): return s.run(hold, b).run(wait)
    def load(s, f): assert s.cmd('load ' + f) == 'ok', f; return s
    def save(s, f): assert s.cmd('save ' + f) == 'ok'; return s
    def peek(s, a, n): return bytes.fromhex(s.cmd(f'peek {a:X} {n}'))
    def ppeek(s, a, n): return bytes.fromhex(s.cmd(f'ppeek {a:X} {n}'))
    def wpeek(s, a, n): return bytes.fromhex(s.cmd(f'wpeek {a:X} {n}'))
    def vpeek(s, a, n): return bytes.fromhex(s.cmd(f'vpeek {a:X} {n}'))
    def ppoke(s, a, b): assert s.cmd(f'ppoke {a:X} {b.hex()}') == 'ok'; return s
    def wpoke(s, a, b): assert s.cmd(f'wpoke {a:X} {b.hex()}') == 'ok'; return s
    def sregs(s): return [int(x, 16) for x in s.cmd('sregs').split()]
    def pad2(s, b='-'): assert s.cmd('pad2 ' + b) == 'ok'; return s
    def w(s, a): return struct.unpack('>H', s.peek(a, 2))[0]
    def l(s, a): return struct.unpack('>I', s.peek(a, 4))[0]
    def poke(s, a, b): assert s.cmd(f'poke {a:X} {b.hex()}') == 'ok'; return s
    def pic(s, ui=0, fn='/tmp/play%d.ppm' % os.getpid()):
        from PIL import Image
        s.cmd(('ui ' if ui else 'shot ') + fn); return Image.open(fn).copy()
    def shot(s, fn, ui=0): s.pic(ui).save(fn); return s
def sheet(ims, fn, cols=5, scale=1.0, labels=None):
    from PIL import Image, ImageDraw
    W, H = 320, max(i.height for i in ims); o = Image.new('RGB', (W * cols, (H + 10) * -(-len(ims) // cols)))
    d = ImageDraw.Draw(o)
    for k, i in enumerate(ims):
        x, y = k % cols * W, k // cols * (H + 10); o.paste(i, (x, y + 10)); d.text((x + 1, y - 1), str(labels[k] if labels else k), fill=(255, 255, 0))
    if scale != 1: o = o.resize((int(o.width * scale), int(o.height * scale)))
    o.save(fn)
