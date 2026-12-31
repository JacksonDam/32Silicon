#!/usr/bin/env python3
"""Calls with random signatures in both directions between Intel and Apple silicon code.

The same file with functions of random types is built twice, as a library for x86_64 and as a program for arm64 that contains the
bridge of src/x64. Every function knows what it must be given, and every caller what it must get back.

With --formats a program for x86_64 prints with random formats, and x64silicon must print what Rosetta does.

  x64_calls.py [--count 400] [--seed 1] [--rounds 1] [--formats]
"""
import argparse
import os
import random
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'build', 'x64', 'random_calls')

PLAIN = [('signed char', 'c'), ('unsigned char', 'C'), ('short', 's'), ('unsigned short', 'S'), ('int', 'i'), ('unsigned', 'I'), ('long', 'q'),
         ('unsigned long', 'Q'), ('_Bool', 'B'), ('float', 'f'), ('double', 'd'), ('void *', '^v'), ('char *', '*')]
SIZE = {'c': 1, 'C': 1, 'B': 1, 's': 2, 'S': 2, 'i': 4, 'I': 4, 'f': 4}
RANGE = {'c': (-128, 127), 'C': (0, 255), 's': (-32768, 32767), 'S': (0, 65535), 'i': (-2**31 + 1, 2**31 - 1), 'I': (0, 2**32 - 1), 'q': (-2**62, 2**62),
         'Q': (0, 2**64 - 1)}


