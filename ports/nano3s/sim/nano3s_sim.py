#!/usr/bin/env python3
"""A stand-in for the Avalon Nano 3S miner API (core_miner), for testing the
AxeForge daemon without the hardware. Speaks the same JSON over TCP as the
trusted socket does, answers summary, estats, pools, coin and version with the
field names of Canaan's SDK (apps/miner/miner_core/api), and takes the writes
AxeForge sends: ascset workmode / reboot, setpool.

    python3 sim/nano3s_sim.py [port]          (default 4028)
    ./build/axeforged --api tcp:127.0.0.1:4028 --port 8080 --share . --data /tmp/af --log sim/miner.log
"""
import json
import random
import socketserver
import sys
import threading
import time

START = time.time()
state = {
    'workmode': 1,
    'pools': [
        {'url': 'stratum+tcp://public-pool.io:21496', 'user': 'bc1qexampleexampleexampleexample.nano', 'status': 'Alive'},
        {'url': 'stratum+tcp://solo.ckpool.org:3333', 'user': 'bc1qexampleexampleexampleexample.nano', 'status': 'Alive'},
        {'url': '', 'user': '', 'status': 'Disabled'},
    ],
    'accepted': 0,
    'best': 0.0,
}
lock = threading.Lock()
GHS_BY_MODE = {0: 4000.0, 1: 5200.0, 2: 6000.0}
W_BY_MODE = {0: 75, 1: 110, 2: 140}


def status(code, n, msg):
    return [{'STATUS': code, 'When': int(time.time()), 'Code': n, 'Msg': msg, 'Description': 'cgminer-sim'}]


def reply(req):
    cmd = req.get('command', '')
    par = req.get('parameter', '')
    with lock:
        m = state['workmode']
        el = int(time.time() - START)
        ghs = GHS_BY_MODE[m] * random.uniform(0.96, 1.03)
        state['accepted'] += random.randint(0, 2)
        state['best'] = max(state['best'], random.expovariate(1 / 20000.0) * random.choice([1, 1, 1, 10]))
        if cmd == 'summary':
            return {'STATUS': status('S', 11, 'Summary'), 'SUMMARY': [{
                'Elapsed': el, 'MHS av': ghs * 1000, 'MHS 5s': ghs * 1000, 'MHS 1m': ghs * 1000,
                'Found Blocks': 0, 'Accepted': state['accepted'], 'Rejected': state['accepted'] // 200,
                'Hardware Errors': 3, 'Best Share': round(state['best']), 'Device Hardware%': 0.12}], 'id': 1}
        if cmd == 'estats':
            return {'STATUS': status('S', 70, 'Stats'), 'STATS': [{'MMID0Summary': {
                'Sysinfo': {'Ver': 'Nano3s-26111401', 'LVer': '26111401', 'FW': 'Release', 'PVer': '1.5',
                            'DNA': '020100004a5b6c7d', 'Elapsed': el, 'BOOTBY': '0x01.00000000',
                            'OTemp': 41, 'FanR': 55 + 15 * m, 'PS': [0, 1200, 12000, 9, 1200, 1190, W_BY_MODE[m]],
                            'SYSTEMSTATU': 'Work: In Work, Hash Board: 1', 'WORKMODE': m},
                'Hashinfo': {'GHSspd': ghs, 'GHSmm': GHS_BY_MODE[m], 'GHSavg': ghs, 'TMax': 62 + 4 * m, 'TAvg': 58,
                             'Freq': 400 + 60 * m, 'TA': 10, 'Core': 'A3197S', 'WORKMODE': m}},
                'MM Count': 1}], 'id': 1}
        if cmd == 'pools':
            out = []
            for i, p in enumerate(state['pools']):
                active = i == 0 and p['url'] != ''
                out.append({'POOL': i, 'URL': p['url'], 'User': p['user'], 'Status': p['status'],
                            'Stratum Active': active, 'Accepted': state['accepted'] if active else 0,
                            'Rejected': 0, 'Diff': 1024 if active else 0, 'Best Share': round(state['best']) if active else 0})
            return {'STATUS': status('S', 7, '%d Pool(s)' % len(out)), 'POOLS': out, 'id': 1}
        if cmd == 'coin':
            return {'STATUS': status('S', 78, 'coin'), 'COIN': [{'Network Difficulty': 1.4509e14}], 'id': 1}
        if cmd == 'version':
            return {'STATUS': status('S', 22, 'version'), 'VERSION': [{'MODEL': 'Nano3s', 'PROD': 'Nano3s'}], 'id': 1}
        if cmd == 'ascset':
            a = par.split(',')
            if len(a) >= 2 and a[1] == 'workmode':
                v = int(a[-1])
                if v not in (0, 1, 2):
                    return {'STATUS': status('E', 120, 'ASC 0 set failed: error:2 parameter error')}
                state['workmode'] = v
                print('sim: workmode ->', v, flush=True)
                return {'STATUS': status('S', 119, 'ASC 0 set OK')}
            if len(a) >= 2 and a[1] == 'reboot':
                print('sim: reboot in', a[2] if len(a) > 2 else 0, 's', flush=True)
                return {'STATUS': status('S', 119, 'ASC 0 set OK')}
            return {'STATUS': status('E', 120, 'ASC 0 set failed: Unknown option: ' + (a[1] if len(a) > 1 else ''))}
        if cmd in ('enablepool', 'disablepool'):
            i = int(par)
            on = cmd == 'enablepool'
            if not on and sum(1 for p in state['pools'] if p['url'] and p['status'] != 'Disabled') <= 1:
                return {'STATUS': status('E', 51, 'Cannot disable last active pool %d' % i)}
            state['pools'][i]['status'] = 'Alive' if on else 'Disabled'
            print('sim:', cmd, i, flush=True)
            return {'STATUS': status('S', 47 if on else 48, 'Pool %d %s' % (i, 'enabled' if on else 'disabled'))}
        if cmd == 'setpool':
            i, url, user, pw = (par.split(',') + ['', '', '', ''])[:4]
            state['pools'][int(i)] = {'url': url, 'user': user, 'status': 'Alive'}
            print('sim: setpool', i, url, user, flush=True)
            return {'STATUS': status('S', 133, 'Set pool OK')}
    return {'STATUS': status('E', 14, 'Invalid command')}


class H(socketserver.BaseRequestHandler):
    def handle(self):
        data = self.request.recv(65536).decode(errors='replace').strip('\0')
        try:
            req = json.loads(data)
        except ValueError:
            req = {'command': data.split('|')[0], 'parameter': data.split('|')[1] if '|' in data else ''}
        self.request.sendall(json.dumps(reply(req)).encode() + b'\0')


class S(socketserver.ThreadingTCPServer):
    allow_reuse_address = True


if __name__ == '__main__':
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 4028
    print('Nano 3S API simulator on :%d' % port, flush=True)
    S(('127.0.0.1', port), H).serve_forever()
