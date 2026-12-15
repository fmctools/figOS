# Where a host keeps its identity key (link/SPEC.md §7.2): the platform's secret store by default (the macOS Keychain
# through /usr/bin/security), a 0600 file only when the developer opts in, or the developer's own store (any object
# with load/save/remove and `kind`). A failing secret store raises: the key is never written somewhere weaker on its own.
from __future__ import annotations

import os
import re
import subprocess
import sys

_SAFE = re.compile(r"[A-Za-z0-9._-]{1,128}")
_HEX = re.compile(r"[0-9a-f]{64}")


class KeyStoreError(Exception):
    pass


class KeychainStore:
    """The macOS login Keychain: a generic password (service, account) holding the key as hex. Made by
    /usr/bin/security, its access list trusts that tool, so other software running as the same user can read it with
    it too: better than a file (encrypted at rest, locked with the Keychain), not isolation. A signed host app should
    keep its key through the Keychain API under its own identity (link/README.md, "Packaging a host on macOS")."""

    kind = "keychain"

    def __init__(self, service: str, account: str):
        if sys.platform != "darwin":
            raise KeyStoreError('the Keychain store is macOS only: pass key_store="file" or your own')
        if not _SAFE.fullmatch(service) or not _SAFE.fullmatch(account):
            raise KeyStoreError("Keychain service and account: letters, digits, . _ -")
        self.service, self.account = service, account

    def load(self) -> bytearray | None:
        r = subprocess.run(["/usr/bin/security", "find-generic-password", "-s", self.service, "-a", self.account, "-w"],
                           capture_output=True, text=True)
        if r.returncode == 44:                       # errSecItemNotFound
            return None
        if r.returncode != 0:
            raise KeyStoreError(f"the Keychain refused to read the key (security exited {r.returncode})")
        h = r.stdout.strip()
        if not _HEX.fullmatch(h):
            raise KeyStoreError("the Keychain item doesn't hold a key")
        return bytearray.fromhex(h)

    def save(self, key) -> None:
        # the secret goes in on stdin (security -i), never on a command line other processes can read
        line = f'add-generic-password -U -s {self.service} -a {self.account} -l "figOS Link host key" -w {bytes(key).hex()}\n'
        r = subprocess.run(["/usr/bin/security", "-i"], input=line, capture_output=True, text=True)
        if r.returncode != 0 or r.stderr.strip():
            raise KeyStoreError(f"the Keychain refused to store the key: {r.stderr.strip() or r.returncode}")
        back = self.load()
        if back is None or bytes(back) != bytes(key):
            raise KeyStoreError("the Keychain didn't keep the key")

    def remove(self) -> None:
        subprocess.run(["/usr/bin/security", "delete-generic-password", "-s", self.service, "-a", self.account],
                       capture_output=True)


class FileStore:
    """A file only the user can read (0600, its folder 0700). Opt-in: key_store="file"."""

    kind = "file"

    def __init__(self, path: str):
        self.path = path

    def load(self) -> bytearray | None:
        if not os.path.exists(self.path):
            return None
        with open(self.path, encoding="utf8") as f:
            h = f.read().strip()
        if not _HEX.fullmatch(h):
            raise KeyStoreError(f"{self.path} doesn't hold a key")
        return bytearray.fromhex(h)

    def save(self, key) -> None:
        d = os.path.dirname(self.path)
        os.makedirs(d, mode=0o700, exist_ok=True)
        tmp = f"{self.path}.{os.urandom(6).hex()}.tmp"
        # a new file (O_EXCL: no symlink followed), 0600 from the start
        fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        try:
            os.write(fd, (bytes(key).hex() + "\n").encode())
            os.fsync(fd)
        finally:
            os.close(fd)
        os.chmod(tmp, 0o600)
        os.replace(tmp, self.path)

    def remove(self) -> None:
        try:
            os.remove(self.path)
        except FileNotFoundError:
            pass


class DpapiStore:
    """Windows: the key in a file encrypted with DPAPI for the current user (CryptProtectData), so only this Windows
    account on this computer can read it. The default on Windows; the same file as @figos/link's dpapiStore (base64)."""

    kind = "dpapi"

    def __init__(self, path: str):
        if sys.platform != "win32":
            raise KeyStoreError('the DPAPI store is Windows only: pass key_store="file" or your own')
        self.path = path

    @staticmethod
    def _crypt(data: bytes, protect: bool) -> bytes:
        import ctypes
        from ctypes import wintypes

        class Blob(ctypes.Structure):
            _fields_ = [("cbData", wintypes.DWORD), ("pbData", ctypes.POINTER(ctypes.c_char))]
        buf = ctypes.create_string_buffer(data, len(data))
        src, out = Blob(len(data), ctypes.cast(buf, ctypes.POINTER(ctypes.c_char))), Blob()
        crypt32, kernel32 = ctypes.windll.crypt32, ctypes.windll.kernel32
        fn = crypt32.CryptProtectData if protect else crypt32.CryptUnprotectData
        if not fn(ctypes.byref(src), None, None, None, None, 0, ctypes.byref(out)):
            raise KeyStoreError(f"DPAPI refused ({ctypes.GetLastError()})")
        try:
            return ctypes.string_at(out.pbData, out.cbData)
        finally:
            kernel32.LocalFree(out.pbData)

    def load(self) -> bytearray | None:
        import base64
        if not os.path.exists(self.path):
            return None
        with open(self.path, encoding="utf8") as f:
            k = self._crypt(base64.b64decode(f.read().strip()), False)
        if len(k) != 32:
            raise KeyStoreError(f"{self.path} doesn't hold a key")
        return bytearray(k)

    def save(self, key) -> None:
        import base64
        os.makedirs(os.path.dirname(self.path), exist_ok=True)
        tmp = f"{self.path}.{os.urandom(6).hex()}.tmp"
        with open(tmp, "x", encoding="utf8") as f:
            f.write(base64.b64encode(self._crypt(bytes(key), True)).decode() + "\n")
        os.replace(tmp, self.path)
        if self.load() != bytearray(key):
            raise KeyStoreError("DPAPI didn't keep the key")

    def remove(self) -> None:
        try:
            os.remove(self.path)
        except FileNotFoundError:
            pass


def keychain_store(service: str, account: str) -> KeychainStore:
    return KeychainStore(service, account)


def dpapi_store(path: str) -> DpapiStore:
    return DpapiStore(path)


def file_store(path: str) -> FileStore:
    return FileStore(path)
