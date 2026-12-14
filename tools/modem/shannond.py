#!/usr/bin/env python3
# Minimal Samsung Shannon modem daemon for the mainline samsung-shannon driver.
#
# Boots the CP from the RADIO partition (RADIO=/dev/sdXN) through
# /dev/umts_boot0, the way Samsung's cbd does, and keeps it open.
# Owns /dev/umts_ipc0 (Samsung IPC), /dev/umts_rfs0 (RFS: the CP's file
# access to the AP) and /dev/umts_router (3GPP AT commands), logs the IPC
# traffic, answers the CP's NV read/write requests against a working copy of
# nv_data.bin, configures rmnetN when the CP reports the IP of a data call,
# and takes commands on a UNIX socket (see tools/modem/shc):
#
#   at <command>            AT command, returns the response
#   ipc <hex>               raw IPC message "group index type data..."
#   radio on|off            IPC_PWR_PHONE_STATE normal / low power
#   mobiledata on|off       GPRS mobile data setting
#   pdp define <cid> <apn>  GPRS define PDP context (IPv4)
#   pdp lte <cid> <apn>     LTE initial attach profile
#   pdp up|down <cid>       activate / deactivate the PDP context
#   dial <number>           voice call (ATD<number>;)
#   answer                  answer the ringing call (ATA)
#   hangup                  end the voice calls (AT+CHUP)
#   status                  SIM / phone state / data calls / voice calls
#
# Voice calls are followed through the CP's IPC call status (group 0x02,
# index 0x05) and logged as "voice ..." lines; incoming calls also through
# IPC 0x0202 and the RING / +CLIP lines on the AT channel. There is no call
# audio yet (that needs the CP <-> ABOX voice path).
#
# The message layouts are those of Samsung's libsec-ril (IpcProtocol41*).
# This is a test tool, not a RIL: no SMS, PIN entry or roaming logic.
import ctypes, fcntl, os, select, socket, struct, subprocess, sys, time

NV = os.environ.get('NV', '/root/modem/efs/nv_data.bin')
RADIO = os.environ.get('RADIO')
SOCK = os.environ.get('SOCK', '/run/shannon.sock')
LOG = open(os.environ.get('LOG', '/root/modem/shannond.log'), 'a', buffering=1)
AT_TIMEOUT = float(os.environ.get('AT_TIMEOUT', '30'))
# call audio: CP voice path (1 handset, 2 speaker?) and volume, and the
# script that routes the A-Box (empty: none)
CALL_PATH = int(os.environ.get('CALL_PATH', '1'))
CALL_VOLUME = int(os.environ.get('CALL_VOLUME', '5'))
CALL_AUDIO = os.environ.get('CALL_AUDIO', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'call-audio.sh'))
t0 = time.time()
state = {'sim': None, 'phone': None, 'calls': {}, 'voice': {}, 'voice_dir': {}, 'clip': None}
# IPC call status values (libsamsung-ipc names; 1, 3 and 4 seen so far)
CALL_STATES = {1: 'dialing', 2: 'alerting', 3: 'connected', 4: 'released'}


def log(*a):
    LOG.write('%9.3f ' % (time.time() - t0) + ' '.join(str(x) for x in a) + '\n')


# ------------------------------------------------------------ CP boot
# ioctls of the vendor modem_v1 driver, _IO('o', nr)
IOCTL_MODEM_ON = 0x6f19
IOCTL_MODEM_BOOT_ON = 0x6f22
IOCTL_MODEM_BOOT_OFF = 0x6f23
IOCTL_MODEM_DL_START = 0x6f28
IOCTL_MODEM_XMIT_BOOT = 0x6f40
IOCTL_MODEM_CLR_CP_BOOTLOG = 0x6f48
IOCTL_SECURITY_REQ = 0x6f53
CP_BASE = 0x40000000            # the CP's address of the modem memory
NV_SIZE = 0x100000


def read_toc(dev):
    # 32-byte entries: name[12], file offset, CP load address, size, crc, id
    with open(dev, 'rb') as f:
        d = f.read(512)
    toc = {}
    for i in range(0, 512, 32):
        name = d[i:i + 12].split(b'\0')[0].decode()
        if not name:
            break
        toc[name] = struct.unpack('<5I', d[i + 12:i + 32])[:3]
    return toc


def xmit(boot, data, cp_addr):
    buf = ctypes.create_string_buffer(data, len(data))
    # struct modem_firmware: binary, size, m_offset, b_offset, mode, len
    arg = struct.pack('<QIIIII', ctypes.addressof(buf), len(data),
                      cp_addr - CP_BASE, 0, 0, len(data))
    fcntl.ioctl(boot, IOCTL_MODEM_XMIT_BOOT, arg)


