#!/usr/bin/env python3
# IMS client for voice over LTE, on top of shannond (notes/modem.md).
#
#   imsd.py [seconds]       register, stay registered (or for that long), log off
#
# Commands on the UNIX socket IMS_SOCK, one per connection (see imsc):
#   status                  "registered yes|no call none", or "... call out|in <state> <number>"
#   dial <number> | answer | hangup
#   dtmf <keys>             key presses during a call
#   cause                   why the last call ended: a SIP status, or 0 for a normal end
#   watch                   keep the connection: the status now and after every change
#
# The modem only carries the packets: the signalling (SIP) runs here, over the
# data connection of the APN "ims" (rmnet1), as in Samsung's imsservice.
#   1. shannond opens the connection and gets the network's call servers
#      (P-CSCF) with it
#   2. REGISTER; the network answers 401 with a challenge for the SIM
#   3. the SIM's answer (AKA) is the password of the second REGISTER, and its
#      keys protect the link: IPsec ESP in transport mode, set up in the kernel
#      (3GPP TS 33.203), needs CONFIG_XFRM_USER and CONFIG_INET_ESP
#
# IPv4 only, one registration, no emergency calls. The identities come from
# the IMSI (3GPP TS 23.003 13); they and the keys stay out of the log.
import array, base64, ctypes, hashlib, math, os, pwd, random, re, secrets, select, shutil, signal, socket, struct
import subprocess, sys, threading, time, uuid

CID = int(os.environ.get('IMS_CID', '2'))
DEV = 'rmnet%d' % (CID - 1)
SOCK = os.environ.get('SOCK', '/run/shannon.sock')
IMS_SOCK = os.environ.get('IMS_SOCK', '/run/imsd.sock')
LOG = os.environ.get('LOG')
# who runs the sound server (empty: this user), and a file for what the other side says
AUDIO_USER = os.environ.get('AUDIO_USER', '')
RECORD = os.environ.get('RECORD')
# instead of PulseAudio: a program that plays its input or records to its output,
# called with play|rec <rate> (Android, android/aosp)
IMS_AUDIO = os.environ.get('IMS_AUDIO', '')
# a routing table for the connection, where the main one isn't used (Android)
TABLE = os.environ.get('IMS_TABLE', '')
# keep a sleeping phone awake while something happens, and wake it to renew the
# registration (Android, which sleeps whenever nobody holds a wake lock)
IMS_WAKE = os.environ.get('IMS_WAKE', '')
# the sound card and its output for calls without headphones (empty: leave it)
CARD = os.environ.get('CARD', 'dream')
CALL_OUTPUT = os.environ.get('CALL_OUTPUT', 'Earpiece')
# the gain a call starts with; it follows the speech from there
MIC_GAIN = float(os.environ.get('MIC_GAIN', '6'))
HERE = os.path.dirname(os.path.abspath(__file__))
ALLOW = 'INVITE, ACK, CANCEL, BYE, OPTIONS, PRACK, UPDATE, NOTIFY'
EMERGENCY = ('112', '911', '101', '102', '103', '104', '999', '000', '110', '118', '119')
EXPIRES = 600000
REQID = 8895
SO_BINDTODEVICE = 25
t0 = time.monotonic()
secret = {}             # text -> what the log shows instead


def log(*a):
    t = ' '.join(str(x) for x in a)
    for k, v in secret.items():
        t = t.replace(k, v)
    line = '%9.3f %s\n' % (time.monotonic() - t0, t)
    if LOG:
        with open(LOG, 'a') as f:
            f.write(line)
    else:
        sys.stdout.write(line)
        sys.stdout.flush()


# ------------------------------------------------------------ modem
def wake(sec):
    if IMS_WAKE:
        try:
            with open('/sys/power/wake_lock', 'w') as f:
                f.write('imsd %d' % (sec * 1000000000))
        except OSError as e:
            log('no wake lock:', e)


def alarm(sec):
    """a file that is readable after this time, also when the phone sleeps then"""
    clock = 9 if IMS_WAKE else time.CLOCK_BOOTTIME      # CLOCK_BOOTTIME_ALARM
    fd = os.timerfd_create(clock, flags=os.TFD_CLOEXEC)
    os.timerfd_settime(fd, initial=sec)
    return fd


def shc(cmd):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(30)
    s.connect(SOCK)
    s.sendall(cmd.encode() + b'\n')
    b = b''
    while not b.endswith(b'\n.\n'):
        d = s.recv(65536)
        if not d:
            break
        b += d
    s.close()
    return b.decode(errors='replace').rsplit('\n.\n', 1)[0].strip()


def run(*a):
    p = subprocess.run(a, capture_output=True, text=True)
    return p.stdout if p.returncode == 0 else ''


def identity_shannond():
    """the same from shannond, where ModemManager doesn't have the AT port"""
    imsi = shc('imsi')
    imei = re.search(r'\b(\d{15})\b', shc('at AT+CGSN'))
    if not imsi.isdigit() or not imei:
        raise OSError('no IMSI or IMEI from the modem')
    # EF_AD: the fourth byte is the length of the network code (3GPP TS 31.102 4.2.18)
    ad = shc('sim b0 6fad 3f007fff 0 0 4').split()
    n = int(ad[1][6:8], 16) & 15 if ad[0] == '9000' and len(ad) > 1 and len(ad[1]) >= 8 else 2
    return imsi, imei[1], 3 + (n if n in (2, 3) else 2)


def identity():
    """IMSI, IMEI and the network's code length, from ModemManager"""
    if not shutil.which('mmcli'):
        return identity_shannond()
    imei = re.search(r'equipment id: *(\d{15})', run('mmcli', '-m', 'any'))
    sim = re.search(r'/org/\S*/SIM/\d+', run('mmcli', '-m', 'any'))
    t = run('mmcli', '-i', sim[0]) if sim else ''
    imsi = re.search(r'imsi: *(\d{14,15})', t)
    oper = re.search(r'operator id: *(\d{5,6})', t)
    if not imsi or not imei:
        raise OSError('no IMSI or IMEI from ModemManager')
    return imsi[1], imei[1], len(oper[1]) if oper else 5


def pdn_up():
    """the data connection for IMS: (own address, call servers)"""
    shc('pdp down %d' % CID)
    time.sleep(1.5)
    shc('pdp ims %d' % CID)
    shc('pdp up %d' % CID)
    for _ in range(20):
        time.sleep(0.5)
        m = re.match(r'ip (\S+)', shc('pdp info %d' % CID))
        if m:
            break
    else:
        raise OSError('no IMS connection: ' + shc('pdp info %d' % CID))
    servers = [x for x in shc('pdp pcscf %d' % CID).split() if x != 'none']
    if not servers:
        raise OSError('the network gave no call server')
    with open('/proc/sys/net/ipv4/conf/%s/rp_filter' % DEV, 'w') as f:
        f.write('2')
    table = ['table', TABLE] if TABLE else []
    if TABLE:
        rule = ['oif', DEV, 'lookup', TABLE, 'pref', '9000']
        subprocess.run(['ip', 'rule', 'del'] + rule, capture_output=True)
        subprocess.run(['ip', 'rule', 'add'] + rule)
    for x in servers:
        subprocess.run(['ip', 'route', 'replace', x + '/32', 'dev', DEV, 'src', m[1]] + table)
    return m[1], servers


