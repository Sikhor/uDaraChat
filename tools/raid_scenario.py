"""Authenticated, loopback-only raid acceptance scenario for the group controller."""
import base64
import concurrent.futures
import hashlib
import hmac
import http.client
import json
import shutil
from pathlib import Path
import secrets
import socket
import ssl
import subprocess
import tempfile
import time

import websocket


def encoded(data):
    return base64.urlsafe_b64encode(data).rstrip(b'=')


def jwt(name, secret):
    now = int(time.time())
    claims = dict(characterName=name, iat=now, exp=now+120, iss='dara-game-server',
                  aud='dara-chat', sub='0', guildId='g1' if name in ('P0', 'P1') else 'g2')
    return sign(claims, secret)


def sign(claims, secret, algorithm='HS256', suffix=b''):
    payload = encoded(json.dumps(dict(alg=algorithm, typ='JWT')).encode()) + b'.' + encoded(json.dumps(claims).encode() + suffix)
    return (payload + b'.' + encoded(hmac.new(secret.encode(), payload, hashlib.sha256).digest())).decode()


class Player:
    def __init__(self, server, name, zone='East', legacy=False):
        self.name = name
        self.ws = websocket.create_connection(server.url, timeout=4, sslopt={'ca_certs': server.cert},
                                              http_no_proxy=['127.0.0.1'])
        self.ws.send(f'connect:name={name};zone={zone};group=fake;pass={jwt(name, server.secret)}')
        self.state = {}
        if not legacy:
            self.sync()

    def sync(self):
        self.ws.send('RosterSync:spoof::{"Version":2}')
        return self.snapshot()

    def send(self, kind, recipient='', **kwargs):
        body = dict(Version=2, Revision=self.state['Revision'])
        body.update(kwargs)
        self.ws.send(f'{kind}:spoof:{recipient}:' + json.dumps(body, separators=(',', ':')))

    def recv(self):
        raw = self.ws.recv()
        assert raw, self.name
        return raw

    def expect(self, prefix):
        while True:
            raw = self.recv()
            if raw.startswith(prefix):
                return raw[len(prefix):]
            assert raw.startswith('GroupInfo:GroupAdmin::'), (self.name, prefix, raw[:100])

    def snapshot(self, repeat=False):
        state = json.loads(self.expect('RosterInfo:GroupAdmin::'))
        assert state['Version'] == 2
        if repeat:
            assert state == self.state
        else:
            assert state['Revision'] > self.state.get('Revision', 0)
        self.state = state
        return state

    def invite(self, target, kind='RaidInvite'):
        self.send(kind, target.name)
        return json.loads(target.expect(f'{kind}:{self.name}:{target.name}:'))['InvitationId']

    def barrier(self):
        self.ws.send(f'Tell:x:{self.name}:barrier')
        self.expect(f'Tell:{self.name}:{self.name}:barrier')


def members(state):
    return {m['Name']: m for g in state['Groups'] for m in g['Members']}


