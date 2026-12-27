#!/usr/bin/env python3
"""The part of the online service that hands out pair keys, as small as it can be: rooms in memory over plain HTTP on 127.0.0.1, for online_pair_test.cpp and as the
worked example of the pair-key specification.  usage: pair_service_fake.py PORT [MODE]
MODE: pair (as specified) | roomkey (an older service: only session.key) | shared (one key for every pair) | short (a 16 byte key)
Who is asking is the bearer token.  POST /v1/rooms/CODE/kick {"slot": n} is the host's; a kicked token cannot come back."""
import base64, http.server, json, os, sys, threading

PORT, MODE = int(sys.argv[1]), sys.argv[2] if len(sys.argv) > 2 else 'pair'
ROOMS, LOCK = {}, threading.Lock()
b64 = lambda b: base64.b64encode(b).decode()

class Room:
    def __init__(s, code):
        s.code, s.version, s.members, s.pairs, s.banned, s.host = code, 0, {}, {}, set(), 0
        s.shared = os.urandom(32)
    def enter(s, token):
        for sl, m in s.members.items():
            if m['token'] == token: return sl
        sl = next((i for i in range(4) if i not in s.members), None)
        if sl is None: return None
        s.version += 1
        s.members[sl] = dict(token=token, vip='10.64.0.%d' % (sl + 1), endpoint=None)      # one address per slot, as rooms.js slotVip
        for o in s.members:                                                                                 # new keys with everybody who is there
            if o != sl:
                key = s.shared if MODE == 'shared' else os.urandom(16 if MODE == 'short' else 32)
                s.pairs[frozenset((sl, o))] = dict(key=b64(key), cookie=int.from_bytes(os.urandom(4), 'big'), epoch=int.from_bytes(os.urandom(4), 'big') | 1)
        return sl
    def leave(s, sl):
        del s.members[sl]; s.version += 1
        s.pairs = {p: v for p, v in s.pairs.items() if sl not in p}                                         # and they are gone with either of the two
        if sl == s.host and s.members: s.host = min(s.members)
    def view(s, sl):
        peers = []
        for o, m in s.members.items():
            if o == sl: continue
            e = dict(slot=o, name='P%d' % o, vip=m['vip'], link='ok', endpoint=m['endpoint'])
            if MODE != 'roomkey': e['pair'] = s.pairs[frozenset((sl, o))]
            peers.append(e)
        v = dict(code=s.code, state='open', slot=sl, version=s.version, hostSlot=s.host, you=dict(name='P%d' % sl, vip=s.members[sl]['vip']), peers=peers)
        if MODE == 'roomkey': v['session'] = dict(key=b64(s.shared), cookie=7)
        return v

class H(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(s, *a): pass
    def out(s, status, o):
        b = json.dumps(o).encode(); s.send_response(status); s.send_header('Content-Length', str(len(b))); s.send_header('Content-Type', 'application/json'); s.end_headers(); s.wfile.write(b)
    def err(s, status, code): s.out(status, dict(error=dict(code=code, message=code)))
    def handle_one(s, method):
        n = int(s.headers.get('Content-Length') or 0); body = json.loads(s.rfile.read(n) or b'{}') if n else {}
        token = (s.headers.get('Authorization') or '')[7:]; path = s.path.split('?')[0].strip('/').split('/')
        with LOCK:
            if path[:2] == ['v1', 'info']: return s.out(200, dict(app=dict(latest='1.0.0'), kill=[], stun=[]))
            if path[:2] == ['v1', 'me']: return s.out(200, dict(relayOnly=False))
            if path[:2] != ['v1', 'rooms']: return s.err(404, 'not_found')
            if path[2:] == [] and method == 'POST': r = ROOMS['TESTAB'] = Room('TESTAB'); return s.out(200, r.view(r.enter(token)))
            r = ROOMS.get(body.get('code') if path[2] == 'join' else path[2])
            if not r: return s.err(404, 'room_not_found')
            if path[2] == 'join':
                if token in r.banned: return s.err(403, 'not_member')
                sl = r.enter(token)
                return s.err(409, 'room_full') if sl is None else s.out(200, r.view(sl))
            sl = next((i for i, m in r.members.items() if m['token'] == token), None)
            if sl is None: return s.err(403, 'not_member')
            what = path[3] if len(path) > 3 else ''
            if what == 'endpoint': r.members[sl]['endpoint'] = body; r.version += 1
            elif what == 'leave': r.leave(sl); return s.out(200, {})
            elif what == 'kick':
                if sl != r.host or body['slot'] not in r.members or body['slot'] == sl: return s.err(403, 'not_host')
                r.banned.add(r.members[body['slot']]['token']); r.leave(body['slot'])
            s.out(200, r.view(sl))
    def do_GET(s): s.handle_one('GET')
    def do_POST(s): s.handle_one('POST')
    def do_PUT(s): s.handle_one('PUT')

http.server.ThreadingHTTPServer(('127.0.0.1', PORT), H).serve_forever()