class Maker:
    def __init__(self, seed):
        self.random = random.Random(seed)
        self.structs, self.text, self.table = [], [], []

    def plain(self):
        return self.random.choice(PLAIN + [('double', 'd'), ('float', 'f'), ('int', 'i')] * 2)

    def struct(self, depth=0):
        """(name, encoding, exact encoding, [(field, type)], size, alignment)"""
        r = self.random
        name = 'S%d' % len(self.structs)
        self.structs.append(None)
        fields, lines, offset, align, exact, inner_text = [], [], 0, 1, [], ''
        same = self.plain() if r.random() < 0.4 else None
        for k in range(r.choice([1, 1, 2, 2, 2, 3, 3, 4, 4, 5, 7])):
            if depth < 2 and r.random() < 0.15:
                t = self.struct(depth + 1)
                size, a = t[4], t[5]
                offset = (offset + a - 1) // a * a
                exact += [(letter, offset + at) for letter, at in t[6]]
                inner_text += t[1]
                lines.append('%s f%d;' % (t[0], k))
                fields.append(('f%d' % k, t))
            else:
                t = same or self.plain()
                count = r.choice([0, 0, 0, 0, 0, 2, 3])
                a = SIZE.get(t[1], 8)
                size = a * max(count, 1)
                offset = (offset + a - 1) // a * a
                letter = '*' if t[1] == '^v' else t[1]
                exact += [(letter, offset + a * n) for n in range(max(count, 1))]
                inner_text += '[%d%s]' % (count, t[1]) if count else t[1]
                lines.append('%s f%d%s;' % (t[0], k, '[%d]' % count if count else ''))
                fields += [('f%d[%d]' % (k, n), t) for n in range(count)] if count else [('f%d' % k, t)]
            offset += size
            align = max(align, a)
        size = (offset + align - 1) // align * align
        self.text.append('typedef struct { %s } %s;' % (' '.join(lines), name))
        made = (name, '{%s=%s}' % (name, inner_text), '{#%d,%d,%s}' % (size, align, ','.join('%s%d' % e for e in exact)), fields, size, align, exact)
        self.structs[int(name[1:])] = made
        return made

    def type(self, result=False):
        r = self.random.random()
        if r < 0.25:
            t = self.struct()
            return t[0], self.random.choice([t[1], t[2]]), t
        if r < 0.29:
            return 'long double', 'D', ('long double', 'D')
        if r < 0.33:
            return 'vector', 'W16', ('vector', 'W16')
        t = self.plain()
        return t[0], t[1], t

    def value(self, t):
        r = self.random
        if t[1] == 'B':
            return str(r.randrange(2))
        if t[1] in ('f', 'd', 'D'):
            return '%s%s' % (r.randrange(-2**20, 2**20) / 64, 'f' if t[1] == 'f' else '')
        if t[1] in ('^v', '*'):
            return '(void *)%dl' % r.randrange(2**62)
        low, high = RANGE[t[1]]
        return '%d%s' % (r.choice([r.randint(low, high), r.randint(max(low, -3), 3)]), {'q': 'l', 'Q': 'ul', 'I': 'u'}.get(t[1], ''))

    def leaves(self, name, t):
        """[(expression, type)]"""
        if t[1] == 'W16':
            return [('%s[%d]' % (name, k), ('float', 'f')) for k in range(4)]
        if len(t) == 2:
            return [(name, t)]
        return [leaf for field, inner in t[3] for leaf in self.leaves('%s.%s' % (name, field), inner)]

    def function(self, number, nested=True):
        """a function that checks its arguments, and one that calls it and checks the result"""
        r = self.random
        many = r.choice([0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 16, 20])
        result = self.type() if r.random() < 0.85 else ('void', 'v', None)
        inner = self.function('%s_%d' % (number, 0), False) if nested and r.random() < 0.25 else None
        place = r.randrange(many + 1)
        parameters, encoding, checks, sets, arguments = [], result[1], [], [], []
        for k in range(many + 1 if inner else many):
            if inner and k == place:
                parameters.append('%s' % inner[1].replace('NAME', 'a%d' % k))
                encoding += 'F(%s)' % inner[0]
                checks.append('BAD(call_%s_0(a%d))' % (number, k))
                arguments.append('function_%s_0' % number)
                continue
            c, e, t = self.type()
            parameters.append('%s a%d' % (c, k))
            encoding += e
            sets.append('%s v%d; __builtin_memset(&v%d, 0, sizeof(v%d));' % (c, k, k, k))
            arguments.append('v%d' % k)
            for name, leaf in self.leaves('', t):
                value = self.value(leaf)
                sets.append('v%d%s = %s;' % (k, name, value))
                checks.append('BAD(a%d%s != (%s)%s)' % (k, name, leaf[0], value))
        self.text.append('KEEP %s function_%s(%s)\n{\n    int bad = 0, line = 0;\n    %s\n    if (bad) wrong(%s, line, 0);' %
                         (result[0], number, ', '.join(parameters) or 'void', '\n    '.join(c + ';' for c in checks), '"%s"' % number))
        back = []
        if result[2]:
            self.text.append('    %s r; __builtin_memset(&r, 0, sizeof(r));' % result[0])
            for name, leaf in self.leaves('', result[2]):
                value = self.value(leaf)
                self.text.append('    r%s = %s;' % (name, value))
                back.append('BAD(r%s != (%s)%s)' % (name, leaf[0], value))
            self.text.append('    return r;')
        self.text.append('}')
        pointer = '%s (*NAME)(%s)' % (result[0], ', '.join(parameters) or 'void')
        self.text.append('KEEP int call_%s(%s)\n{\n    int bad = 0, line = 0;\n    %s\n    %sf(%s);\n    %s\n    if (bad) wrong("%s", line, 1);\n    return bad;\n}' % (
            number, pointer.replace('NAME', 'f'), '\n    '.join(sets), '%s r = ' % result[0] if result[2] else '', ', '.join(arguments),
            '\n    '.join(c + ';' for c in back), number))
        self.table.append((number, encoding))
        return encoding, pointer


HEAD = '''#include <stdio.h>
typedef float vector __attribute__((vector_size(16)));
#define KEEP __attribute__((visibility("default"), noinline))
#define BAD(what) ++line, bad += (what) ? (where[bad < 8 ? bad : 7] = line, 1) : 0
static __thread int where[8];
static void wrong(const char *number, int line, int result)
{
    printf("%s %s: %s %d of %d wrong\\n", SIDE, number, result ? "result, part" : "arguments, part", where[0], line);
}
'''