class Scenario:
    def query(self, names, auth=True, status=200, raw=None):
        headers = {'Content-Type': 'application/json'}
        if auth:
            headers['Authorization'] = 'Bearer ' + (self.token if auth is True else auth)
        conn = http.client.HTTPSConnection('127.0.0.1', self.private, context=self.ctx, timeout=4)
        try:
            conn.request('POST', '/v2/rosters', raw if raw is not None else json.dumps({'Names': names}), headers)
            res = conn.getresponse()
            assert res.status == status and res.getheader('Cache-Control') == 'no-store', res.status
            if status == 200:
                return json.loads(res.read())
        finally:
            conn.close()

    def authenticate(self):
        now = int(time.time())
        claims = dict(iss='dara-server-auth', aud='dara-chat-roster', sub='zone-1234',
                      tokenType='game_server', roles=['roster_game_server'], iat=now, exp=now+300)
        self.token = sign(claims, self.roster_key)
        reused = sign(dict(claims, iat=now-270, exp=now+30), self.roster_key)
        for token in (reused, reused, self.token, self.token):
            assert self.query([], token) == []
        for token in (False, self.legacy, 'bad', 'a.b.c', self.token + '=', self.token[:-1],
                      self.token + '.x', sign(claims, self.roster_key, suffix=b'junk'),
                      jwt('P0', self.secret), sign(claims, self.secret),
                      sign(claims, self.roster_key, 'HS512'), sign(claims, self.roster_key, 'none')):
            self.query([], token, 401)
        for field in claims:
            partial = claims.copy()
            del partial[field]
            self.query([], sign(partial, self.roster_key), 403 if field == 'roles' else 401)
        for changes in (dict(iss='dara-game-server'), dict(aud='dara-chat'), dict(aud='inventory'),
                        dict(aud='QuestX'), dict(tokenType='admin'), dict(sub='  '), dict(sub=1),
                        dict(iat=now-300, exp=now), dict(iat=now+60), dict(iat=now+30, exp=now+10), dict(exp=now+301),
                        dict(iat=now+10, exp=now+10), dict(exp=float(now+300)), dict(iat=str(now)),
                        dict(roles='roster_game_server'), dict(roles=['roster_game_server', 1])):
            self.query([], sign(dict(claims, **changes), self.roster_key), 401)
        for roles in ([], ['chat_admin'], ['inventory'], ['QuestX']):
            self.query([], sign(dict(claims, roles=roles), self.roster_key), 403)
        print('Roster JWT reuse, renewal, expiry, signature, claims and roles passed')

    def exercise(self):
        self.authenticate()
        for raw in ('', '{}', '{"Names":[1]}', '{"Names":[]}junk', '{"Names":["x:y"]}'):
            self.query([], status=400, raw=raw)
        self.query([], status=413, raw='x'*65537)
        assert self.query([]) == []
        players = [Player(self, f'P{i}') for i in range(25)]
        a, b, c = players[:3]
        assert a.state['Mode'] == 'Solo' and self.query(['P0', 'Missing']) == []
        a.ws.send('GroupInvite:spoof:P1:')
        a.snapshot()
        b.expect('GroupInvite:P0:P1:')
        b.ws.send('GroupJoin:spoof:P0:')
        assert a.snapshot() == b.snapshot()
        group = a.state['Groups'][0]
        a.ws.send('Group:x::legacy')
        b.expect('Group:P0::legacy')
        a.expect('Group:P0::legacy')
        a.ws.send('Guild:x:fake:test')
        b.expect('Guild:P0:g1:test')
        a.expect('Guild:P0:g1:test')
        c.barrier()
        a.send('RaidCreate')
        assert a.snapshot() == b.snapshot() and a.state['Groups'][0] == group
        a.send('RaidLeave', Revision=1)
        a.expect('RosterError:GroupAdmin::Stale')
        a.snapshot(repeat=True)
        for frame in ('GroupDisband:x::', 'GroupInvite:x:P2:', 'GroupJoin:x:P2:',
                      'RosterInfo:GroupAdmin::{}', 'RaidWarning:P0::bad'):
            b.ws.send(frame)
            b.expect('RosterError:GroupAdmin::')
        for topic in (group['GroupId'], a.state['RaidId']):
            c.ws.send('subscribe:' + topic)
            c.ws.send(f'publish:{topic}:bad')
            c.ws.send(f'Channel:spoof:{topic}:bad')
            a.ws.send('unsubscribe:' + topic)
        c.barrier()
        a.ws.send('Raid:spoof::check:echo')
        a.expect('Raid:P0::check:echo')
        b.expect('Raid:P0::check:echo')
        c.barrier()
        print('Legacy, guild, spoofing, stale requests and topic isolation passed')
        for i in range(2, 23):
            p = players[i]
            ticket = a.invite(p)
            p.send('RaidAccept', InvitationId=ticket)
            expected = a.snapshot()
            for peer in players[1:i+1]:
                assert peer.snapshot() == expected
        contenders = players[23:]
        tickets = [a.invite(p) for p in contenders]
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            list(pool.map(lambda p,t: p.send('RaidAccept', InvitationId=t), contenders, tickets))
        full = a.snapshot()
        assert [len(g['Members']) for g in full['Groups']] == [6]*4
        winner = next(p for p in contenders if p.name in members(full))
        loser = next(p for p in contenders if p != winner)
        loser.expect('RosterError:GroupAdmin::')
        for p in players[1:23] + [winner]:
            assert p.snapshot() == full
        winner.send('RaidAccept', InvitationId=tickets[contenders.index(winner)])
        winner.expect('RosterError:GroupAdmin::')
        a.send('RaidInvite', loser.name)
        a.expect('RosterError:GroupAdmin::')
        loser.send('RaidCreate')
        separate = loser.snapshot()
        assert self.query(['P0','P7','P0',loser.name]) == [full, separate]
        print('Concurrent final accepts, overflow, replay and two independent raids passed')
        a.send('RaidPromote', CharacterId=members(full)['P1']['CharacterId'], Role='Assistant')
        a.snapshot()
        b.snapshot()
        b.ws.send('RaidWarning:spoof::pull')
        b.expect('RaidWarning:P1::pull')
        a.expect('RaidWarning:P1::pull')
        loser.barrier()
        with concurrent.futures.ThreadPoolExecutor(1) as pool:
            pending = pool.submit(self.query, ['P0', 'P1', 'P6'])
            before = a.state
            a.send('RaidMove', CharacterId=members(full)['P1']['CharacterId'], Index=1, Slot=0)
            after = a.snapshot()
            assert pending.result() in ([before], [after])
        assert b.snapshot() == after
        c.snapshot()
        c.expect('RaidWarning:P1::pull')
        assert c.snapshot() == after
        a.ws.send('Group:x::subgroup')
        a.expect('Group:P0::subgroup')
        c.expect('Group:P0::subgroup')
        b.barrier()
        a.ws.send('Alive:x::0.8')
        for p in (a,b,c):
            p.expect('AliveInfo:P0::East;0.8')
            p.barrier()
        a.ws.close()
        assert not members(b.snapshot())['P0']['Online']
        a = Player(self,'P0','West')
        assert a.state == b.snapshot() and members(a.state)['P0']['Zone'] == 'West'
        assert a.state['LeaderId'] == full['LeaderId']
        replacement = Player(self,'P0','South')
        assert not members(b.snapshot())['P0']['Online']
        assert replacement.state == b.snapshot() and members(b.state)['P0']['Online']
        a = replacement
        assert self.query(['P0']) == [a.state]
        b.send('RaidLeave')
        assert b.snapshot()['Mode'] == 'Solo'
        a.snapshot()
        a.send('RaidDisband')
        assert a.snapshot()['Mode'] == 'Group'
        assert len(self.query(['P0','P1','P7',loser.name])) == 3
        print('Moves, warnings, cross-zone presence, replacement, leave and HTTPS parity passed')
        legacy = Player(self, 'Old', legacy=True)
        b.ws.send('GroupInvite:x:Old:')
        b.snapshot()
        legacy.expect('GroupInvite:P1:Old:')
        legacy.ws.send('GroupJoin:x:P1:')
        b.snapshot()
        b.send('RaidCreate')
        b.expect('RosterError:GroupAdmin::')
        legacy.sync()
        ticket = loser.invite(b, 'RaidInviteGroup')
        b.send('RaidAccept', InvitationId=ticket)
        assert loser.snapshot() == b.snapshot() == legacy.snapshot()
        loser.send('RaidDetachGroup', Index=1)
        loser.snapshot()
        assert b.snapshot() == legacy.snapshot() and b.state['Mode'] == 'Group'
        legacy.ws.send('GroupDisband:spoof::')
        assert legacy.snapshot()['Mode'] == 'Solo'
        assert len(members(b.snapshot())) == 1
        b.expect('GroupDisbandInfo:Old::left the group')
        print('Mixed-version rejection, whole-group acceptance, detach and legacy leave passed')
        ticket = loser.invite(legacy)
        legacy.send('RaidAccept', InvitationId=ticket)
        assert loser.snapshot() == legacy.snapshot()
        old_id = members(loser.state)[loser.name]['CharacterId']
        loser.ws.close()
        assert not members(legacy.snapshot())[loser.name]['Online']
        successor = legacy.snapshot()
        assert list(members(successor)) == ['Old']
        assert successor['LeaderId'] == members(successor)['Old']['CharacterId']
        returned = Player(self, loser.name)
        assert returned.state['Mode'] == 'Solo'
        returned.send('RaidCreate')
        assert returned.snapshot()['LeaderId'] == old_id
        print('Real grace expiry, succession and stable ID after re-entry passed')


