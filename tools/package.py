# package.py [--dev] [--install] : build dist/glass_reflections-<version>.zip from build/ (release), or with --dev
# dist/glass_reflections-<version>-dev.zip from build_dev/ (build.bat dev); --install copies it into the local SWML
# mods folder.
import os, re, shutil, sys, zipfile

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
mod_ini = open(os.path.join(root, 'mod.ini'), encoding='utf-8').read()
ver = re.search(r'^version=(.+)$', mod_ini, re.M).group(1).strip()
mid = re.search(r'^id=(.+)$', mod_ini, re.M).group(1).strip()
dll = re.search(r'^dll=(.+)$', mod_ini, re.M).group(1).strip()
files = {n: os.path.join(root, n) for n in ('mod.ini', 'settings.default.ini', 'settings.schema.json', 'README.md', 'CHANGELOG.md', 'LICENSE')}
dev = '--dev' in sys.argv
files[dll] = os.path.join(root, 'build_dev' if dev else 'build', dll)
for k, v in files.items():
    assert os.path.isfile(v), 'missing ' + v
os.makedirs(os.path.join(root, 'dist'), exist_ok=True)
zpath = os.path.join(root, 'dist', '%s-%s%s.zip' % (mid, ver, '-dev' if dev else ''))
with zipfile.ZipFile(zpath, 'w', zipfile.ZIP_DEFLATED) as z:
    for arc, full in sorted(files.items()):
        z.write(full, arc)
print('wrote', zpath)
if '--install' in sys.argv:
    dst_dir = os.path.join(os.environ['LOCALAPPDATA'], 'swml', 'mods', mid)
    os.makedirs(dst_dir, exist_ok=True)
    for arc, full in files.items():
        shutil.copy2(full, os.path.join(dst_dir, arc))
    print('installed to', dst_dir)
