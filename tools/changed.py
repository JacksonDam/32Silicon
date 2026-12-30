"""Build only what changed: remembers the command and the files behind every output, and the compiler."""
import concurrent.futures
import json
import os
import re
import subprocess
import sys

SEARCH_PATHS = ('CPATH', 'C_INCLUDE_PATH', 'CPLUS_INCLUDE_PATH', 'OBJC_INCLUDE_PATH', 'OBJCPLUS_INCLUDE_PATH', 'LIBRARY_PATH')
for variable in SEARCH_PATHS:  # Apple's python3 adds /usr/local/include, where old copies of system headers may lie
    os.environ.pop(variable, None)


def state(files):
    found = {}
    for path in files:
        try:
            info = os.stat(path)
        except OSError:
            return None
        found[path] = [info.st_mtime_ns, info.st_size]
    return found


def together(function, items, jobs=None):
    """function(item) for all of them, as many at once as there are processors; the results in order"""
    with concurrent.futures.ThreadPoolExecutor(jobs or os.cpu_count() or 4) as pool:
        futures = [pool.submit(function, item) for item in items]
        try:
            return [f.result() for f in futures]
        except BaseException:
            for f in futures:
                f.cancel()
            raise


class Record:
    def __init__(self, path):
        self.path = path
        self.verbose = False
        self.compiler = subprocess.run(['clang', '--version'], capture_output=True, text=True).stdout
        self.made = {}
        try:
            with open(path) as handle:
                saved = json.load(handle)
            if saved.get('compiler') == self.compiler:
                self.made = saved['made']
        except (OSError, ValueError, AttributeError, KeyError):
            pass

    def save(self):
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        with open(self.path + '.new', 'w') as handle:
            json.dump({'compiler': self.compiler, 'made': self.made}, handle)
        os.replace(self.path + '.new', self.path)

    def fresh(self, output, key):
        before = self.made.get(output)
        return bool(before) and before[0] == key and state([output]) == before[1] and state(before[2]) == before[2]

    def note(self, output, key, inputs):
        """inputs: what state() said about them before the output was made"""
        if inputs is None:
            self.made.pop(output, None)
        else:
            self.made[output] = [key, state([output]), inputs]

    def run(self, command):
        result = subprocess.run(command, capture_output=True, text=True, errors='replace')
        if self.verbose or result.returncode:
            print(' '.join(command) + '\n' + result.stdout + result.stderr, flush=True)
        if result.returncode:
            sys.exit('failed: %s' % ' '.join(command))

    def make(self, command, output, inputs, depends=None):
        """runs the command unless the output comes from the same command and the same files; True if it ran.
        depends: the file in which clang's -MMD lists the headers"""
        if self.fresh(output, command):
            return False
        os.makedirs(os.path.dirname(output), exist_ok=True)
        now = state(inputs)
        self.run(command)
        if depends:
            with open(depends) as handle:
                text = handle.read().replace('\\\n', ' ')
            os.unlink(depends)
            now = state(sorted({f.replace('\\ ', ' ') for f in re.findall(r'(?:\\ |[^\s])+', text.split(': ', 1)[1])}))
        self.note(output, command, now)
        return True
