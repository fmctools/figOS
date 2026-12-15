"""Improv Wi-Fi over serial (https://www.improv-wifi.com/serial/), the computer's side, for figos-board wifi: the same
packets as web/improv.js, through the serial reader (its inbox takes the bytes, its log has the board's answers).
The password is only ever in the packet written to the reader's inbox: never printed or logged here.

  python3 tools/board/improv.py test       the packet code against known bytes
"""
import os, time

MAGIC = b'IMPROV'
STATE, ERROR, RPC, RESULT = 1, 2, 3, 4
READY, PROVISIONING, PROVISIONED = 2, 3, 4
RPC_WIFI, RPC_STATE, RPC_INFO, RPC_SCAN = 1, 2, 3, 4
ERRORS = {1: "the board didn't understand the request", 2: "the board doesn't know this request",
          3: "the board couldn't join that network: check the name and the password", 255: 'the board reported an error'}


def packet(kind, data):
    if len(data) > 255: raise ValueError('an Improv packet is at most 255 bytes of data')
    p = MAGIC + bytes([1, kind, len(data)]) + bytes(data)
    return p + bytes([sum(p) & 255])


def rpc(cmd, *strings):
    body = b''
    for s in strings:
        b = s.encode() if isinstance(s, str) else s
        body += bytes([len(b)]) + b
    return packet(RPC, bytes([cmd, len(body)]) + body)


def wifi_request(ssid, password):
    s, w = ssid.encode(), password.encode()
    if not 1 <= len(s) <= 32 or len(w) > 63 or 0 < len(w) < 8:
        raise ValueError('the network name is 1 to 32 bytes; the password is empty or 8 to 63')
    return rpc(RPC_WIFI, s, w)


def packets(buf):
    """Every whole packet with a right checksum in bytes that mix log text and packets: [(type, data)]."""
    out, i = [], 0
    while True:
        i = buf.find(MAGIC, i)
        if i < 0 or len(buf) < i + 10: return out
        n = buf[i + 8]
        end = i + 9 + n
        if len(buf) <= end: return out
        if sum(buf[i:end]) & 255 == buf[end] and buf[i + 6] == 1: out.append((buf[i + 7], buf[i + 9:end])); i = end + 1
        else: i += 1


def strings(data):
    """An RPC result's strings: data is [command, length, (len, bytes)…]."""
    out, i = [], 2
    while i < len(data):
        n = data[i]; out.append(data[i + 1:i + 1 + n].decode('utf-8', 'replace')); i += 1 + n
    return out


class Board:
    """The board through the serial reader's folder d (serial.in, serial.log)."""
    def __init__(self, d, write):
        self.log, self.write = os.path.join(d, 'serial.log'), write

    def _mark(self): return os.path.getsize(self.log) if os.path.exists(self.log) else 0

    def _since(self, mark):
        with open(self.log, 'rb') as f: f.seek(mark); return f.read()

    def ask(self, pkt, done, timeout):
        """Writes pkt, then waits until done(list of packets so far) returns something other than None."""
        mark = self._mark()
        self.write(pkt)
        t0 = time.time()
        while time.time() - t0 < timeout:
            r = done(packets(self._since(mark)))
            if r is not None: return r
            time.sleep(0.1)
        return None

    def speaks_improv(self, timeout=3.0):
        """The board's Improv state (READY, PROVISIONED…), or None: firmware without Improv."""
        return self.ask(rpc(RPC_STATE), lambda ps: next((d[0] for t, d in ps if t == STATE and d), None), timeout)

    def info(self, timeout=3.0):
        return self.ask(rpc(RPC_INFO), lambda ps: next((strings(d) for t, d in ps if t == RESULT and d and d[0] == RPC_INFO), None), timeout)

    def scan(self, timeout=12.0):
        """[(name, rssi, secured)], strongest first; None when the board can't scan now."""
        def done(ps):
            nets = []
            for t, d in ps:
                if t == ERROR and d and d[0]: return []
                if t == RESULT and d and d[0] == RPC_SCAN:
                    s = strings(d)
                    if not s: return nets
                    if len(s) >= 3: nets.append((s[0], int(s[1]), s[2] == 'YES'))
            return None
        return self.ask(rpc(RPC_SCAN), done, timeout)

    def provision(self, ssid, password, timeout=45.0):
        """Sends the network; True when the board joined it (and saved it), else raises RuntimeError with the reason."""
        def done(ps):
            for t, d in ps:
                if t == ERROR and d and d[0]: return ERRORS.get(d[0], ERRORS[255])
                if t == RESULT and d and d[0] == RPC_WIFI: return True
            return None
        r = self.ask(wifi_request(ssid, password), done, timeout)
        if r is True: return True
        raise RuntimeError(r or "the board didn't answer in time")


if __name__ == '__main__':
    import sys
    if sys.argv[1:] == ['test']:
        p = wifi_request('ab', 'xyzxyzxyz')
        assert p[:9] == b'IMPROV\x01\x03\x0f' and p[9:11] == bytes([1, 13]) and p[11:14] == b'\x02ab', p
        assert packets(b'log line\n' + p + b'\nmore') == [(RPC, p[9:-1])]
        assert packets(p[:-1] + bytes([(p[-1] + 1) & 255])) == []
        r = packet(RESULT, bytes([RPC_INFO, 13, 5]) + b'figOS' + bytes([6]) + b'0.1.0x')
        assert strings(packets(r)[0][1]) == ['figOS', '0.1.0x']
        print('ok')
