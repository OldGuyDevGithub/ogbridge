# Copyright (c) 2026 OldGuyDevelopment
"""Puts a finished build and the case files on the website, for the installer in the browser and for download.

  1. Set the version in version.txt.
  2. Build the main firmware and the radio for both chips in fresh folders, so that no local setting gets in:
       idf.py -B <c6> -D SDKCONFIG=<c6>/sdkconfig -D IDF_TARGET=esp32c6 build                 (main folder)
       idf.py -B <h2> -D SDKCONFIG=<h2>/sdkconfig -D IDF_TARGET=esp32h2 build                 (folder radio)
       idf.py -B <r6> -D SDKCONFIG=<r6>/sdkconfig -D IDF_TARGET=esp32c6 build                 (folder radio)
  3. python tools/release.py <c6> <h2> <r6> <folder of ogbridge-website> [date, e.g. 2026-12-26]

Needs IDF_PATH for the license texts. Stops if a build has another version or still contains a path of this computer.
"""
import datetime, hashlib, json, os, re, struct, sys, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
C6, H2, R6, WEB = map(Path, sys.argv[1:5])
DAY = datetime.date.fromisoformat(sys.argv[5]) if len(sys.argv) > 5 else datetime.date.today()
VERSION = (ROOT / 'version.txt').read_text().strip()
IDF = Path(os.environ['IDF_PATH'])
FW, DL = WEB / 'firmware', WEB / 'downloads'
FW.mkdir(exist_ok=True); DL.mkdir(exist_ok=True)

# ---- firmware -----------------------------------------------------------------
APP = {'c6': 'ogbridge', 'h2': 'ogbridge_radio', 'radio-c6': 'ogbridge_radio'}            # name of the project = name of the file
NAME = {'bootloader.bin': 'bootloader', 'partition-table.bin': 'partitions', 'ota_data_initial.bin': 'otadata'}
builds, sums = {}, []
for chip, folder, family in (('h2', H2, 'ESP32-H2'), ('c6', C6, 'ESP32-C6'), ('radio-c6', R6, 'ESP32-C6')):
    args = json.loads((folder / 'flasher_args.json').read_text())
    if args['extra_esptool_args']['chip'] != family.lower().replace('-', ''): sys.exit(f'{folder} is not a build for the {family}')
    parts = []
    for offset, file in sorted(args['flash_files'].items(), key=lambda x: int(x[0], 0)):
        data = (folder / file).read_bytes(); short = Path(file).name
        if short == APP[chip] + '.bin':
            magic, version, project = struct.unpack_from('<I12x32s32s', data, 32)          # esp_app_desc_t
            version, project = (x.split(b'\0')[0].decode() for x in (version, project))
            if magic != 0xABCD5432 or version != VERSION: sys.exit(f'{file}: version {version}, but version.txt says {VERSION}')
            if project != APP[chip]: sys.exit(f'{file} is {project}, not {APP[chip]}')
            target = f'ogbridge-{chip}.bin'
        else: target = f'{chip}-{NAME[short]}.bin'
        found = re.search(rb'[A-Za-z]:[\\/]+Users[\\/]+|/home/[a-z]', data)
        if found: sys.exit(f'{file} contains a path of this computer at {found.start():#x}')
        (FW / target).write_bytes(data)
        parts.append({'path': target, 'offset': int(offset, 0)}); sums.append(f'{hashlib.sha256(data).hexdigest()}  {target}')
    builds[chip] = {'chipFamily': family, 'improv': False, 'parts': parts}
# The installer only sees which chip is connected. A C6 can be both, so the radio for the C6 has a manifest and a button of its own.
for file, name, chips in (('manifest.json', 'OG Bridge', ('h2', 'c6')), ('manifest-radio-c6.json', 'OG Bridge radio', ('radio-c6',))):
    manifest = {'name': name, 'version': VERSION, 'new_install_prompt_erase': True, 'new_install_improv_wait_time': 0, 'builds': [builds[c] for c in chips]}
    (FW / file).write_text(json.dumps(manifest, indent=2) + '\n', newline='\n')
