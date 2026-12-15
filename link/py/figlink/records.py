# Records over a TCP stream: each one is preceded by its length, 2 bytes big-endian (link/SPEC.md §3.1). A record
# longer than the limit closes the connection: 4,124 bytes for transport messages, 256 during the handshakes.
from __future__ import annotations

import asyncio

from .proto import RECORD_MAX

OUTPUT_MAX = 256 * 1024                 # bytes waiting to go out to a peer that stopped reading (§7)


class RecordError(Exception):
    pass


class RecordReader:
    """Reads one record at a time from an asyncio stream. asyncio's own flow control stops reading from the socket
    while unread data piles up, so a peer can't make records queue without bound."""

    def __init__(self, reader: asyncio.StreamReader):
        self.reader = reader
        self.failed: Exception | None = None

    async def next(self, timeout: float | None, max_len: int = RECORD_MAX) -> bytes:
        if self.failed:
            raise self.failed
        try:
            return await asyncio.wait_for(self._read(max_len), timeout)
        except asyncio.TimeoutError:
            self.failed = RecordError("timed out")
        except asyncio.IncompleteReadError:
            self.failed = RecordError("connection closed")
        except (ConnectionError, OSError) as e:
            self.failed = RecordError(f"connection failed: {e}")
        except RecordError as e:
            self.failed = e
        raise self.failed

    async def _read(self, max_len: int) -> bytes:
        h = await self.reader.readexactly(2)
        n = (h[0] << 8) | h[1]
        if n == 0 or n > max_len:
            raise RecordError("record too long" if n else "empty record")
        return await self.reader.readexactly(n)


def write_record(writer: asyncio.StreamWriter, r: bytes) -> None:
    """Queues a record. Raises when the connection is closing or the peer stopped reading (OUTPUT_MAX unsent)."""
    if not r or len(r) > 0xFFFF:
        raise RecordError("record length")
    if writer.is_closing():
        raise RecordError("connection closed")
    if writer.transport.get_write_buffer_size() > OUTPUT_MAX:
        raise RecordError("the peer stopped reading")
    writer.write(len(r).to_bytes(2, "big") + bytes(r))