def security_req(boot, mode, size_boot=0, size_main=0):
    fcntl.ioctl(boot, IOCTL_SECURITY_REQ,
                    struct.pack('<IIII', mode, size_boot, size_main, 0))
    log('security request mode %d' % mode)


def handshake(boot, req, resp):
    os.write(boot, struct.pack('<I', req))
    r = struct.unpack('<I', os.read(boot, 4))[0]
    if r != resp:
        raise RuntimeError('boot handshake %#x: got %#x, expected %#x' % (req, r, resp))


def boot_cp():
    toc = read_toc(RADIO)
    log('RADIO', RADIO, ' '.join('%s@%#x' % (n, t[1]) for n, t in toc.items()))
    boot = os.open('/dev/umts_boot0', os.O_RDWR)
    security_req(boot, 2)
    with open(RADIO, 'rb') as f:
        for name in ('BOOT', 'MAIN', 'VSS'):
            off, addr, size = toc[name]
            f.seek(off)
            xmit(boot, f.read(size), addr)
    with open(NV, 'rb') as f:
        xmit(boot, f.read(NV_SIZE), toc['NV'][1])
    # the secure world checks BOOT and MAIN and opens the memory to the CP
    security_req(boot, 0, toc['BOOT'][2], toc['MAIN'][2])
    fcntl.ioctl(boot, IOCTL_MODEM_ON)
    fcntl.ioctl(boot, IOCTL_MODEM_BOOT_ON)
    fcntl.ioctl(boot, IOCTL_MODEM_DL_START)
    handshake(boot, 0x900d, 0xa00d)
    handshake(boot, 0x9f00, 0xaf00)
    fcntl.ioctl(boot, IOCTL_MODEM_BOOT_OFF)     # waits for PHONE_START
    fcntl.ioctl(boot, IOCTL_MODEM_CLR_CP_BOOTLOG)
    log('CP booted')
    return boot


ipc = os.open('/dev/umts_ipc0', os.O_RDWR)
rfs = os.open('/dev/umts_rfs0', os.O_RDWR)
rt = os.open('/dev/umts_router', os.O_RDWR)
mseq = 0


def ipc_send(body):
    global mseq
    mseq = (mseq + 1) & 0xff or 1
    pkt = struct.pack('<HBB', 4 + len(body), mseq, 0) + body
    os.write(ipc, pkt)
    log('ipc <-', pkt[:40].hex(' '))
    return mseq


# ------------------------------------------------------------ IPC builders
def msg_phone_state(on):
    return bytes([0x01, 0x07, 0x01]) + struct.pack('<H', 0x0202 if on else 0x0001)


def msg_mobile_data(on):
    return bytes([0x0d, 0x1d, 0x03, int(on), int(on)])


def msg_define_pdp(cid, apn):
    return bytes([0x0d, 0x01, 0x03, 1, cid, 2]) + apn.encode().ljust(101, b'\0') + bytes(23)


def msg_lte_attach(cid, apn):
    return (bytes([0x0d, 0x14, 0x03, 1, cid, 2]) + apn.encode().ljust(101, b'\0') +
            bytes(23) + bytes(200) + bytes([0, 2, 0]))


def msg_pdp_state(cid, up):
    return bytes([0x0d, 0x04, 0x03, int(up), cid]) + bytes(244 - 5)


def msgs_call_sound():
    # the CP checks its voice device settings when a call starts: without
    # these the voice firmware fails ("VSS checkDevParam") and faults
    return [bytes([0x09, 0x09, 0x01, 0x01]),                  # clock on
            bytes([0x09, 0x03, 0x03, CALL_PATH, 0x00]),       # audio path
            bytes([0x09, 0x01, 0x03, 0x01, CALL_VOLUME])]     # voice volume


call_audio_on = False


def call_audio(on):
    global call_audio_on
    if on == call_audio_on:
        return
    call_audio_on = on
    log('call audio', 'on' if on else 'off')
    if on:
        for m in msgs_call_sound():
            ipc_send(m)
    if CALL_AUDIO and os.path.exists(CALL_AUDIO):
        subprocess.Popen(['sh', CALL_AUDIO, 'on' if on else 'off'],
                         stdin=subprocess.DEVNULL, stdout=LOG, stderr=LOG)


