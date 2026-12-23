"""The JDK for the tests that compile and run the app's Java on this PC (not a test module)."""
import functools, shutil, subprocess, unittest


@functools.cache
def has_jdk():   # macOS keeps a javac and a java in /usr/bin that only say no JDK is installed: being on PATH is not enough
    return all(shutil.which(x) and subprocess.run([x, '-version'], capture_output=True).returncode == 0 for x in ('javac', 'java'))


def needs_jdk(test): return unittest.skipUnless(has_jdk(), 'a JDK (javac and java) is needed to run the app\'s Java')(test)