# ------------------------------------------------------------ SIP messages
class Msg:
    def __init__(self, raw):
        head, _, self.body = raw.partition(b'\r\n\r\n')
        lines = re.sub(r'\r\n[ \t]+', ' ', head.decode('utf-8', 'replace')).split('\r\n')
        self.first = lines[0]
        self.h = []
        for x in lines[1:]:
            k, _, v = x.partition(':')
            k = k.strip().lower()
            self.h.append(({'v': 'via', 'f': 'from', 't': 'to', 'i': 'call-id', 'm': 'contact',
                            'l': 'content-length', 'c': 'content-type', 'k': 'supported'}.get(k, k), v.strip()))
        p = self.first.split(' ', 2)
        self.code = int(p[1]) if p[0].startswith('SIP/') else 0
        self.method = '' if self.code else p[0]

    def get(self, k, default=''):
        return next((v for n, v in self.h if n == k), default)

    def all(self, k):
        return [v for n, v in self.h if n == k]


def sip_split(buf):
    """the first complete message in a TCP stream, and the rest"""
    buf = buf.lstrip(b'\r\n')
    i = buf.find(b'\r\n\r\n')
    if i < 0:
        return None, buf
    m = re.search(rb'\r\n(?:content-length|l)[ \t]*:[ \t]*(\d+)', buf[:i], re.I)
    n = i + 4 + (int(m[1]) if m else 0)
    return (buf[:n], buf[n:]) if len(buf) >= n else (None, buf)


def params(v):
    """name=value pairs of a header, quoted or not"""
    return {k.lower(): (q or p).strip() for k, q, p in
            re.findall(r'([\w-]+)\s*=\s*(?:"([^"]*)"|([^;,"]*))', v)}


# ------------------------------------------------------------ IPsec
class Ipsec:
    """the four one-way links of 3GPP TS 33.203 7.1: each side has a client port
    (it sends requests from there) and a server port (it takes them there)"""

    def __init__(self, ue, server):
        self.ue, self.srv, self.sas = ue, server, []
        self.spi_c, self.spi_s = random.sample(range(0x10000, 0x7fffffff), 2)
        self.port_c, self.port_s = random.sample(range(20000, 30000), 2)

    def offer(self):
        return ', '.join('ipsec-3gpp; alg=%s; prot=esp; mod=trans; ealg=null; spi-c=%d; spi-s=%d; port-c=%d; port-s=%d'
                         % (a, self.spi_c, self.spi_s, self.port_c, self.port_s)
                         for a in ('hmac-sha-1-96', 'hmac-md5-96'))

    def up(self, sec, ik):
        p = params(sec)
        if p.get('ealg', 'null') != 'null' or p.get('alg') not in ('hmac-sha-1-96', 'hmac-md5-96'):
            raise OSError('the network wants an unknown protection: ' + sec)
        self.r_c, self.r_s = int(p['port-c']), int(p['port-s'])
        # a SHA-1 key is IK and 32 zero bits
        alg = ('hmac(sha1)', '0x' + ik + '0' * 8) if p['alg'] == 'hmac-sha-1-96' else ('hmac(md5)', '0x' + ik)
        ue, srv = self.ue, self.srv
        for src, sp, dst, dp, spi, way in (
                (ue, self.port_c, srv, self.r_s, int(p['spi-s']), 'out'),
                (ue, self.port_s, srv, self.r_c, int(p['spi-c']), 'out'),
                (srv, self.r_c, ue, self.port_s, self.spi_s, 'in'),
                (srv, self.r_s, ue, self.port_c, self.spi_c, 'in')):
            # one id per link, or a policy could pick another link's keys
            rid = str(REQID + len(self.sas))
            self.sas.append((src, dst, spi))
            self.xfrm('state', 'add', 'src', src, 'dst', dst, 'proto', 'esp', 'spi', str(spi), 'reqid', rid,
                      'mode', 'transport', 'auth-trunc', alg[0], alg[1], '96', 'enc', 'ecb(cipher_null)', '')
            for proto in ('6', '17'):       # TCP and UDP: Android's ip knows no names
                self.xfrm('policy', 'add', 'src', src, 'dst', dst, 'proto', proto, 'sport', str(sp),
                          'dport', str(dp), 'dir', way, 'tmpl', 'src', src, 'dst', dst, 'proto', 'esp',
                          'reqid', rid, 'mode', 'transport')

    @staticmethod
    def xfrm(*a):
        p = subprocess.run(('ip', 'xfrm') + a, capture_output=True, text=True)
        if p.returncode:
            # not the whole command: it has the key
            raise OSError('ip xfrm %s %s: %s' % (a[0], a[1], p.stderr.strip()))

    def down(self):
        for src, dst, spi in self.sas:
            subprocess.run(['ip', 'xfrm', 'state', 'delete', 'src', src, 'dst', dst, 'proto', 'esp',
                            'spi', str(spi)], capture_output=True)
        subprocess.run(['ip', 'xfrm', 'policy', 'deleteall', 'src', self.ue], capture_output=True)
        subprocess.run(['ip', 'xfrm', 'policy', 'deleteall', 'dst', self.ue], capture_output=True)
        self.sas = []