# ------------------------------------------------------------ IPC input
def ipc_input(b):
    if len(b) < 7:
        log('ipc short', b.hex(' '))
        return
    l, ms, a, g, i, ty = struct.unpack('<HBBBBB', b[:7])
    d = b[7:]
    log('ipc %02x%02x t%d mseq %d aseq %d: %s' % (g, i, ty, ms, a, d[:72].hex(' ')))
    if (g, i) == (0x05, 0x01) and d:          # SIM (PIN) status
        state['sim'] = d[0]
    elif (g, i) == (0x01, 0x07) and d:        # phone state
        state['phone'] = d[0]
    elif (g, i) == (0x02, 0x05) and len(d) >= 4:    # voice call status
        # type, call id, ?, status, ?, end cause
        cid, st = d[1], CALL_STATES.get(d[3], 'state %d' % d[3])
        cause = d[5] if len(d) > 5 else 0
        log('voice call %d: %s%s' % (cid, st, ' (cause %d)' % cause if cause else ''))
        if cid == 0:
            if st != 'released':
                call_audio(True)    # before the CP has given the call an id
        elif st == 'released':
            state['voice'].pop(cid, None)
            state['voice_dir'].pop(cid, None)
        else:
            state['voice'][cid] = st
            state['voice_dir'].setdefault(cid, 'out')
            call_audio(True)
        if not state['voice'] and st == 'released':
            call_audio(False)
    elif (g, i) == (0x02, 0x02):                 # incoming call
        log('voice incoming call (IPC):', d[:32].hex(' '))
        cid = d[1] if len(d) > 1 else 0
        state['voice'][cid] = 'incoming'
        state['voice_dir'][cid] = 'in'
        call_audio(True)
    elif (g, i) == (0x0d, 0x09) and len(d) >= 15:   # GPRS IP configuration
        cid, ip = d[0], '.'.join(str(x) for x in d[3:7])
        dns = ['.'.join(str(x) for x in d[7:11]), '.'.join(str(x) for x in d[11:15])]
        state['calls'][cid] = (ip, dns)
        dev = 'rmnet%d' % (cid - 1)
        log('data call cid %d: %s dns %s -> %s' % (cid, ip, dns, dev))
        subprocess.run(['ip', 'addr', 'flush', 'dev', dev])
        subprocess.run(['ip', 'addr', 'add', ip + '/32', 'dev', dev])
        subprocess.run(['ip', 'link', 'set', dev, 'up'])
        with open('/run/shannon-%s.dns' % dev, 'w') as f:
            f.write(''.join('nameserver %s\n' % x for x in dns))


# ------------------------------------------------------------ RFS
rfs_buf = b''


def rfs_handle(msg):
    length, cmd, rid = struct.unpack('<IBB', msg[:6])
    data = msg[6:]
    if cmd == 0x01 and len(data) >= 8:          # NV read item
        off, ln = struct.unpack('<II', data[:8])
        with open(NV, 'rb') as f:
            f.seek(off)
            d = f.read(ln)
        body = struct.pack('<BII', 1, off, len(d)) + d
        log('rfs NV read off %#x len %#x' % (off, ln))
    elif cmd == 0x02 and len(data) >= 8:        # NV write item
        off, ln = struct.unpack('<II', data[:8])
        d = data[8:8 + ln]
        with open(NV, 'r+b') as f:
            f.seek(off)
            f.write(d)
        body = struct.pack('<BII', 1, off, len(d))
        log('rfs NV write off %#x len %#x' % (off, ln))
    elif cmd == 0x11 and len(data) >= 8:        # open file: not served yet
        flags, plen = struct.unpack('<II', data[:8])
        log('rfs open %r flags %#x -> ENOENT' % (data[8:8 + plen], flags))
        body = struct.pack('<iI', -1, 2)
    else:
        log('rfs unhandled cmd %#x id %d len %d: %s' % (cmd, rid, length, msg[:48].hex(' ')))
        return
    os.write(rfs, struct.pack('<IBB', 6 + len(body), cmd, rid) + body)


def rfs_input(b):
    global rfs_buf
    rfs_buf += b
    while len(rfs_buf) >= 6:
        length = struct.unpack('<I', rfs_buf[:4])[0]
        if length < 6 or length > 0x200000:
            log('rfs bad length', length, rfs_buf[:16].hex(' '))
            rfs_buf = b''
            return
        if len(rfs_buf) < length:
            return
        msg, rfs_buf = rfs_buf[:length], rfs_buf[length:]
        rfs_handle(msg)


# ------------------------------------------------------------ AT
at_buf = b''
at_queue = []      # [(conn, command)], the head is the one sent
at_deadline = 0


def at_send_next():
    global at_buf, at_deadline
    at_buf = b''
    if at_queue:
        at_deadline = time.time() + AT_TIMEOUT
        os.write(rt, at_queue[0][1].encode() + b'\r')
        log('at <-', at_queue[0][1])


