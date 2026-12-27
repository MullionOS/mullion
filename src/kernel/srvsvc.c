/*
 * srvsvc.c - what a server shares, milestone 42.
 *
 * WfW's Connect Network Drive listed the shared directories of the
 * computer chosen, and a server answers that question through DCE/RPC:
 * NetrShareEnum, operation 15 of the SRVSVC interface, over the named
 * pipe \PIPE\srvsvc on the server's IPC$ share. Written from the
 * published documents - MS-SRVS for the call, MS-RPCE and the Open Group's
 * DCE 1.1 RPC for the bind, the request and NDR - and checked against
 * Samba, whose answer the boot check reads.
 *
 * Only what one listing needs: a bind with no authentication of its own
 * (the SMB session already proves who is asking, and signs it), NDR in
 * little-endian, level 1 - a name, a type and a remark - and the disk
 * shares among them, not printers, pipes or the hidden ones ending in $.
 */

#include "srvsvc.h"
#include "smb2.h"
#include "kalloc.h"
#include "serial.h"

#define PTYPE_REQUEST   0
#define PTYPE_RESPONSE  2
#define PTYPE_FAULT     3
#define PTYPE_BIND      11
#define PTYPE_BIND_ACK  12
#define PFC_FIRST       0x01
#define PFC_LAST        0x02

#define FRAG_MAX        4280
#define RPC_BUF         65536

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static uint32_t get16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }

static void copy(uint8_t *d, const uint8_t *s, uint32_t n) { while (n--) *d++ = *s++; }

/* 4b324fc8-1670-01d3-1278-5a47bf6ee188 v3.0, and NDR 8a885d04-1ceb-11c9-
   9fe8-08002b104860 v2: a UUID's first three fields little-endian, the
   last two as they are written. */
static const uint8_t g_srvsvc[16] = {
    0xc8, 0x4f, 0x32, 0x4b, 0x70, 0x16, 0xd3, 0x01,
    0x12, 0x78, 0x5a, 0x47, 0xbf, 0x6e, 0xe1, 0x88,
};
static const uint8_t g_ndr[16] = {
    0x04, 0x5d, 0x88, 0x8a, 0xeb, 0x1c, 0xc9, 0x11,
    0x9f, 0xe8, 0x08, 0x00, 0x2b, 0x10, 0x48, 0x60,
};

static void header(uint8_t *p, int type, uint32_t len, uint32_t call)
{
    p[0] = 5; p[1] = 0;                 /* version 5.0 */
    p[2] = (uint8_t)type;
    p[3] = PFC_FIRST | PFC_LAST;
    p[4] = 0x10; p[5] = 0; p[6] = 0; p[7] = 0;   /* little-endian, ASCII */
    put16(p + 8, len);
    put16(p + 10, 0);                   /* no authentication */
    put32(p + 12, call);
}

/* One PDU out, and the whole answer back - every fragment of it, the
   stubs of a response joined. Its stub length, or negative. */
static int transact(struct smb2_conn *c, const uint8_t fid[16],
                    const uint8_t *pdu, uint32_t len, int want,
                    uint8_t *out, uint32_t max)
{
    static uint8_t frag[FRAG_MAX + 64];
    uint32_t got = 0, n;

    if (smb2_write(c, fid, 0, pdu, len) != (int)len) return -1;
    for (;;) {
        int r = smb2_read(c, fid, 0, frag, sizeof frag);
        uint32_t flen, off;

        if (r < 16) return -1;
        flen = get16(frag + 8);
        if (frag[2] == PTYPE_FAULT) {
            kprintf("srvsvc: the server answered a fault, %x\n",
                    r >= 28 ? get32(frag + 24) : 0);
            return -1;
        }
        if (frag[2] != want || flen > (uint32_t)r) return -1;
        if (want == PTYPE_BIND_ACK) {
            n = flen < max ? flen : max;
            copy(out, frag, n);
            return (int)n;
        }
        off = 24;                       /* header, alloc hint, context */
        if (flen < off) return -1;
        n = flen - off;
        if (got + n > max) return -1;
        copy(out + got, frag + off, n);
        got += n;
        if (frag[3] & PFC_LAST) return (int)got;
    }
}

/* A conformant varying string at *AT, as 1252 into OUT; *AT moved past
   it and its padding. */
static int ndr_string(const uint8_t *s, uint32_t len, uint32_t *at,
                      char *out, int max)
{
    uint32_t count, i;
    int k = 0;

    if (*at + 12 > len) return -1;
    count = get32(s + *at + 8);
    *at += 12;
    if (count > 1024 || *at + count * 2 > len) return -1;
    for (i = 0; i < count; i++) {
        uint32_t ch = get16(s + *at + 2 * i);

        if (!ch) break;
        if (k < max - 1) out[k++] = ch < 0x100 ? (char)ch : '_';
    }
    out[k] = 0;
    *at += count * 2;
    *at = (*at + 3) & ~3u;
    return 0;
}

