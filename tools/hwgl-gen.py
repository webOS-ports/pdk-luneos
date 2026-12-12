#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate the hwgl GL forwarder's encoders (armel library) and decoder
(aarch64 helper) from the Khronos registry (gl.xml).

Every GLES 1.0 and GLES 2.0 command is emitted, plus the extension commands
named in --extra. A command is encoded by the generator when each of its
pointer arguments has a size the registry states (a constant, an expression of
other arguments, or COMPSIZE, for which src/hwgl/compsize.c supplies a
function). Commands listed in HAND are left to src/hwgl/guest.c entirely;
those in WRAP get a non-exported encoder, hwgl_enc_<name>, that the hand code
calls after keeping its own state. Anything else gets a stub that reports it
is unimplemented, so that every symbol a title may look up exists.

  hwgl-gen.py gl.xml --extra extra.txt --out DIR
writes DIR/hwgl_gen_ops.h, DIR/hwgl_gen_guest.c and DIR/hwgl_gen_host.c.
"""
import argparse
import re
import sys
import xml.etree.ElementTree as ET

SCALAR = {
    'GLenum': 'u', 'GLboolean': 'u', 'GLbitfield': 'u', 'GLuint': 'u',
    'GLint': 'i', 'GLsizei': 'i', 'GLshort': 'i', 'GLushort': 'u',
    'GLubyte': 'u', 'GLbyte': 'i', 'GLfixed': 'i', 'GLclampx': 'i',
    'GLfloat': 'f', 'GLclampf': 'f',
    'GLintptr': 'i', 'GLsizeiptr': 'i',
}
ELEM = {
    'GLfloat': 4, 'GLclampf': 4, 'GLint': 4, 'GLuint': 4, 'GLfixed': 4,
    'GLclampx': 4, 'GLenum': 4, 'GLsizei': 4, 'GLbitfield': 4,
    'GLboolean': 1, 'GLubyte': 1, 'GLbyte': 1, 'GLchar': 1, 'void': 1,
    'GLvoid': 1, 'GLshort': 2, 'GLushort': 2,
}

# Implemented wholly by hand in guest.c (they keep pointers for later, return
# pointers, or need the guest's own state).
HAND = {
    'glVertexPointer', 'glColorPointer', 'glNormalPointer', 'glTexCoordPointer',
    'glPointSizePointerOES', 'glMatrixIndexPointerOES', 'glWeightPointerOES',
    'glVertexAttribPointer', 'glGetPointerv', 'glGetString',
    'glGetVertexAttribPointerv', 'glShaderSource', 'glMapBufferOES',
    'glUnmapBufferOES', 'glGetBufferPointervOES',
    'glEGLImageTargetTexture2DOES', 'glEGLImageTargetRenderbufferStorageOES',
    'glDrawElements',
}
# Encoded by the generator, but exported by guest.c, which tracks state first.
WRAP = {
    'glEnableClientState', 'glDisableClientState', 'glClientActiveTexture',
    'glBindBuffer', 'glDeleteBuffers', 'glEnableVertexAttribArray',
    'glDisableVertexAttribArray', 'glPixelStorei', 'glDrawArrays',
    'glFinish', 'glFlush', 'glGetError',
    'glGetVertexAttribiv', 'glGetVertexAttribfv', 'glBufferData', 'glBufferSubData',
    'glGetBufferParameteriv', 'glEnable', 'glDisable', 'glIsEnabled',
    'glClipPlanef', 'glClipPlanex', 'glGetClipPlanef', 'glGetClipPlanex',
}
# Sizes the registry leaves out.
LEN_OVERRIDE = {('glGetFixedv', 'params'): 'COMPSIZE(pname)'}
# Wait for the helper even though nothing comes back.
FORCE_SYNC = {'glFinish'}


def text_of(el):
    return ''.join(el.itertext()).strip()


class Param:
    def __init__(self, el):
        self.name = el.find('name').text
        pt = el.find('ptype')
        self.ptype = pt.text if pt is not None else None
        self.decl = text_of(el)
        self.len = el.get('len')
        self.ptr = '*' in self.decl
        head = self.decl[: self.decl.rfind(self.name)]
        self.const = head.strip().startswith('const')
        self.ptrptr = head.count('*') > 1
        if self.ptr and self.ptype is None:
            self.ptype = 'void'


class Command:
    def __init__(self, el):
        proto = el.find('proto')
        self.name = proto.find('name').text
        rt = text_of(proto)
        self.ret = rt[: rt.rfind(self.name)].strip()
        self.params = [Param(p) for p in el.findall('param')]


def size_expr(cmd, p):
    """C expression for the bytes behind pointer p, or None if unknown."""
    elem = ELEM.get(p.ptype)
    ln = LEN_OVERRIDE.get((cmd.name, p.name), p.len)
    if ln is None and p.ptype == 'GLchar' and p.const and not p.ptrptr:
        ln = 'COMPSIZE(%s)' % p.name
    if elem is None or p.ptrptr or ln is None:
        return None
    m = re.fullmatch(r'COMPSIZE\((.*)\)', ln)
    names = {q.name for q in cmd.params}
    if m:
        args = [a.strip() for a in m.group(1).split(',') if a.strip()]
        if args == [p.name] and p.ptype == 'GLchar' and p.const:
            return '(%s ? strlen(%s) + 1 : 0)' % (p.name, p.name)
        if any(a not in names for a in args):
            return None
        return 'hwgl_cs_%s_%s(%s)' % (cmd.name, p.name, ', '.join(args))
    if not re.fullmatch(r'[A-Za-z0-9_*+ ()]+', ln):
        return None
    for tok in re.findall(r'[A-Za-z_][A-Za-z0-9_]*', ln):
        if tok not in names:
            return None
    return '((size_t)(%s) * %d)' % (ln, elem)


def classify(cmd):
    """'gen', 'hand' or 'stub'."""
    if cmd.name in HAND:
        return 'hand'
    rt = cmd.ret.replace('const', '').strip()
    if '*' in rt or (rt != 'void' and rt not in SCALAR):
        return 'stub'
    for p in cmd.params:
        if p.ptr:
            if size_expr(cmd, p) is None:
                return 'stub'
        elif p.ptype not in SCALAR:
            return 'stub'
    return 'gen'


def proto_params(cmd):
    return ', '.join(p.decl for p in cmd.params) or 'void'


def compsize_decls(cmds):
    out = set()
    for c in cmds:
        for p in c.params:
            e = size_expr(c, p) if p.ptr else None
            if e and e.startswith('hwgl_cs_'):
                byname = {q.name: q for q in c.params}
                args = [byname[a] for a in e[e.index('(') + 1:-1].split(', ')]
                out.add('extern size_t %s(%s) __attribute__((weak));' % (
                    e[: e.index('(')],
                    ', '.join('%s %s' % (q.ptype, q.name) for q in args)))
    return sorted(out)


def emit_guest(cmds, ops):
    o = ['/* Generated by tools/hwgl-gen.py from gl.xml: do not edit. */',
         '#include <stddef.h>', '#include <stdint.h>', '#include <string.h>',
         '#include "hwgl_types.h"', '#include "hwgl_guest.h"',
         '#include "hwgl_gen_ops.h"', '']
    o += compsize_decls([c for c in cmds if classify(c) == 'gen'])
    o.append('')
    for c in cmds:
        kind = classify(c)
        if kind == 'hand':
            continue
        rt = c.ret
        rv = rt != 'void'
        if kind == 'stub':
            o.append('HWGL_EXPORT %s %s(%s)' % (rt, c.name, proto_params(c)))
            o.append('{')
            for p in c.params:
                o.append('    (void)%s;' % p.name)
            o.append('    hwgl_unimpl("%s");' % c.name)
            if rv:
                o.append('    return (%s)0;' % rt)
            o.append('}')
            o.append('')
            continue
        outs = [p for p in c.params if p.ptr and not p.const]
        sync = rv or outs or c.name in FORCE_SYNC
        vis = 'HWGL_HIDDEN' if c.name in WRAP else 'HWGL_EXPORT'
        fn = ('hwgl_enc_' + c.name) if c.name in WRAP else c.name
        o.append('%s %s %s(%s)' % (vis, rt, fn, proto_params(c)))
        o.append('{')
        for p in c.params:
            if p.ptr:
                e = size_expr(c, p)
                if e.startswith('hwgl_cs_'):
                    o.append('    if (!%s) { hwgl_unimpl("%s(%s)"); %s }' % (
                        e[: e.index('(')], c.name, p.name,
                        ('return (%s)0;' % rt) if rv else 'return;'))
                o.append('    size_t n_%s = %s;' % (p.name, e))
        if rv:
            o.append('    %s r;' % rt)
        o.append('    hwgl_lock();')
        o.append('    hwgl_begin(%s);' % ops[c.name])
        for p in c.params:
            if not p.ptr:
                t = SCALAR[p.ptype]
                if t == 'f':
                    o.append('    hwgl_putf(%s);' % p.name)
                else:
                    o.append('    hwgl_put32((uint32_t)(%s)%s);' % (
                        'int32_t' if t == 'i' else 'uint32_t', p.name))
            elif p.const:
                o.append('    hwgl_put_blob(%s, n_%s);' % (p.name, p.name))
            else:
                o.append('    hwgl_put_out(%s, n_%s);' % (p.name, p.name))
        o.append('    hwgl_end();')
        if sync:
            o.append('    hwgl_call();')
            if rv:
                o.append('    r = (%s)hwgl_get32();' % rt)
            for p in outs:
                o.append('    hwgl_get_out(%s, n_%s);' % (p.name, p.name))
        o.append('    hwgl_unlock();')
        if rv:
            o.append('    return r;')
        o.append('}')
        o.append('')
    return '\n'.join(o) + '\n'


def emit_host(cmds, ops):
    o = ['/* Generated by tools/hwgl-gen.py from gl.xml: do not edit. */',
         '#include <stddef.h>', '#include <stdint.h>',
         '#include "hwgl_types.h"', '#include "hwgl_host.h"',
         '#include "hwgl_gen_ops.h"', '',
         'int hwgl_host_dispatch_gen(uint32_t op, struct hwgl_rd *r)',
         '{', '    switch (op) {']
    for c in cmds:
        if classify(c) != 'gen':
            continue
        rt = c.ret
        rv = rt != 'void'
        outs = [p for p in c.params if p.ptr and not p.const]
        sync = rv or outs or c.name in FORCE_SYNC
        o.append('    case %s: {' % ops[c.name])
        o.append('        typedef %s (*fn_t)(%s);' % (rt, ', '.join(
            ('%s' % p.decl[: p.decl.rfind(p.name)].strip()) for p in c.params)
            or 'void'))
        o.append('        static fn_t fns[2];')
        o.append('        int api = hwgl_host_api();')
        o.append('        if (!fns[api]) fns[api] = (fn_t)hwgl_host_proc_api("%s", api);' % c.name)
        o.append('        fn_t fn = fns[api];')
        args = []
        for p in c.params:
            if not p.ptr:
                t = SCALAR[p.ptype]
                if t == 'f':
                    o.append('        %s a_%s = hwgl_rdf(r);' % (p.ptype, p.name))
                elif t == 'i':
                    o.append('        %s a_%s = (%s)(int32_t)hwgl_rd32(r);' % (
                        p.ptype, p.name, p.ptype))
                else:
                    o.append('        %s a_%s = (%s)hwgl_rd32(r);' % (
                        p.ptype, p.name, p.ptype))
                args.append('a_' + p.name)
            elif p.const:
                o.append('        const void *a_%s = hwgl_rd_blob(r, NULL);' % p.name)
                args.append('a_' + p.name)
            else:
                o.append('        void *a_%s = hwgl_rd_out(r);' % p.name)
                args.append('a_' + p.name)
        o.append('        if (hwgl_rd_bad(r)) return hwgl_host_fail(r, "%s");' % c.name)
        # No function under this context's API (a GLES 2 one under GLES 1):
        # nothing is done, as Mesa does, and the outputs stay zero.
        call = 'fn(%s)' % ', '.join(args)
        if rv:
            o.append('        uint32_t ret = 0;')
            o.append('        if (fn) ret = (uint32_t)%s;' % call)
        else:
            o.append('        if (fn) %s;' % call)
        o.append('        else hwgl_host_missing("%s");' % c.name)
        if sync:
            o.append('        hwgl_reply_begin(r);')
            if rv:
                o.append('        hwgl_reply32(r, ret);')
            o.append('        hwgl_reply_outs(r);')
            o.append('        hwgl_reply_end(r);')
        o.append('        return 0;')
        o.append('    }')
    o += ['    default:', '        return -1;', '    }', '}']
    return '\n'.join(o) + '\n'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('registry')
    ap.add_argument('--extra', help='file of extension command names')
    ap.add_argument('--out', required=True)
    ap.add_argument('--report', action='store_true')
    a = ap.parse_args()
    root = ET.parse(a.registry).getroot()
    allc = {}
    for el in root.find('commands').findall('command'):
        c = Command(el)
        allc[c.name] = c
    want = []
    for f in root.findall('feature'):
        if (f.get('api'), f.get('number')) in (('gles1', '1.0'), ('gles2', '2.0')):
            for r in f.findall('require'):
                if r.get('profile') == 'core' and f.get('api') == 'gles1':
                    pass
                for cmd in r.findall('command'):
                    want.append(cmd.get('name'))
    if a.extra:
        for line in open(a.extra):
            n = line.strip()
            if n.startswith('gl') and n in allc:
                want.append(n)
    seen = set()
    cmds = []
    for n in want:
        if n not in seen and n in allc:
            seen.add(n)
            cmds.append(allc[n])
    cmds.sort(key=lambda c: c.name)
    ops = {c.name: 'HWGL_OP_' + c.name for c in cmds}
    h = ['/* Generated by tools/hwgl-gen.py from gl.xml: do not edit. */',
         '#ifndef HWGL_GEN_OPS_H', '#define HWGL_GEN_OPS_H']
    for i, c in enumerate(cmds):
        h.append('#define %s %d' % (ops[c.name], 1 + i))
    h.append('#define HWGL_OP_GEN_COUNT %d' % (len(cmds) + 1))
    h.append('#endif')
    open(a.out + '/hwgl_gen_ops.h', 'w').write('\n'.join(h) + '\n')
    open(a.out + '/hwgl_gen_guest.c', 'w').write(emit_guest(cmds, ops))
    host = emit_host(cmds, ops)
    host += '\n/* For logs: the GL function behind a generated op. */\n'
    host += 'const char *const hwgl_gen_op_names[HWGL_OP_GEN_COUNT] = {\n    NULL,\n'
    host += ''.join('    "%s",\n' % c.name for c in cmds) + '};\n'
    open(a.out + '/hwgl_gen_host.c', 'w').write(host)
    if a.report:
        for c in cmds:
            print(classify(c), c.name)
    return 0


if __name__ == '__main__':
    sys.exit(main())