def at_done(text):
    conn, _ = at_queue.pop(0)
    reply(conn, text)
    at_send_next()


def at_input(b):
    global at_buf
    at_buf += b
    if at_queue:
        if b'\r\nOK\r\n' in at_buf or b'ERROR' in at_buf:
            at_done(at_buf.decode(errors='replace'))
    else:
        for line in at_buf.split(b'\r\n'):
            if line.strip():
                t = line.decode(errors='replace').strip()
                log('at unsolicited:', t)
                if t == 'RING' or t.startswith('+CRING'):
                    log('voice ringing, from %s' % state['clip'])
                elif t.startswith('+CLIP:'):
                    state['clip'] = t.split('"')[1] if '"' in t else t[6:].strip()
        at_buf = b''


def reply(conn, text):
    try:
        conn.sendall(text.encode() + b'\n.\n')
    except OSError:
        pass


def command(conn, line):
    w = line.split()
    if not w:
        return reply(conn, '')
    at = None
    if w[0] == 'at':
        at = line[3:]
    elif w[0] == 'dial':
        if len(w) != 2 or not all(c in '0123456789+*#' for c in w[1]):
            return reply(conn, 'usage: dial <number>')
        at = 'ATD%s;' % w[1]
    elif w[0] == 'answer':
        at = 'ATA'
    elif w[0] == 'hangup':
        at = 'AT+CHUP'
    if at is not None:
        at_queue.append((conn, at))
        if len(at_queue) == 1:
            at_send_next()
        return
    try:
        if w[0] == 'ipc':
            s = ipc_send(bytes.fromhex(line[4:]))
        elif w[0] == 'radio':
            s = ipc_send(msg_phone_state(w[1] == 'on'))
        elif w[0] == 'mobiledata':
            s = ipc_send(msg_mobile_data(w[1] == 'on'))
        elif w[:2] == ['pdp', 'define']:
            s = ipc_send(msg_define_pdp(int(w[2]), w[3]))
        elif w[:2] == ['pdp', 'lte']:
            s = ipc_send(msg_lte_attach(int(w[2]), w[3]))
        elif w[:2] == ['pdp', 'info']:
            c = state['calls'].get(int(w[2]))
            return reply(conn, 'ip %s dns %s' % (c[0], ' '.join(c[1])) if c else 'none')
        elif w[0] == 'pdp' and w[1] in ('up', 'down'):
            cid = int(w[2])
            s = ipc_send(msg_pdp_state(cid, w[1] == 'up'))
            if w[1] == 'down' and state['calls'].pop(cid, None):
                subprocess.run(['ip', 'addr', 'flush', 'dev', 'rmnet%d' % (cid - 1)])
        elif w[0] == 'calls':
            # the voice calls for ModemManager: "<id> <in|out> <state>"
            return reply(conn, '\n'.join('%d %s %s' % (c, state['voice_dir'].get(c, 'out'), st)
                                         for c, st in sorted(state['voice'].items())))
        elif w[0] == 'status':
            return reply(conn, 'sim %s phone %s calls %s voice %s' % (
                None if state['sim'] is None else hex(state['sim']),
                state['phone'], state['calls'], state['voice']))
        else:
            return reply(conn, 'unknown command')
    except (IndexError, ValueError) as e:
        return reply(conn, 'bad arguments: %s' % e)
    reply(conn, 'sent mseq %d' % s)


# ------------------------------------------------------------ main loop
try:
    os.unlink(SOCK)
except FileNotFoundError:
    pass
srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
srv.bind(SOCK)
srv.listen(4)
clients = {}
log('started')
# kept open: closing it doesn't stop the CP, but the vendor daemon watches it
boot = boot_cp() if RADIO else None

while True:
    r, _, _ = select.select([ipc, rfs, rt, srv] + list(clients), [], [], 1)
    if at_queue and time.time() > at_deadline:
        at_done(at_buf.decode(errors='replace') + '\n(timeout)')
    for f in r:
        if f == srv:
            c, _ = srv.accept()
            clients[c] = b''
        elif f in clients:
            d = f.recv(4096)
            if not d:
                del clients[f]
                # drop its queued AT commands (not the one already sent)
                at_queue[1:] = [q for q in at_queue[1:] if q[0] != f]
                f.close()
                continue
            clients[f] += d
            while b'\n' in clients[f]:
                line, clients[f] = clients[f].split(b'\n', 1)
                command(f, line.decode().strip())
        else:
            b = os.read(f, 65536)
            if not b:
                continue
            if f == ipc:
                ipc_input(b)
            elif f == rfs:
                rfs_input(b)
            else:
                at_input(b)