# ------------------------------------------------------------ registration
class Ims:
    def __init__(self):
        self.imsi, imei, mnc = identity()
        self.dom = 'ims.mnc%s.mcc%s.3gppnetwork.org' % (self.imsi[3:3 + mnc - 3].zfill(3), self.imsi[:3])
        secret[self.imsi] = '<imsi>'
        secret[imei[8:14]] = '<serial>'
        self.instance = '<urn:gsma:imei:%s-%s-0>' % (imei[:8], imei[8:14])
        self.ip, self.servers = pdn_up()
        self.net = self.imsi[:mnc]
        self.user = str(uuid.uuid4())
        self.call_id, self.tag, self.cseq = str(uuid.uuid4()), secrets.token_hex(6), 0
        self.sec = self.sock = None
        self.buf = b''
        self.registered = False
        self.route, self.uris, self.refresh = [], [], 0
        self.auth = self.call = self.last = None
        self.cause = 0
        log('IMS connection: %s on %s, call servers %s' % (self.ip, DEV, ' '.join(self.servers)))

    def me(self):
        return next((u for u in self.uris if u.startswith('tel:')), self.uris[0] if self.uris else
                    'sip:%s@%s' % (self.imsi, self.dom))

    def access(self):
        c = shc('cell').split()
        tac, eci = (int(c[1], 16), int(c[2], 16)) if c[:1] == ['lte'] else (0, 0)
        return '3GPP-E-UTRAN-FDD; utran-cell-id-3gpp=%s%04x%07x' % (self.net, tac, eci)

    def connect(self, server, port, own):
        s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        s.setsockopt(socket.SOL_SOCKET, SO_BINDTODEVICE, DEV.encode())
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.settimeout(10)
        s.bind((self.ip, own))
        s.connect((server, port))
        self.sock, self.buf = s, b''

    def register(self, expires, port, verify=None):
        self.cseq += 1
        uri = 'sip:' + self.dom
        me = '<sip:%s@%s>' % (self.imsi, self.dom)
        h = ['REGISTER %s SIP/2.0' % uri,
             'Via: SIP/2.0/TCP %s:%d;branch=z9hG4bK%s;rport' % (self.ip, port, secrets.token_hex(8)),
             'Max-Forwards: 70',
             'From: %s;tag=%s' % (me, self.tag),
             'To: ' + me,
             'Call-ID: ' + self.call_id,
             'CSeq: %d REGISTER' % self.cseq,
             'Contact: <sip:%s@%s:%d>;+sip.instance="%s";'
             '+g.3gpp.icsi-ref="urn%%3Aurn-7%%3A3gpp-service.ims.icsi.mmtel";audio;expires=%d'
             % (self.user, self.ip, port, self.instance, expires),
             'Expires: %d' % expires,
             'Authorization: ' + self.authorization('REGISTER', uri),
             'Security-Client: ' + self.sec.offer(),
             'Require: sec-agree',
             'Proxy-Require: sec-agree',
             'Supported: path, sec-agree',
             'Allow: INVITE, ACK, CANCEL, BYE, OPTIONS, PRACK, UPDATE, NOTIFY',
             'P-Access-Network-Info: ' + self.access(),
             'User-Agent: dream2lte-imsd']
        if verify:
            h.append('Security-Verify: ' + verify)
        self.sock.sendall(('\r\n'.join(h) + '\r\nContent-Length: 0\r\n\r\n').encode())
        return self.answer()

    def answer(self, timeout=15):
        """the final response to the request just sent"""
        self.sock.settimeout(timeout)
        while True:
            raw, self.buf = sip_split(self.buf)
            if raw:
                m = Msg(raw)
                if m.code >= 200 and m.get('cseq').split()[0] == str(self.cseq):
                    return m
                log('SIP <-', m.first)
                continue
            d = self.sock.recv(65536)
            if not d:
                raise ConnectionError('the call server closed the connection')
            self.buf += d

    def authorization(self, method, uri):
        who = 'Digest username="%s@%s", realm="%s", uri="%s"' % (self.imsi, self.dom, self.dom, uri)
        if not self.auth:
            return who + ', nonce="", response=""'
        a = self.auth
        a['nc'] += 1
        md5 = lambda x: hashlib.md5(x).hexdigest()
        ha1 = md5(('%s@%s:%s:' % (self.imsi, self.dom, a['realm'])).encode() + a['res'])
        ha2 = md5(('%s:%s' % (method, uri)).encode())
        out = who.replace('realm="%s"' % self.dom, 'realm="%s"' % a['realm']) + ', nonce="%s", algorithm=AKAv1-MD5' % a['nonce']
        if a['opaque']:
            out += ', opaque="%s"' % a['opaque']
        if a.get('auts'):
            out += ', auts="%s"' % a['auts']
        if a['qop']:
            nc, cn = '%08x' % a['nc'], secrets.token_hex(8)
            return out + ', qop=auth, nc=%s, cnonce="%s", response="%s"' % (
                nc, cn, md5(('%s:%s:%s:%s:auth:%s' % (ha1, a['nonce'], nc, cn, ha2)).encode()))
        return out + ', response="%s"' % md5(('%s:%s:%s' % (ha1, a['nonce'], ha2)).encode())

    def login(self, server):
        self.server, self.auth = server, None
        self.sec = Ipsec(self.ip, server)
        for again in (False, True):
            self.connect(server, 5060, 0)
            m = self.register(EXPIRES, self.sock.getsockname()[1])
            self.sock.close()
            if m.code != 401:
                raise ConnectionError('expected a challenge: ' + m.first)
            c = params(m.get('www-authenticate'))
            ch = base64.b64decode(c['nonce'])
            r = shc('aka %s %s' % (ch[:16].hex(), ch[16:32].hex())).split()
            log('challenge from %s, the SIM says: %s' % (server, r[0] if r[0] in ('ok', 'sync') else ' '.join(r)))
            self.auth = {'realm': c.get('realm', self.dom), 'nonce': c['nonce'], 'opaque': c.get('opaque', ''),
                         'qop': 'auth' in c.get('qop', ''), 'res': b'', 'nc': 0}
            if r[0] == 'ok':
                self.auth['res'] = bytes.fromhex(r[1])
                break
            # the network's counter is behind the SIM's: it gets the SIM's and sends a new
            # challenge (RFC 3310 3.4, the answer to the old one is computed without a password)
            if r[0] != 'sync' or again:
                raise ConnectionError('no login without the SIM')
            self.auth['auts'] = base64.b64encode(bytes.fromhex(r[1])).decode()
        verify = m.get('security-server')
        self.sec.up(verify, r[3])
        self.connect(server, self.sec.r_s, self.sec.port_c)
        m = self.register(EXPIRES, self.sec.port_s, verify)
        if m.code != 200:
            raise ConnectionError('the network refused the login: %s %s' % (m.first, m.get('reason') or m.get('warning')))
        self.verify, self.registered = verify, True
        self.route, self.uris = m.all('service-route'), re.findall(r'<([^>]*)>', ', '.join(m.all('p-associated-uri')))
        for i, u in enumerate(self.uris):
            n = re.search(r'\+?\d{9,}', u)
            if n and n[0] not in secret:
                secret[n[0]] = '<number>'
        e = re.search(r'expires=(\d+)', m.get('contact')) or re.match(r'(\d+)', m.get('expires'))
        self.refresh = int(e[1]) if e else 3600
        log('REGISTERED for %d s; identities: %s' % (self.refresh, ' '.join(self.uris)))
        log('route:', ', '.join(self.route), '| allows:', m.get('allow') or '-')

    def logoff(self):
        if self.registered:
            try:
                m = self.register(0, self.sec.port_s, self.verify)
                log('logged off:', m.first)
            except OSError as e:
                log('log off failed:', e)
        self.registered = False
        if self.sock:
            self.sock.close()
        if self.sec:
            self.sec.down()


    def status(self):
        c = self.call if self.call and self.call.state != 'released' else None
        return 'registered %s call %s' % ('yes' if self.registered else 'no',
                                          '%s %s %s' % ('out' if c.out else 'in', c.state, c.number or '-') if c else 'none')

    def changed(self):
        for c in list(watchers):
            try:
                c.send(self.status().encode() + b'\n', socket.MSG_DONTWAIT | socket.MSG_NOSIGNAL)
            except OSError:
                watchers.discard(c)
                c.close()

    # -------------------------------------------------------- requests over the protected link
    def listen(self):
        """the server port: the network opens its own connection to it, or sends UDP"""
        self.tcp = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        for x in (self.tcp, self.udp):
            x.setsockopt(socket.SOL_SOCKET, SO_BINDTODEVICE, DEV.encode())
            x.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            x.bind((self.ip, self.sec.port_s))
        self.tcp.listen(4)
        # over UDP everything we send leaves from the client port (3GPP TS 33.203 7.1)
        self.udp_c = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.udp_c.setsockopt(socket.SOL_SOCKET, SO_BINDTODEVICE, DEV.encode())
        self.udp_c.bind((self.ip, self.sec.port_c))
        self.udp_back = False   # answer to where a request came from, too
        self.conns = {self.sock: self.buf}

    def contact(self):
        return ('Contact: <sip:%s@%s:%d>;+sip.instance="%s";+g.3gpp.icsi-ref="urn%%3Aurn-7%%3A3gpp-service.ims.icsi.mmtel";audio'
                % (self.user, self.ip, self.sec.port_s, self.instance))

    def via(self, branch=None):
        return 'Via: SIP/2.0/TCP %s:%d;branch=%s;rport' % (self.ip, self.sec.port_s, branch or 'z9hG4bK' + secrets.token_hex(8))

    def send(self, lines, body=b'', to=None):
        raw = ('\r\n'.join(lines) + '\r\nContent-Length: %d\r\n\r\n' % len(body)).encode() + body
        log('SIP ->', lines[0])
        if isinstance(to, tuple):
            self.udp_c.sendto(raw, (self.server, self.sec.r_s))
            if self.udp_back:
                self.udp.sendto(raw, to)
        else:
            (to or self.sock).sendall(raw)

    def respond(self, m, frm, code, text, tag='', extra=(), body=b''):
        h = ['SIP/2.0 %d %s' % (code, text)] + ['Via: ' + v for v in m.all('via')]
        h += ['Record-Route: ' + v for v in m.all('record-route')]
        to = m.get('to')
        h += ['From: ' + m.get('from'), 'To: ' + (to if ';tag=' in to or not tag else to + ';tag=' + tag),
              'Call-ID: ' + m.get('call-id'), 'CSeq: ' + m.get('cseq')]
        if m.method == 'INVITE':
            self.last = m.get('via'), h + list(extra), body
        self.send(h + list(extra), body, frm)

    def repeated(self, m, frm):
        """an INVITE again: our answer got lost. The same answer, both ways from now on"""
        if m.method != 'INVITE' or not self.last or self.last[0] != m.get('via'):
            return False
        if isinstance(frm, tuple):
            self.udp_back = True
        log('SIP: repeated')
        self.send(self.last[1], self.last[2], frm)
        return True