MAIN = '''
#include "call.h"
#include "load.h"
#include <stdlib.h>
#include <string.h>
#include "../log.h"
void x64_signals_start(void);
void s32_record_fatal(const char *message) {}
static const struct { const char *number, *how; void *function; int (*call)(void *); } table[] = {
%s
};
int main(int argc, char **argv)
{
    s32_log_init();
    x64_call_start();
    x64_signals_start();
    x64_replace(x64_functions);
    struct x64_image *image = x64_load(argv[1], NULL, NULL);
    if (!image) { puts(x64_load_error); return 1; }
    int bad = 0, count = sizeof(table) / sizeof(table[0]);
    for (int k = 0; k < count; ++k) {
        char name[60];
        const struct x64_signature *how = x64_signature_objc(table[k].how);
        if (!how) { printf("%%s not understood: %%s\\n", table[k].number, table[k].how); ++bad; continue; }
        snprintf(name, sizeof(name), "_function_%%s", table[k].number);
        uint64_t function = x64_export(image, name);
        snprintf(name, sizeof(name), "_call_%%s", table[k].number);
        uint64_t call = x64_export(image, name);
        if (table[k].call(x64_entry(function, how))) printf("in %%s %%s\\n", table[k].number, table[k].how), ++bad;
        uint64_t alias = x64_alias((uint64_t)table[k].function, how);
        if ((int)x64_call(call, 1, &alias)) printf("out %%s %%s\\n", table[k].number, table[k].how), ++bad;
    }
    printf("%%d of %%d calls wrong\\n", bad, 2 * count);
    return bad != 0;
}
'''


FORMATS = '''#include <CoreFoundation/CoreFoundation.h>
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>
static void list(const char *format, ...)
{
    va_list l;
    va_start(l, format);
    vprintf(format, l);
    va_end(l);
}
static void object(CFStringRef s)
{
    char text[4000];
    CFStringGetCString(s, text, sizeof(text), kCFStringEncodingUTF8);
    puts(text);
}
static void objects(CFStringRef format, ...)
{
    va_list l;
    va_start(l, format);
    object(CFStringCreateWithFormatAndArguments(NULL, NULL, format, l));
    va_end(l);
}
int main(void)
{
    char text[4000];
    setvbuf(stdout, NULL, _IOLBF, 0);
%s
    return 0;
}
'''


def formats(seed, count):
    """printf and its relatives"""
    r, lines = random.Random(seed), []
    for k in range(count):
        parts, arguments = [], []
        positions = r.random() < 0.15
        for n in range(r.choice([0, 1, 2, 3, 5, 7, 9, 12, 20])):
            width = r.choice(['', '', '%d' % r.randrange(1, 15), '-%d' % r.randrange(1, 15), '0%d' % r.randrange(1, 15)])
            exact = r.choice(['', '', '.%d' % r.randrange(0, 12)])
            kind = r.choice(['d', 'd', 'i', 'u', 'x', 'X', 'o', 'c', 's', 's', 'f', 'f', 'e', 'g', 'G', 'a', 'Lf', 'Lg', 'Le', 'ld', 'lld', 'lu', 'llx', 'hd', 'hhu', 'zu', 'p', '%'])
            if kind == '%':
                parts.append('%%')
                continue
            if not positions and r.random() < 0.1:
                width = '*'
                arguments.append(str(r.randrange(-12, 12)))
            if kind in ('c', 'p', 's'):
                width = width.lstrip('0')
            if kind in ('c', 'p'):
                exact = ''
            parts.append('%%%s%s%s%s' % ('%d$' % (len(arguments) + 1) if positions else '', width, exact, kind))
            last = kind[-1]
            if last in 'fegGa':
                arguments.append('%r%s' % (r.randrange(-2**30, 2**30) / 2**r.randrange(24), 'L' if kind[0] == 'L' else ''))
            elif last == 's':
                arguments.append('"%s"' % ''.join(r.choice('abcdef ') for _ in range(r.randrange(12))))
            elif last == 'c':
                arguments.append("'%s'" % r.choice('abcxyz'))
            elif last == 'p':
                arguments.append('(void *)%dl' % r.randrange(1, 2**47))
            elif kind[0] in 'lz':
                arguments.append('(%s)%dl' % ({'ld': 'long', 'lld': 'long long', 'lu': 'unsigned long', 'llx': 'unsigned long long', 'zu': 'size_t'}[kind], r.randrange(-2**62, 2**62)))
            else:
                arguments.append('(int)%d' % r.randrange(-2**31 + 1, 2**31))
        text, rest = ' '.join(parts), ''.join(', ' + a for a in arguments)
        lines.append(r.choice(['printf("{0}\\n"{1});', 'list("{0}\\n"{1});', 'snprintf(text, sizeof(text), "{0}"{1}); puts(text);',
                               'object(CFStringCreateWithFormat(NULL, NULL, CFSTR("{0}"){1}));', 'objects(CFSTR("{0}"){1});']).format(text, rest))
    path = os.path.join(OUT, 'formats')
    with open(path + '.c', 'w') as f:
        f.write(FORMATS % '\n'.join('    ' + l for l in lines))
    run(['clang', '-arch', 'x86_64', '-O1', '-w', path + '.c', '-o', path, '-framework', 'CoreFoundation'])
    want = subprocess.run([path], capture_output=True, text=True, errors='replace').stdout.split('\n')
    done = subprocess.run([os.path.join(ROOT, 'build', 'arm64', 'x64silicon'), path], capture_output=True, text=True, errors='replace', env=dict(os.environ, S32_NO_LOG_FILE='1'))
    got = done.stdout.split('\n')
    wrong = [k for k in range(len(lines)) if k >= len(got) or got[k] != want[k]]
    print('formats, seed %d: %d of %d wrong' % (seed, len(wrong), len(lines)))
    for k in wrong[:8]:
        print('  %s\n    %s\n    %s' % (lines[k], got[k] if k < len(got) else done.stderr[:1000], want[k]))
    return bool(wrong)


