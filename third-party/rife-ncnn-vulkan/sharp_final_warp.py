# sharp_final_warp.py src.param dst.param: adds inputs in3/in4 that feed only the final warps, so in0/in1
# drive motion estimation alone and the output is still warped from the sharp frames.
import sys
src, dst = sys.argv[1], sys.argv[2]
lines = open(src).read().rstrip('\n').split('\n')
layers, blobs = map(int, lines[1].split())
body = lines[2:]
final = {}
for i, l in enumerate(body):
    f = l.split()
    if f[0] == 'rife.Warp':
        for n, name in (('in0', 'in3'), ('in1', 'in4')):
            if f[4].startswith(n + '_splitncnn'):
                final[n] = (i, f[4], name)
for n, (i, blob, name) in final.items():
    body[i] = body[i].replace(' ' + blob + ' ', ' ' + name + ' ', 1)
    for j, l in enumerate(body):
        f = l.split()
        if f[0] == 'Split' and f[4] == n:
            outs = [b for b in f[5:] if b != blob]
            body[j] = '%-24s %-24s 1 %d %s %s' % (f[0], f[1], len(outs), n, ' '.join(outs))
k = next(i for i, l in enumerate(body) if l.split()[:2] == ['Input', 'in2'])
body[k + 1:k + 1] = ['%-24s %-24s 0 1 %s' % ('Input', name, name) for name in ('in3', 'in4')]
open(dst, 'w').write('\n'.join([lines[0], '%d %d' % (layers + 2, blobs)] + body) + '\n')
print('final warps:', {n: b for n, (i, b, _) in final.items()})
