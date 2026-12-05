# SPDX-License-Identifier: GPL-2.0-or-later
"""Cooperating tlg.ini writer. Preservation requirement: Sraleff, iss_pc PR #574.

Same stable .write-lock file/range as gpu/shim/tlg_ini_atomic.h. No third-party dependency.
"""
import contextlib
import ctypes
import os
from pathlib import Path
import tempfile
import time


def key_of(line):
    text = line.lstrip(' \t\r\n')
    if not text or text.startswith(('#', ';')) or '=' not in text:
        return None
    return text.split('=', 1)[0].rstrip(' \t') or None


def merge(previous, updates):
    values, order, other = {}, [], []
    lines = previous.removeprefix('\ufeff').split('\n')
    if lines[-1] == '':
        lines.pop()
    for line in lines:
        line = line.removesuffix('\r')
        key = key_of(line)
        if key is None:
            other.append(line)
        else:
            if key not in values:
                order.append(key)
            values[key] = key + '=' + line.split('=', 1)[1]
    for key, value in updates.items():
        if not key or key_of(key + '=') != key or any(c in key for c in '\r\n='):
            raise ValueError('invalid INI key')
        if value is None:
            values.pop(key, None)
        else:
            value = str(value)
            if '\n' in value or '\r' in value:
                raise ValueError('multiline INI value')
            if key not in order:
                order.append(key)
            values[key] = f'{key}={value}'
    return '\n'.join(other + [values[k] for k in order if k in values]) + '\n'


@contextlib.contextmanager
def writer_lock(path):
    # Opening/closing a distinct descriptor for every save also serializes threads.
    with open(str(path) + '.write-lock', 'a+b') as lock:
        held = False
        end = time.monotonic() + 1.0
        if os.name == 'nt':
            import msvcrt
            from ctypes import wintypes
            class Overlapped(ctypes.Structure):
                _fields_ = [('internal', ctypes.c_size_t), ('internal_high', ctypes.c_size_t),
                            ('offset', wintypes.DWORD), ('offset_high', wintypes.DWORD),
                            ('event', wintypes.HANDLE)]
            api = ctypes.WinDLL('kernel32', use_last_error=True)
            api.LockFileEx.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.DWORD,
                                      wintypes.DWORD, wintypes.DWORD, ctypes.POINTER(Overlapped)]
            api.LockFileEx.restype = wintypes.BOOL
            api.UnlockFileEx.argtypes = [wintypes.HANDLE, wintypes.DWORD, wintypes.DWORD,
                                        wintypes.DWORD, ctypes.POINTER(Overlapped)]
            api.UnlockFileEx.restype = wintypes.BOOL
            handle, ov = msvcrt.get_osfhandle(lock.fileno()), Overlapped()
            def attempt():
                if api.LockFileEx(handle, 3, 0, 1, 0, ctypes.byref(ov)):
                    return True
                error = ctypes.get_last_error()
                if error != 33:  # ERROR_LOCK_VIOLATION
                    raise ctypes.WinError(error)
                return False
        else:
            import fcntl
            def attempt():
                try:
                    fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                    return True
                except BlockingIOError:
                    return False
        while not held:
            held = attempt()
            if not held:
                if time.monotonic() >= end:
                    raise TimeoutError('configuration writer is busy')
                time.sleep(.01)
        try:
            yield
        finally:
            if os.name == 'nt':
                if not api.UnlockFileEx(handle, 0, 1, 0, ctypes.byref(ov)):
                    raise ctypes.WinError(ctypes.get_last_error())
            else:
                fcntl.flock(lock.fileno(), fcntl.LOCK_UN)
    # Never unlink lock path; a waiter may already hold its inode/handle.


def replace_file(temp, path):
    if os.name != 'nt':
        os.replace(temp, path)
        return
    from ctypes import wintypes
    api = ctypes.WinDLL('kernel32', use_last_error=True)
    if path.exists():
        api.ReplaceFileW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.LPCWSTR,
                                     wintypes.DWORD, ctypes.c_void_p, ctypes.c_void_p]
        api.ReplaceFileW.restype = wintypes.BOOL
        ok = api.ReplaceFileW(str(path), str(temp), None, 0, None, None)
    else:
        api.MoveFileExW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD]
        api.MoveFileExW.restype = wintypes.BOOL
        ok = api.MoveFileExW(str(temp), str(path), 8)  # MOVEFILE_WRITE_THROUGH
    if not ok:
        raise ctypes.WinError(ctypes.get_last_error())


def write_ini(path, updates):
    path = Path(path).resolve()
    path.parent.mkdir(parents=True, exist_ok=True)
    with writer_lock(path):
        try:
            previous = path.read_bytes().decode('utf-8')
        except FileNotFoundError:
            previous = ''
        # Permission, malformed UTF-8 and other read errors must not become an empty file.
        result = merge(previous, updates)
        if result == previous and path.exists():
            return
        fd, name = tempfile.mkstemp(prefix=path.name + '.tmp.', dir=path.parent)
        try:
            if os.name != 'nt' and path.exists():
                os.fchmod(fd, path.stat().st_mode & 0o777)
            with os.fdopen(fd, 'wb') as out:
                fd = -1
                out.write(result.encode('utf-8'))
                out.flush()
                os.fsync(out.fileno())
            replace_file(name, path)
            if os.name != 'nt':
                # Replacement has committed: a directory-sync error is a durability warning,
                # not a reason to retry a save which already succeeded.
                import warnings
                directory = None
                try:
                    directory = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY)
                    os.fsync(directory)
                except OSError:
                    warnings.warn('INI saved; directory durability uncertain', RuntimeWarning)
                finally:
                    if directory is not None:
                        os.close(directory)
        finally:
            if fd != -1:
                os.close(fd)
            try:
                os.unlink(name)
            except FileNotFoundError:
                pass
