#!/usr/bin/env python3
"""
wsdtest.py - a computer that announces itself by WS-Discovery, for
testing netbrowse.c, milestone 42.

Answers a Probe for devices on 239.255.255.250:3702 with a ProbeMatch
whose metadata address is http://ADDR:5357/UUID/, and a WS-Transfer Get
on 127.0.0.1:PORT, 15357 by default, with the Computer element a Windows machine publishes,
"NAME/Workgroup:WORKGROUP". ADDR is what the guest is told to connect to:
10.0.2.100 by default, which tools/smbtest.sh's QEMU forwards - port 445
to the SMB server and 5357 to this - PORT on the host, because 5357 there
is Windows' own WSDAPI, under WSL's mirrored networking.

Written from the WS-Discovery and DPWS specifications and the
publication data Microsoft documents as MS-PBSD; it is a test fixture,
and what it shows is that netbrowse.c reads what the documents say a
Windows machine sends, not what one does. A real Windows machine on a
real network is the check that settles that.

    python3 tools/wsdtest.py [NAME] [ADDR] [PORT]
"""

import socket
import struct
import sys
import threading
import uuid
from http.server import BaseHTTPRequestHandler, HTTPServer

NAME = sys.argv[1] if len(sys.argv) > 1 else 'TESTPC'
ADDR = sys.argv[2] if len(sys.argv) > 2 else '10.0.2.100'
PORT = int(sys.argv[3]) if len(sys.argv) > 3 else 15357
ID = str(uuid.uuid4())

MATCH = '''<?xml version="1.0" encoding="utf-8"?>
<soap:Envelope xmlns:soap="http://www.w3.org/2003/05/soap-envelope"
 xmlns:wsa="http://schemas.xmlsoap.org/ws/2004/08/addressing"
 xmlns:wsd="http://schemas.xmlsoap.org/ws/2005/04/discovery"
 xmlns:wsdp="http://schemas.xmlsoap.org/ws/2006/02/devprof"
 xmlns:pub="http://schemas.microsoft.com/windows/pub/2005/07">
<soap:Header><wsa:To>http://schemas.xmlsoap.org/ws/2004/08/addressing/role/anonymous</wsa:To>
<wsa:Action>http://schemas.xmlsoap.org/ws/2005/04/discovery/ProbeMatches</wsa:Action>
<wsa:MessageID>urn:uuid:%s</wsa:MessageID><wsa:RelatesTo>%s</wsa:RelatesTo>
</soap:Header><soap:Body><wsd:ProbeMatches><wsd:ProbeMatch>
<wsa:EndpointReference><wsa:Address>urn:uuid:%s</wsa:Address></wsa:EndpointReference>
<wsd:Types>wsdp:Device pub:Computer</wsd:Types>
<wsd:XAddrs>http://%s:5357/%s/</wsd:XAddrs>
<wsd:MetadataVersion>1</wsd:MetadataVersion>
</wsd:ProbeMatch></wsd:ProbeMatches></soap:Body></soap:Envelope>'''

META = '''<?xml version="1.0" encoding="utf-8"?>
<soap:Envelope xmlns:soap="http://www.w3.org/2003/05/soap-envelope"
 xmlns:wsa="http://schemas.xmlsoap.org/ws/2004/08/addressing"
 xmlns:wsx="http://schemas.xmlsoap.org/ws/2004/09/mex"
 xmlns:pub="http://schemas.microsoft.com/windows/pub/2005/07">
<soap:Header><wsa:Action>http://schemas.xmlsoap.org/ws/2004/09/transfer/GetResponse</wsa:Action>
</soap:Header><soap:Body><wsx:Metadata><wsx:MetadataSection
 Dialect="http://schemas.xmlsoap.org/ws/2006/02/devprof/Relationship">
<pub:Computer>%s/Workgroup:WORKGROUP</pub:Computer>
</wsx:MetadataSection></wsx:Metadata></soap:Body></soap:Envelope>'''


def element(text, tag):
    i = text.find(tag + '>')
    if i < 0:
        return ''
    j = text.find('<', i)
    return text[i + len(tag) + 1:j]


def udp():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('', 3702))
    mreq = struct.pack('4sl', socket.inet_aton('239.255.255.250'),
                       socket.INADDR_ANY)
    s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreq)
    while True:
        data, who = s.recvfrom(8192)
        text = data.decode('utf-8', 'replace')
        if 'Probe' not in text or 'ProbeMatches' in text:
            continue
        mid = element(text, 'MessageID')
        print('wsdtest: probe from %s:%d' % who, flush=True)
        reply = MATCH % (uuid.uuid4(), mid, ID, ADDR, ID)
        s.sendto(reply.encode(), who)


class Get(BaseHTTPRequestHandler):
    def do_POST(self):
        n = int(self.headers.get('Content-Length', 0))
        body = self.rfile.read(n).decode('utf-8', 'replace')
        print('wsdtest: get for %s' % element(body, 'To'), flush=True)
        out = (META % NAME).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/soap+xml')
        self.send_header('Content-Length', str(len(out)))
        self.end_headers()
        self.wfile.write(out)

    def log_message(self, *a):
        pass


threading.Thread(target=udp, daemon=True).start()
print('wsdtest: %s at %s, endpoint %s' % (NAME, ADDR, ID), flush=True)
HTTPServer(('127.0.0.1', PORT), Get).serve_forever()
