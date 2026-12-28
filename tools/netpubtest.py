#!/usr/bin/env python3
"""
netpubtest.py - netpub.c's answers checked from outside, milestone 46.

Asks a guest that shares a folder for its WS-Discovery metadata and,
by LLMNR, its address, over the ports tools/netpubtest.sh's QEMU forwards
from 127.0.0.1: 15357 and 15355. The multicast half - WS-Discovery's Probe,
mDNS and the groups themselves - is tools/netpublan.py's.

    python3 tools/netpubtest.py NAME
"""

import socket
import struct
import sys
import urllib.request
import uuid

NAME = sys.argv[1] if len(sys.argv) > 1 else 'MULLION'
fails = 0


def check(what, ok):
    global fails
    print('   %-46s %s' % (what, 'OK' if ok else 'WRONG'))
    if not ok:
        fails += 1


def udp(port, data, wait=3.0):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(wait)
    s.sendto(data, ('127.0.0.1', port))
    try:
        return s.recv(4096)
    except socket.timeout:
        return b''
    finally:
        s.close()


def probe(types):
    mid = 'urn:uuid:%s' % uuid.uuid4()
    x = ('<?xml version="1.0" encoding="utf-8"?>'
         '<soap:Envelope xmlns:soap="http://www.w3.org/2003/05/soap-envelope"'
         ' xmlns:wsa="http://schemas.xmlsoap.org/ws/2004/08/addressing"'
         ' xmlns:wsd="http://schemas.xmlsoap.org/ws/2005/04/discovery"'
         ' xmlns:wsdp="http://schemas.xmlsoap.org/ws/2006/02/devprof"'
         ' xmlns:wprt="http://schemas.microsoft.com/windows/2006/08/wdp/print">'
         '<soap:Header><wsa:To>urn:schemas-xmlsoap-org:ws:2005:04:discovery'
         '</wsa:To><wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/'
         'discovery/Probe</wsa:Action><wsa:MessageID>%s</wsa:MessageID>'
         '</soap:Header><soap:Body><wsd:Probe><wsd:Types>%s</wsd:Types>'
         '</wsd:Probe></soap:Body></soap:Envelope>' % (mid, types))
    return mid, udp(13702, x.encode()).decode('utf-8', 'replace')


def element(x, tag):
    i = x.find(tag + '>')
    if i < 0:
        return ''
    return x[i + len(tag) + 1:x.find('<', i)]


def dns_query(qid, name, qtype):
    q = struct.pack('>HHHHHH', qid, 0, 1, 0, 0, 0)
    for label in name.split('.'):
        q += bytes([len(label)]) + label.encode()
    return q + b'\0' + struct.pack('>HH', qtype, 1)


print('netpubtest: asking %s' % NAME)
# WS-Discovery and mDNS are asked on tools/netpublan.py's pretend network:
# QEMU's user network hands the guest a datagram for a port the guest has
# already sent multicast from as coming from 127.0.0.1, so the answer goes
# to the guest's own loopback - measured with a capture, December 2026.
body = ('<?xml version="1.0" encoding="utf-8"?>'
        '<soap:Envelope xmlns:soap="http://www.w3.org/2003/05/soap-envelope"'
        ' xmlns:wsa="http://schemas.xmlsoap.org/ws/2004/08/addressing">'
        '<soap:Header><wsa:To>urn:uuid:x</wsa:To><wsa:Action>'
        'http://schemas.xmlsoap.org/ws/2004/09/transfer/Get</wsa:Action>'
        '<wsa:MessageID>urn:uuid:get-1</wsa:MessageID></soap:Header>'
        '<soap:Body/></soap:Envelope>').encode()
req = urllib.request.Request('http://127.0.0.1:15357/x/', data=body,
                             headers={'Content-Type': 'application/soap+xml'})
try:
    meta = urllib.request.urlopen(req, timeout=5).read().decode()
except Exception as e:
    meta = ''
    print('   metadata: %s' % e)
comp = element(meta, 'pub:Computer')
check('the metadata names the computer', comp.startswith(NAME + '/Workgroup:'))
check('  relating to the Get', element(meta, 'wsa:RelatesTo') == 'urn:uuid:get-1')
check('  with ThisDevice and ThisModel', 'wsdp:ThisDevice' in meta
      and 'wsdp:ThisModel' in meta)

r = udp(15355, dns_query(0x0101, NAME, 1))
check('LLMNR: %s answered' % NAME, len(r) > 12 and r[:2] == b'\x01\x01'
      and r[-4:] == bytes([10, 0, 2, 15]))
r = udp(15355, dns_query(0x0102, 'SOMEONE-ELSE', 1), wait=1.5)
check('LLMNR: another name gets no answer', r == b'')
print('netpubtest: %s' % ('OK' if not fails else '%d WRONG' % fails))
sys.exit(1 if fails else 0)
