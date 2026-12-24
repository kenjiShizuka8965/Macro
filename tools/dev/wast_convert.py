#!/usr/bin/env python3
"""Converts WebAssembly spec tests (.wast) into the line format tests/wasm_spec_runner reads.

Usage: wast_convert.py [--pack=FILE] OUT_DIR file.wast...   (needs `pip install wasmtime` for the text -> binary step)

Per .wast: OUT_DIR/<name>.txt plus OUT_DIR/<name>.<n>.wasm. Lines (fields separated by spaces; names hex-encoded):
  module <id|-> <file>            register <as-hex> <id|->
  return <id|-> <field> <args> = <results>     (assert_return; also `get` actions: kind field is "get:<field>")
  trap <id|-> <field> <args> ! <message-hex>   exhaust <id|-> <field> <args> ! <message-hex>
  action <id|-> <field> <args>
  invalid|malformed|unlinkable|uninstantiable <file|-> <message-hex>
Values: i32:<u32> i64:<u64> f32:<bits> f64:<bits> f32:nan:canonical f32:nan:arithmetic funcref:null externref:null
        externref:<n> funcref:any externref:any either{v|v}
"""
import os, re, sys
from fractions import Fraction

try:
    import wasmtime
except ImportError:
    sys.exit("pip install wasmtime")


def tokenize(src):
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c in ' \t\r\n':
            i += 1
        elif src.startswith(';;', i):
            while i < n and src[i] != '\n':
                i += 1
        elif src.startswith('(;', i):
            depth, i = 1, i + 2
            while depth:
                if src.startswith('(;', i): depth, i = depth + 1, i + 2
                elif src.startswith(';)', i): depth, i = depth - 1, i + 2
                else: i += 1
        elif c in '()':
            yield (c, i, i + 1)
            i += 1
        elif c == '"':
            j = i + 1
            while src[j] != '"':
                j += 2 if src[j] == '\\' else 1
            yield ('str', i, j + 1)
            i = j + 1
        else:
            j = i
            while j < n and src[j] not in ' \t\r\n()";':
                j += 1
            yield ('atom', i, j)
            i = j


def parse(src):
    stack, top = [], []
    for kind, a, b in tokenize(src):
        if kind == '(':
            stack.append(([], a))
        elif kind == ')':
            items, start = stack.pop()
            node = ('list', items, start, b)
            (stack[-1][0] if stack else top).append(node)
        else:
            (stack[-1][0] if stack else top).append((kind, src[a:b], a, b))
    return top


def unescape(s):
    s = s[1:-1]
    out, i = bytearray(), 0
    while i < len(s):
        c = s[i]
        if c == '\\':
            d = s[i + 1]
            if d == 'n': out += b'\n'; i += 2
            elif d == 't': out += b'\t'; i += 2
            elif d == 'r': out += b'\r'; i += 2
            elif d in '"\'\\': out += d.encode(); i += 2
            elif d == 'u':
                j = s.index('}', i)
                out += chr(int(s[i + 3:j], 16)).encode('utf-8'); i = j + 1
            else:
                out.append(int(s[i + 1:i + 3], 16)); i += 3
        else:
            out += c.encode('utf-8'); i += 1
    return bytes(out)


def parse_int(text, bits):
    t = text.replace('_', '')
    neg = t.startswith('-')
    t = t.lstrip('+-')
    v = int(t, 16) if t.startswith('0x') else int(t)
    if neg: v = -v
    return v % (1 << bits)


def float_bits(text, bits):
    mb, eb = (23, 8) if bits == 32 else (52, 11)
    bias = (1 << (eb - 1)) - 1
    t = text.replace('_', '')
    sign = 0
    if t[0] in '+-':
        sign, t = (1 if t[0] == '-' else 0), t[1:]
    if t == 'inf':
        return (sign << (bits - 1)) | (((1 << eb) - 1) << mb)
    if t.startswith('nan'):
        payload = int(t[6:], 16) if t.startswith('nan:0x') else 1 << (mb - 1)
        return (sign << (bits - 1)) | (((1 << eb) - 1) << mb) | payload
    if t.startswith('0x'):
        m = re.fullmatch(r'0x([0-9a-fA-F]*)(?:\.([0-9a-fA-F]*))?(?:[pP]([+-]?\d+))?', t)
        ip, fp, ex = m.group(1) or '0', m.group(2) or '', int(m.group(3) or 0)
        x = Fraction(int(ip + fp or '0', 16), 16 ** len(fp)) * Fraction(2) ** ex
    else:
        x = Fraction(t)
    if x == 0:
        return sign << (bits - 1)
    e = x.numerator.bit_length() - x.denominator.bit_length()
    if Fraction(2) ** e > x: e -= 1
    emin = 1 - bias
    if e < emin:
        scaled = x / Fraction(2) ** (emin - mb)
        e_field = 0
    else:
        scaled = x / Fraction(2) ** (e - mb)
        e_field = e + bias
    q, r = divmod(scaled.numerator, scaled.denominator)
    rem = Fraction(r, scaled.denominator)
    if rem > Fraction(1, 2) or (rem == Fraction(1, 2) and q & 1): q += 1
    if e_field == 0:
        if q >> mb: e_field, q = 1, q & ((1 << mb) - 1)
    else:
        if q >> (mb + 1): q >>= 1; e_field += 1
        q &= (1 << mb) - 1
    if e_field >= (1 << eb) - 1:
        return (sign << (bits - 1)) | (((1 << eb) - 1) << mb)
    return (sign << (bits - 1)) | (e_field << mb) | q