(FW / 'SHA256SUMS.txt').write_text('\n'.join(sums) + '\n', newline='\n')

# ---- licenses -------------------------------------------------------------------
c = IDF / 'components'
LIB = [('ESP-IDF, with the Espressif WiFi, coexistence and PHY libraries', IDF / 'LICENSE'), ('esp-zigbee-lib', ROOT / 'managed_components/espressif__esp-zigbee-lib/LICENSE'),
       ('led_strip', ROOT / 'managed_components/espressif__led_strip/LICENSE'), ('FreeRTOS kernel', c / 'freertos/FreeRTOS-Kernel/LICENSE.md'), ('lwIP', c / 'lwip/lwip/COPYING'),
       ('Mbed TLS', c / 'mbedtls/mbedtls/LICENSE'), ('wpa_supplicant', c / 'wpa_supplicant/COPYING'), ('newlib', c / 'newlib/COPYING.NEWLIB'), ('http_parser', c / 'http_parser/LICENSE.txt'),
       ('OpenThread (radio firmware)', c / 'openthread/openthread/LICENSE')]
seen = {}; out = ['OG Bridge firmware ' + VERSION, '', (ROOT / 'LICENSE.md').read_text(encoding='utf-8').strip(), '', '', 'The firmware contains the following software of others under its own licenses.']
for name, file in LIB:
    if not file.is_file(): sys.exit(f'license text missing: {file}')
    text = file.read_text(encoding='utf-8', errors='replace').strip(); key = re.sub(r'\s+', '', text)
    out += ['', '=' * 78, name, '=' * 78, '', f'Same text as for {seen[key]}.' if key in seen else text]; seen.setdefault(key, name)
(FW / 'LICENSES.txt').write_text('\n'.join(out) + '\n', encoding='utf-8', newline='\n')

# ---- case -------------------------------------------------------------------------
case = ROOT / 'case'
for name, file in (('base', 'c6_h2_case_base'), ('lid', 'c6_h2_case_lid'), ('lid-c6', 'c6_c6_case_lid')): (DL / f'ogbridge-case-{name}.stl').write_bytes((case / f'ogbridge_{file}.stl').read_bytes())
with zipfile.ZipFile(DL / 'ogbridge-case.zip', 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for name in ('README.md', 'preview_c6_h2.png', 'preview.png', 'ogbridge_c6_h2_case.scad', 'ogbridge_logo.scad', 'oldguydev_logo.scad', 'ogbridge_c6_h2_case_base.stl', 'ogbridge_c6_h2_case_lid.stl', 'ogbridge_c6_c6_case_lid.stl'):
        info = zipfile.ZipInfo('ogbridge-case/' + name, (2026, 1, 1, 0, 0, 0)); info.compress_type = zipfile.ZIP_DEFLATED      # same files, same zip
        z.writestr(info, (case / name).read_bytes())

# ---- version and date in the pages ---------------------------------------------------
MONTH = {'de': 'Januar Februar März April Mai Juni Juli August September Oktober November Dezember'.split(), 'en': 'January February March April May June July August September October November December'.split()}
n = 0
for page in [*WEB.glob('*.html'), *WEB.glob('en/*.html')]:
    lang = 'en' if page.parent.name == 'en' else 'de'; old = page.read_text(encoding='utf-8')
    day = f'{DAY.day}{"." if lang == "de" else ""} {MONTH[lang][DAY.month - 1]} {DAY.year}'
    new, a = re.subn(r'(<b class="version">)[^<]*', lambda m: m[1] + VERSION, old); new, b = re.subn(r'(<span class="date">)[^<]*', lambda m: m[1] + day, new); n += a + b
    if new != old: page.write_text(new, encoding='utf-8', newline='\n')
print(f'OG Bridge {VERSION}, {DAY}: {len(sums)} firmware files, {n} places in the pages')
