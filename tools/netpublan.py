#!/usr/bin/env python3
"""
netpublan.py - a pretend network for netpub.c's multicast, milestone 46.

QEMU's `-netdev socket,mcast=230.0.0.1:12346` carries the guest's
Ethernet frames, one to a UDP datagram, to whatever else has joined that
group. This joins it and plays the rest of a LAN: it answers ARP, hands
out an address by DHCP, and once the guest has said Hello, asks it what
a Windows machine and a Macintosh would - by MULTICAST, to the right
group MAC and address, which QEMU's user network cannot carry in. It
checks:

  - the IGMP reports for the three groups;
  - the WS-Discovery Hello, and a multicast Probe answered by unicast;
  - an mDNS question to the group answered to the group;
  - an LLMNR question to the group answered to its sender;
  - and a Probe sent to a group the guest did not join left unanswered,
    which is what says the filter is a filter.

Nothing leaves this machine: 230.0.0.1 is joined on the loopback path
QEMU uses, and nothing here routes. Run by tools/netpubtest.sh.

    python3 tools/netpublan.py NAME
"""

import socket
import struct
import sys
import time
import uuid

NAME = sys.argv[1] if len(sys.argv) > 1 else 'MULLION'
GROUP, PORT = '230.0.0.1', 12346
HMAC = bytes.fromhex('020000000001')
HIP = bytes([10, 9, 0, 1])
GIP = bytes([10, 9, 0, 15])
BCAST = b'\xff' * 6

s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
if hasattr(socket, 'SO_REUSEPORT'):
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
s.bind(('', PORT))
s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
             socket.inet_aton(GROUP) + socket.inet_aton('127.0.0.1'))
s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF,
             socket.inet_aton('127.0.0.1'))
s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
s.settimeout(0.2)

gmac = None
seen = {'igmp': set(), 'hello': False}
answers = {}


