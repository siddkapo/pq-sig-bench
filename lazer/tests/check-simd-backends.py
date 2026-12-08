"""Run upstream checks; some report errors without a nonzero exit status."""
import pathlib
import subprocess
import sys

for filename in sys.argv[1:]:
    path = pathlib.Path(filename).resolve()
    try:
        result = subprocess.run([str(path)], capture_output=True, text=True, timeout=180)
    except subprocess.TimeoutExpired as error:
        print((error.stdout or b"").decode(errors="replace"))
        print((error.stderr or b"").decode(errors="replace"), file=sys.stderr)
        raise SystemExit(f"TIMEOUT: {path.name}") from None
    # Upstream tests print errors but may return zero. Our smoke test checks
    # exit status itself and deliberately triggers rejection diagnostics.
    upstream_error = path.name in {"aes-test", "poly-test"} and (
        "ERROR" in result.stdout or "ERROR" in result.stderr)
    if result.returncode or upstream_error:
        print(result.stdout)
        print(result.stderr, file=sys.stderr)
        raise SystemExit(f"FAILED: {path.name} (exit {result.returncode})")
    print(f"PASS: {path.name}", flush=True)