def value(node):
    _, items, _, _ = node
    op = items[0][1]
    arg = items[1][1] if len(items) > 1 else None
    if op == 'i32.const': return 'i32:%d' % parse_int(arg, 32)
    if op == 'i64.const': return 'i64:%d' % parse_int(arg, 64)
    if op in ('f32.const', 'f64.const'):
        b = 32 if op[1] == '3' else 64
        if arg in ('nan:canonical', 'nan:arithmetic'): return 'f%d:%s' % (b, arg)
        return 'f%d:%d' % (b, float_bits(arg, b))
    if op == 'ref.null': return ('funcref' if arg == 'func' else 'externref') + ':null'
    if op == 'ref.extern': return 'externref:%d' % int(arg) if arg else 'externref:any'
    if op == 'ref.func': return 'funcref:any'
    if op == 'either': return 'either{' + '|'.join(value(x) for x in items[1:]) + '}'
    raise ValueError('unknown value ' + op)


def hexs(b):
    if isinstance(b, str): b = b.encode('utf-8')
    return b.hex() or '-'


class Converter:
    def __init__(self, src, out_dir, name):
        self.src, self.out_dir, self.name, self.n, self.lines = src, out_dir, name, 0, []

    def module_bytes(self, node):
        _, items, a, b = node
        rest = items[1:]
        mid = None
        if rest and rest[0][0] == 'atom' and rest[0][1].startswith('$'):
            mid, rest = rest[0][1], rest[1:]
        if rest and rest[0][0] == 'atom' and rest[0][1] == 'binary':
            return mid, b''.join(unescape(x[1]) for x in rest[1:])
        if rest and rest[0][0] == 'atom' and rest[0][1] == 'quote':
            return mid, None  # text-format test: not ours
        return mid, bytes(wasmtime.wat2wasm(self.src[a:b]))

    def write(self, data):
        fname = '%s.%d.wasm' % (self.name, self.n)
        self.n += 1
        with open(os.path.join(self.out_dir, fname), 'wb') as f:
            f.write(data)
        return fname

    def action(self, node):
        _, items, _, _ = node
        kind = items[0][1]
        rest = items[1:]
        mid = '-'
        if rest[0][0] == 'atom':
            mid, rest = rest[0][1], rest[1:]
        field = hexs(unescape(rest[0][1]))
        if kind == 'get':
            return '%s get:%s' % (mid, field)
        args = ' '.join(value(x) for x in rest[1:])
        return ('%s %s %s' % (mid, field, args)).rstrip()

    def run(self):
        for node in parse(self.src):
            if node[0] != 'list': continue
            items = node[1]
            head = items[0][1]
            try:
                self.command(head, node, items)
            except Exception as e:  # a module wat2wasm cannot assemble: skip that command
                self.lines.append('skip %s' % hexs(('%s: %s' % (head, e))[:200]))
        with open(os.path.join(self.out_dir, self.name + '.txt'), 'w') as f:
            f.write('\n'.join(self.lines) + '\n')

    def command(self, head, node, items):
        if head == 'module':
            try:
                mid, data = self.module_bytes(node)
            except Exception:
                mid, data = None, None
            if data is None:  # text-format-only module: later commands on it are skipped too
                self.lines.append('module - SKIP')
                return
            self.lines.append('module %s %s' % (mid or '-', self.write(data)))
        elif head == 'register':
            mid = items[2][1] if len(items) > 2 else '-'
            self.lines.append('register %s %s' % (hexs(unescape(items[1][1])), mid))
        elif head == 'assert_return':
            exp = ' '.join(value(x) for x in items[2:])
            self.lines.append(('return %s = %s' % (self.action(items[1]), exp)).rstrip())
        elif head in ('assert_trap', 'assert_exhaustion'):
            target, msg = items[1], hexs(unescape(items[2][1]))
            if target[1][0][1] == 'module':
                _, data = self.module_bytes(target)
                self.lines.append('uninstantiable %s %s' % (self.write(data), msg))
            else:
                self.lines.append('%s %s ! %s' % ('trap' if head == 'assert_trap' else 'exhaust', self.action(target), msg))
        elif head in ('invoke', 'get'):
            self.lines.append('action %s' % self.action(node))
        elif head in ('assert_invalid', 'assert_malformed', 'assert_unlinkable'):
            msg = hexs(unescape(items[2][1]))
            try:
                _, data = self.module_bytes(items[1])
            except Exception:
                return  # text the assembler rejects (malformed text): not a binary test
            if data is None: return
            self.lines.append('%s %s %s' % (head[7:], self.write(data), msg))
        else:
            self.lines.append('skip %s' % hexs(head))


def main():
    args = sys.argv[1:]
    pack = None
    if args and args[0].startswith('--pack='):
        pack, args = args[0][7:], args[1:]
    out = args[0]
    os.makedirs(out, exist_ok=True)
    for path in args[1:]:
        name = os.path.splitext(os.path.basename(path))[0]
        with open(path, encoding='utf-8') as f:
            Converter(f.read(), out, name).run()
    if pack:  # one file for the repo: "<name> <size>\n<bytes>" per file, sorted
        with open(pack, 'wb') as p:
            for fname in sorted(os.listdir(out)):
                data = open(os.path.join(out, fname), 'rb').read()
                p.write(('%s %d\n' % (fname, len(data))).encode())
                p.write(data)


if __name__ == '__main__':
    main()
