#!/usr/bin/env python3
"""Filter mohpa-functions.csv to main-menu test-build scope -> menu-functions.csv.
Rules documented in MENU-FUNCTIONS.md. Anchored/propagated rows = MUST where the
bucket is menu-core; range-inferred region buckets = SHOULD (ceiling, not proof
every row is touched by the menu). Keyword rows pulled from mixed buckets."""
import csv, re, collections

rows = list(csv.DictReader(open('mohpa-functions.csv')))
out = {}  # address -> (area, priority)

def add(r, area, pri):
    cur = out.get(r['address'])
    rank = {'MUST': 0, 'SHOULD': 1}
    if cur is None or rank[pri] < rank[cur[1]]:
        out[r['address']] = (area, pri)

SCRIPT_KW = re.compile(r'shell|hover|camera|script|listener|anim|entity|prefab|cache|spawn|attachmodel|moveto|lookat', re.I)
UI_KW = re.compile(r'\.urc|ui/%s|UILayout|shell_mainmenu|MenuManager|UIWidget|RitualFont', re.I)
INPUT_KW = re.compile(r'\bmouse\b|keyboard|showmouse|hidemouse', re.I)

for r in rows:
    sub, attr, s = r['subsystem'], r['attribution'], r['str_refs']
    if sub == 'platform/FS/console':
        add(r, 'boot_fs_console_config', 'MUST')
    elif sub == 'setup/launcher':
        add(r, 'boot_fs_console_config', 'SHOULD')
    elif sub == 'UI/HUD/front-end':
        add(r, 'ui_urc_fonts_csf', 'MUST' if attr in ('anchored', 'propagated') else 'SHOULD')
    elif sub == 'renderer':
        add(r, 'renderer_materials_terrain_sky_water_post',
            'MUST' if attr in ('anchored', 'propagated') else 'SHOULD')
    elif sub == 'worlddb/terrain':
        add(r, 'world_wld_wdb_prefabs', 'MUST')
    elif sub == 'Granny glue':
        add(r, 'models_animation_hag_gr2', 'MUST')
    elif sub == 'Granny glue/model':
        add(r, 'models_animation_hag_gr2', 'SHOULD')  # region ceiling
    elif sub == 'Miles/audio':
        add(r, 'audio_music_ui_sounds', 'MUST' if attr == 'anchored' else 'SHOULD')
    elif sub == 'Bink (middleware glue)':
        add(r, 'audio_music_ui_sounds', 'SHOULD')  # intro movie only
    elif sub == 'CRT/STL (middleware)':
        add(r, 'crt_stl_support', 'SHOULD')
    elif sub.startswith('fgame') and SCRIPT_KW.search(s):
        add(r, 'script_shell_camera_npcs', 'MUST' if attr == 'anchored' else 'SHOULD')
    elif sub == 'unattributed' and UI_KW.search(s):
        add(r, 'ui_urc_fonts_csf', 'MUST')
    elif sub == 'unattributed' and SCRIPT_KW.search(s):
        add(r, 'script_shell_camera_npcs', 'SHOULD')
    elif sub.startswith('registration') and (SCRIPT_KW.search(s) or INPUT_KW.search(s)):
        add(r, 'script_shell_camera_npcs' if SCRIPT_KW.search(s) else 'input_cursor_keys', 'SHOULD')
    if INPUT_KW.search(s) and r['address'] not in out:
        add(r, 'input_cursor_keys', 'SHOULD')

sel = [r for r in rows if r['address'] in out]
with open('menu-functions.csv', 'w', newline='') as f:
    w = csv.DictWriter(f, fieldnames=list(rows[0].keys()) + ['menu_area', 'priority'])
    w.writeheader()
    for r in sel:
        area, pri = out[r['address']]
        w.writerow({**r, 'menu_area': area, 'priority': pri})

print('total rows', len(sel), 'of', len(rows))
for (area, pri), n in sorted(collections.Counter(out.values()).items()):
    print(f'{area:45} {pri:6} {n}')
print('by priority', collections.Counter(p for _, p in out.values()))
print('by attribution', collections.Counter(r['attribution'] for r in sel))
excl = [r for r in rows if r['address'] not in out]
print('excluded', len(excl))
for k, v in collections.Counter(r['subsystem'] for r in excl).most_common():
    print('  excl', k, v)
