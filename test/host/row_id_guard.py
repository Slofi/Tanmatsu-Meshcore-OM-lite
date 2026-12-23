#!/usr/bin/env python3
# S535 (Claude): Settings row ids must be unique ACROSS sections. The Enter handler in main/main.cpp dispatches
# by id alone, in a fixed order: v144's MAP "Position source" (23) fell into the SOUND event range (20..26) and
# never opened its picker; the first map pack row (40) shared its id with "Wi-Fi at boot". This guard expands the
# id RANGES (sound events, map packs, chat channels) and fails on any duplicate among kSetRow*, kMapRow*,
# kGpsRow*, kRptrRow*, kChatRow* and kNodesRow*.
#
# S555 (Claude; Filip on v154: Enter on General > Name opened the Nodes "REMOVE A CONTACT" list): kNodesRow*
# were wrongly left out as "their own page". They are rows of the OM Lite tab ROOT, read by the SAME dispatch
# in main.cpp, so kNodesRowRemove = 1 collided with General's kSetRowName = 1 (and kNodesRowClear = 2 with
# Advert now, kNodesRowClearRadio = 12 with Even out volumes). They are checked here now. Only kChatSub* is
# left out: those ids are read solely by the chat sub-page's own handler (chatSubAction).
import re, sys
src = open(sys.argv[1], encoding='utf-8').read()
snd = open(sys.argv[2], encoding='utf-8').read()
packs = int(re.search(r'kMaxMapPacks\s*=\s*(\d+)', open(sys.argv[3], encoding='utf-8').read()).group(1))
chans = int(re.search(r'kMaxChannels\s*=\s*(\d+)', open(sys.argv[4], encoding='utf-8').read()).group(1))
ev = re.search(r'enum class Event[^{]*\{(.*?)\}', snd, re.S).group(1)
events = [e.split('=')[0].strip() for e in ev.split(',') if e.split('//')[0].strip()]
events = [e for e in events if e and e != 'Count']
ids = {}
for m in re.finditer(r'enum\s*:\s*uint16_t\s*\{(.*?)\};', src, re.S):
    val = -1
    for line in m.group(1).split('\n'):
        line = line.split('//')[0].strip().rstrip(',')
        mm = re.match(r'(k\w+)\s*(?:=\s*(\d+))?$', line)
        if not mm:
            continue
        val = int(mm.group(2)) if mm.group(2) else val + 1
        ids[mm.group(1)] = val
owners = {}
def claim(v, who):
    owners.setdefault(v, []).append(who)
for k, v in ids.items():
    if not re.match(r'k(SetRow|MapRow|GpsRow|RptrRow|ChatRow|NodesRow)', k):
        continue
    if k == 'kSetRowSoundEventBase':
        for i in range(len(events)):
            claim(v + i, f'sound event {i}')
    elif k == 'kMapRowPackBase':
        for i in range(packs):
            claim(v + i, f'map pack {i}')
    elif k == 'kChatRowChannelBase':
        for i in range(chans):
            claim(v + i, f'chat channel {i}')
    else:
        claim(v, k)
bad = {v: w for v, w in owners.items() if len(w) > 1}
if bad:
    print('FAIL row-id guard: duplicate Settings row ids (the Enter handler dispatches by id alone):')
    for v in sorted(bad):
        print(f'  {v}: ' + ', '.join(bad[v]))
    sys.exit(1)
print(f'row-id guard: ok ({len(owners)} ids, {len(events)} sound events, {packs} map packs, {chans} channels)')
