# NeDO checkpoint -> MacroEngine nedo.bin (+ a numpy reference of the network for the GPU test).
import sys, struct, numpy as np, math
sys.path.insert(0, 'tools/nedo')
from load_pt import load
ck = load(sys.argv[1])['network']
W = 96
def pad4(n): return (n + 3) // 4 * 4
def dense(name, n_in, n_out):
    w = ck[name + '.weight'].astype(np.float32)  # (out, in)
    b = ck[name + '.bias'].astype(np.float32)
    t = np.zeros((pad4(n_in), pad4(n_out)), np.float32); t[:n_in, :n_out] = w.T
    bb = np.zeros(pad4(n_out), np.float32); bb[:n_out] = b
    return [t.ravel(), bb]
order = []
order += dense('input_encoder.0', 9, W) + dense('input_encoder.2', W, W)
order += [ck['blocks.0.norm1.weight'], ck['blocks.0.norm1.bias']] + dense('blocks.0.projection', W, W)
order += [ck['blocks.0.norm2.weight'], ck['blocks.0.norm2.bias']] + dense('blocks.0.mlp.0', W, 4 * W) + dense('blocks.0.mlp.2', 4 * W, W)
order += [ck['output_norm.weight'], ck['output_norm.bias']] + dense('direction_head.0', W, W) + dense('direction_head.2', W, 3)
order += dense('scale_head.0', W, W) + dense('scale_head.2', W, 3)
data = np.concatenate([a.astype(np.float32).ravel() for a in order])
with open(sys.argv[2], 'wb') as f:
    f.write(b'NEDO' + struct.pack('<III', 1, W, data.size)); f.write(data.tobytes())
print('words', data.size, [a.size for a in order])

# ---- reference forward (torch semantics) on a small graph
def lin(x, name): return x @ ck[name + '.weight'].T + ck[name + '.bias']
def ln(x, name): m = x.mean(-1, keepdims=True); v = ((x - m) ** 2).mean(-1, keepdims=True); return (x - m) / np.sqrt(v + 1e-5) * ck[name + '.weight'] + ck[name + '.bias']
silu = lambda x: x / (1 + np.exp(-x))
erf = np.vectorize(math.erf)
gelu = lambda x: 0.5 * x * (1 + erf(x / math.sqrt(2)))
soft = lambda v: 10 * np.tanh(v / 10)
rng = np.random.default_rng(5)
V = 8
edges = [(i, (i + 1) % V) for i in range(V)] + [(i, (i + 3) % V) for i in range(V)]
nbr = [[] for _ in range(V)]
for a, b in edges: nbr[a].append(b); nbr[b].append(a)
pinned = np.zeros(V, bool); pinned[0] = True
g = rng.normal(size=(V, 3)) * 5; lg = rng.normal(size=(V, 3)); lu = rng.normal(size=(V, 3)) * 1e-3
log_scale = np.log(np.array([2e-3, 1e-3, 3e-3]))
raw = np.where(pinned[:, None], 0, g)
peak = np.abs(raw).max(); scaled = raw / peak; cnt = max((~pinned).sum() * 3, 1)
rms = peak * math.sqrt((scaled ** 2).sum() / cnt)
scale = np.exp(log_scale)
feat = np.concatenate([soft(raw / rms), soft(np.where(pinned[:, None], 0, lg) / rms), soft(np.where(pinned[:, None], 0, lu) / scale)], -1)
h = lin(silu(lin(feat, 'input_encoder.0')), 'input_encoder.2')
n1 = ln(h, 'blocks.0.norm1'); mean = np.stack([n1[nbr[i]].mean(0) for i in range(V)])
h = h + lin(mean, 'blocks.0.projection')
h = h + lin(gelu(lin(ln(h, 'blocks.0.norm2'), 'blocks.0.mlp.0')), 'blocks.0.mlp.2')
o = ln(h, 'output_norm')
d = np.tanh(lin(silu(lin(o, 'direction_head.0')), 'direction_head.2'))
ctrl = lin(silu(lin(o.mean(0), 'scale_head.0')), 'scale_head.2'); ctrl = 2 * np.tanh(ctrl / 2) - 1
new_log = np.maximum(log_scale + ctrl, -20)
update = np.exp(new_log) * d
def arr(name, a, ty='float'):
    return 'static const %s %s[] = {%s};\n' % (ty, name, ', '.join(('%.9g' % x) if ty == 'float' else str(int(x)) for x in np.ravel(a)))
out = '// NeDO network reference (tools: /tmp convert.py, numpy, torch semantics) for gfx_tests.\n'
out += arr('kNedoEdges', np.array(edges), 'int') + arr('kNedoGradient', g) + arr('kNedoLastGradient', lg) + arr('kNedoLastUpdate', lu)
out += arr('kNedoLogScale', log_scale) + arr('kNedoExpectedUpdate', update) + arr('kNedoExpectedLogScale', new_log)
open(sys.argv[3], 'w').write(out)
print('update[1]', update[1], 'log', new_log)
