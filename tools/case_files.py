# Copyright (c) 2026 OldGuyDevelopment
"""Puts the files of the case on the website for download. Needed only when the case has changed.

  python tools/case_files.py <folder of ogbridge-website>
"""
import sys, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DL = Path(sys.argv[1]) / 'downloads'
DL.mkdir(exist_ok=True)

case = ROOT / 'case'
for name, file in (('base', 'c6_h2_case_base'), ('lid', 'c6_h2_case_lid'), ('lid-c6', 'c6_c6_case_lid')): (DL / f'ogbridge-case-{name}.stl').write_bytes((case / f'ogbridge_{file}.stl').read_bytes())
with zipfile.ZipFile(DL / 'ogbridge-case.zip', 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for name in ('README.md', 'preview_c6_h2.png', 'preview.png', 'ogbridge_c6_h2_case.scad', 'ogbridge_logo.scad', 'oldguydev_logo.scad', 'ogbridge_c6_h2_case_base.stl', 'ogbridge_c6_h2_case_lid.stl', 'ogbridge_c6_c6_case_lid.stl'):
        info = zipfile.ZipInfo('ogbridge-case/' + name, (2026, 1, 1, 0, 0, 0)); info.compress_type = zipfile.ZIP_DEFLATED      # same files, same zip
        z.writestr(info, (case / name).read_bytes())
