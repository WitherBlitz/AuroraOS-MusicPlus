"""A stand-in Windows PC for the screen test's "Find on this network": answers
NetBIOS name and node status queries on 127.0.0.1 (a test port, not 137) as
TESTPC in WORKGROUP. Localhost only.

    python nbns_pc.py <port> <seconds>
"""
import socket
import struct
import sys
import time

port, seconds = int(sys.argv[1]), float(sys.argv[2])
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(('127.0.0.1', port))
s.settimeout(0.2)
end = time.time() + seconds


def name_entry(name, suffix, flags):
    return name.ljust(15).encode() + bytes([suffix]) + struct.pack('>H', flags)


while time.time() < end:
    try:
        q, addr = s.recvfrom(600)
    except socket.timeout:
        continue
    if len(q) < 50:
        continue
    tid, qname, qtype = q[:2], q[12:12 + 34], struct.unpack('>H', q[46:48])[0]
    head = tid + struct.pack('>HHHHH', 0x8500, 0, 1, 0, 0)
    if qtype == 0x20:
        rdata = struct.pack('>H', 0) + socket.inet_aton('127.0.0.1')
        a = qname + struct.pack('>HHIH', 0x20, 1, 300, len(rdata)) + rdata
    elif qtype == 0x21:
        names = name_entry('TESTPC', 0x00, 0x0400) + name_entry('WORKGROUP', 0x00, 0x8400) + \
            name_entry('TESTPC', 0x20, 0x0400)
        rdata = bytes([3]) + names + bytes(46)
        a = qname + struct.pack('>HHIH', 0x21, 1, 0, len(rdata)) + rdata
    else:
        continue
    s.sendto(head + a, addr)
