# The key stores (SPEC §7.2): the opt-in file store is 0600 in a 0700 folder and refuses what isn't a key; a store that
# fails stops Host.open instead of the key going somewhere weaker. The Keychain store is not exercised here (it would
# touch the user's login Keychain).
import os
import stat
import tempfile
import unittest

import device  # noqa: F401
from figlink import Host, KeyStoreError, file_store

POSIX = os.name != "nt"


class FileStoreTest(unittest.TestCase):
    def test_round_trip_and_modes(self):
        d = tempfile.mkdtemp()
        p = os.path.join(d, "sub", "identity.key")
        ks = file_store(p)
        self.assertIsNone(ks.load())
        ks.save(bytes(range(32)))
        self.assertEqual(bytes(ks.load()), bytes(range(32)))
        if POSIX:   # (Windows has no mode bits: the user's profile folders are theirs by ACL)
            self.assertEqual(stat.S_IMODE(os.stat(p).st_mode), 0o600)
            self.assertEqual(stat.S_IMODE(os.stat(os.path.dirname(p)).st_mode), 0o700)
        with open(p, "w") as f:
            f.write("not a key\n")
        with self.assertRaises(KeyStoreError):
            ks.load()
        ks.remove()
        self.assertFalse(os.path.exists(p))


class Failing:
    kind = "test"

    def load(self):
        return None

    def save(self, key):
        raise KeyStoreError("the store is locked")

    def remove(self):
        pass


class HostKeys(unittest.IsolatedAsyncioTestCase):
    async def test_a_failing_store_stops_the_host(self):
        d = tempfile.mkdtemp()
        with self.assertRaises(KeyStoreError):
            await Host.open(app_id="test.keys", name="Keys", key_store=Failing(), data_dir=d, advertise=False)
        self.assertEqual([f for f in os.listdir(d) if f.endswith(".key")], [])

    async def test_one_key_per_installation(self):
        d = tempfile.mkdtemp()
        a = await Host.open(app_id="test.keys", name="Keys", key_store="file", data_dir=d, advertise=False)
        b = await Host.open(app_id="test.keys", name="Keys", key_store="file", data_dir=d, advertise=False)
        self.assertEqual(a.fingerprint, b.fingerprint)
        if POSIX:
            self.assertEqual(stat.S_IMODE(os.stat(d).st_mode), 0o700)
            self.assertEqual(stat.S_IMODE(os.stat(os.path.join(d, "identity.key")).st_mode), 0o600)

    async def test_bad_ids(self):
        with self.assertRaises(ValueError):
            await Host.open(app_id="bad id", name="x", key_store="file", data_dir=tempfile.mkdtemp())
        with self.assertRaises(ValueError):
            await Host.open(app_id="ok", name="x" * 48, key_store="file", data_dir=tempfile.mkdtemp())


if __name__ == "__main__":
    unittest.main()
