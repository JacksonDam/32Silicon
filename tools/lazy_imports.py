"""lazy_imports.py TRIAL OUT.S [ENGINE.o...]
dyld binds every imported function when a program starts, about 10,000 cycles each. This writes a stub for each function
that the trial link TRIAL only calls, so that it is looked up at the first call instead. Data stays with dyld, and so does
whatever serves the lookup or has its address taken, except the functions in TAKEN. Fault handlers run in the ENGINE objects: what
they use is looked up at the start of main, except for LATE, which no handler needs."""
import os, re, subprocess, sys

KEEP = re.compile(r'_dl(open|sym|error|addr|close)$|___error$|___chkstk|_objc_|__tlv|dyld_|___cxa|__Unwind|__Block|___gxx')
LATE = re.compile(r'_(access|atan2|atexit|atof|atoi|closedir|cos|dup2|execv|exp2|expm1|fcntl|fesetround|fgets|fmodf?|fopen|freopen|'
                  r'frexp|getcwd|getpwuid|getrusage|getsectiondata|gettimeofday|ilogb|isatty|ldexp|log|log10|log1p|log2|mkdir|'
                  r'nextafterf?|opendir|pipe|poll|printf|proc_pid_rusage|pthread_atfork|pthread_detach|pthread_is_threaded_np|'
                  r'pthread_key_create|putchar|qsort|readdir|realpath\$DARWIN_EXTSN|remainder|rename|setenv|setrlimit|sin|sleep|'
                  r'stat|strdup|strndup|strsep|strtoul|sysctlbyname|tan|task_info|unlink|unsetenv|usleep)$')
TAKEN = ('_strcmp', '_strxfrm', '_wcscoll', '_wcslcpy', '_wcsxfrm', '_getopt_long', '_getopt_long_only')


def output(*command):
    return subprocess.run(command, check=True, capture_output=True, text=True).stdout


def main():
    trial, out = sys.argv[1:3]
    engine = set(output('nm', '-ju', *sys.argv[3:]).split()) if len(sys.argv) > 3 else set()
    paths = {'<main-executable>': ''}
    for line in output('otool', '-L', trial).splitlines()[1:]:
        path = line.split(' (compat')[0].strip()
        name = os.path.basename(path)
        while name:
            paths.setdefault(name, path)
            name = name.rpartition('.')[0]
    called, taken = {}, set()
    for line in output('xcrun', 'dyld_info', '-fixups', trial).splitlines():
        match = re.search(r'\s(lazy-)?bind\s+(\S+?)/(\S+)', line)
        if match and (match[1] or match[3] in TAKEN):
            called[match[3]] = match[2]
        elif match:
            taken.add(match[3])
    found = {name: paths[library] for name, library in called.items()
             if library != 'libobjc' and name not in taken and not KEEP.match(name)}
    if not found:
        sys.exit('lazy_imports: no lazy bindings in ' + trial)
    early = sorted(name for name in found if name in engine and not LATE.match(name))
    names = early + sorted(found.keys() - set(early))
    libraries = sorted(set(found.values()))
    text = ['.section __TEXT,__text,regular,pure_instructions', '.p2align 2']
    for k, name in enumerate(names):
        text += ['.private_extern "%s"' % name, '.globl "%s"' % name, '"%s":' % name, 'adrp x16, Lslots+%d@PAGE' % (8 * k),
                 'ldr x16, [x16, Lslots+%d@PAGEOFF]' % (8 * k), 'br x16']
    text += ['Lhelpers:']
    for k in range(len(names)):
        text += ['mov w17, #%d' % k, 'b Lbind']
    text += ['Lbind:', '.cfi_startproc', 'stp x29, x30, [sp, #-224]!', 'mov x29, sp', '.cfi_def_cfa w29, 224',
             '.cfi_offset w30, -216', '.cfi_offset w29, -224', 'stp x0, x1, [sp, #16]', 'stp x2, x3, [sp, #32]',
             'stp x4, x5, [sp, #48]', 'stp x6, x7, [sp, #64]', 'str x8, [sp, #80]', 'stp q0, q1, [sp, #96]',
             'stp q2, q3, [sp, #128]', 'stp q4, q5, [sp, #160]', 'stp q6, q7, [sp, #192]', 'adrp x0, Limports@PAGE',
             'add x0, x0, Limports@PAGEOFF', 'mov w1, w17', 'bl _s32_import', 'mov x16, x0', 'ldp q6, q7, [sp, #192]',
             'ldp q4, q5, [sp, #160]', 'ldp q2, q3, [sp, #128]', 'ldp q0, q1, [sp, #96]', 'ldr x8, [sp, #80]',
             'ldp x6, x7, [sp, #64]', 'ldp x4, x5, [sp, #48]', 'ldp x2, x3, [sp, #32]', 'ldp x0, x1, [sp, #16]',
             'ldp x29, x30, [sp], #224', 'br x16', '.cfi_endproc']
    if early:
        text += ['.private_extern _s32_early_imports', '.globl _s32_early_imports', '_s32_early_imports:', 'mov w1, #%d' % len(early),
                 'adrp x0, Limports@PAGE', 'add x0, x0, Limports@PAGEOFF', 'b _s32_bind_imports']
    text += ['.section __DATA,__s32_imports', '.p2align 3', 'Lslots:']
    text += ['.quad Lhelpers+%d' % (8 * k) for k in range(len(names))]
    text += ['Limports:', '.quad Lslots', '.quad Lnames', '.quad Llibraries', '.quad Ltext', '.quad Lpaths', '.quad Lhandles',
             'Lpaths:'] + ['.quad Lpath%d' % k for k in range(len(libraries))]
    text += ['.zerofill __DATA,__bss,Lhandles,%d,3' % (8 * len(libraries)), '.section __TEXT,__const', '.p2align 2', 'Lnames:']
    offset = 0
    for name in names:
        text += ['.long %d' % offset]
        offset += len(name)
    text += ['Llibraries:'] + ['.byte %d' % libraries.index(found[name]) for name in names]
    text += ['Ltext:'] + ['.asciz "%s"' % name[1:] for name in names]
    text += ['Lpath%d: .asciz "%s"' % pair for pair in enumerate(libraries)]
    with open(out, 'w') as file:
        file.write('\n'.join(text) + '\n')


main()