# ------------------------------------------------------------ voice: AMR over RTP
def lib(*names):
    for n in names:
        try:
            return ctypes.CDLL(n)
        except OSError:
            pass


class Codec:
    """AMR (8 kHz) or AMR-WB (16 kHz), one 20 ms frame at a time"""
    BITS = {8000: [95, 103, 118, 134, 148, 159, 204, 244, 39],
            16000: [132, 177, 253, 285, 317, 365, 397, 461, 477, 40]}

    def __init__(self, rate):
        self.rate, self.n = rate, rate // 50
        self.nb = lib('libopencore-amrnb.so.0', 'libims_amr.so')
        self.dec = self.nb if rate == 8000 else lib('libopencore-amrwb.so.0', 'libims_amr.so')
        self.enc = self.nb if rate == 8000 else lib('libims_amr.so', 'libvo-amrwbenc.so.0', os.path.join(HERE, 'libvo-amrwbenc.so.0'))
        if not self.dec or not self.enc:
            raise OSError('no codec for %d Hz' % rate)
        p = ctypes.c_void_p
        if rate == 8000:
            self.dec_init, self.decode_f = self.dec.Decoder_Interface_init, self.dec.Decoder_Interface_Decode
            self.enc_init, self.encode_f = self.enc.Encoder_Interface_init, self.enc.Encoder_Interface_Encode
            self.mode = 7           # 12.2 kbit/s
        else:
            self.dec_init, self.decode_f = self.dec.D_IF_init, self.dec.D_IF_decode
            self.enc_init, self.encode_f = self.enc.E_IF_init, self.enc.E_IF_encode
            self.mode = 2           # 12.65 kbit/s
        self.dec_init.restype = self.enc_init.restype = p
        self.decode_f.argtypes, self.decode_f.restype = [p, p, p, ctypes.c_int], None
        self.encode_f.argtypes = [p, ctypes.c_int, p, p, ctypes.c_int]
        self.d = self.dec_init()
        self.e = self.enc_init(0) if rate == 8000 else self.enc_init()
        self.pcm, self.out = (ctypes.c_short * self.n)(), ctypes.create_string_buffer(64)

    def encode(self, pcm):
        """an RTP payload, bandwidth-efficient (RFC 4867 4.3): CMR, F, FT, Q, speech bits"""
        ctypes.memmove(self.pcm, pcm, self.n * 2)
        n = self.encode_f(self.e, self.mode, self.pcm, self.out, 0)
        ft = self.out.raw[0] >> 3 & 15
        bits = self.BITS[self.rate][ft]
        v = int.from_bytes(self.out.raw[1:n], 'big') >> ((n - 1) * 8 - bits)
        v |= (15 << 6 | ft << 1 | 1) << bits
        total = 10 + bits
        size = (total + 7) // 8
        return (v << (size * 8 - total)).to_bytes(size, 'big')

    def decode(self, payload):
        """the frames of a payload as PCM"""
        left = len(payload) * 8 - 4
        v = int.from_bytes(payload, 'big') & ((1 << left) - 1)
        toc, more = [], True
        while more and left >= 6:
            left -= 6
            t = v >> left & 63
            more, f = t >> 5, (t >> 1 & 15, t & 1)
            toc.append(f)
        out = b''
        for ft, q in toc:
            bits = self.BITS[self.rate][ft] if ft < len(self.BITS[self.rate]) else 0
            if bits > left:
                break
            left -= bits
            x = v >> left & ((1 << bits) - 1)
            size = (bits + 7) // 8
            frame = bytes([ft << 3 | q << 2]) + (x << (size * 8 - bits)).to_bytes(size, 'big')
            if not bits:
                frame = b'\x7c'      # no data
            self.decode_f(self.d, frame, self.pcm, 0)
            out += bytes(self.pcm)
        return out


def level(pcm):
    x = array.array('h', pcm)
    return math.sqrt(sum(a * a for a in x) / len(x)) if x else 0


