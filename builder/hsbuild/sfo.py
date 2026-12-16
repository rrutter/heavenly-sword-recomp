"""PARAM.SFO reader (the PSF key/value format of PS3 discs and packages)."""
import struct


def parse(data):
    """Return {key: value} of a PARAM.SFO's bytes; raises ValueError when it is not one."""
    if len(data) < 20 or data[:4] != b"\0PSF":
        raise ValueError("not a PARAM.SFO")
    _ver, key_start, data_start, n = struct.unpack_from("<IIII", data, 4)
    out = {}
    for i in range(n):
        koff, fmt, dlen, _dmax, doff = struct.unpack_from("<HHIII", data, 20 + i * 16)
        k0 = key_start + koff
        key = data[k0:data.index(b"\0", k0)].decode("ascii", "replace")
        raw = data[data_start + doff: data_start + doff + dlen]
        if fmt == 0x0404:                      # unsigned 32-bit integer
            out[key] = struct.unpack("<I", raw[:4])[0]
        else:                                  # 0x0204 utf-8 text (NUL-terminated), 0x0004 raw
            out[key] = raw.split(b"\0", 1)[0].decode("utf-8", "replace") if fmt == 0x0204 else raw
    return out