def run(command):
    done = subprocess.run(command, capture_output=True, text=True)
    if done.returncode:
        sys.exit('%s\n%s' % (' '.join(command), done.stderr[:4000]))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--count', type=int, default=400)
    parser.add_argument('--seed', type=int, default=1)
    parser.add_argument('--rounds', type=int, default=1)
    parser.add_argument('--formats', action='store_true')
    options = parser.parse_args()
    os.makedirs(OUT, exist_ok=True)
    if options.formats:
        return int(any([formats(seed, options.count) for seed in range(options.seed, options.seed + options.rounds)]))
    source = os.path.join(ROOT, 'src', 'x64')
    objects = []
    for name in sorted(os.listdir(source)):
        if name.endswith(('.c', '.S')) and name != 'main.c':
            path, obj = os.path.join(source, name), os.path.join(OUT, name + '.o')
            objects.append(obj)
            newest = max(os.path.getmtime(os.path.join(source, n)) for n in os.listdir(source) if n.endswith('.h') or n == name)
            if not os.path.exists(obj) or os.path.getmtime(obj) < newest:
                run(['clang', '-arch', 'arm64', '-O2', '-w', '-c', path, '-o', obj])
    failed = 0
    for seed in range(options.seed, options.seed + options.rounds):
        maker = Maker(seed)
        for k in range(options.count):
            maker.function(str(k))
        path = os.path.join(OUT, 'functions.c')
        with open(path, 'w') as f:
            f.write(HEAD + '\n'.join(maker.text) + '\n#ifdef __arm64__' + MAIN %
                    '\n'.join('    {"%s", "%s", function_%s, (void *)call_%s},' % (n, how, n, n) for n, how in maker.table) + '#endif\n')
        library, program = os.path.join(OUT, 'functions.dylib'), os.path.join(OUT, 'functions')
        run(['clang', '-arch', 'x86_64', '-O1', '-w', '-dynamiclib', '-DSIDE="Intel"', path, '-o', library])
        run(['clang', '-arch', 'arm64', '-O1', '-w', '-DSIDE="arm"', '-I' + source, path, os.path.join(ROOT, 'src', 'log.c')] + objects +
            ['-o', program, '-lobjc', '-framework', 'CoreFoundation'])
        done = subprocess.run([program, library], capture_output=True, text=True, errors='replace', timeout=300, env=dict(os.environ, S32_NO_LOG_FILE='1'))
        lines = done.stdout.strip().split('\n')
        print('seed %d: %s' % (seed, '\n  '.join(lines[:30] + lines[-1:] if len(lines) > 30 else lines)))
        if done.returncode:
            failed = 1
            print(done.stderr[:3000])
    return failed


if __name__ == '__main__':
    sys.exit(main())
