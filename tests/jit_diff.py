#!/usr/bin/env python3
"""Differential test of the arm64 block translator against the interpreter.

Generates random i386 code that mixes integer flag producers and consumers, memory
operands, pushes, calls, branches and loops with SSE and x87 instructions and MXCSR mode
changes followed by floating-point work on inputs that include denormals and with calls to
the libc functions the translator writes out at the call, builds it into one guest program,
and runs it with S32_JIT=0 and in several ways with S32_JIT_THRESHOLD=0: as a program with one
thread, with the ordered accesses of one with more, with a second thread half way, with
S32_ORDER=0, which addresses memory with other displacements, with a fault handler, for
which more flags are stored, and as on processors without FEAT_AFP. Those flush operands
whenever they flush results, so for them the program sets DAZ with every FTZ. Every case runs several times on different inputs, so the second
and later runs go through linked translations. All runs must print the same registers, flags,
XMM state and memory.

  jit_diff.py [--seed N] [--cases N] [--length N] [--keep]
"""
import argparse
import os
import random
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tests'))
import build_guest  # noqa: E402

# the modes set the same variables to values of one length, since their size moves the guest's stack and some cases
# compute with esp or its parity
MODES = [(name, {'S32_JIT': jit, 'S32_JIT_THRESHOLD': '0', 'S32_ORDER': order, 'JIT_DIFF_HANDLER': handler,
                 'S32_JIT_MXCSR': '-----'}, second)
         for name, jit, order, handler, second in (('interp', '0', '-', '0', 0), ('jit', '1', '-', '0', 0),
                                                   ('jit, ordered', '1', '1', '0', 0), ('jit, second thread', '1', '-', '0', 1),
                                                   ('jit, unordered', '1', '0', '0', 0),
                                                   ('jit, fault handler', '1', '-', '1', 0))]
NO_AFP = dict(MODES[1][1], S32_JIT_MXCSR='noafp')
ARM = os.environ.get('S32_JIT_DIFF_RUNTIME', os.path.join(ROOT, 'build', 'arm64', '32silicon'))
OUT = os.path.join(ROOT, 'build', 'jit_diff')

R32 = ['eax', 'ebx', 'ecx', 'edx', 'edi', 'ebp']
R8 = ['al', 'bl', 'cl', 'dl', 'ah', 'bh', 'ch', 'dh']
CC = ['o', 'no', 'b', 'ae', 'e', 'ne', 'be', 'a', 's', 'ns', 'p', 'np', 'l', 'ge', 'le', 'g']
MEM_BASE = 176
MEM_SIZE = 512