def run():
    scenario = Scenario()
    with tempfile.TemporaryDirectory() as tmp:
        scenario.cert = str(Path(tmp)/'cert.pem')
        key = str(Path(tmp)/'key.pem')
        subprocess.run(['openssl','req','-x509','-newkey','rsa:2048','-nodes','-days','1',
                        '-subj','/CN=127.0.0.1','-addext','subjectAltName=IP:127.0.0.1',
                        '-keyout',key,'-out',scenario.cert], check=True, stderr=subprocess.DEVNULL)
        scenario.ctx = ssl.create_default_context(cafile=scenario.cert)
        with socket.socket() as one, socket.socket() as two:
            for sock in (one, two):
                sock.bind(('127.0.0.1', 0))
            public, scenario.private = one.getsockname()[1], two.getsockname()[1]
        scenario.url = f'wss://127.0.0.1:{public}/'
        scenario.secret, scenario.legacy = secrets.token_hex(32), secrets.token_hex(32)
        scenario.roster_key = 'é' + secrets.token_hex(14) + '  '  # 32 bytes including spaces
        env = dict(DARA_CHAT_JWT_SECRET=scenario.secret, DARA_ROSTER_TOKEN=scenario.legacy,
                   DARA_CHAT_TLS_KEY=key, DARA_CHAT_TLS_CHAIN=scenario.cert, DARA_CHAT_BIND='127.0.0.1',
                   DARA_RAID_GRACE_SECONDS="2", DARA_CHAT_PORT=str(public))
        repo = Path(tmp)/'repo'
        repo.mkdir()
        binary = repo/'uDaraChatServer'
        shutil.copy(Path(__file__).resolve().parents[1]/binary.name, binary)
        path = Path(tmp)/'secrets'/'DARA_ROSTER_JWT_SECRET'
        path.parent.mkdir()
        valid = scenario.roster_key.encode() + b'\r\n'
        port = str(scenario.private)
        cases = [(None, port), (valid[:-3], port), (scenario.secret.encode(), port),
                 (valid + b'\n', port), (b'\xff' + valid, port), (valid, 'invalid'), (valid, port)]
        for data, configured_port in cases:
            enabled = data == valid and configured_port == port
            env['DARA_ROSTER_PORT'] = configured_port
            if data is not None:
                path.write_bytes(data)
            with subprocess.Popen([binary], cwd=tmp, env=env, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.PIPE) as proc:
                try:
                    for _ in range(50):
                        if proc.poll() is not None:
                            raise RuntimeError(f'Server exited with status {proc.returncode}')
                        try:
                            with socket.create_connection(('127.0.0.1', public), timeout=1):
                                break
                        except ConnectionRefusedError:
                            time.sleep(.05)
                    if enabled:
                        scenario.exercise()
                    else:
                        Player(scenario, 'Probe').ws.close()
                        with socket.socket() as probe:
                            assert probe.connect_ex(('127.0.0.1', scenario.private)) != 0
                finally:
                    proc.terminate()
                    diagnostics = proc.communicate(timeout=5)[1]
                for value in (scenario.secret, scenario.roster_key, scenario.legacy):
                    assert value.encode() not in diagnostics
                if not enabled:
                    assert b'Private roster listener disabled' in diagnostics
        print('Disabled roster configuration with working WebSocket login passed')