def csum(b):
    if len(b) % 2:
        b += b'\0'
    t = sum(struct.unpack('>%dH' % (len(b) // 2), b))
    while t >> 16:
        t = (t & 0xFFFF) + (t >> 16)
    return ~t & 0xFFFF


def mcast_mac(ip):
    return bytes([1, 0, 0x5e, ip[1] & 0x7F, ip[2], ip[3]])


def send_ip(dmac, dip, proto, payload, ttl=64):
    h = struct.pack('>BBHHHBBH4s4s', 0x45, 0, 20 + len(payload), 1, 0, ttl,
                    proto, 0, HIP, dip)
    h = h[:10] + struct.pack('>H', csum(h)) + h[12:]
    s.sendto(dmac + HMAC + b'\x08\x00' + h + payload, (GROUP, PORT))


def send_udp(dmac, dip, sport, dport, data, src_ip=HIP):
    u = struct.pack('>HHHH', sport, dport, 8 + len(data), 0) + data
    if src_ip != HIP:
        h = struct.pack('>BBHHHBBH4s4s', 0x45, 0, 28 + len(data), 1, 0, 64,
                        17, 0, src_ip, dip)
        h = h[:10] + struct.pack('>H', csum(h)) + h[12:]
        s.sendto(dmac + HMAC + b'\x08\x00' + h + u, (GROUP, PORT))
    else:
        send_ip(dmac, dip, 17, u)


def dhcp_reply(req, kind):
    xid = req[4:8]
    chaddr = req[28:44]
    b = struct.pack('>BBBB', 2, 1, 6, 0) + xid + b'\0' * 8 + GIP + HIP + \
        b'\0' * 4 + chaddr + b'\0' * 192 + b'\x63\x82\x53\x63'
    b += bytes([53, 1, kind, 54, 4]) + HIP + bytes([51, 4, 0, 0, 14, 16])
    b += bytes([1, 4, 255, 255, 255, 0, 3, 4]) + HIP + bytes([6, 4]) + HIP
    b += b'\xff'
    send_udp(BCAST, b'\xff\xff\xff\xff', 67, 68, b)


def handle(f):
    global gmac
    if len(f) < 14 or f[6:12] == HMAC:
        return
    et = f[12:14]
    if et == b'\x08\x06' and f[14 + 24:14 + 28] == HIP and f[14 + 7] == 1:
        a = f[14:]
        rep = a[:6] + b'\x00\x02' + HMAC + HIP + a[8:14] + a[14:18]
        s.sendto(f[6:12] + HMAC + b'\x08\x06' + rep, (GROUP, PORT))
        return
    if et != b'\x08\x00':
        return
    ip = f[14:]
    ihl = (ip[0] & 15) * 4
    proto, src, dst = ip[9], ip[12:16], ip[16:20]
    if proto == 2 and ip[ihl] == 0x16:
        seen['igmp'].add(socket.inet_ntoa(ip[ihl + 4:ihl + 8]))
        return
    if proto != 17:
        return
    sp, dp = struct.unpack('>HH', ip[ihl:ihl + 4])
    data = ip[ihl + 8:]
    if dp == 67 and len(data) > 240:
        kind = data[242] if data[240] == 53 else 0
        if kind == 1:
            dhcp_reply(data, 2)
        elif kind == 3:
            gmac = f[6:12]
            dhcp_reply(data, 5)
        return
    if src != GIP:
        return
    if sp == 3702 and b'/Hello' in data:
        seen['hello'] = True
    answers.setdefault((sp, socket.inet_ntoa(dst), dp), []).append(data)


def pump(secs):
    end = time.time() + secs
    while time.time() < end:
        try:
            f, _ = s.recvfrom(2048)
        except socket.timeout:
            continue
        handle(f)


def dns_query(qid, name, qtype):
    q = struct.pack('>HHHHHH', qid, 0, 1, 0, 0, 0)
    for label in name.split('.'):
        q += bytes([len(label)]) + label.encode()
    return q + b'\0' + struct.pack('>HH', qtype, 1)


def probe(mid):
    return ('<?xml version="1.0" encoding="utf-8"?>'
            '<soap:Envelope xmlns:soap="http://www.w3.org/2003/05/soap-envelope"'
            ' xmlns:wsa="http://schemas.xmlsoap.org/ws/2004/08/addressing"'
            ' xmlns:wsd="http://schemas.xmlsoap.org/ws/2005/04/discovery"'
            ' xmlns:wsdp="http://schemas.xmlsoap.org/ws/2006/02/devprof">'
            '<soap:Header><wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/'
            'discovery/Probe</wsa:Action><wsa:MessageID>%s</wsa:MessageID>'
            '</soap:Header><soap:Body><wsd:Probe><wsd:Types>wsdp:Device'
            '</wsd:Types></wsd:Probe></soap:Body></soap:Envelope>'
            % mid).encode()


fails = 0


def check(what, ok):
    global fails
    print('   %-50s %s' % (what, 'OK' if ok else 'WRONG'))
    if not ok:
        fails += 1


t0 = time.time()
while not seen['hello'] and time.time() - t0 < 150:
    pump(1)
print('netpublan: the guest at 10.9.0.15, %d s' % (time.time() - t0))
check('an address taken by DHCP', gmac is not None)
check('the Hello sent to the group', seen['hello'])
for g in ('224.0.0.251', '224.0.0.252', '239.255.255.250'):
    check('IGMP report for %s' % g, g in seen['igmp'])

wsd = bytes([239, 255, 255, 250])
mid = 'urn:uuid:%s' % uuid.uuid4()
answers.clear()
send_udp(mcast_mac(wsd), wsd, 54001, 3702, probe(mid))
pump(3)
got = answers.get((3702, '10.9.0.1', 54001), [])
check('a multicast Probe answered to its sender',
      any(b'ProbeMatches' in a and mid.encode() in a for a in got))

other = bytes([239, 1, 2, 3])
answers.clear()
send_udp(mcast_mac(other), other, 54003, 3702, probe('urn:uuid:other'))
pump(3)
check('a Probe to a group not joined is not answered',
      not answers.get((3702, '10.9.0.1', 54003)))

md = bytes([224, 0, 0, 251])
answers.clear()
send_udp(mcast_mac(md), md, 5353, 5353, dns_query(0, NAME + '.local', 1))
pump(3)
got = answers.get((5353, '224.0.0.251', 5353), [])
check('mDNS: %s.local answered to the group' % NAME,
      any(len(a) > 12 and a[7] == 1 and a[-4:] == GIP for a in got))

ll = bytes([224, 0, 0, 252])
answers.clear()
send_udp(mcast_mac(ll), ll, 54002, 5355, dns_query(0x0303, NAME, 1))
pump(3)
got = answers.get((5355, '10.9.0.1', 54002), [])
check('LLMNR: %s answered to its sender' % NAME,
      any(a[:2] == b'\x03\x03' and a[-4:] == GIP for a in got))
print('netpublan: %s' % ('OK' if not fails else '%d WRONG' % fails))
sys.exit(1 if fails else 0)