class Gen:
    def __init__(self, rng, length, extra=None, calls=None, wide=None, rows=None, chains=None):
        self.r = rng
        self.x = extra
        self.c = calls
        self.w = wide
        self.v = rows
        self.y = chains
        self.length = length
        self.label = 0
        self.lines = []

    def emit(self, text):
        self.lines.append('    ' + text)

    def mem(self, size=4, align=1):
        off = self.r.randrange(0, MEM_SIZE - 16)
        off -= off % align
        return '%d(%%esi)' % (MEM_BASE + off)

    def reg(self, avoid=()):
        return '%' + self.r.choice([x for x in R32 if x not in avoid])

    def r8(self):
        return '%' + self.r.choice(R8)

    def imm(self):
        return '$%d' % self.r.choice([0, 1, 2, -1, 7, 0x7f, 0x80, 0xff, 0x7fffffff, -0x80000000,
                                     self.r.randrange(-1000, 1000), self.r.getrandbits(32) - (1 << 31)])

    def xmm(self):
        return '%%xmm%d' % self.r.randrange(8)

    def local(self):
        self.label += 1
        return self.label

    def integer(self, avoid=()):
        r = self.r.random()
        op = self.r.choice(['add', 'sub', 'and', 'or', 'xor', 'adc', 'sbb', 'cmp', 'test'])
        if r < 0.25:
            self.emit('%sl %s, %s' % (op, self.reg(avoid), self.reg(avoid)))
        elif r < 0.4:
            self.emit('%sl %s, %s' % (op, self.imm(), self.reg(avoid)))
        elif r < 0.5:
            if op == 'test':
                self.emit('testl %s, %s' % (self.reg(avoid), self.mem()))
            else:
                self.emit('%sl %s, %s' % (op, self.mem(), self.reg(avoid)))
        elif r < 0.58:
            self.emit('%sl %s, %s' % (op, self.reg(avoid), self.mem()))
        elif r < 0.63:
            self.emit('%sl %s, %s' % (op, self.imm(), self.mem()))
        elif r < 0.7:
            regs8 = R8 if not avoid else [x for x in R8 if x[0] not in [a[1] for a in avoid]]
            a, b = '%' + self.r.choice(regs8), '%' + self.r.choice(regs8)
            choice = self.r.random()
            if choice < 0.5:
                self.emit('%sb %s, %s' % (op, a, b))
            elif choice < 0.75:
                self.emit('%sb $%d, %s' % (op, self.r.randrange(256), a))
            else:
                self.emit('%sb %s, %s' % (op, self.mem(1), a))
        elif r < 0.78:
            self.emit('%sl %s' % (self.r.choice(['inc', 'dec', 'neg', 'not']), self.reg(avoid)))
        elif r < 0.8:
            self.emit('%sl %s' % (self.r.choice(['inc', 'dec']), self.mem()))
        elif r < 0.88:
            sh = self.r.choice(['shl', 'shr', 'sar', 'sal', 'rol', 'ror'])
            dst = self.reg(avoid) if self.r.random() < 0.6 else self.mem()
            k = self.r.random()
            if (avoid or k < 0.5) and sh in ('rol', 'ror'):
                self.emit('%sl $%d, %s' % (sh, self.r.randrange(0, 32), dst))
            elif avoid or k < 0.6:
                self.emit('%sl $%d, %s' % (sh, self.r.randrange(0, 32), dst))
            elif k < 0.75:
                self.emit('%sl %s' % (sh, dst))
            else:
                self.emit('%sl %%cl, %s' % (sh, dst))
        elif r < 0.93:
            k = self.r.random()
            if k < 0.4:
                self.emit('imull %s, %s' % (self.reg(avoid), self.reg(avoid)))
            elif k < 0.7:
                self.emit('imull %s, %s, %s' % (self.imm(), self.reg(avoid), self.reg(avoid)))
            elif k < 0.85:
                self.emit('imull %s, %s' % (self.mem(), self.reg(avoid)))
            elif not avoid:
                self.emit('%s %s' % (self.r.choice(['mull', 'imull']), self.reg(['eax', 'edx'])))
        else:
            k = self.r.random()
            dst = self.reg(avoid)
            if k < 0.3:
                self.emit('movl %s, %s' % (self.mem(), dst))
            elif k < 0.5:
                self.emit('movl %s, %s' % (self.reg(avoid), self.mem()))
            elif k < 0.6:
                self.emit('leal %d(%s,%s,%d), %s' % (self.r.randrange(-300, 300), self.reg(avoid), self.reg(avoid),
                                                       self.r.choice([1, 2, 4, 8]), dst))
            elif k < 0.7:
                self.emit('%s %s, %s' % (self.r.choice(['movzbl', 'movsbl']), self.mem(1), dst))
            elif k < 0.8:
                self.emit('%s %s, %s' % (self.r.choice(['movzwl', 'movswl']), self.mem(2), dst))
            elif k < 0.9:
                self.emit('movw %s, %s' % (self.mem(2), '%' + dst[2:4] if dst[2] != 'b' else '%bx'))
            else:
                self.emit('movl %s, %s' % (self.imm(), dst))

    def consumer(self, avoid=()):
        r = self.r.random()
        cc = self.r.choice(CC)
        if r < 0.3:
            self.emit('set%s %s' % (cc, self.r8() if not avoid else '%al' if 'eax' not in avoid else '%bl'))
        elif r < 0.5:
            self.emit('cmov%sl %s, %s' % (cc, self.reg(avoid), self.reg(avoid)))
        elif r < 0.6:
            self.emit('cmov%sl %s, %s' % (cc, self.mem(), self.reg(avoid)))
        else:
            n = self.local()
            self.emit('j%s %df' % (cc, n))
            for _ in range(self.r.randrange(1, 4)):
                self.any(avoid, nested=True)
            self.lines.append('%d:' % n)

    def sse(self, avoid=()):
        r = self.r.random()
        sd = self.r.choice(['ss', 'sd'])
        size = 4 if sd == 'ss' else 8
        if r < 0.15:
            self.emit('mov%s %s, %s' % (sd, self.mem(size), self.xmm()))
        elif r < 0.25:
            self.emit('mov%s %s, %s' % (sd, self.xmm(), self.mem(size)))
        elif r < 0.5:
            op = self.r.choice(['add', 'sub', 'mul', 'div'])
            src = self.xmm() if self.r.random() < 0.7 else self.mem(size)
            self.emit('%s%s %s, %s' % (op, sd, src, self.xmm()))
        elif r < 0.58:
            self.emit('%s %s, %s' % (self.r.choice(['movaps', 'movapd']), self.xmm(), self.xmm()))
        elif r < 0.64:
            op = self.r.choice(['xorps', 'andps', 'orps', 'andnps', 'pxor', 'xorpd'])
            src = self.xmm() if self.r.random() < 0.7 else self.mem(16, 16)
            self.emit('%s %s, %s' % (op, src, self.xmm()))
        elif r < 0.7:
            self.emit('cvtsi2%s %s, %s' % (sd, self.reg(avoid) if self.r.random() < 0.7 else self.mem(), self.xmm()))
        elif r < 0.76:
            self.emit('cvtt%s2si %s, %s' % (sd, self.xmm(), self.reg(avoid)))
        elif r < 0.8:
            self.emit('%s %s, %s' % (self.r.choice(['cvtss2sd', 'cvtsd2ss']), self.xmm(), self.xmm()))
        elif r < 0.9:
            op = self.r.choice(['ucomi', 'comi'])
            self.emit('%s%s %s, %s' % (op, sd, self.xmm() if self.r.random() < 0.7 else self.mem(size), self.xmm()))
            self.consumer(avoid)
        elif r < 0.95:
            if self.r.random() < 0.5:
                self.emit('movd %s, %s' % (self.reg(avoid), self.xmm()))
            else:
                self.emit('movd %s, %s' % (self.xmm(), self.reg(avoid)))
        else:
            self.emit('%s %s, %s' % (self.r.choice(['movaps', 'movups']), self.mem(16, 16), self.xmm()))

    def x87(self):
        depth = 0
        for _ in range(self.r.randrange(1, 4)):
            self.emit(self.r.choice(['fldl %s' % self.mem(8), 'flds %s' % self.mem(4), 'fildl %s' % self.mem(4)]))
            depth += 1
        for _ in range(self.r.randrange(0, 4)):
            k = self.r.random()
            if k < 0.2 and depth > 1:
                self.emit('fxch %%st(%d)' % self.r.randrange(1, depth))
            elif k < 0.35:
                self.emit('fld %%st(%d)' % self.r.randrange(depth))
                depth += 1
            elif k < 0.5 and depth > 1:
                self.emit(self.r.choice(['faddp', 'fmulp', 'fsubp', 'fdivrp']))
                depth -= 1
            elif k < 0.6 and depth > 1:
                self.emit('fstp %%st(%d)' % self.r.randrange(1, depth))
                depth -= 1
            elif k < 0.8:
                self.emit(self.r.choice(['fstl %s' % self.mem(8), 'fsts %s' % self.mem(4)]))
        for _ in range(depth):
            self.emit(self.r.choice(['fstpl %s' % self.mem(8), 'fstps %s' % self.mem(4)]))

    def xsrc(self, packed=True):
        return self.xmm() if self.r.random() < 0.75 else self.mem(16, 16) if packed else self.mem(8)

    def packed(self, avoid=()):
        r = self.r.random()
        x, y = self.xmm(), self.xmm()
        if r < 0.22:
            op = self.r.choice(['add', 'sub', 'mul', 'div', 'min', 'max', 'sqrt', 'and', 'or', 'xor', 'andn'])
            self.emit('%s%s %s, %s' % (op, self.r.choice(['ps', 'pd']), self.xsrc(), y))
        elif r < 0.3:
            op = self.r.choice(['min', 'max', 'sqrt'])
            sd = self.r.choice(['ss', 'sd'])
            src = x if self.r.random() < 0.7 else self.mem(4 if sd == 'ss' else 8)
            self.emit('%s%s %s, %s' % (op, sd, src, y))
        elif r < 0.36:
            kind = self.r.choice(['ps', 'pd', 'ss', 'sd'])
            src = self.xsrc() if kind[0] == 'p' else (x if self.r.random() < 0.7 else self.mem(4 if kind == 'ss' else 8))
            self.emit('cmp%s $%d, %s, %s' % (kind, self.r.randrange(8), src, y))
        elif r < 0.5:
            imm = self.r.choice([0x00, 0x55, 0xaa, 0xff, 0x44, 0xee, 0x88, 0xdd, 0x4e, 0xb1, 0xe4, 0x1b,
                                 self.r.randrange(256), self.r.randrange(256)])
            op = self.r.choice(['shufps', 'shufps', 'pshufd', 'pshufd', 'shufpd', 'pshuflw', 'pshufhw'])
            if op == 'shufpd':
                imm &= 3
            self.emit('%s $%d, %s, %s' % (op, imm, self.xsrc(), y))
        elif r < 0.58:
            op = self.r.choice(['unpcklps', 'unpckhps', 'unpcklpd', 'unpckhpd', 'movsldup', 'movshdup',
                                'haddps', 'hsubps', 'haddpd', 'hsubpd', 'addsubps', 'addsubpd'])
            self.emit('%s %s, %s' % (op, self.xsrc(), y))
        elif r < 0.64:
            k = self.r.random()
            if k < 0.2:
                self.emit('movlhps %s, %s' % (x, y))
            elif k < 0.4:
                self.emit('movhlps %s, %s' % (x, y))
            elif k < 0.7:
                self.emit('%s %s, %s' % (self.r.choice(['movlps', 'movhps', 'movlpd', 'movhpd']), self.mem(8), y))
            elif k < 0.9:
                self.emit('%s %s, %s' % (self.r.choice(['movlps', 'movhps']), x, self.mem(8)))
            else:
                self.emit('movddup %s, %s' % (x if self.r.random() < 0.5 else self.mem(8), y))
        elif r < 0.7:
            k = self.r.random()
            if k < 0.4:
                self.emit('%s %s, %s' % (self.r.choice(['movmskps', 'movmskpd', 'pmovmskb']), x, self.reg(avoid)))
            elif k < 0.7:
                self.emit('pextrw $%d, %s, %s' % (self.r.randrange(8), x, self.reg(avoid)))
            else:
                src = self.reg(avoid) if self.r.random() < 0.6 else self.mem(2)
                self.emit('pinsrw $%d, %s, %s' % (self.r.randrange(8), src, y))
        elif r < 0.85:
            op = self.r.choice(['paddb', 'paddw', 'paddd', 'paddq', 'psubb', 'psubw', 'psubd', 'psubq',
                                'paddsb', 'paddsw', 'psubsb', 'psubsw', 'paddusb', 'paddusw', 'psubusb', 'psubusw',
                                'pmullw', 'pmulhw', 'pmulhuw', 'pmuludq', 'pmaddwd', 'psadbw', 'pavgb', 'pavgw',
                                'pminub', 'pmaxub', 'pminsw', 'pmaxsw', 'pcmpeqb', 'pcmpeqw', 'pcmpeqd',
                                'pcmpgtb', 'pcmpgtw', 'pcmpgtd', 'punpcklbw', 'punpcklwd', 'punpckldq', 'punpcklqdq',
                                'punpckhbw', 'punpckhwd', 'punpckhdq', 'punpckhqdq', 'packsswb', 'packuswb',
                                'packssdw', 'pshufb', 'pabsb', 'pabsw', 'pabsd', 'pand', 'pandn', 'por', 'pxor'])
            self.emit('%s %s, %s' % (op, self.xsrc(), y))
        elif r < 0.92:
            k = self.r.random()
            if k < 0.6:
                op = self.r.choice(['psrlw', 'psraw', 'psllw', 'psrld', 'psrad', 'pslld', 'psrlq', 'psllq',
                                    'psrldq', 'pslldq'])
                n = self.r.choice([0, 1, 3, 7, 8, 15, 16, 31, 32, 63, 64, 200, self.r.randrange(70)])
                if op.endswith('dq'):
                    n = self.r.choice([0, 1, 4, 8, 15, 16, 31, self.r.randrange(20)])
                self.emit('%s $%d, %s' % (op, n, y))
            elif 'eax' not in avoid:
                op = self.r.choice(['psrlw', 'psraw', 'psllw', 'psrld', 'psrad', 'pslld', 'psrlq', 'psllq'])
                self.emit('movl $%d, %%eax' % self.r.choice([0, 1, 5, 15, 16, 31, 32, 63, 64, 65, 1000, -1]))
                self.emit('movd %%eax, %s' % x)
                self.emit('%s %s, %s' % (op, x, y))
        else:
            k = self.r.random()
            if k < 0.6:
                op = self.r.choice(['cvtps2pd', 'cvtpd2ps', 'cvtdq2ps', 'cvttps2dq', 'cvtps2dq', 'cvtdq2pd',
                                    'cvttpd2dq', 'cvtpd2dq'])
                src = self.xsrc() if op not in ('cvtps2pd', 'cvtdq2pd') or self.r.random() < 0.8 else self.mem(8)
                self.emit('%s %s, %s' % (op, src, y))
            elif k < 0.8:
                sd = self.r.choice(['ss', 'sd'])
                self.emit('cvt%s2si %s, %s' % (sd, x if self.r.random() < 0.7 else self.mem(4 if sd == 'ss' else 8),
                                               self.reg(avoid)))
            elif k < 0.85:
                self.emit(self.r.choice(['prefetcht0 %s' % self.mem(), 'prefetchnta %s' % self.mem(), 'sfence',
                                         'lfence', 'mfence', 'stmxcsr %s' % self.mem(4, 4)]))
            elif k < 0.88:
                self.emit('%s %s, %s' % (self.r.choice(['rcpps', 'rsqrtps', 'rcpss', 'rsqrtss']), x, y))
            elif k < 0.9 and 'edi' not in avoid:
                fill = self.r.random()
                if fill < 0.2:
                    self.emit('pcmpeqb %s, %s' % (x, x))
                elif fill < 0.3:
                    self.emit('pxor %s, %s' % (x, x))
                self.emit('leal %d(%%esi), %%edi' % (MEM_BASE + self.r.randrange(MEM_SIZE - 32)))
                self.emit('maskmovdqu %s, %s' % (x, y))
            else:
                mode = self.r.choice([0x1f80, 0x1fc0, 0x9f80, 0x3f80, 0x5f80, 0x7f80, 0x9fc0])
                self.emit('pushl $%d' % mode)
                self.emit('ldmxcsr (%esp)')
                self.emit('addl $4, %esp')

    def float_op(self):
        x, y = self.xmm(), self.xmm()
        kind = self.r.choice(['ps', 'pd', 'ss', 'sd'])
        src = x if self.r.random() < 0.7 else self.mem(16, 16) if kind[0] == 'p' else self.mem(4 if kind == 'ss' else 8)
        r = self.r.random()
        if r < 0.7:
            op = self.r.choice(['add', 'sub', 'mul', 'mul', 'mul', 'div', 'div', 'min', 'max', 'sqrt'])
            self.emit('%s%s %s, %s' % (op, kind, src, y))
        elif r < 0.8:
            self.emit('cmp%s $%d, %s, %s' % (kind, self.r.randrange(8), src, y))
        elif r < 0.9:
            op = {'ps': 'cvtps2pd', 'pd': 'cvtpd2ps', 'ss': 'cvtss2sd', 'sd': 'cvtsd2ss'}[kind]
            if kind == 'ps':
                src = x if self.r.random() < 0.7 else self.mem(8)
            self.emit('%s %s, %s' % (op, src, y))
        else:
            op = self.r.choice(['haddps', 'hsubps', 'addsubps', 'haddpd', 'addsubpd', 'cvtps2dq', 'cvtdq2ps'])
            self.emit('%s %s, %s' % (op, self.xsrc(), y))

    def mxcsr(self, avoid=()):
        self.emit('pushl $%d' % self.r.choice([0x9fc0, 0x9fc0, 0x9f80, 0x1fc0, 0x3f80, 0x5f80, 0x7f80, 0xbfc0, 0xffc0,
                                                0x1f80]))
        self.emit('ldmxcsr (%esp)')
        self.emit('addl $4, %esp')
        if self.r.random() < 0.5:
            n = self.local()
            self.emit('j%s %df' % (self.r.choice(CC), n))
            self.lines.append('%d:' % n)
        for _ in range(self.r.randrange(1, 5)):
            k = self.r.random()
            if k < 0.45:
                self.float_op()
            elif k < 0.6:
                self.packed(avoid)
            elif k < 0.7:
                self.sse(avoid)
            elif k < 0.8:
                self.x87()
            elif k < 0.9 and 'ecx' not in avoid and 'edi' not in avoid:
                self.emit('leal %d(%%esi), %%edi' % (MEM_BASE + self.r.randrange(MEM_SIZE - 200)))
                self.emit('movl $%d, %%ecx' % self.r.randrange(17, 40))
                self.emit('cld')
                self.emit('rep stosl')
            else:
                self.integer(avoid)

    def sse4(self, avoid=()):
        r = self.r.random()
        x, y = self.xmm(), self.xmm()
        imm = self.r.randrange(256)
        if r < 0.2:
            op = self.r.choice(['roundss', 'roundsd', 'roundps', 'roundpd'])
            imm = self.r.choice([0, 1, 2, 3, 4, 8, 9, 10, 11, 12, self.r.randrange(16), imm])
            src = x if self.r.random() < 0.7 else self.mem(16, 16) if op[-2] == 'p' else self.mem(4 if op[-1] == 's' else 8)
            self.emit('%s $%d, %s, %s' % (op, imm, src, y))
        elif r < 0.32:
            op = self.r.choice(['blendps', 'blendpd', 'pblendw', 'mpsadbw', 'dpps', 'dppd'])
            self.emit('%s $%d, %s, %s' % (op, imm, self.xsrc(), y))
        elif r < 0.47:
            op = self.r.choice(['pextrb', 'pextrd', 'extractps', 'pextrw'])
            dst = self.reg(avoid) if op != 'pextrw' and self.r.random() < 0.6 else self.mem(4)
            self.emit('%s $%d, %s, %s' % (op, imm, x, dst))
        elif r < 0.62:
            op = self.r.choice(['pinsrb', 'pinsrd', 'insertps', 'insertps'])
            if op == 'insertps':
                src = x if self.r.random() < 0.7 else self.mem(4)
            else:
                src = self.reg() if self.r.random() < 0.6 else self.mem(1 if op == 'pinsrb' else 4)
            self.emit('%s $%d, %s, %s' % (op, imm, src, y))
        elif r < 0.77:
            op = self.r.choice(['pminsb', 'pminsd', 'pminuw', 'pminud', 'pmaxsb', 'pmaxsd', 'pmaxuw', 'pmaxud',
                                'pcmpeqq', 'pcmpgtq', 'pmulld', 'pmuldq', 'packusdw', 'phminposuw'])
            self.emit('%s %s, %s' % (op, self.xsrc(), y))
        elif r < 0.86:
            op = self.r.choice(['pmovsxbw', 'pmovsxbd', 'pmovsxbq', 'pmovsxwd', 'pmovsxwq', 'pmovsxdq',
                                'pmovzxbw', 'pmovzxbd', 'pmovzxbq', 'pmovzxwd', 'pmovzxwq', 'pmovzxdq'])
            size = {'bw': 8, 'bd': 4, 'bq': 2, 'wd': 8, 'wq': 4, 'dq': 8}[op[-2:]]
            self.emit('%s %s, %s' % (op, x if self.r.random() < 0.6 else self.mem(size), y))
        elif r < 0.93:
            op = self.r.choice(['blendvps', 'blendvpd', 'pblendvb', 'ptest', 'movntdqa'])
            if op == 'ptest':
                self.emit('ptest %s, %s' % (self.xsrc(), y))
                self.consumer(avoid)
            elif op == 'movntdqa':
                self.emit('movntdqa %s, %s' % (self.mem(16, 16), y))
            else:
                self.emit('%s %%xmm0, %s, %s' % (op, self.xsrc(), y))
        elif r < 0.97 or 'ecx' in avoid:
            op = self.r.choice(['crc32b', 'crc32w', 'crc32l', 'popcntl', 'popcntw'])
            dst = self.reg(avoid)
            if op[-1] == 'w' and op.startswith('popcnt'):
                src, dst = (self.r16() if self.r.random() < 0.6 else self.mem(2)), '%' + dst[2:]
            elif op == 'crc32b':
                src = self.r8() if self.r.random() < 0.6 else self.mem(1)
            elif op == 'crc32w':
                src = self.r16() if self.r.random() < 0.6 else self.mem(2)
            else:
                src = self.reg() if self.r.random() < 0.6 else self.mem(4)
            self.emit('%s %s, %s' % (op, src, dst))
        else:
            op = self.r.choice(['pcmpestri', 'pcmpestrm', 'pcmpistri', 'pcmpistrm'])
            self.emit('%s $%d, %s, %s' % (op, imm & 0x7f, x if self.r.random() < 0.6 else self.mem(16), y))
            if self.r.random() < 0.5:
                self.consumer(avoid)

    def mmx(self, avoid=()):
        m = lambda: '%%mm%d' % self.r.randrange(8)
        r = self.r.random()
        if r < 0.2:
            self.emit('movq %s, %s' % (self.mem(8), m()))
        elif r < 0.3:
            self.emit('movd %s, %s' % (self.reg(avoid), m()))
        elif r < 0.75:
            op = self.r.choice(['paddb', 'paddw', 'paddd', 'paddq', 'psubb', 'psubw', 'psubd', 'paddusb', 'psubsw',
                                'pmullw', 'pmulhw', 'pmaddwd', 'pcmpeqb', 'pcmpgtw', 'punpcklbw', 'punpckhwd',
                                'packuswb', 'packssdw', 'pand', 'pandn', 'por', 'pxor', 'pavgb', 'pminub', 'pmaxsw'])
            self.emit('%s %s, %s' % (op, m() if self.r.random() < 0.7 else self.mem(8), m()))
        elif r < 0.85:
            op = self.r.choice(['psrlw', 'psraw', 'psllw', 'psrld', 'psrad', 'pslld', 'psrlq', 'psllq'])
            self.emit('%s $%d, %s' % (op, self.r.choice([0, 1, 7, 15, 16, 31, 32, 63, 64]), m()))
        elif r < 0.95:
            self.emit('movq %s, %s' % (m(), self.mem(8)))
        else:
            self.emit('movd %s, %s' % (m(), self.reg(avoid)))
        if self.r.random() < 0.3:
            self.emit('emms')

    def x87_arith(self, avoid=()):
        depth = 0
        if self.r.random() < 0.15:
            self.emit('pushl $%d' % self.r.choice([0x037f, 0x077f, 0x0b7f, 0x0f7f, 0x027f, 0x007f, 0x007f, 0x007f, 0x0e7f]))
            self.emit('fldcw (%esp)')
            self.emit('addl $4, %esp')
        for _ in range(self.r.randrange(1, 4)):
            self.emit(self.r.choice(['fldl %s' % self.mem(8), 'flds %s' % self.mem(4), 'fildl %s' % self.mem(4),
                                     'filds %s' % self.mem(2), 'fildll %s' % self.mem(8), 'fld1', 'fldz', 'fldpi',
                                     'fldl2e', 'fldln2', 'fldlg2', 'fldl2t']))
            depth += 1
        for _ in range(self.r.randrange(1, 6)):
            k = self.r.random()
            ar = self.r.choice(['fadd', 'fsub', 'fsubr', 'fmul', 'fdiv', 'fdivr'])
            if k < 0.2 and depth > 1:
                i = self.r.randrange(1, depth)
                self.emit(self.r.choice(['%s %%st(%d), %%st' % (ar, i), '%s %%st, %%st(%d)' % (ar, i)]))
            elif k < 0.3 and depth > 1:
                self.emit('%sp %%st, %%st(%d)' % (ar, self.r.randrange(1, depth)))
                depth -= 1
            elif k < 0.45:
                self.emit('%s %s' % (ar + self.r.choice(['s', 'l']), self.mem(8)) if self.r.random() < 0.6 else
                          '%s %s' % ('fi' + ar[1:] + self.r.choice(['l', 's']), self.mem(4)))
            elif k < 0.55:
                self.emit(self.r.choice(['fchs', 'fabs', 'fsqrt', 'fxch %st(0)']))
            elif k < 0.62 and depth > 1:
                self.emit('fxch %%st(%d)' % self.r.randrange(1, depth))
            elif k < 0.68 and depth < 7:
                self.emit('fld %%st(%d)' % self.r.randrange(depth))
                depth += 1
            elif k < 0.82 and depth > 1:
                pops = self.r.choice([0, 1, 2]) if depth > 2 else self.r.choice([0, 1])
                if self.r.random() < 0.5 and pops < 2:
                    op = self.r.choice(['fcomi', 'fucomi']) + ('p' if pops else '')
                    self.emit('%s %%st(%d), %%st' % (op, self.r.randrange(1, depth)))
                    depth -= pops
                    self.consumer(avoid)
                elif 'eax' not in avoid:
                    if pops == 2:
                        self.emit(self.r.choice(['fcompp', 'fucompp']))
                    else:
                        op = self.r.choice(['fcom', 'fucom']) + ('p' if pops else '')
                        self.emit('%s %%st(%d)' % (op, self.r.randrange(1, depth)))
                    depth -= pops
                    self.emit('fnstsw %ax')
                    if self.r.random() < 0.7:
                        self.emit('sahf')
                        self.consumer(avoid)
            elif k < 0.88 and 'eax' not in avoid:
                self.emit(self.r.choice(['ftst', 'fcoms %s' % self.mem(4), 'fcoml %s' % self.mem(8)]))
                self.emit('fnstsw %ax')
            elif k < 0.95 and depth > 1:
                self.emit(self.r.choice(['fistl', 'fistps', 'fistpl', 'fistpll', 'fisttpl', 'fisttpll', 'fists']) +
                          ' ' + self.mem(8))
                if not self.lines[-1].split()[0].startswith('fist ') and 'p' in self.lines[-1].split()[0][4:]:
                    depth -= 1
            elif depth > 1:
                self.emit('fstp %%st(%d)' % self.r.randrange(1, depth))
                depth -= 1
        for _ in range(depth):
            self.emit(self.r.choice(['fstpl %s' % self.mem(8), 'fstps %s' % self.mem(4), 'fistpl %s' % self.mem(4)]))

    def r16(self, avoid=()):
        return '%' + self.reg(avoid)[2:]

    def narrow(self, avoid=()):
        r = self.r.random()
        op = self.r.choice(['add', 'sub', 'and', 'or', 'xor', 'adc', 'sbb', 'cmp', 'test'])
        imm16 = '$%d' % self.r.choice([0, 1, 0x7fff, 0x8000, 0xffff, self.r.randrange(0x10000)])
        if r < 0.2:
            self.emit('%sw %s, %s' % (op, self.r16(avoid), self.r16(avoid)))
        elif r < 0.35:
            self.emit('%sw %s, %s' % (op, imm16, self.r16(avoid)))
        elif r < 0.45:
            self.emit('%sw %s, %s' % (op, imm16, self.mem(2)))
        elif r < 0.55:
            self.emit('%sw $%d, %s' % (op, self.r.randrange(-128, 128), self.mem(2)))
        elif r < 0.65:
            self.emit('%sw %s, %s' % (op, self.mem(2) if op != 'test' else self.r16(avoid), self.r16(avoid)))
        elif r < 0.72:
            self.emit('%sw %s, %s' % (op, self.r16(avoid), self.mem(2)))
        elif r < 0.78 and 'eax' not in avoid:
            self.emit('%sw %s, %%ax' % (op, imm16))
        elif r < 0.9:
            k = self.r.choice(['incb', 'decb'])
            self.emit('%s %s' % (k, self.mem(1) if self.r.random() < 0.4 else
                                 ('%' + self.r.choice([x for x in R8 if not avoid or x[0] not in [a[1] for a in avoid]]))))
        else:
            k = self.r.choice(['incw', 'decw'])
            self.emit('%s %s' % (k, self.mem(2) if self.r.random() < 0.4 else self.r16(avoid)))
        if self.r.random() < 0.6:
            self.consumer(avoid)

    def misc(self, avoid=()):
        r = self.r.random()
        if r < 0.3:
            self.emit('bswap %s' % self.reg(avoid))
        elif r < 0.55:
            self.emit('set%s %s' % (self.r.choice(CC), self.mem(1)))
        elif r < 0.75 and 'edi' not in avoid:
            self.emit('leal %d(%%esi), %%edi' % (MEM_BASE + 16 + self.r.randrange(MEM_SIZE - 48)))
            self.emit(self.r.choice(['cld', 'cld', 'std']))
            self.emit(self.r.choice(['stosl', 'stosb']))
        elif r < 0.85 and not avoid:
            self.emit('pushl %esi')
            self.emit('leal %d(%%esi), %%edi' % (MEM_BASE + 64 + self.r.randrange(MEM_SIZE - 160)))
            self.emit('leal %d(%%esi), %%esi' % (MEM_BASE + 64 + self.r.randrange(MEM_SIZE - 160)))
            self.emit('movl $%d, %%ecx' % self.r.choice([0, 1, 2, 3, 7, 15, 16, 17, 20]))
            self.emit(self.r.choice(['cld', 'cld', 'cld', 'std']))
            self.emit(self.r.choice(['rep movsl', 'rep movsb', 'rep stosl', 'rep stosb', 'rep movsw', 'rep stosw']))
            self.emit('popl %esi')
        elif r < 0.88 and not avoid:
            self.emit('pushl %esi')
            self.emit('leal %d(%%esi), %%edi' % (MEM_BASE + 64 + self.r.randrange(MEM_SIZE - 160)))
            self.emit('leal %d(%%esi), %%esi' % (MEM_BASE + 64 + self.r.randrange(MEM_SIZE - 160)))
            self.emit(self.r.choice(['cld', 'cld', 'cld', 'std']))
            for _ in range(self.r.randrange(1, 4)):
                self.emit(self.r.choice(['movsl', 'movsb', 'movsw']))
            self.emit('popl %esi')
        elif r < 0.91 and not avoid:
            a, b = self.reg(avoid), self.reg(avoid)
            self.emit(self.r.choice(['shrl %s' % a, 'addl %s, %s' % (b, a), 'cmpl %s, %s' % (b, a), 'incl %s' % a, 'fwait']))
            self.emit('%s %s' % (self.r.choice(['rcrl', 'rcll']), b))
            if self.r.random() < 0.7:
                self.emit(self.r.choice(['testl %s, %s' % (b, b), 'orl %s, %s' % (a, a), 'shrl %s' % a]))
            self.consumer()
        elif r < 0.95 and not avoid:
            self.emit('pushl %esi')
            self.emit('leal %d(%%esi), %%edi' % (MEM_BASE + 64 + self.r.randrange(MEM_SIZE - 200)))
            if self.r.random() < 0.3:
                self.emit('movl %edi, %esi')
            else:
                self.emit('leal %d(%%esi), %%esi' % (MEM_BASE + 64 + self.r.randrange(MEM_SIZE - 200)))
            self.emit('movl $%d, %%ecx' % self.r.choice([0, 1, 2, 3, 7, 16, 31, 32, 33]))
            self.emit(self.r.choice(['cld', 'cld', 'cld', 'std']))
            size = self.r.choice('bwl')
            what = self.r.choice(['repe cmps', 'repe cmps', 'repne scas', 'repe scas'])
            if 'scas' in what and self.r.random() < 0.5:
                self.emit('movl %d(%%edi), %%eax' % self.r.randrange(40))
            self.emit(what + size)
            self.emit('popl %esi')
            self.consumer()
        else:
            self.emit(self.r.choice(['cld', 'std']))

    def any(self, avoid=(), nested=False):
        r = self.r.random()
        if r < 0.05:
            self.misc(avoid)
        elif r < 0.1:
            self.narrow(avoid)
        elif r < 0.42:
            self.integer(avoid)
        elif r < 0.45:
            self.mxcsr(avoid)
        elif r < 0.62:
            self.consumer(avoid)
        elif r < 0.7:
            self.sse(avoid)
        elif r < 0.78:
            if self.r.random() < 0.3:
                self.sse4(avoid)
            else:
                self.packed(avoid)
        elif r < 0.8:
            self.mmx(avoid)
        elif r < 0.835:
            self.x87_arith(avoid)
        elif r < 0.85:
            self.x87()
        elif r < 0.9 and not nested:
            a, b = self.reg(avoid), self.reg(avoid)
            self.emit('pushl %s' % a)
            self.integer(avoid)
            self.emit('popl %s' % b)
        elif r < 0.94 and not nested and not avoid:
            self.emit('call _jd_helper%d' % self.r.randrange(3))
            self.emit('testl %s, %s' % (self.reg(), self.reg()))
        elif not nested and not avoid:
            n = self.local()
            self.emit('movl $%d, %%ecx' % self.r.randrange(1, 6))
            self.lines.append('%d:' % n)
            for _ in range(self.r.randrange(1, 4)):
                self.any(('ecx',), nested=True)
            self.emit('decl %ecx')
            self.emit('jnz %db' % n)
        else:
            self.integer(avoid)

    def extra(self):
        x = self.x
        reg = '%' + x.choice(R32)
        r = x.random()
        if r < 0.25:
            self.emit('pushfl')
            self.emit('%sl $%d, %s' % (x.choice(['add', 'sub', 'and', 'xor', 'cmp']), x.randrange(-300, 300), reg))
            self.emit('popfl')
            self.emit('set%s %%%s' % (x.choice(CC), x.choice(R8)))
        elif r < 0.4:
            self.emit('pushl %s' % reg)
            self.emit('popfl')
            self.emit(x.choice(['cmov%sl %s, %s' % (x.choice(CC), reg, '%' + x.choice(R32)), 'set%s %%%s' % (x.choice(CC), x.choice(R8)),
                                'adcl $%d, %s' % (x.randrange(100), reg)]))
            self.emit('cld')
        elif r < 0.5:
            self.emit('pushfl')
            self.emit('popl %s' % reg)
        elif r < 0.7:
            mm, xr = '%%mm%d' % x.randrange(8), '%%xmm%d' % x.randrange(8)
            m8 = '%d(%%esi)' % (MEM_BASE + 8 * x.randrange(0, (MEM_SIZE - 16) // 8))
            self.emit(x.choice(['cvtpi2ps %s, %s' % (mm, xr), 'cvtpi2ps %s, %s' % (m8, xr), 'cvttps2pi %s, %s' % (xr, mm),
                                'cvttps2pi %s, %s' % (m8, mm), 'cvtps2pi %s, %s' % (xr, mm), 'cvtps2pi %s, %s' % (m8, mm)]))
            if x.random() < 0.5:
                self.emit(x.choice(['movq %s, %s' % (mm, m8), 'movd %s, %s' % (mm, reg)]))
            if x.random() < 0.3:
                self.emit('emms')
        elif r < 0.75:
            off = MEM_BASE + x.randrange(0, MEM_SIZE - 16)
            if x.random() < 0.8: off -= off % 4
            self.emit('xchgl %s, %d(%%esi)' % (reg, off) if x.random() < 0.5 else 'xchgl %d(%%esi), %s' % (off, reg))
        elif r < 0.8:
            self.emit('movw $%d, %s' % (x.choice([0, 1, 0x7fff, 0x8000, 0xffff, x.randrange(0x10000)]), '%' + reg[2:]))
        elif r < 0.85:
            # 16-byte aligned operands whose displacement is not a multiple of 16, or with an index
            q, odd = x.randrange(0, (MEM_SIZE - 32) // 16), x.randrange(1, 16)
            self.emit('leal %d(%%esi), %s' % (MEM_BASE + 16 * q + odd, reg))
            xr = '%%xmm%d' % x.randrange(8)
            op = x.choice(['movaps', 'movdqa', 'movapd', 'andps', 'xorps'])
            if x.random() < 0.5:
                self.emit('%s %d(%s), %s' % (op, -odd, reg, xr) if op in ('andps', 'xorps') or x.random() < 0.6 else
                          '%s %s, %d(%s)' % (op, xr, -odd, reg))
            else:
                self.emit('movl $%d, %s' % (MEM_BASE + 16 * q, reg))
                self.emit('%s (%%esi,%s,1), %s' % (op, reg, xr) if op in ('andps', 'xorps') or x.random() < 0.6 else
                          '%s %s, (%%esi,%s,1)' % (op, xr, reg))
        else:
            # a base register near 4 GB and a displacement that wraps into the program's mach header at 0x1000
            k = x.randrange(0x40, 0xb80) * 4
            other = [r for r in R32 if r != reg[1:]]
            self.emit('movl $0x%x, %s' % ((1 << 32) - k, reg))
            for _ in range(x.randrange(1, 3)):
                disp = k + 0x1000 + x.randrange(0, 0x40) * 4
                dst = '%' + x.choice(other)
                self.emit(x.choice(['movl %d(%s), %s' % (disp, reg, dst), 'addl %d(%s), %s' % (disp, reg, dst),
                                    'movss %d(%s), %%xmm%d' % (disp, reg, x.randrange(8)),
                                    'movzbl %d(%s), %s' % (k + 0x1000 + x.randrange(0x100), reg, dst) if k < 0xe00 else
                                    'cmpl %d(%s), %s' % (disp, reg, dst)]))

    def bridge(self):
        """a call to one of the libc functions that are written out at the call"""
        c = self.c
        at = lambda room: MEM_BASE + c.randrange(0, MEM_SIZE - room)
        name = c.choice(['memcpy', 'memmove', 'memset', 'memcmp', 'strcmp', 'strlen', 'tolower', 'toupper'])
        size = c.choice([0, 1, 2, 3, 4, 5, 7, 8, 11, 15, 16, 17, 24, 31, 32, 33, 48, 63, 64, 65, 100, 127, 128, 129])
        first, second = at(132), at(132)
        if name in ('tolower', 'toupper'):
            self.emit('movzbl %d(%%esi), %%eax' % first if c.random() < 0.7 else 'movl %d(%%esi), %%eax' % first)
            if c.random() < 0.6:
                self.emit('andl $127, %eax')
            self.emit('pushl %eax')
            words = 1
        elif name == 'strlen':
            self.emit('movb $0, %d(%%esi)' % (first + c.randrange(0, 110)))
            self.emit('leal %d(%%esi), %%eax' % first)
            self.emit('pushl %eax')
            words = 1
        else:
            if name in ('memcmp', 'strcmp') and c.random() < 0.7:
                for k in range(0, 20, 4):
                    self.emit('movl %d(%%esi), %%eax' % (first + k))
                    self.emit('movl %%eax, %d(%%esi)' % (second + k))
                if c.random() < 0.5:
                    self.emit('movb $%d, %d(%%esi)' % (c.randrange(256), second + c.randrange(20)))
            if name == 'strcmp':
                end = c.randrange(1, 110)
                self.emit('movb $0, %d(%%esi)' % (first + end))
                self.emit('movb $0, %d(%%esi)' % (second + end))
            else:
                self.emit('pushl $%d' % size)
            self.emit('leal %d(%%esi), %%eax' % second)
            self.emit('pushl %eax')
            self.emit('leal %d(%%esi), %%eax' % first)
            self.emit('pushl %eax')
            words = 2 if name == 'strcmp' else 3
        self.emit('call _%s' % {'tolower': '__tolower', 'toupper': '__toupper'}.get(name, name))
        self.emit('addl $%d, %%esp' % (4 * words))
        if name in ('memcpy', 'memmove', 'memset'):
            self.emit('subl %esi, %eax')

    def wide(self):
        # disp(base, index, scale) in the state whose parts wrap around 4 GB in every way, the index often from the input
        w = self.w
        if w.random() < 0.3:
            # disp(base) whose base lies above it
            base, other = w.sample(R32, 2)
            disp = w.choice([-0x2000, 0x1f40, 0x2000, 0x3ff0, 0x12345, 0x123450, -0x123450, 0xf00000, w.randrange(1, 1 << 24)])
            off = MEM_BASE + 16 * w.randrange(0, (MEM_SIZE - 48) // 16)
            if w.random() < 0.6:
                off, disp = w.randrange(0x40) * 4, 0x1000 + 4 * w.randrange(1, 0x10000)
                self.emit('movl $%d, %%%s' % (off + 0x1000 - disp, base))
                ops = ['movl %s, %%{o}', 'addl %s, %%{o}', 'cmpl $5, %s', 'movzbl %s, %%{o}', 'movsd %s, %%{x}', 'movups %s, %%{x}']
            else:
                self.emit('leal %d(%%esi), %%%s' % (off - disp, base))
                ops = ['movl %s, %%{o}', 'addl %%{o}, %s', 'incl %s', 'movw $7, %s', 'movups %%{x}, %s', 'movsd %s, %%{x}', 'movzwl %s, %%{o}']
            for _ in range(w.randrange(1, 4)):
                self.emit((w.choice(ops) % ('%d(%%%s)' % (disp + w.randrange(8), base))).format(o=other, x='xmm%d' % w.randrange(8)))
            return
        base, index, other = w.sample(R32, 3)
        shift, off = w.randrange(4), MEM_BASE + 16 * w.randrange(0, (MEM_SIZE - 16) // 16)
        disp = w.choice([0, 0, 16, -16, 0x1230, -0x4560, 0xffff0, 0x123450, -0xfedcb0, 0x7654320, w.getrandbits(28) << 4])
        kind = w.random()
        if kind < 0.6:
            self.emit('movl $%d, %%%s' % (w.choice([0, 1, -1, 5, -300, 70000, -70000, 0x7fffffff, 0x80000000, 0x40000000, w.getrandbits(32)]), index))
        elif kind < 0.8:
            self.emit('%s $%d, %%%s' % (w.choice(['shrl', 'sarl']), w.randrange(1, 32), index))
        self.emit('movl %%%s, %%%s' % (index, base))
        if shift: self.emit('shll $%d, %%%s' % (shift, base))
        self.emit('negl %%%s' % base)
        self.emit('leal %d(%%esi,%%%s), %%%s' % (((off - disp + (1 << 31)) & 0xffffffff) - (1 << 31), base, base))
        low = [r for r in R32 if r[2] == 'x' and r not in (base, index)]
        for _ in range(w.randrange(1, 4)):
            near = w.choice([0, 0, 0, 4, 8, 1, 3])
            at = '%d(%%%s,%%%s,%d)' % (((disp + near + (1 << 31)) & 0xffffffff) - (1 << 31), base, index, 1 << shift)
            xmm = '%%xmm%d' % w.randrange(8)
            ops = ['movl %s, %%%s' % (at, other), 'movl %%%s, %s' % (other, at), 'addl %s, %%%s' % (at, other), 'addl %%%s, %s' % (other, at),
                   'cmpl $5, %s' % at, 'incl %s' % at, 'movzbl %s, %%%s' % (at, other), 'movswl %s, %%%s' % (at, other), 'movb $7, %s' % at,
                   'movw $300, %s' % at, 'movss %s, %s' % (at, xmm), 'movsd %s, %s' % (xmm, at), 'addsd %s, %s' % (at, xmm),
                   'movups %s, %s' % (at, xmm), 'movups %s, %s' % (xmm, at), 'imull %s, %%%s' % (at, other), 'fldl %s; fstpl %s' % (at, at)]
            if not near: ops += ['movaps %s, %s' % (at, xmm), 'movdqa %s, %s' % (xmm, at), 'paddd %s, %s' % (at, xmm)] * 2
            if low: ops += ['movb %%%sl, %s' % (w.choice(low)[1], at), 'addb %s, %%%sh' % (at, w.choice(low)[1])]
            self.emit(w.choice(ops))

    def compare(self):
        # compares whose flags only the jump behind them reads: both ways on start by writing them
        w, saved = self.w, self.r
        self.r = w
        skip = self.local()
        byte = '$%d' % w.choice([0, 0, 0, 1, 0x7f, 0x80, 0xff, w.randrange(256)])
        at = self.mem(1)
        if w.random() < 0.3: self.emit('movb %s, %s' % (byte, at))
        self.emit(w.choice(['cmpb %s, %s' % (byte, at), 'cmpb %s, %s' % (byte, at), 'cmpb %s, %s' % (byte, self.r8()), 'cmpb %s, %s' % (self.r8(), self.r8()),
                            'cmpb %s, %s' % (at, self.r8()), 'cmpb %s, %s' % (self.r8(), at), 'cmpl $0, %s' % self.reg(), 'cmpl $0, %s' % self.mem(),
                            'cmpl %s, %s' % (self.reg(), self.reg()), 'ucomisd %%xmm%d, %%xmm%d' % (w.randrange(8), w.randrange(8)),
                            'comiss %%xmm%d, %%xmm%d' % (w.randrange(8), w.randrange(8))]))
        self.emit('j%s %df' % (w.choice(CC), skip))
        self.emit('leal %d(%s), %s' % (w.randrange(1, 100), self.reg(), self.reg()))
        self.emit('testl %s, %s' % (self.reg(), self.reg()))
        self.lines.append('%d:' % skip)
        self.emit('addl %s, %s' % (self.imm(), self.reg()))
        self.r = saved

    def turns(self):
        # a loop of several blocks: ifs, early exits, the test at the top or at the bottom, tables, constants
        w, saved = self.w, self.r
        self.r = w
        top, out = self.local(), self.local()
        at_top, table = w.random() < 0.3, w.choice(R32)

        def some(most):
            for _ in range(w.randrange(most + 1)):
                r = w.random()
                if r < 0.6:
                    self.any((), nested=True)
                elif r < 0.7:
                    self.emit('movl $%d, %s' % (w.getrandbits(32) - (1 << 31), self.mem(4, 4)))
                elif r < 0.75:
                    self.emit('cmpl $%d, %%%s' % (w.getrandbits(32) - (1 << 31), table))
                else:
                    self.emit('andl $%d, %%%s' % (w.choice([31, 63, 127, 7]), table))
                    at = '%d(%%esi,%%%s,%d)' % (MEM_BASE + 4 * w.randrange(4), table, w.choice([1, 2, 4]))
                    if w.random() < 0.4: at = '_jd_state+%d(,%%%s,%d)' % (MEM_BASE + 4 * w.randrange(4), table, w.choice([1, 2, 4]))
                    reg = w.choice([x for x in R32 if x != table])
                    self.emit(w.choice(['movl %s, %%%s' % (at, reg), 'addl %%%s, %s' % (reg, at), 'xorl %s, %%%s' % (at, reg), 'movzbl %s, %%%s' % (at, reg),
                                        'movl %%%s, %s' % (reg, at), 'movss %s, %%xmm%d' % (at, w.randrange(8)), 'movw $5, %s' % at, 'incl %s' % at]))

        def test(label):
            if w.random() < 0.2:
                self.emit('%s %%xmm%d, %%xmm%d' % (w.choice(['ucomisd', 'comiss', 'ucomiss']), w.randrange(8), w.randrange(8)))
            elif w.random() < 0.8:
                self.emit(w.choice(['cmpl %s, %s' % (self.imm(), self.reg()), 'testl %s, %s' % (self.imm(), self.reg()), 'cmpl %s, %s' % (self.mem(), self.reg()),
                                    'testb $%d, %s' % (w.randrange(256), self.r8()), 'subl %s, %s' % (self.reg(), self.reg())]))
            self.emit('j%s %df' % (w.choice(CC), label))

        self.emit('pushl $%d' % w.randrange(3, 40))
        self.lines.append('%d:' % top)
        if at_top:
            self.emit('decl (%esp)')
            self.emit('js %df' % out)
        for _ in range(w.randrange(4)):
            some(3)
            if w.random() < 0.15:
                test(out)
            elif w.random() < 0.8:
                skip = self.local()
                test(skip)
                some(3)
                self.lines.append('%d:' % skip)
        some(3)
        if at_top:
            self.emit('jmp %db' % top)
        else:
            self.emit('decl (%esp)')
            self.emit('jnz %db' % top)
        self.lines.append('%d:' % out)
        self.emit('leal 4(%esp), %esp')
        self.r = saved

    def rows(self):
        # a loop of one block, or the same without the jump, whose operands wrap around 4 GB in every way: a table entered from
        # its middle with a negative row, a pointer in the index's place, an index from the input that differs between runs
        v = self.v
        base, index, count, other = v.sample(R32, 4)
        shift, step, loop = v.randrange(4), v.choice([1, 1, 1, -1, 2, -2]), v.random() < 0.7
        turns = v.randrange(2, 12) if loop else 1
        reach = turns * abs(step) << shift
        off = MEM_BASE + 4 * v.randrange((reach + 3) // 4, (MEM_SIZE - 48 - reach) // 4)
        if v.random() < 0.5: off &= ~15
        table = v.random() < 0.5
        disp = v.choice([256, 1024, 4096, 4100, 0x12340]) if table else v.choice([0, 0, 8, -8, 300, -300, 0x1230, -0x4560, 0x12340, 0x654320, -0xfedcb0, 0x7654320])
        kind = v.random()
        if kind < 0.3:
            self.emit('movl $%d, %%%s' % (v.choice([0, 1, -1, 5, -300, 70000, -70000, 0x7ffffff0, 0x80000000, 0x40000000, v.getrandbits(32)]), index))
        elif kind < 0.7:
            self.emit('andl $%d, %%%s' % (v.choice([15, 255, 4095]), index))
            self.emit('subl $%d, %%%s' % (v.choice([0, 8, 128, 2048]), index))
        self.emit('movl %%%s, %%%s' % (index, base))
        if shift: self.emit('shll $%d, %%%s' % (shift, base))
        self.emit('negl %%%s' % base)
        if table:
            self.emit('addl $%d, %%%s' % (-disp, base))
        else:
            self.emit('leal %d(%%esi,%%%s), %%%s' % (((off - disp + (1 << 31)) & 0xffffffff) - (1 << 31), base, base))
        if loop: self.emit('movl $%d, %%%s' % (turns, count))
        turned = not shift and v.random() < 0.5
        if turned: base, index = index, base
        walk = base if turned else index

        def at():
            near = v.choice([0, 0, 0, 4, 8, 1, 3, 15])
            text = '_jd_state+%d' % (off + disp + near) if table else '%d' % (((disp + near + (1 << 31)) & 0xffffffff) - (1 << 31))
            return '%s(%%%s,%%%s,%d)' % (text, base, index, 1 << shift)

        low = [r for r in R32 if r[2] == 'x' and r not in (base, index, count)]
        lines = []
        for _ in range(v.randrange(1, 5)):
            xmm = '%%xmm%d' % v.randrange(8)
            ops = ['movl A, R', 'movl R, A', 'addl A, R', 'addl R, A', 'cmpl $5, A; adcl $3, R', 'incl A', 'decl A', 'negl A', 'notl A', 'shll $3, A',
                   'movzbl A, R', 'movzwl A, R', 'movswl A, R', 'movswl A, R', 'movsbl A, R', 'movb $7, A', 'movw $300, A', 'movl $0x1234567, A',
                   'testl $255, A; cmovel A, R', 'imull A, R', 'imull $77, A, R', 'xorl $0x12345678, A', 'orb $1, A', 'xaddl R, A', 'xchgl R, A',
                   'lock; addl R, A', 'leal A, R', 'movss A, X', 'movss X, A', 'movsd A, X', 'movsd X, A', 'movups A, X', 'movups X, A', 'addsd A, X',
                   'addss A, X', 'movq A, X', 'movq X, A', 'movhps A, X', 'movhps X, A', 'movlps X, A', 'movd A, X', 'movd X, A', 'cvtsi2sdl A, X',
                   'fildl A; fistpl A', 'fldl A; fstpl A', 'flds A; fstps A', 'movsd A, X; movsd X, A', 'pushl A; popl R']
            if low: ops += ['movb L, A', 'movb A, L', 'addb A, L', 'movw W, A', 'movw A, W', 'addw A, W', 'movsbw A, W', 'cmpb $0, A; setne L'] * 2
            here, reg = at(), v.choice(low) if low else ''
            names = {'A': here, 'R': '%' + other, 'X': xmm, 'L': '%' + reg[1:2] + v.choice('lh'), 'W': '%' + reg[1:]}
            lines.append(' '.join(names.get(w.rstrip(',;'), w.rstrip(',;')) + w[len(w.rstrip(',;')):] for w in v.choice(ops).split(' ')))
        lines.insert(v.randrange(len(lines) + 1), {1: 'incl %%%s', -1: 'decl %%%s'}.get(step, 'addl $%d, %%%%%%s' % step) % walk)
        top = self.local()
        if loop: self.lines.append('%d:' % top)
        for line in lines: self.emit(line)
        if loop:
            self.emit('decl %%%s' % count)
            self.emit('jnz %db' % top)

    def addresses(self):
        # accesses through bases and indexes that moves, lea, add, inc, push and pop change between them
        y = self.y
        regs = y.sample(R32, 5)
        at = {}
        signed = lambda v: ((v + (1 << 31)) & 0xffffffff) - (1 << 31)
        if y.random() < 0.7:
            at[regs[0]] = ('p', y.randrange(-400, 400))
            self.emit('leal %d(%%esi), %%%s' % (at[regs[0]][1], regs[0]))
        at[regs[1]] = ('n', y.choice([0, 1, 3, 17, -5, 0x1000, y.randrange(1 << 32)]) & 0xffffffff)
        self.emit('movl $%d, %%%s' % (signed(at[regs[1]][1]), regs[1]))

        def operand(size=4):
            where = MEM_BASE + y.randrange(0, MEM_SIZE - 16)
            if y.random() < 0.7:
                where -= where % size
            points = [k for k in at if at[k][0] == 'p'] + ['esi']
            counts = [k for k in at if at[k][0] == 'n']
            base = y.choice(points) if y.random() < 0.85 else None
            index = y.choice(counts) if counts and y.random() < 0.6 else None
            if index is None and base is None:
                return '_jd_state+%d' % where
            off = 0 if base is None else 0 if base == 'esi' else at[base][1]
            scale = y.choice([1, 2, 4, 8])
            if index:
                off += at[index][1] * scale
            disp = signed(where - off)
            head = '%d' % disp if base else '_jd_state%+d' % disp
            return '%s(%s%s)' % (head, '%' + base if base else '', ',%%%s,%d' % (index, scale) if index else '')

        for _ in range(y.randrange(4, 12)):
            if not at:
                break
            k = y.random()
            known, dst = y.choice(list(at)), y.choice(regs)
            kind, v = at[known]
            if k < 0.45:
                op = y.random()
                m = operand()
                if op < 0.3:
                    self.emit('%s %s, %%%s' % (y.choice(['movl', 'movl', 'addl', 'xorl', 'imull', 'movzbl', 'movswl']), m, dst))
                    at.pop(dst, None)
                elif op < 0.6:
                    self.emit('%s %s, %s' % (y.choice(['movl', 'movl', 'addl', 'subl', 'cmpl', 'testl']),
                                             y.choice(['%' + y.choice([q for q in regs if q not in at or at[q][0] == 'n'] or ['esp']),
                                                       '$%d' % y.randrange(-9, 300)]).replace('%esp', '$7'), m))
                elif op < 0.7:
                    self.emit('%s %s' % (y.choice(['incl', 'decl', 'negl', 'notl']), m))
                elif op < 0.8:
                    self.emit('movss %s, %%xmm%d' % (m, y.randrange(8)) if y.random() < 0.5 else 'movss %%xmm%d, %s' % (y.randrange(8), m))
                elif op < 0.87:
                    self.emit('pushl %s' % m)
                    self.emit('popl %s' % operand())
                elif op < 0.95:
                    # slow paths that come back into the block: a NaN, a locked operand across a boundary
                    self.emit(y.choice(['flds %s\n    fstps %s' % (m, operand()), 'lock\n    addl $%d, %s' % (y.randrange(99), m)]))
                else:
                    self.emit('movb $%d, %s' % (y.randrange(256), m))
            elif k < 0.55:
                d = y.choice([1, 2, 4, 8, 16, 255, 256, 257, 4095, 4096, 5000, y.randrange(1 << 20)])
                op = y.choice(['addl', 'subl', 'incl', 'decl'])
                d = 1 if op in ('incl', 'decl') else d
                self.emit('%s %s%%%s' % (op, '' if op in ('incl', 'decl') else '$%d, ' % d, known))
                v = v + d if op in ('addl', 'incl') else v - d
                at[known] = (kind, v & 0xffffffff if kind == 'n' else v)
            elif k < 0.63:
                self.emit('movl %%%s, %%%s' % (known, dst))
                at[dst] = (kind, v)
            elif k < 0.7:
                d = y.randrange(-300, 300)
                self.emit('leal %d(%%%s), %%%s' % (d, known, dst))
                at[dst] = (kind, (v + d) & 0xffffffff if kind == 'n' else v + d)
            elif k < 0.75 and kind == 'n':
                n = y.randrange(4)
                self.emit('leal 0(%%esi,%%%s,%d), %%%s' % (known, 1 << n, dst))
                at[dst] = ('p', v << n)
            elif k < 0.8 and kind == 'n':
                n = y.randrange(5)
                self.emit(y.choice(['shll $%d, %%%s' % (n, known), 'imull $%d, %%%s, %%%s' % (1 << n, known, known)]))
                at[known] = (kind, (v << n) & 0xffffffff)
            elif k < 0.86:
                self.emit('pushl %%%s' % known)
                if y.random() < 0.5:
                    self.emit('movl (%%esp), %%%s' % dst)
                    at[dst] = (kind, v)
                    kind, v = at[known]
                self.emit('popl %%%s' % dst)
                at[dst] = (kind, v) if known != dst else at[dst]
            elif k < 0.94:
                # a value kept in memory, loaded again and used as an address at once, also past a branch
                m = operand()
                self.emit('movl %%%s, %s' % (known, m))
                self.emit('movl %s, %%%s' % (m, dst))
                at[dst] = (kind, v)
                if y.random() < 0.5:
                    n = self.local()
                    self.emit(y.choice(['testl %%%s, %%%s' % (dst, dst), 'cmpl $%d, %%%s' % (y.choice([0, 8, -1]), dst)]))
                    self.emit('j%s %df' % (y.choice(CC), n))
                    if y.random() < 0.5:
                        self.emit('orl $%d, %s' % (y.randrange(99), operand()))
                    self.lines.append('%d:' % n)
            else:
                self.emit('xchgl %%%s, %%%s' % (known, dst))
                other = at.get(dst)
                at[dst] = (kind, v)
                if known != dst:
                    if other:
                        at[known] = other
                    else:
                        at.pop(known, None)

    def flag_chain(self):
        # one producer of flags, instructions that leave them alone, one reader of them
        y = self.y
        a, b = '%' + y.choice(R32), '%' + y.choice(R32)
        size = y.choice('lllbbw')
        if size == 'b':
            a, b = '%' + y.choice(R8), '%' + y.choice(R8)
        elif size == 'w':
            a, b = '%' + a[2:], '%' + b[2:]
        imm = '$%d' % y.choice([0, 1, -1, 5, 0x7f, -0x80, y.randrange(-128, 128)])
        if y.random() < 0.3:
            self.emit(y.choice(['stc', 'clc', 'cmpl %eax, %ebx', 'addl %ecx, %edx', 'incl %edi', 'shrl $3, %ebp']))
        k = y.random()
        if k < 0.6:
            op = y.choice(['add', 'sub', 'cmp', 'cmp', 'adc', 'sbb', 'and', 'or', 'xor', 'test'])
            self.emit('%s%s %s, %s' % (op, size, y.choice([b, imm, a]), a))
        elif k < 0.7:
            self.emit('%s%s %s' % (y.choice(['inc', 'dec', 'neg']), size, a))
        elif k < 0.8:
            self.emit('%sl $%d, %%%s' % (y.choice(['shl', 'shr', 'sar']), y.choice([0, 1, 5, 31]), y.choice(R32)))
        elif k < 0.88:
            self.emit('movb $%d, %%cl' % y.choice([0, 1, 7, 31, 32, 33, 64]))
            self.emit('%sl %%cl, %%%s' % (y.choice(['shl', 'shr', 'sar']), y.choice(R32)) if y.random() < 0.7 else
                      '%s %%cl, %%%s, %%%s' % (y.choice(['shldl', 'shrdl']), y.choice(R32), y.choice(R32)))
        elif k < 0.94:
            self.emit('imull %%%s, %%%s' % (y.choice(R32), y.choice(R32)))
        else:
            self.emit('%s %%%s' % (y.choice(['mull', 'imull']), y.choice(R32)))
        for _ in range(y.choice([0, 0, 0, 1, 2])):
            self.emit(y.choice(['movl %%%s, %%%s' % (y.choice(R32), y.choice(R32)), 'notl %%%s' % y.choice(R32),
                                'leal 4(%%%s), %%%s' % (y.choice(R32), y.choice(R32)), 'movl $0, %%%s' % y.choice(R32)]))
        cc = y.choice(CC)
        k = y.random()
        if k < 0.25:
            self.emit('%sl %s, %%%s' % (y.choice(['adc', 'sbb']), y.choice(['$0', '$-1', '%' + y.choice(R32)]), y.choice(R32)))
            if y.random() < 0.4:
                self.emit('set%s %%%s' % (cc, y.choice(R8)))
        elif k < 0.35:
            self.emit(y.choice(['incl', 'decl']) + ' %' + y.choice(R32))
            self.emit('set%s %%%s' % (cc, y.choice(R8)))
        elif k < 0.6:
            self.emit('set%s %%%s' % (cc, y.choice(R8)))
        elif k < 0.7:
            self.emit('cmov%sl %%%s, %%%s' % (cc, y.choice(R32), y.choice(R32)))
        elif k < 0.75:
            self.emit('pushfl')
            self.emit('popl %%%s' % y.choice(R32))
        else:
            n = self.local()
            self.emit('j%s %df' % (cc, n))
            self.emit(y.choice(['adcl $3, %eax', 'xorl %ecx, %ecx', 'sete %dl', 'incl %edi', 'imull $7, %ebx, %ebx']))
            self.lines.append('%d:' % n)
            if y.random() < 0.5:
                self.emit(y.choice(['adcl $0, %edx', 'set%s %%bl' % y.choice(CC), 'decl %ebp']))

    def byte_branch(self):
        y = self.y
        a, m = '%' + y.choice(R8), self.mem_at(y)
        op = y.choice(['cmpb', 'cmpb', 'testb'])
        imm = '$%d' % y.choice([0, 1, 0x7f, 0x80, 0xff, y.randrange(256)])
        first, second = y.choice([(a, a), ('%' + y.choice(R8), a), ('%' + y.choice(R8), a), (imm, a), (imm, m), (a, m)])
        self.emit('%s %s, %s' % (op, first, second))
        n = self.local()
        self.emit('j%s %df' % (y.choice(CC), n))
        self.emit('addl $%d, %%%s' % (y.randrange(1, 999), y.choice(R32)))
        self.lines.append('%d:' % n)

    def mem_at(self, rng):
        return '%d(%%esi)' % (MEM_BASE + rng.randrange(0, MEM_SIZE - 16))

    def fused(self):
        # a copy and the operation after it, a multiplication and the shift of its high half
        y = self.y
        a, b, c = ('%' + y.choice(R32) for _ in range(3))
        if y.random() < 0.6:
            self.emit('movl %s, %s' % (b, a))
            op = y.random()
            if op < 0.6:
                self.emit('%sl %s, %s' % (y.choice(['add', 'sub', 'and', 'or', 'xor', 'adc', 'sbb', 'cmp']),
                                          y.choice([a, b, c, '$%d' % y.choice([0, 1, -1, 255, 4096, 0x12345678])]), a))
            elif op < 0.8:
                self.emit('%sl $%d, %s' % (y.choice(['shl', 'shr', 'sar']), y.randrange(32), a))
            else:
                self.emit('%sl %s' % (y.choice(['inc', 'dec', 'neg', 'not']), a))
        else:
            self.emit('movl $0x%x, %%edx' % y.choice([0xaaaaaaab, 0xcccccccd, 0x51eb851f, 0x92492493, y.getrandbits(32)]))
            self.emit('%s %s' % (y.choice(['mull', 'mull', 'imull']), y.choice(['%edx', a])))
            self.emit('%sl $%d, %%edx' % (y.choice(['shr', 'shr', 'sar', 'shl']), y.choice([0, 1, 2, 3, 31, y.randrange(32)])))
        if y.random() < 0.3:
            self.emit('set%s %%%s' % (y.choice(CC), y.choice(R8)))

    def transfers(self):
        # calls through registers and memory, returns that no call matches, frames, calls that only read the pc; the
        # translator drops flags at calls and returns, as compiled code does, so new ones follow
        y = self.y
        k = y.random()
        n = y.randrange(5)
        if k < 0.3:
            if n == 4:
                self.emit('pushl $%d' % y.randrange(999))
            if y.random() < 0.5:
                self.emit('movl $_jd_helper%d, %%ecx' % n)
                self.emit('call *%ecx')
            else:
                self.emit('movl $%d, %%ecx' % n)
                self.emit('call *_jd_table(,%ecx,4)')
        elif k < 0.45:
            m = self.local()
            self.emit('pushl $%df' % m)
            self.emit('ret')
            self.lines.append('%d:' % m)
        elif k < 0.55:
            m = self.local()
            self.emit('call %df' % m)
            self.lines.append('%d:' % m)
            self.emit('popl %%%s' % y.choice(['eax', 'ebx', 'edx']))
        elif k < 0.7:
            m = self.local()
            self.emit('movl $%df, %%edx' % m)
            self.emit(y.choice(['jmp *%edx', 'pushl %edx\n    ret', 'movl %edx, 176(%esi)\n    jmp *176(%esi)']))
            self.emit('incl %ecx')
            self.lines.append('%d:' % m)
        else:
            self.emit('pushl %ebp')
            self.emit('movl %esp, %ebp')
            self.emit('subl $%d, %%esp' % y.choice([16, 40, 296]))
            for _ in range(y.randrange(1, 5)):
                a, b = '%' + y.choice(R32[:-1]), '%' + y.choice(R32[:-1])
                self.emit(y.choice(['movl %s, -4(%%ebp)\n    movl -4(%%ebp), %s' % (a, b),
                                    'movl %s, 4(%%esp)\n    addl 4(%%esp), %s' % (a, b),
                                    'pushl %s\n    pushl (%%esp)\n    popl %s\n    popl %s' % (a, b, a),
                                    'pushl %s\n    pushl %s\n    pushl $7\n    addl $4, %%esp\n    popl %s\n    popl %s' % (a, b, a, b),
                                    'pushl %s\n    movl 0(%%esp), %s\n    popl 176(%%esi)' % (a, b),
                                    'pushl %s\n    call _jd_helper4' % a,
                                    'movl %s, 8(%%esp)\n    call _jd_helper3\n    xorl 8(%%esp), %s' % (a, b)]))
            self.emit('leave')
        self.emit('testl %eax, %eax')

    def chain(self):
        self.y.choice([self.addresses, self.addresses, self.flag_chain, self.flag_chain, self.byte_branch, self.fused,
                       self.transfers])()

    def body(self):
        for _ in range(self.length):
            self.any()
            if self.x and self.x.random() < 0.08:
                self.extra()
            if self.c and self.c.random() < 0.08:
                self.bridge()
            if self.w and self.w.random() < 0.06:
                self.wide()
            if self.w and self.w.random() < 0.03:
                self.turns()
            if self.w and self.w.random() < 0.08:
                self.compare()
            if self.v and self.v.random() < 0.08:
                self.rows()
            if self.y and self.y.random() < 0.25:
                self.chain()
        return self.lines


class StackGen(Gen):
    """The x87 stack and the mm registers as state: stacks that over- and underflow, tops and tags a block does not
    expect, loops that keep values on the stack, MMX between x87 code, and images of the whole state on the way."""

    def __init__(self, rng, length):
        super().__init__(rng, length)
        self.depth = 0
        self.wild = rng.random() < 0.3

    def fmem(self, size):
        if self.r.random() < 0.06:
            return '%d(%%esi)' % (MEM_BASE + self.r.randrange(0, MEM_SIZE - 16))
        return self.mem(size, size)

    def st(self, free=False):
        if self.wild or self.depth < 1:
            return self.r.randrange(8)
        return self.r.randrange(self.depth + (1 if free else 0)) & 7

    def fload(self):
        if self.depth >= 7 and not self.wild:
            return self.fpop()
        self.emit(self.r.choice(['fldl %s' % self.fmem(8), 'fldl %s' % self.fmem(8), 'flds %s' % self.fmem(4),
                                 'fildl %s' % self.fmem(4), 'filds %s' % self.fmem(2), 'fildll %s' % self.fmem(8),
                                 'fld1', 'fldz', 'fldpi', 'fldl2e', 'fldln2', 'fldlg2', 'fldl2t', 'fldt %s' % self.fmem(16),
                                 'fldt _jd_reals+%d' % (16 * self.r.randrange(6)), 'fld %%st(%d)' % self.st(), 'fld %%st(%d)' % self.st()]))
        self.depth += 1

    def fpop(self):
        if self.depth < 1 and not self.wild:
            return self.fload()
        self.emit(self.r.choice(['fstpl %s' % self.fmem(8), 'fstps %s' % self.fmem(4), 'fistpl %s' % self.fmem(4),
                                 'fstpl %s' % self.fmem(8), 'fstpt %s' % self.fmem(16),
                                 'fistps %s' % self.fmem(2), 'fistpll %s' % self.fmem(8), 'fisttpl %s' % self.fmem(4),
                                 'fisttpll %s' % self.fmem(8), 'fstp %st(0)', 'fstp %%st(%d)' % self.st(),
                                 'ffreep %%st(%d)' % self.st(), 'fucomp %%st(%d)' % self.st()]))
        self.depth -= 1

    def fop(self, avoid=()):
        if self.depth < 1 and not self.wild:
            return self.fload()
        k = self.r.random()
        ar = self.r.choice(['fadd', 'fsub', 'fsubr', 'fmul', 'fmul', 'fdiv', 'fdivr'])
        i = self.st()
        if k < 0.22:
            self.emit(self.r.choice(['%s %%st(%d), %%st' % (ar, i), '%s %%st, %%st(%d)' % (ar, i)]))
        elif k < 0.32 and (self.depth > 1 or self.wild):
            self.emit('%sp %%st, %%st(%d)' % (ar, self.r.randrange(1, max(2, min(self.depth, 8)))))
            self.depth -= 1
        elif k < 0.42:
            self.emit(self.r.choice(['%ss %s' % (ar, self.fmem(4)), '%sl %s' % (ar, self.fmem(8)),
                                     'fi%ss %s' % (ar[1:], self.fmem(2)), 'fi%sl %s' % (ar[1:], self.fmem(4))]))
        elif k < 0.52:
            self.emit('fxch %%st(%d)' % i)
        elif k < 0.62:
            self.emit(self.r.choice(['fchs', 'fabs', 'fsqrt', 'frndint', 'ftst', 'fxam', 'fnop']))
        elif k < 0.7:
            self.emit(self.r.choice(['fstl %s' % self.fmem(8), 'fsts %s' % self.fmem(4), 'fistl %s' % self.fmem(4),
                                     'fists %s' % self.fmem(2), 'fst %%st(%d)' % self.st(True)]))
        elif k < 0.76:
            self.emit('fcmov%s %%st(%d), %%st' % (self.r.choice(['b', 'e', 'be', 'u', 'nb', 'ne', 'nbe', 'nu']), i))
        elif k < 0.84:
            self.emit('%s %%st(%d), %%st' % (self.r.choice(['fcomi', 'fucomi']), i))
            if self.r.random() < 0.5:
                self.consumer(avoid)
        elif k < 0.92 and 'eax' not in avoid:
            self.emit(self.r.choice(['fcom %%st(%d)' % i, 'fucom %%st(%d)' % i, 'fcoms %s' % self.fmem(4),
                                     'fcoml %s' % self.fmem(8), 'ficoml %s' % self.fmem(4)]))
            self.emit('fnstsw %ax')
        elif k < 0.95:
            self.emit(self.r.choice(['fnstsw %s' % self.fmem(2), 'fnstcw %s' % self.fmem(2), 'fnclex']))
        else:
            self.emit(self.r.choice(['fsin', 'fcos', 'fscale', 'fprem', 'f2xm1', 'fptan', 'fsincos', 'fxtract', 'fpatan']))

    def control(self):
        self.emit('pushl $%d' % self.r.choice([0x037f, 0x037f, 0x027f, 0x077f, 0x0b7f, 0x0f7f, 0x007f, 0x0c7f, 0x033f]))
        self.emit('fldcw (%esp)')
        self.emit('addl $4, %esp')

    def image(self):
        k = self.r.random()
        at = MEM_BASE + 16 * self.r.randrange(0, (MEM_SIZE - 128) // 16)
        if k < 0.3:
            self.emit('fnsave %d(%%esi)' % at)
            if self.r.random() < 0.7:
                self.emit('frstor %d(%%esi)' % at)
            else:
                self.depth = 0
        elif k < 0.5:
            self.emit('fnstenv %d(%%esi)' % at)
            self.emit('fldenv %d(%%esi)' % at)
        elif k < 0.8:
            self.emit('fxsave _jd_image')
            if self.r.random() < 0.5:
                self.emit('movups _jd_image+%d, %s' % (self.r.choice([0, 32, 48, 64, 80, 144]), self.xmm()))
        else:
            self.emit('fxsave _jd_image')
            self.emit('fxrstor _jd_image')

    def shape(self):
        self.emit(self.r.choice(['ffree %%st(%d)' % self.r.randrange(8), 'fincstp', 'fdecstp', 'fninit', 'emms']))
        if self.lines[-1].strip() in ('fninit', 'emms'):
            self.depth = 0

    def mm(self, avoid=()):
        m = lambda: '%%mm%d' % self.r.randrange(8)
        for _ in range(self.r.randrange(1, 7)):
            k = self.r.random()
            if k < 0.2:
                self.emit(self.r.choice(['movq %s, %s' % (self.fmem(8), m()), 'movd %s, %s' % (self.fmem(4), m()),
                                         'movd %s, %s' % (self.reg(avoid), m()), 'movq %s, %s' % (m(), m())]))
            elif k < 0.7:
                op = self.r.choice(['paddb', 'paddw', 'paddd', 'paddq', 'psubb', 'psubw', 'psubd', 'psubq', 'paddusb',
                                    'paddusw', 'psubusb', 'psubusw', 'paddsb', 'paddsw', 'psubsb', 'psubsw', 'pmullw',
                                    'pmulhw', 'pmulhuw', 'pmuludq', 'pmaddwd', 'psadbw', 'pcmpeqb', 'pcmpeqw', 'pcmpeqd',
                                    'pcmpgtb', 'pcmpgtw', 'pcmpgtd', 'punpcklbw', 'punpcklwd', 'punpckldq', 'punpckhbw',
                                    'punpckhwd', 'punpckhdq', 'packuswb', 'packsswb', 'packssdw', 'pand', 'pandn', 'por',
                                    'pxor', 'pavgb', 'pavgw', 'pminub', 'pmaxub', 'pminsw', 'pmaxsw', 'pshufb', 'pabsb',
                                    'pabsw', 'pabsd', 'psrlw', 'psrlq', 'psraw', 'psllw', 'pslld', 'phaddw', 'phaddd',
                                    'phaddsw', 'phsubw', 'phsubd', 'phsubsw', 'pmaddubsw', 'pmulhrsw', 'psignb', 'psignw',
                                    'psignd'])
                self.emit('%s %s, %s' % (op, m() if self.r.random() < 0.7 else self.fmem(8), m()))
            elif k < 0.78:
                op = self.r.choice(['psrlw', 'psraw', 'psllw', 'psrld', 'psrad', 'pslld', 'psrlq', 'psllq'])
                self.emit('%s $%d, %s' % (op, self.r.choice([0, 1, 7, 8, 15, 16, 31, 32, 63, 64]), m()))
            elif k < 0.88:
                self.emit(self.r.choice(['movq %s, %s' % (m(), self.fmem(8)), 'movd %s, %s' % (m(), self.fmem(4)),
                                         'movd %s, %s' % (m(), self.reg(avoid)), 'movntq %s, %s' % (m(), self.mem(8, 8))]))
            else:
                self.emit(self.r.choice(['pshufw $%d, %s, %s' % (self.r.randrange(256), m(), m()),
                                         'palignr $%d, %s, %s' % (self.r.randrange(20), m(), m()),
                                         'palignr $%d, %s, %s' % (self.r.randrange(20), self.fmem(8), m()),
                                         'pmovmskb %s, %s' % (m(), self.reg(avoid)),
                                         'pinsrw $%d, %s, %s' % (self.r.randrange(4), self.reg(avoid), m()),
                                         'pinsrw $%d, %s, %s' % (self.r.randrange(4), self.fmem(2), m()),
                                         'pextrw $%d, %s, %s' % (self.r.randrange(4), m(), self.reg(avoid)),
                                         'movdq2q %s, %s' % (self.xmm(), m()), 'movq2dq %s, %s' % (m(), self.xmm()),
                                         'cvtpi2ps %s, %s' % (m(), self.xmm()), 'cvttps2pi %s, %s' % (self.xmm(), m()),
                                         'cvtpi2pd %s, %s' % (m(), self.xmm()), 'cvttpd2pi %s, %s' % (self.xmm(), m())]))
        self.depth = 8
        if self.r.random() < 0.7:
            self.emit('emms')
            self.depth = 0

    def step(self, avoid=()):
        k = self.r.random()
        if k < 0.24:
            self.fload()
        elif k < 0.36:
            self.fpop()
        elif k < 0.72:
            self.fop(avoid)
        elif k < 0.75:
            self.control()
        elif k < 0.77:
            self.image()
        elif k < 0.79:
            self.shape()
        elif k < 0.84:
            self.mm(avoid)
        elif k < 0.89:
            self.integer(avoid)
        elif k < 0.94:
            self.sse(avoid)
        elif k < 0.96:
            self.packed(avoid)
        else:
            self.consumer(avoid)

    def any(self, avoid=(), nested=False):
        if self.r.random() < 0.6:
            self.fop(avoid)
        else:
            self.integer(avoid)

    def loop(self):
        """a loop that ends each round with the stack as it began, or with one slot more, or only with mm registers"""
        n = self.local()
        kind = self.r.random()
        avoid = ('ecx', 'edi')
        before = max(0, min(self.depth, 6))
        self.emit('movl $%d, %%ecx' % self.r.randrange(1, 9))
        self.emit('leal %d(%%esi), %%edi' % (MEM_BASE + 8 * self.r.randrange(0, 40)))
        self.lines.append('%d:' % n)
        for _ in range(self.r.randrange(1, 7)):
            if kind < 0.3:
                self.mm(avoid)
            elif kind < 0.9:
                self.r.choice([self.fload, lambda: self.fop(avoid), lambda: self.fop(avoid), self.fpop])()
            else:
                self.step(avoid)
        if kind >= 0.3:
            while self.depth > before:
                self.fpop()
            while self.depth < before:
                self.fload()
            if self.r.random() < 0.1:
                self.fload()
        elif self.r.random() < 0.5:
            self.emit('movq (%%edi), %%mm%d' % self.r.randrange(8))
            self.emit('addl $8, %edi')
            self.emit('movq %%mm%d, -8(%%edi)' % self.r.randrange(8))
        self.emit('decl %ecx')
        self.emit('jnz %db' % n)

    def body(self):
        for _ in range(self.r.choice([0, 0, 0, 1, 3, 8])):
            self.emit(self.r.choice(['fld1', 'fldpi', 'fdecstp', 'fincstp']))
        self.depth = 0 if self.r.random() < 0.8 else 4
        if self.r.random() < 0.3:
            self.control()
        for _ in range(self.length // 2):
            k = self.r.random()
            if k < 0.12:
                self.loop()
            elif k < 0.2:
                n = self.local()
                self.emit('j%s %df' % (self.r.choice(CC), n))
                self.step()
                self.lines.append('%d:' % n)
            else:
                self.step()
        return self.lines


class CopyGen(Gen):
    """Few xmm registers and many moves between them: copies of values just computed, copies whose source or whose own
    register is written next, reads of a copy by every kind of instruction, rcp and rsqrt of all kinds of operands, and
    values that stay in registers over the end of a block."""

    def __init__(self, rng, length):
        super().__init__(rng, length)
        self.pool = rng.sample(range(8), rng.randrange(2, 5))

    def xmm(self):
        return '%%xmm%d' % self.r.choice(self.pool)

    def copy(self):
        self.emit('%s %s, %s' % (self.r.choice(['movaps', 'movaps', 'movapd', 'movdqa']), self.xmm(), self.xmm()))

    def pic(self, avoid=()):
        reg = self.reg(avoid)
        self.emit('call 0f')
        self.lines.append('0:')
        self.emit('popl %s' % reg)
        self.emit('movl (%s), %s' % (reg, reg))

    def step(self, avoid=()):
        x, y = self.xmm(), self.xmm()
        r = self.r.random()
        if r < 0.3:
            self.copy()
        elif r < 0.42:
            self.emit('%s%s %s, %s' % (self.r.choice(['add', 'sub', 'mul', 'div', 'sqrt', 'min', 'max']),
                                       self.r.choice(['ps', 'pd']), self.xsrc(), y))
            if self.r.random() < 0.5:
                self.emit('movaps %s, %s' % (y, x))
        elif r < 0.56:
            sd = self.r.choice(['ss', 'sd', 'sd'])
            if self.r.random() < 0.3:
                self.emit(self.r.choice(['mov%s %s, %s' % (sd, self.mem(8), y), 'xorps %s, %s' % (y, y)]))
            self.emit('%s%s %s, %s' % (self.r.choice(['add', 'sub', 'mul', 'div', 'sqrt']), sd,
                                       x if self.r.random() < 0.8 else self.mem(8), y))
            if self.r.random() < 0.3:
                self.integer(avoid)
            if self.r.random() < 0.6:
                self.emit('%s %s, %s' % (self.r.choice(['movaps', 'movapd', 'movsd', 'movss']), y, x))
        elif r < 0.62:
            if self.r.random() < 0.6:
                self.emit(self.r.choice(['mulps %s, %s' % (x, x), 'pabsd %s, %s' % (x, x), 'movups %s, %s' % (self.mem(4, 4), x)]))
            self.emit('%s %s, %s' % (self.r.choice(['rcpps', 'rsqrtps', 'rsqrtps', 'rcpss', 'rsqrtss']),
                                     x if self.r.random() < 0.8 else self.mem(16, 16), y))
        elif r < 0.68:
            self.emit('%s $%d, %s, %s' % (self.r.choice(['shufps', 'shufps', 'pshufd', 'pshuflw', 'pshufhw']),
                                          self.r.choice([0, 0x55, 0xaa, 0xff, self.r.randrange(256)]), x, y))
        elif r < 0.72:
            self.emit('ucomi%s %s, %s' % (self.r.choice(['ss', 'sd']), x, y))
            self.consumer(avoid)
        elif r < 0.75:
            self.emit('ucomi%s %s, %s' % (self.r.choice(['ss', 'sd']), x, y))
            n = self.local()
            self.emit('j%s %df' % (self.r.choice(['a', 'ae', 'b', 'be', 'p', 'e', 'ne']), n))
            self.emit('%sl $%d, %s' % (self.r.choice(['add', 'cmp', 'adc']), self.r.randrange(99), self.reg(avoid)))
            self.copy()
            self.lines.append('%d:' % n)
        elif r < 0.78:
            self.emit('%s %s, %s' % (self.r.choice(['movaps', 'movups', 'movntps']), x, self.mem(16, 16)))
        elif r < 0.8:
            self.pic(avoid)
        elif r < 0.9:
            self.packed(avoid)
        elif r < 0.93:
            self.sse4(avoid)
        elif r < 0.95:
            self.sse(avoid)
        elif r < 0.96:
            self.mm8(x)
        else:
            self.integer(avoid)

    def mm8(self, x):
        k = self.r.randrange(8)
        self.emit(self.r.choice(['movdq2q %s, %%mm%d' % (x, k), 'movq2dq %%mm%d, %s' % (k, x), 'cvtpi2ps %%mm%d, %s' % (k, x)]))
        self.emit('emms')

    def split(self, avoid):
        """The end of a block in the middle of code that keeps values in the pool."""
        n = self.local()
        k = self.r.random()
        if k < 0.35:
            self.emit('jmp %df' % n)
        elif k < 0.75:
            self.emit('testl $%d, %s' % (1 << self.r.randrange(3), '%ecx' if self.r.random() < 0.7 else self.reg(avoid)))
            self.emit('%s %df' % (self.r.choice(['jz', 'jnz']), n))
            for _ in range(self.r.randrange(1, 3)):
                self.step(avoid)
        else:
            self.emit('call _jd_helper5')
            self.emit('testl %s, %s' % (self.reg(), self.reg()))
        self.lines.append('%d:' % n)

    def chain(self):
        """A loop of a few blocks that hand packed values from one to the next, and round."""
        n = self.local()
        self.emit('movl $%d, %%ecx' % self.r.randrange(2, 12))
        self.lines.append('%d:' % n)
        for _ in range(self.r.randrange(2, 5)):
            for _ in range(self.r.randrange(0, 3)):
                self.step(('ecx',))
            for _ in range(self.r.randrange(1, 3)):
                self.emit('%s %s, %s' % (self.r.choice(['addps', 'paddd', 'xorps', 'mulps', 'addpd', 'pshufd $0x39,', 'unpckhps', 'movhlps']),
                                         self.xmm(), self.xmm()))
            self.split(('ecx',))
        self.emit('decl %ecx')
        self.emit('jnz %db' % n)

    def body(self):
        if self.r.random() < 0.2:
            self.emit('pushl $%d' % self.r.choice([0x9fc0, 0x9f80, 0x1fc0, 0x3f80, 0x5f80, 0x7f80, 0xffc0]))
            self.emit('ldmxcsr (%esp)')
            self.emit('addl $4, %esp')
        for _ in range(self.length // 2):
            k = self.r.random()
            if k < 0.04:
                self.chain()
            elif k < 0.15:
                n = self.local()
                self.emit('movl $%d, %%ecx' % self.r.randrange(1, 6))
                self.lines.append('%d:' % n)
                for _ in range(self.r.randrange(1, 7)):
                    self.step(('ecx',))
                self.emit('decl %ecx')
                self.emit('jnz %db' % n)
            elif k < 0.2:
                self.emit('call _jd_helper2')
                self.emit('testl %s, %s' % (self.reg(), self.reg()))
            else:
                self.step()
        return self.lines


PRELUDE = r'''
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct state {
    uint32_t r[8];
    uint32_t flags;
    uint32_t pad[3];
    uint8_t xmm[8][16];
    uint8_t mem[%(mem)d];
} __attribute__((aligned(16)));

struct state jd_state __attribute__((aligned(16)));
uint8_t jd_image[512] __attribute__((aligned(16)));
const uint8_t jd_reals[6][16] __attribute__((aligned(16))) = {
    {1, 0, 0, 0, 0, 8, 0, 0x80, 0xff, 0x7f}, {0, 0x10, 0, 0, 0, 0, 0, 0xa0, 0xff, 0xff}, {0, 0, 0, 0, 0, 0, 0x34, 0xc0, 0xff, 0x7f},
    {0, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0xff}, {0, 0, 0, 0, 0, 0x11, 0, 0xc0, 0x05, 0x3c}, {1, 8, 0, 0, 0, 0, 0, 0x80, 0xff, 0x3f}};
uint8_t jd_last[512] __attribute__((aligned(16)));

__asm__(".text\n"
        "_jd_helper0: addl %%ebx, %%eax\n imull $3, %%eax\n ret\n"
        "_jd_helper1: pushl %%ebx\n movl 8(%%esp), %%ebx\n xorl %%ebx, %%edx\n popl %%ebx\n ret\n"
        "_jd_helper2: cmpl %%eax, %%edx\n setl %%cl\n mulss %%xmm1, %%xmm0\n ret\n"
        "_jd_helper3: pushl %%ebp\n movl %%esp, %%ebp\n pushl %%ebx\n subl $20, %%esp\n movl %%edx, -12(%%ebp)\n"
        " call _jd_helper0\n addl -12(%%ebp), %%eax\n addl $20, %%esp\n popl %%ebx\n leave\n ret\n"
        "_jd_helper4: movl 4(%%esp), %%edx\n leal 1(%%edx,%%edx,4), %%edx\n ret $4\n"
        "_jd_helper5: pshufd $0x1b, %%xmm1, %%xmm0\n paddw %%xmm0, %%xmm2\n ret\n"
        ".data\n.align 2\n_jd_table: .long _jd_helper0, _jd_helper1, _jd_helper2, _jd_helper3, _jd_helper4\n.text\n");

static uint32_t rng;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng ^ (rng >> 13); }

static uint64_t fnv(const void *p, size_t n)
{
    const uint8_t *b = p;
    uint64_t h = 1469598103934665603ull;
    for (size_t k = 0; k < n; ++k) h = (h ^ b[k]) * 1099511628211ull;
    return h;
}

static void fill(void)
{
    static const uint32_t specials[] = {0, 0x80000000u, 0x7fc00000u, 0x7f800000u, 0x3f800000u, 0xbf800000u, 0x00000001u,
                                        0x4f000000u, 0xcf000000u, 0x7f7fffffu, 0x40490fdbu, 0x3fe00000u};
    static const uint32_t tiny[] = {0x00000001u, 0x807fffffu, 0x00800000u, 0x80800001u, 0x00012345u, 0x1f800000u,
                                    0x9f800000u, 0x20000000u, 0x1f7fffffu, 0x1ff00000u, 0x00100000u, 0x80100001u,
                                    0x000fffffu};
    for (int k = 0; k < 8; ++k) jd_state.r[k] = (rnd() & 3) == 0 ? specials[rnd() %% 12] : rnd();
    jd_state.flags = (rnd() & 0x8d5) | 0x202;
    uint32_t *x = (uint32_t *)jd_state.xmm;
    for (int k = 0; k < 32; ++k)
        x[k] = (rnd() & 3) == 0 ? specials[rnd() %% 12] : (rnd() & 7) == 0 ? tiny[rnd() %% 13]
                                : (rnd() & 0x7fffffff) %% 0x4b000000u + 0x30000000u;
    uint32_t *m = (uint32_t *)jd_state.mem;
    for (int k = 0; k < %(mem)d / 4; ++k) m[k] = (rnd() & 7) == 0 ? specials[rnd() %% 12] : (rnd() & 7) == 0 ? tiny[rnd() %% 13] : rnd();
    double *d = (double *)jd_state.mem;
    for (int k = 0; k < 8; ++k) d[(rnd() %% (%(mem)d / 8))] = (double)(int32_t)rnd() / 1000.0;
}
'''

CASE_HEAD = '''
    pushl %ebp
    pushl %ebx
    pushl %esi
    pushl %edi
    movl $_jd_state, %esi
    movdqu 48(%esi), %xmm0
    movdqu 64(%esi), %xmm1
    movdqu 80(%esi), %xmm2
    movdqu 96(%esi), %xmm3
    movdqu 112(%esi), %xmm4
    movdqu 128(%esi), %xmm5
    movdqu 144(%esi), %xmm6
    movdqu 160(%esi), %xmm7
    movl 0(%esi), %eax
    movl 4(%esi), %ecx
    movl 8(%esi), %edx
    movl 12(%esi), %ebx
    movl 20(%esi), %ebp
    movl 28(%esi), %edi
    pushl 32(%esi)
    popfl
'''

CASE_TAIL = '''
    pushfl
    popl 32(%esi)
    cld
    movl %eax, 0(%esi)
    movl %ecx, 4(%esi)
    movl %edx, 8(%esi)
    movl %ebx, 12(%esi)
    movl %ebp, 20(%esi)
    movl %edi, 28(%esi)
    movdqu %xmm0, 48(%esi)
    movdqu %xmm1, 64(%esi)
    movdqu %xmm2, 80(%esi)
    movdqu %xmm3, 96(%esi)
    movdqu %xmm4, 112(%esi)
    movdqu %xmm5, 128(%esi)
    movdqu %xmm6, 144(%esi)
    movdqu %xmm7, 160(%esi)
    fxsave _jd_last
    emms
    fninit
    pushl $0x1f80
    ldmxcsr (%esp)
    addl $4, %esp
    popl %edi
    popl %esi
    popl %ebx
    popl %ebp
    ret
'''


def program(seed, cases, length, runs, stack, copies):
    rng = random.Random(seed)
    xrng = random.Random(seed * 7919 + 17)
    crng = random.Random(seed * 104729 + 5)
    wrng = random.Random(seed * 6007 + 5)
    vrng = random.Random(seed * 4001 + 3)
    yrng = random.Random(seed * 104729 + 11)
    srng = random.Random(seed * 104729 + 5)
    krng = random.Random(seed * 15485863 + 11)
    parts = [PRELUDE % {'mem': MEM_SIZE}]
    for k in range(cases + stack + copies):
        if k < cases: g = Gen(rng, length, xrng, crng, wrng, vrng, yrng)
        else: g = StackGen(srng, length) if k < cases + stack else CopyGen(krng, length)
        body = g.body()
        text = '_jd_case%d:' % k + CASE_HEAD + '\n'.join(body) + CASE_TAIL
        parts.append('__asm__(".text\\n"\n' + '\n'.join('"%s\\n"' % line.replace('\\', '\\\\').replace('"', '\\"')
                                                        for line in text.splitlines()) + ');')
        parts.append('extern void jd_case%d(void);' % k)
    parts.append('static void (*const jd_cases[])(void) = {%s};' % ', '.join('jd_case%d' % k for k in range(cases + stack + copies)))
    parts.append(r'''
static void *idle(void *p) { return p; }
static char *jd_page;
static void jd_on_fault(int sig)
{
    if (!jd_page) _exit(sig);
    mprotect(jd_page, 4096, PROT_READ);
    jd_page = NULL;
}

int main(int argc, char **argv)
{
    unsigned second = (unsigned)atoi(argv[1]);
    const char *handler = getenv("JIT_DIFF_HANDLER");
    if (handler && *handler == '1') {
        signal(SIGSEGV, jd_on_fault);
        signal(SIGBUS, jd_on_fault);
        jd_page = mmap(NULL, 4096, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
        (void)*(volatile char *)jd_page;
    }
    __asm__ volatile("fxsave _jd_last"); /* the opcode is right from the second one on */
    for (unsigned k = 0; k < sizeof(jd_cases) / sizeof(jd_cases[0]); ++k) {
        for (unsigned run = 0; run < %d; ++run) {
            pthread_t thread;
            if (k == second && run == 1 && !pthread_create(&thread, NULL, idle, NULL)) pthread_join(thread, NULL);
            rng = k * 2654435761u + run * 40503u + %du;
            fill();
            jd_cases[k]();
            printf("%%u %%u %%08x %%08x %%08x %%08x %%08x %%08x %%03x %%016llx %%016llx %%08x %%08x %%016llx\n", k, run, jd_state.r[0],
                   jd_state.r[1], jd_state.r[2], jd_state.r[3], jd_state.r[5], jd_state.r[7], jd_state.flags & 0xcd5,
                   (unsigned long long)fnv(jd_state.xmm, sizeof(jd_state.xmm)),
                   (unsigned long long)fnv(jd_state.mem, sizeof(jd_state.mem)), *(uint32_t *)jd_last,
                   *(uint32_t *)(jd_last + 4), (unsigned long long)fnv(jd_last + 32, 128));
        }
    }
    return 0;
}
''' % (runs, seed))
    return '\n'.join(parts)


def run(extra, binary, second=99999):
    env = dict(os.environ, S32_HEADLESS='1', S32_MUTE='1', S32_NO_LOG_FILE='1')
    env.update(extra)
    result = subprocess.run([ARM, binary, '%05d' % second], capture_output=True, text=True, env=env, timeout=600)
    if result.returncode != 0:
        sys.stderr.write(result.stderr[-3000:])
        raise SystemExit('%s exited with %d' % (extra, result.returncode))
    return result.stdout.splitlines()


def build(name, text):
    source, binary = os.path.join(OUT, name + '.c'), os.path.join(OUT, name)
    with open(source, 'w') as handle:
        handle.write(text)
    build_guest.link(build_guest.compile_sources([source], os.path.join(OUT, 'obj'), []), binary, 'classic')
    return binary


def compare(options, name, interp, jit):
    bad = [(a, b) for a, b in zip(interp, jit) if a != b]
    for a, b in bad[:options.show]:
        print('case %d differs:\n  interp: %s\n  %s: %s' % (int(a.split()[0]), a, name, b))
    if len(interp) != len(jit):
        print('interp printed %d lines, %s %d' % (len(interp), name, len(jit)))
    print('jit_diff seed %d, %s: %d/%d runs match' % (options.seed, name, len(interp) - len(bad), len(interp)))
    return bool(bad) or len(interp) != len(jit)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--seed', type=int, default=1)
    parser.add_argument('--cases', type=int, default=1500)
    parser.add_argument('--stack', type=int, default=700, help='cases of x87 stack and MMX state after those')
    parser.add_argument('--copies', type=int, default=700, help='cases of moves between xmm registers after those')
    parser.add_argument('--length', type=int, default=24)
    parser.add_argument('--runs', type=int, default=3)
    parser.add_argument('--show', type=int, default=8)
    options = parser.parse_args()
    os.makedirs(OUT, exist_ok=True)
    text = program(options.seed, options.cases, options.length, options.runs, options.stack, options.copies)
    ftz, both = ('"    pushl $%d\\n"' % value for value in (0x9f80, 0x9fc0))
    binary, daz = build('jit_diff_%d' % options.seed, text), build('jit_diff_%d_daz' % options.seed, text.replace(ftz, both))
    interp = run(MODES[0][1], binary)
    middle = (options.cases + options.stack + options.copies) // 2
    failed = not interp
    for name, env, second in MODES[1:]:
        failed |= compare(options, name, interp, run(env, binary, middle if second else 99999))
    failed |= compare(options, 'jit, no FEAT_AFP', run(MODES[0][1], daz), run(NO_AFP, daz))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
