"""python tools/stack/check_file.py src/nfs3hp/FILE.cpp [...]: each file compiled alone (-fsyntax-only)
with the arm64 build's own command line, so several can be checked at once without the build."""
import json, os, subprocess, sys, glob
HERE = os.path.dirname(os.path.abspath(__file__))
db = sorted(glob.glob(os.path.join(HERE, '..', '..', 'android', 'app', '.cxx', 'RelWithDebInfo', '*', 'arm64-v8a',
                                   'compile_commands.json')), key=os.path.getmtime)[-1]
commands = {os.path.normcase(os.path.abspath(e['file'])): e for e in json.load(open(db))}
rc = 0
for f in sys.argv[1:]:
    e = commands.get(os.path.normcase(os.path.abspath(f)))
    if not e:
        print('no command for', f)
        rc = 1
        continue
    cmd = e['command'].split(' -o ')[0] + ' -fsyntax-only ' + e['file']
    cmd = cmd.replace(' -c ' + e['file'], '')
    r = subprocess.run(cmd, shell=True, cwd=e['directory'], capture_output=True, text=True)
    out = '\n'.join(l for l in (r.stdout + r.stderr).splitlines() if 'error' in l or 'warning: unused variable' in l)
    print(f, 'OK' if r.returncode == 0 else 'FAILED')
    if out:
        print(out)
    rc |= r.returncode
sys.exit(rc)