class Agc:
    """brings speech from the microphone to a normal level (the mics are quiet,
    Samsung's voice processing does this too), one frame at a time"""
    TARGET, LOW, HIGH = 5500, 1.0, 40.0     # RMS of speech (-15.5 dBFS), gain 0 to 32 dB
    KNEE = 14000                            # above it peaks are rounded off, not cut

    def __init__(self, rate):
        self.gain = self.now = MIC_GAIN
        self.noise, self.speech, self.n = 30.0, 0.0, 0
        self.raw = self.sent = 0.0          # for the log: speech before the filter, and as sent
        # high-pass at 150 Hz, 4th order: breath and handling are louder than the voice down there,
        # and no phone at the other end plays them
        w = math.tan(math.pi * 150 / rate)
        self.f = []         # two sections: factor, a1, a2, state
        for q in (1.8478, 0.7654):
            k = 1 / (1 + q * w + w * w)
            self.f.append([k, 2 * (w * w - 1) * k, (1 - q * w + w * w) * k, 0.0, 0.0])

    def frame(self, pcm, far=0):
        """far: level of what the other side says now; its echo is no speech"""
        x = array.array('h', pcm)
        y = x
        for f in self.f:
            b0, a1, a2, z1, z2 = f
            src, y = y, []
            for v in src:
                v *= b0
                o = v + z1
                z1 = z2 - 2 * v - a1 * o
                z2 = v - a2 * o
                y.append(o)
            f[3:] = z1, z2
        rms = math.sqrt(sum([v * v for v in y]) / max(1, len(y)))
        # the background: down at once, up by 1 dB a second
        self.noise = max(2.0, min(rms, self.noise * 1.0023))
        speech = rms > max(4 * self.noise, 25) and far < 300
        if speech:
            self.n += 1
            self.speech += (rms - self.speech) / min(self.n, 50)
            want = min(self.HIGH, max(self.LOW, self.TARGET / self.speech))
            # down in 0.1 s, up in 0.4 s
            self.gain += (want - self.gain) * (0.2 if want < self.gain else 0.05)
        peak = max(map(abs, y), default=0)
        g = min(self.gain, 50000 / peak) if peak else self.gain
        # from the last gain to this one within 2 ms, no steps
        n, old, knee, room = max(1, len(y) // 10), self.now, self.KNEE, 32000 - self.KNEE
        for i, v in enumerate(y):
            v *= g if i >= n else old + (g - old) * i / n
            if v > knee:
                v = knee + room * (1 - math.exp((knee - v) / room))
            elif v < -knee:
                v = -knee - room * (1 - math.exp((knee + v) / room))
            x[i] = int(v)
        self.now = g
        out = x.tobytes()
        if speech:
            self.raw += (level(pcm) - self.raw) / min(self.n, 500)
            self.sent += (level(out) - self.sent) / min(self.n, 500)
        return out


class Voice(threading.Thread):
    """the sound of a call: RTP to and from the network, PCM to and from the
    sound server. RECORD=<file>: also what the other side says, as raw PCM"""

    def __init__(self, ims):
        super().__init__(daemon=True)
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setsockopt(socket.SOL_SOCKET, SO_BINDTODEVICE, DEV.encode())
        while True:
            try:
                self.port = random.randrange(40000, 50000, 2)
                self.s.bind((ims.ip, self.port))
                break
            except OSError:
                pass
        self.peer = self.codec = self.pt = None
        self.stop, self.sent, self.got, self.lost = False, 0, 0, 0
        self.keys, self.key_pt, self.key = [], None, None
        self.talk = False       # nothing from the microphone before the call is answered

    @staticmethod
    def as_user(cmd):
        if AUDIO_USER:
            uid = pwd.getpwnam(AUDIO_USER).pw_uid
            cmd = ['runuser', '-u', AUDIO_USER, '--', 'env', 'XDG_RUNTIME_DIR=/run/user/%d' % uid] + cmd
        return cmd

    def microphone(self):
        """a real source: the default may be the monitor of the speaker, and the
        other side would hear itself"""
        if IMS_AUDIO:
            return 'Android'
        names = [x.split('\t')[1] for x in run(*self.as_user(['pactl', 'list', 'short', 'sources'])).splitlines()
                 if x.count('\t') > 1]
        return next((x for x in names if not x.endswith('.monitor')), None)

    def output(self, on):
        """the earpiece during a call, unless headphones are plugged in"""
        self.old = None if on else self.old
        if IMS_AUDIO:           # Android does this itself
            return
        get = lambda: re.search(r': values=(\d+)', run('amixer', '-c', CARD, 'cget', 'name=Output'))
        if on:
            m = get()
            self.old = m[1] if m and m[1] != '0' and CALL_OUTPUT else None
            if self.old:
                run('amixer', '-c', CARD, '-q', 'cset', 'name=Output', CALL_OUTPUT)
        elif self.old:
            m = get()
            if m and m[1] != '0':       # headphones came in meanwhile: leave them
                run('amixer', '-c', CARD, '-q', 'cset', 'name=Output', self.old)

    def sound(self, prog, device=None):
        if IMS_AUDIO:
            return subprocess.Popen([IMS_AUDIO, 'play' if prog == 'pacat' else 'rec', str(self.codec.rate)],
                                    stdin=subprocess.PIPE if prog == 'pacat' else subprocess.DEVNULL,
                                    stdout=subprocess.PIPE if prog == 'parec' else subprocess.DEVNULL, bufsize=0)
        cmd = [prog, '--raw', '--format=s16le', '--channels=1', '--rate=%d' % self.codec.rate, '--latency-msec=40',
               '--property=media.role=phone']
        if device:
            cmd.append('--device=' + device)
        return subprocess.Popen(self.as_user(cmd), stdin=subprocess.PIPE if prog == 'pacat' else subprocess.DEVNULL,
                                stdout=subprocess.PIPE if prog == 'parec' else subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL, bufsize=0)

    def key_frame(self, ts):
        """a key press as RTP events (RFC 4733): 160 ms, the end three times, 100 ms pause"""
        if not self.key:
            if not self.keys:
                return None
            self.key = [self.keys.pop(0), 0, ts]
        code, n, start = self.key
        self.key[1] += 1
        if n >= 15:
            self.key = None
        if n > 10:
            return b''          # the pause: nothing at all
        end = n >= 8
        return struct.pack('>BBHII', 0x80, self.key_pt | (0x80 if n == 0 else 0), 0, start, 0), \
            struct.pack('>BBH', code, (0x80 if end else 0) | 10, min(n + 1, 8) * self.codec.n)

    def begin(self, peer, pt, rate):
        if self.peer:
            self.peer = peer
            return
        self.codec, self.pt, self.peer = Codec(rate), pt, peer
        self.start()

    def run(self):
        mic_name = self.microphone()
        log('voice: microphone:', mic_name or 'none, sending silence')
        self.output(True)
        play, rec = self.sound('pacat'), self.sound('parec', mic_name) if mic_name else None
        os.set_blocking(play.stdin.fileno(), False)
        ears = [self.s]
        if rec:
            os.set_blocking(rec.stdout.fileno(), False)
            ears.append(rec.stdout)
        dump = open(RECORD, 'wb') if RECORD else None
        agc, far, far_t = Agc(self.codec.rate), 0, 0
        seq, ts, ssrc = secrets.randbelow(65536), secrets.randbelow(1 << 31), secrets.randbelow(1 << 32)
        size, mic, last, due = self.codec.n * 2, b'', None, time.monotonic()
        try:
            while not self.stop:
                r, _, _ = select.select(ears, [], [], max(0, due - time.monotonic()))
                if self.s in r:
                    d, a = self.s.recvfrom(2048)
                    if len(d) > 12 and d[0] >> 6 == 2 and d[1] & 127 == self.pt:
                        n = struct.unpack('>H', d[2:4])[0]
                        if last is not None and (n - last) & 0xffff < 0x8000:
                            self.lost += max(0, ((n - last) & 0xffff) - 1)
                        last = n
                        self.got += 1
                        pcm = self.codec.decode(d[12 + 4 * (d[0] & 15):])
                        # the echo comes later than the sound: hold the level for 0.3 s
                        v = level(pcm)
                        if v >= far or time.monotonic() > far_t:
                            far, far_t = v, time.monotonic() + 0.3
                        if dump:
                            dump.write(pcm)
                        try:
                            os.write(play.stdin.fileno(), pcm)
                        except (BlockingIOError, BrokenPipeError):
                            pass
                if rec and rec.stdout in r:
                    x = os.read(rec.stdout.fileno(), 65536)
                    if not x:
                        log('voice: the microphone stopped')
                        ears.remove(rec.stdout)
                    # not more than 100 ms behind
                    mic = (mic + x)[-5 * size:]
                if time.monotonic() >= due:
                    due += 0.02
                    frame, mic = (mic[:size], mic[size:]) if len(mic) >= size else (bytes(size), mic)
                    ev = self.key_frame(ts)
                    if ev is None:
                        pl = self.codec.encode(agc.frame(frame, far) if self.talk else bytes(size))
                        self.s.sendto(struct.pack('>BBHII', 0x80, self.pt | (0x80 if not self.sent else 0), seq, ts, ssrc) + pl, self.peer)
                    elif ev:
                        h, pl = ev
                        self.s.sendto(h[:2] + struct.pack('>H', seq) + h[4:8] + struct.pack('>I', ssrc) + pl, self.peer)
                    else:
                        seq = (seq - 1) & 0xffff        # not sent, no gap
                    seq, ts, self.sent = (seq + 1) & 0xffff, (ts + self.codec.n) & 0xffffffff, self.sent + 1
        except Exception as e:
            log('voice:', repr(e))
        finally:
            for x in (play, rec):
                if x:
                    x.terminate()
            self.output(False)
            log('voice: microphone: speech %.0f, without the rumble %.0f, background %.0f, gain %.0f dB, sent at %.0f'
                % (agc.raw, agc.speech, agc.noise, 20 * math.log10(agc.gain), agc.sent))
            if dump:
                dump.close()

    def close(self):
        self.stop = True
        if self.is_alive():
            self.join(1)
        self.s.close()
        log('voice: %d packets sent, %d received, %d lost' % (self.sent, self.got, self.lost))


def sdp_codecs():
    wb = lib('libims_amr.so') or (lib('libvo-amrwbenc.so.0', os.path.join(HERE, 'libvo-amrwbenc.so.0')) and
                                  lib('libopencore-amrwb.so.0'))
    return ([(104, 'AMR-WB', 16000)] if wb else []) + [(102, 'AMR', 8000)]


class Call:
    """one voice call; state: dialing, alerting, incoming, connected, released"""

    def __init__(self, ims, number='', invite=None, frm=None):
        self.ims, self.number, self.invite, self.frm = ims, number, invite, frm
        self.out = not invite
        self.voice, self.state = Voice(ims), 'dialing' if self.out else 'incoming'
        self.tag, self.cseq, self.cid = secrets.token_hex(6), 1, str(uuid.uuid4())
        self.rtag, self.target, self.route, self.answered = '', '', [], False
        self.sid = secrets.randbelow(1 << 31)
        self.branch, self.rel, self.ok, self.events = None, set(), None, {}
        if self.out:
            self.dial()
        else:
            self.incoming()

    def sdp(self, codecs=None):
        c = codecs or sdp_codecs()
        ip, t = self.ims.ip, []
        clocks = []
        for pt, name, rate in c:
            t += ['a=rtpmap:%d %s/%d/1' % (pt, name, rate), 'a=fmtp:%d mode-change-capability=2;max-red=0' % pt]
        # key presses, one for each clock rate; an answer keeps the caller's numbers
        for pt, _, rate in c:
            k = pt - 3 if not codecs else self.events.get(rate)
            if k is not None:
                clocks.append(k)
                t += ['a=rtpmap:%d telephone-event/%d' % (k, rate), 'a=fmtp:%d 0-15' % k]
        self.sid += 1
        return '\r\n'.join(['v=0', 'o=- %d %d IN IP4 %s' % (self.sid, self.sid, ip), 's=-', 'c=IN IP4 ' + ip, 't=0 0',
                            'm=audio %d RTP/AVP %s' % (self.voice.port, ' '.join(str(x) for x in [y[0] for y in c] + clocks)),
                            'b=AS:41', 'b=RS:0', 'b=RR:2000'] + t + ['a=ptime:20', 'a=maxptime:240', 'a=sendrecv', '']).encode()

    def media(self, body):
        """the other side's address and the codec it chose; None without one we have"""
        t = body.decode(errors='replace').replace('\r', '')
        m = re.search(r'^m=audio (\d+) \S+ (.*)$', t, re.M)
        if not m:
            return None
        part = t[m.start():]
        ip = re.search(r'^c=IN IP4 (\S+)', part, re.M) or re.search(r'^c=IN IP4 (\S+)', t, re.M)
        maps = {int(a): (b.upper(), int(c)) for a, b, c in re.findall(r'^a=rtpmap:(\d+) ([\w-]+)/(\d+)', part, re.M)}
        fmtp = dict(re.findall(r'^a=fmtp:(\d+) (.*)$', part, re.M))
        ours = {(n, r) for _, n, r in sdp_codecs()}
        self.events = {r: p for p, (n, r) in maps.items() if n == 'TELEPHONE-EVENT'}
        for x in m[2].split():
            pt = int(x)
            if maps.get(pt) in ours and 'octet-align=1' not in fmtp.get(x, ''):
                return (ip[1], int(m[1])), pt, maps[pt][1], maps[pt][0]

    def start_media(self, body):
        x = self.media(body)
        if x and x[0][1] and x[0][0] != '0.0.0.0':
            if not self.voice.peer:
                log('voice: %s at %d Hz with %s:%d' % (x[3], x[2], *x[0]))
            self.voice.key_pt = self.events.get(x[2])
            self.voice.begin(x[0], x[1], x[2])
        return x

    def request(self, method, extra=(), body=b'', cseq=None, branch=None):
        i = self.ims
        me = '<%s>' % i.me()
        other = self.remote
        if cseq is None:
            self.cseq += 1
            cseq = self.cseq
        h = ['%s %s SIP/2.0' % (method, self.target), i.via(branch), 'Max-Forwards: 70'] + ['Route: ' + r for r in self.route]
        if self.out:
            h += ['From: %s;tag=%s' % (me, self.tag), 'To: %s%s' % (other, ';tag=' + self.rtag if self.rtag else '')]
        else:
            h += ['From: %s;tag=%s' % (self.local, self.tag), 'To: ' + self.remote]
        h += ['Call-ID: ' + self.cid, 'CSeq: %d %s' % (cseq, method), 'User-Agent: dream2lte-imsd']
        if method not in ('ACK', 'CANCEL'):
            h += ['Security-Verify: ' + i.verify, 'Require: sec-agree', 'Proxy-Require: sec-agree',
                  'P-Access-Network-Info: ' + i.access()]
        i.send(h + list(extra), body)

    # ---- calling
    def dial(self):
        i = self.ims
        n = re.sub(r'[^\d+*#]', '', self.number)
        ctx = '' if n.startswith('+') else ';phone-context=' + i.dom
        self.uri = 'sip:%s%s@%s;user=phone' % (n.replace('#', '%23'), ctx, i.dom)
        self.remote, self.target = '<%s>' % self.uri, self.uri
        self.route = ['<sip:%s:%d;lr>' % (i.server, i.sec.r_s)] + i.route
        self.branch = 'z9hG4bK' + secrets.token_hex(8)
        self.request('INVITE', [i.contact(), 'P-Preferred-Identity: <%s>' % i.me(),
                                'P-Preferred-Service: urn:urn-7:3gpp-service.ims.icsi.mmtel',
                                'Accept-Contact: *;+g.3gpp.icsi-ref="urn%3Aurn-7%3A3gpp-service.ims.icsi.mmtel"',
                                'P-Early-Media: supported', 'Supported: 100rel, timer', 'Session-Expires: 1800',
                                'Allow: ' + ALLOW, 'Accept: application/sdp', 'Content-Type: application/sdp'],
                     self.sdp(), 1, self.branch)
        self.cseq = 1

    def dialog(self, m):
        t = re.search(r';tag=([^;>\s]+)', m.get('to').split('>')[-1])
        self.rtag = t[1] if t else self.rtag
        c = re.search(r'<([^>]*)>', m.get('contact'))
        if c:
            self.target = c[1]
        rr = [x.strip() for v in m.all('record-route') for x in re.split(r',\s*(?=<)', v)]
        if rr:
            self.route = rr[::-1]

    def response(self, m):
        method = m.get('cseq').split()[1]
        if method != 'INVITE' or self.state == 'released':
            return
        if m.code < 200:
            if m.code > 100:
                self.dialog(m)
                if m.body:
                    self.start_media(m.body)
                # a reliable provisional answer wants a PRACK (RFC 3262)
                rs = m.get('rseq')
                if '100rel' in m.get('require') and rs and rs not in self.rel:
                    self.rel.add(rs)
                    self.request('PRACK', ['RAck: %s %s' % (rs, m.get('cseq'))])
                if m.code == 180:
                    self.set('alerting')
            return
        if m.code < 300:
            self.dialog(m)
            self.request('ACK', cseq=int(m.get('cseq').split()[0]))
            if m.body:
                self.start_media(m.body)
            self.voice.talk = self.answered = True
            self.set('connected')
            return
        # refused: the ACK belongs to the INVITE itself
        t = re.search(r';tag=([^;>\s]+)', m.get('to').split('>')[-1])
        self.rtag, self.target = t[1] if t else '', self.uri
        self.route = self.route if not self.answered else []
        self.request('ACK', cseq=1, branch=self.branch)
        self.ims.cause = m.code
        self.end('%d %s %s' % (m.code, m.first.split(' ', 2)[2], m.get('reason') or m.get('warning')))

    # ---- being called
    def incoming(self):
        m, i = self.invite, self.ims
        self.cid, self.remote, self.local = m.get('call-id'), m.get('from'), m.get('to')
        n = re.search(r'(?:sip|tel):(\+?\d+)', m.get('p-asserted-identity') or m.get('from'))
        self.number = n[1] if n else ''
        if len(self.number) >= 9:
            secret.setdefault(self.number, '<caller>')
        c = re.search(r'<([^>]*)>', m.get('contact'))
        self.target = c[1] if c else ''
        self.route = [x.strip() for v in m.all('record-route') for x in re.split(r',\s*(?=<)', v)]
        i.respond(m, self.frm, 100, 'Trying')
        self.offer = self.media(m.body) if m.body else ()
        if self.offer is None:
            i.respond(m, self.frm, 488, 'Not Acceptable Here', self.tag)
            return self.end('no codec in common')
        rel = '100rel' in m.get('require')
        extra = [i.contact(), 'Allow: ' + ALLOW]
        if rel:
            extra += ['Require: 100rel', 'RSeq: 1']
        i.respond(m, self.frm, 180, 'Ringing', self.tag, extra)

    def answer(self):
        if self.state != 'incoming':
            return 'error not ringing'
        body = self.sdp([(self.offer[1], self.offer[3], self.offer[2])] if self.offer else None)
        self.ims.respond(self.invite, self.frm, 200, 'OK', self.tag,
                         [self.ims.contact(), 'Allow: ' + ALLOW, 'Content-Type: application/sdp'], body)
        self.answered = True
        # sent again until the other side confirms it (RFC 3261 13.3.1.4)
        self.ok = self.ims.last
        self.ok_wait, self.ok_next, self.ok_end = 0.5, time.monotonic() + 0.5, time.monotonic() + 32
        if self.offer:
            self.start_media(self.invite.body)
        self.voice.talk = True
        self.set('connected')
        return 'ok'

    def tick(self):
        if not self.ok or self.state != 'connected' or time.monotonic() < self.ok_next:
            return
        if time.monotonic() > self.ok_end:
            self.ok = None
            self.request('BYE')
            return self.end('the other side never confirmed our answer')
        self.ims.send(self.ok[1], self.ok[2], self.frm)
        self.ok_wait = min(self.ok_wait * 2, 4)
        self.ok_next = time.monotonic() + self.ok_wait

    # ---- both
    def incoming_request(self, m, frm):
        i = self.ims
        if m.method == 'ACK':
            self.ok = None
            if m.body and not self.voice.peer:
                self.start_media(m.body)
        elif m.method == 'BYE':
            i.respond(m, frm, 200, 'OK')
            self.end('hung up by the other side ' + m.get('reason'))
        elif m.method == 'CANCEL':
            i.respond(m, frm, 200, 'OK', self.tag)
            if self.state == 'incoming':
                i.respond(self.invite, self.frm, 487, 'Request Terminated', self.tag)
                self.end('the caller gave up ' + m.get('reason'))
        elif m.method in ('INVITE', 'UPDATE'):
            extra = [i.contact(), 'Allow: ' + ALLOW]
            if m.get('session-expires'):
                extra += ['Session-Expires: ' + m.get('session-expires'), 'Require: timer']
            x = self.start_media(m.body) if m.body else None
            if m.body:
                extra.append('Content-Type: application/sdp')
            i.respond(m, frm, 200, 'OK', self.tag, extra, self.sdp([(x[1], x[3], x[2])] if x else None) if m.body else b'')
        else:                   # PRACK, INFO, NOTIFY
            i.respond(m, frm, 200, 'OK', self.tag)

    def hangup(self):
        if self.state in ('dialing', 'alerting'):
            keep = self.rtag, self.target, self.route
            self.rtag, self.target = '', self.uri
            self.route = ['<sip:%s:%d;lr>' % (self.ims.server, self.ims.sec.r_s)] + self.ims.route
            self.request('CANCEL', cseq=1, branch=self.branch)
            self.rtag, self.target, self.route = keep
            return                  # the 487 ends it
        if self.state == 'incoming':
            self.ims.respond(self.invite, self.frm, 486, 'Busy Here', self.tag)
        elif self.state == 'connected':
            self.request('BYE')
        self.end('hung up here')

    def set(self, state):
        if state != self.state:
            self.state = state
            log('call:', state)
            self.ims.changed()

    def end(self, why):
        if self.state != 'released':
            self.set('released')
            log('call ended:', why.strip())
            self.voice.close()


# ------------------------------------------------------------ main loop
watchers = set()        # connections of "watch"


def command(ims, line):
    w = line.split()
    c = ims.call if ims.call and ims.call.state != 'released' else None
    if w == ['status']:
        return ims.status()
    if w == ['cause']:
        return str(ims.cause)
    if w[:1] == ['dtmf'] and len(w) == 2 and re.fullmatch(r'[\d*#A-Da-d]+', w[1]):
        if not c or c.state != 'connected' or c.voice.key_pt is None:
            return 'error no call that takes key presses'
        c.voice.keys += ['0123456789*#ABCD'.index(k) for k in w[1].upper()]
        return 'ok'
    if w[:1] == ['dial'] and len(w) == 2 and re.fullmatch(r'\+?[\d*#]+', w[1]):
        if c:
            return 'error busy'
        if w[1] in EMERGENCY:
            return 'error no emergency calls here: use the modem ("shc dial")'
        ims.cause = 0
        ims.call = Call(ims, w[1])
        ims.changed()
        return 'ok'
    if w == ['answer']:
        return c.answer() if c else 'error no call'
    if w == ['hangup']:
        if c:
            c.hangup()
        return 'ok' if c else 'error no call'
    return 'error unknown command'


def request_in(ims, m, frm):
    log('SIP <-', m.first, '(UDP from port %d)' % frm[1] if isinstance(frm, tuple) else '(TCP)')
    if m.method == 'INVITE':
        log('  answer to', ', '.join(re.sub(r';branch=[^;,]*', '', x) for x in m.all('via')[:1]),
            '| requires', m.get('require') or '-', '| supports', m.get('supported') or '-')
    if ims.repeated(m, frm):
        return
    c = ims.call
    if m.code:
        if c and m.get('call-id') == c.cid:
            c.response(m)
    elif c and c.state != 'released' and m.get('call-id') == c.cid:
        c.incoming_request(m, frm)
    elif m.method == 'INVITE':
        if c and c.state != 'released':
            ims.respond(m, frm, 486, 'Busy Here', secrets.token_hex(6))
        else:
            ims.cause = 0
            ims.call = Call(ims, invite=m, frm=frm)
            ims.changed()
    elif m.method in ('OPTIONS', 'NOTIFY'):
        ims.respond(m, frm, 200, 'OK', secrets.token_hex(6), ['Allow: ' + ALLOW])
    elif m.method != 'ACK':
        ims.respond(m, frm, 481, 'Call Does Not Exist', secrets.token_hex(6))


def serve(ims, end):
    """until the link is lost, the time is up or the registration is old"""
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        os.unlink(IMS_SOCK)
    except FileNotFoundError:
        pass
    srv.bind(IMS_SOCK)
    os.chmod(IMS_SOCK, 0o600)
    srv.listen(4)
    renew, old, held = alarm(ims.refresh / 2), False, 0
    while (not end or time.monotonic() < end) and (not old or ims.call and ims.call.state != 'released'):
        if ims.call:
            ims.call.tick()
            if ims.call.state != 'released' and time.monotonic() - held > 5:
                wake(15)
                held = time.monotonic()
        for f in select.select([srv, ims.tcp, ims.udp] + list(ims.conns) + ([] if old else [renew]), [], [], 0.25)[0]:
            if f == renew:
                wake(60)
                os.close(renew)
                old = True
            elif f == srv:
                c, _ = srv.accept()
                c.settimeout(2)
                try:
                    line = c.recv(4096).decode(errors='replace').strip()
                    if line == 'watch':
                        watchers.add(c)
                        ims.changed()
                        continue
                    c.sendall((command(ims, line) + '\n').encode())
                except OSError as e:
                    log('command:', e)
                c.close()
            elif f == ims.tcp:
                c, a = f.accept()
                if a[0] != ims.server:
                    c.close()
                else:
                    ims.conns[c] = b''
            elif f == ims.udp:
                wake(15)
                d, a = f.recvfrom(65536)
                if a[0] == ims.server and d.strip():
                    request_in(ims, Msg(d), a)
            else:
                wake(15)
                try:
                    d = f.recv(65536)
                except OSError:
                    d = b''
                if not d:
                    del ims.conns[f]
                    f.close()
                    if f == ims.sock:
                        log('the call server closed the connection')
                        return
                    continue
                b = ims.conns[f] + d
                while True:
                    raw, b = sip_split(b)
                    if not raw:
                        break
                    request_in(ims, Msg(raw), f)
                ims.conns[f] = b


def session(end):
    """one registration, until it is old, lost or no longer wanted"""
    ims = Ims()
    try:
        for x in ims.servers:
            try:
                ims.login(x)
                break
            except OSError as e:
                log('%s: %s' % (x, e))
                ims.logoff()
        else:
            raise OSError('not registered with any call server')
        ims.listen()
        serve(ims, end)
    finally:
        if ims.call and ims.call.state != 'released':
            ims.call.hangup()
        ims.logoff()
        # a client that comes back finds the next registration
        for c in list(watchers):
            c.close()
        watchers.clear()
        try:
            shc('pdp down %d' % CID)
        except OSError:
            pass


def wait_for_lte():
    """no attempts, and no longer and longer pauses, while there is no network to register on"""
    while True:
        try:
            r = shc('reg').split()
            if len(r) == 6 and r[1] in ('2', '6') and r[2] == 'lte':
                wake(60)
                return
        except OSError:         # shannond isn't there yet
            pass
        time.sleep(3)


def main():
    end = time.monotonic() + float(sys.argv[1]) if len(sys.argv) > 1 else None
    signal.signal(signal.SIGTERM, lambda *a: sys.exit(0))
    wait = 5
    while not end or time.monotonic() < end:
        if not end:
            wait_for_lte()
        t = time.monotonic()
        try:
            session(end)
        except OSError as e:
            log('no registration:', e)
        except KeyboardInterrupt:
            break
        # lost at once: the network or the modem isn't ready
        wait = 5 if time.monotonic() - t > 120 else min(wait * 2, 300)
        if not end:
            fd = alarm(wait)
            os.read(fd, 8)
            os.close(fd)


if __name__ == '__main__':
    main()