int srvsvc_shares(uint32_t ip, uint16_t port, const char *server,
                  struct ntlm *auth, struct srvsvc_share *out, int max,
                  uint32_t *status)
{
    struct smb2_conn *c;
    uint8_t *buf = NULL, pdu[512], fid[16];
    static const uint8_t pipe[] = { 's', 0, 'r', 0, 'v', 0, 's', 0,
                                    'v', 0, 'c', 0 };
    uint32_t at, n, entries, i, k, sl;
    int r, found = -1;

    c = smb2_connect(ip, port, server, "IPC$", auth, status);
    if (!c) return -1;
    buf = kalloc(RPC_BUF);
    if (!buf) goto done;
    if (smb2_create(c, pipe, sizeof pipe, SMB_READ_DATA | SMB_WRITE_DATA,
                    0, SMB_OPEN, 0, fid, NULL) < 0) {
        *status = smb2_status(c);
        goto done;
    }

    /* The bind: one context, SRVSVC 3.0 in NDR 2.0. */
    header(pdu, PTYPE_BIND, 72, 1);
    put16(pdu + 16, FRAG_MAX);
    put16(pdu + 18, FRAG_MAX);
    put32(pdu + 20, 0);                 /* association group */
    pdu[24] = 1; pdu[25] = 0; pdu[26] = 0; pdu[27] = 0;
    put16(pdu + 28, 0);                 /* context id */
    pdu[30] = 1; pdu[31] = 0;           /* one transfer syntax */
    copy(pdu + 32, g_srvsvc, 16);
    put16(pdu + 48, 3); put16(pdu + 50, 0);
    copy(pdu + 52, g_ndr, 16);
    put32(pdu + 68, 2);
    r = transact(c, fid, pdu, 72, PTYPE_BIND_ACK, buf, RPC_BUF);
    if (r < 26) { *status = NT_MULLION_BAD_REPLY; goto close; }

    /*
     * NetrShareEnum(ServerName, InfoStruct, PreferedMaximumLength,
     * TotalEntries, ResumeHandle): a unique pointer to the name, level 1
     * with a pointer to an empty container, no limit, no resume handle.
     */
    n = 24;
    put32(pdu + n, 0x00020000); n += 4;         /* ServerName, unique */
    sl = 2;
    for (k = 0; server[k] && k < 60; k++) sl++;
    sl += 1;                                    /* the two backslashes */
    put32(pdu + n, sl); put32(pdu + n + 4, 0); put32(pdu + n + 8, sl);
    n += 12;
    put16(pdu + n, '\\'); put16(pdu + n + 2, '\\'); n += 4;
    for (k = 0; server[k] && k < 60; k++, n += 2)
        put16(pdu + n, (unsigned char)server[k]);
    put16(pdu + n, 0); n += 2;
    while (n & 3) pdu[n++] = 0;
    put32(pdu + n, 1); n += 4;                  /* Level */
    put32(pdu + n, 1); n += 4;                  /* union discriminant */
    put32(pdu + n, 0x00020004); n += 4;         /* container, unique */
    put32(pdu + n, 0); n += 4;                  /* EntriesRead */
    put32(pdu + n, 0); n += 4;                  /* Buffer: null */
    put32(pdu + n, 0xFFFFFFFFu); n += 4;        /* PreferedMaximumLength */
    put32(pdu + n, 0); n += 4;                  /* ResumeHandle: null */
    header(pdu, PTYPE_REQUEST, n, 2);
    put32(pdu + 16, n - 24);                    /* alloc hint */
    put16(pdu + 20, 0);                         /* context */
    put16(pdu + 22, 15);                        /* NetrShareEnum */
    r = transact(c, fid, pdu, n, PTYPE_RESPONSE, buf, RPC_BUF);
    if (r < 20) { *status = NT_MULLION_BAD_REPLY; goto close; }

    /* Level, discriminant, container pointer, EntriesRead, Buffer
       pointer, then the array's conformance and its entries; the
       strings follow, each name before its remark. */
    at = 12;
    entries = get32(buf + at);
    if (!get32(buf + at + 4) || entries > 1000) {
        found = 0;
        goto close;
    }
    at += 8;
    if ((uint32_t)r < at + 4 + entries * 12) { *status = NT_MULLION_BAD_REPLY; goto close; }
    at += 4;
    {
        uint32_t base = at, t;
        int kept = 0;

        at = base + entries * 12;
        for (i = 0; i < entries; i++) {
            char name[64], remark[64];

            t = get32(buf + base + 12 * i + 4);
            name[0] = remark[0] = 0;
            if (get32(buf + base + 12 * i)
                && ndr_string(buf, (uint32_t)r, &at, name, sizeof name) < 0)
                break;
            if (get32(buf + base + 12 * i + 8)
                && ndr_string(buf, (uint32_t)r, &at, remark, sizeof remark) < 0)
                break;
            /* A disk, not hidden: type 0 without the special bit. */
            if ((t & 0x0FFFFFFFu) != 0 || (t & 0x80000000u)) continue;
            k = 0;
            while (name[k]) k++;
            if (k && name[k - 1] == '$') continue;
            if (kept < max) {
                for (k = 0; name[k] && k < (int)sizeof out[kept].name - 1; k++)
                    out[kept].name[k] = name[k];
                out[kept].name[k] = 0;
                for (k = 0; remark[k] && k < (int)sizeof out[kept].remark - 1; k++)
                    out[kept].remark[k] = remark[k];
                out[kept].remark[k] = 0;
                kept++;
            }
        }
        found = kept;
        *status = NT_SUCCESS;
    }

close:
    smb2_close(c, fid);
done:
    if (buf) kfree(buf);
    smb2_disconnect(c);
    return found;
}
