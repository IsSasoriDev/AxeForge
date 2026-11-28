#!/usr/bin/env python3
"""Turns API replies captured from an ESP32 AxeForge miner into the templates the
Nano 3S daemon fills in (skeleton/*.json). Keeps every key and its type, so the
web UI finds what it reads, and drops anything personal or live: Wi-Fi name,
addresses, pool logins, IPs, counters.

    python tools/make_skeleton.py skeleton
"""
import json
import os
import sys

d = sys.argv[1] if len(sys.argv) > 1 else 'skeleton'


def blank(v, key=''):
    if isinstance(v, dict):
        return {k: blank(x, k) for k, x in v.items()}
    if isinstance(v, list):
        # keep one element as the shape of the list, the daemon fills the rest
        return [blank(v[0], key)] if v and isinstance(v[0], dict) else []
    if isinstance(v, bool):
        return False
    if isinstance(v, (int, float)):
        return 0
    if isinstance(v, str):
        return ''
    return v


# settings keep their defaults (they are the miner's settings form), minus anything personal
PERSONAL = {'ssid', 'hostname', 'tgchat', 'mqtturi', 'mqttuser', 'solarpath', 'city', 'worker', 'pricepath'}

for name in sorted(os.listdir(d)):
    if not name.endswith('.json'):
        continue
    p = os.path.join(d, name)
    j = json.load(open(p, encoding='utf-8'))
    if name == 'settings.json':
        for k in PERSONAL:
            if k in j:
                j[k] = ''
        for k in list(j):
            if k.endswith('Set'):
                j[k] = False
    elif name == 'layout.json':
        pass  # the default custom page layouts, nothing personal
    else:
        j = blank(j)
    json.dump(j, open(p, 'w', encoding='utf-8'), separators=(',', ':'), ensure_ascii=False)
    print(name, os.path.getsize(p))
