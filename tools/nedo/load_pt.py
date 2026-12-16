# Reads a PyTorch .pt state dict without torch (zip: data.pkl + data/<key> raw storages).
import pickle, zipfile, sys, numpy as np, collections
def load(path):
    z = zipfile.ZipFile(path)
    root = [n for n in z.namelist() if n.endswith('data.pkl')][0][:-len('data.pkl')]
    dt = {'FloatStorage': np.float32, 'DoubleStorage': np.float64, 'LongStorage': np.int64, 'IntStorage': np.int32, 'HalfStorage': np.float16, 'BoolStorage': np.bool_}
    class StorageType:
        def __init__(self, name): self.name = name
    def rebuild(storage, offset, size, stride, *rest):
        a = storage
        if not size: return a[offset:offset+1].reshape(())
        strides = [s * a.itemsize for s in stride]
        return np.lib.stride_tricks.as_strided(a[offset:], shape=size, strides=strides).copy()
    class U(pickle.Unpickler):
        def find_class(self, mod, name):
            if name == '_rebuild_tensor_v2' or name == '_rebuild_tensor': return rebuild
            if name == '_rebuild_parameter': return lambda data, *a: data
            if name.endswith('Storage'): return StorageType(name)
            if mod == 'collections' and name == 'OrderedDict': return collections.OrderedDict
            if mod.startswith('torch'): return lambda *a, **k: None
            return super().find_class(mod, name)
        def persistent_load(self, pid):
            _, st, key, loc, numel = pid
            raw = z.read(root + 'data/' + key)
            name = st.name if isinstance(st, StorageType) else str(st)
            return np.frombuffer(raw, dtype=dt.get(name, np.float32))
    return U(z.open(root + 'data.pkl')).load()
if __name__ == '__main__':
    d = load(sys.argv[1])
    def walk(x, p=''):
        if isinstance(x, dict):
            for k, v in x.items(): walk(v, p + '.' + str(k))
        elif isinstance(x, np.ndarray): print(p, x.shape, x.dtype)
        else: print(p, type(x).__name__, str(x)[:80])
    walk(d)
