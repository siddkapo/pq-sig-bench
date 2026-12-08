"""Compare copied Python declarations with the backend's release-mode layout."""
import pathlib
import re
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix="lazer-layout-") as directory:
    directory = pathlib.Path(directory)
    for q in (32, 36, 38):
        header = (root / f"src/labrados{q}_py.h").read_text()
        header = re.sub(r"#ifndef NDEBUG.*?#endif", "", header, flags=re.S)
        records = re.findall(r"typedef (?:struct|union)[^{]*\{(.*?)\}\s+labrador\d+_(\w+)(\[1\])?;", header, re.S)
        if not records:
            raise SystemExit(f"No binding structures found for Labrador {q}")
        outputs = []
        for binding in (False, True):
            include = f"src/labrados{q}_py.h" if binding else "src/labrados/labrados_python.h"
            lines = ['#include <stdio.h>', '#include <stddef.h>', '#include <sys/types.h>', f'#include "{include}"', 'int main(void) {']
            for body, name, array in records:
                typ = f"labrador{q}_{name}" if binding else ("union vecn" if name == "vecn" else name)
                lines.append(f'printf("{name} %zu %zu\\n", sizeof({typ}), _Alignof({typ}));')
                body = re.sub(r"//[^\n]*", "", body)
                for field in re.findall(r"\b(\w+)\s*(?:\[[^;]*?\])?\s*;", body):
                    if not binding and name == "poly" and field == "vec":
                        lines.append('printf("poly.vec 0 %zu\\n", sizeof(poly));')
                        continue
                    member = f"(({typ} *)0)[0]" + ("[0]" if array or (not binding and name == "polz") else "")
                    lines.append(f'printf("{name}.{field} %zu %zu\\n", offsetof(__typeof__({member}), {field}), sizeof({member}.{field}));')
            lines.append('}')
            source = directory / 'layout.c'
            source.write_text('\n'.join(lines))
            binary = directory / 'layout'
            args = ['cc', '-std=gnu2x', '-O2', '-DNDEBUG', f'-DLOGQ={q}', '-I.', str(source), '-o', str(binary)]
            # Native AVX-512 alignment, without executing any AVX-512 operations.
            if not binding:
                args.insert(1, '-mavx512f')
            subprocess.run(args, cwd=root, check=True)
            outputs.append(subprocess.check_output([str(binary)], text=True))
        if outputs[0] != outputs[1]:
            import difflib
            print(''.join(difflib.unified_diff(outputs[0].splitlines(True), outputs[1].splitlines(True))))
            raise SystemExit(f"Layout mismatch: Labrador {q}")
        print(f"PASS: Labrador {q} structure sizes, alignments and field offsets")
