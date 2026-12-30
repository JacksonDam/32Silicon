#!/usr/bin/env python3
"""Compile the Java classes of the java_ tests into classes.h: python3 tests/guest/java/make.py JAVA_HOME

The tests carry their classes, so that building them needs no Java. The class files are those of Java 8.
"""
import glob
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

with tempfile.TemporaryDirectory() as out:
    subprocess.run([os.path.join(sys.argv[1], 'bin', 'javac'), '--release', '8', '-Xlint:-options', '-g:none', '-d', out] +
                   sorted(glob.glob(os.path.join(HERE, 't', '*.java'))), check=True)
    text = '/* made by make.py from the .java files beside it */\n'
    names = []
    for path in sorted(glob.glob(os.path.join(out, 't', '*.class'))):
        with open(path, 'rb') as f:
            data = f.read()
        variable = 'class_' + os.path.basename(path)[:-6].replace('$', '_')
        names.append('    {"%s", %s, sizeof(%s)},\n' % (os.path.relpath(path, out), variable, variable))
        rows = [', '.join('%d' % b for b in data[k:k + 32]) for k in range(0, len(data), 32)]
        text += 'static const unsigned char %s[] = {\n    %s};\n' % (variable, ',\n    '.join(rows))
text += 'static const struct { const char *path; const unsigned char *bytes; unsigned size; } classes[] = {\n%s};\n' % ''.join(names)
with open(os.path.join(HERE, 'classes.h'), 'w') as f:
    f.write(text)
