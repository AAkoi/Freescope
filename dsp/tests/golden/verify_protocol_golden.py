"""Compile the DSP-only runner and compare it against independently encoded captures."""

from pathlib import Path
import json
import math
import os
import shutil
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
BUILD = ROOT / "dsp" / "build" / "tmp"


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    mingw = Path("C:/msys64/mingw64/bin")
    if os.name == "nt" and (mingw / "g++.exe").is_file():
        env["PATH"] = str(mingw) + os.pathsep + env["PATH"]
    compiler = env.get("CXX") or shutil.which("g++", path=env["PATH"]) or "g++"
    src = ROOT / "dsp" / "src"
    flags = ["-std=c++17", "-O2", "-Wall", "-Wextra", "-Wpedantic", "-Wconversion",
             "-Wdouble-promotion", "-Wshadow", "-fno-exceptions", "-fno-rtti", "-Werror"]
    with tempfile.TemporaryDirectory(prefix="protocol-", dir=BUILD) as temp:
        exe = Path(temp) / ("run_protocol_golden.exe" if os.name == "nt" else "run_protocol_golden")
        vectors = Path(temp) / "vectors.json"
        subprocess.run([sys.executable, "-I", str(HERE / "generate_protocol_golden.py"), str(vectors)],
                       check=True)
        cases = json.loads(vectors.read_text(encoding="utf-8"))
        subprocess.run([compiler, *flags, "-I", str(src), str(HERE / "run_protocol_golden.cpp"),
                        *map(str, sorted(src.glob("protocol_*.cpp"))), "-o", str(exe)],
                       cwd=temp, env=env, check=True)
        lines = []
        for case in cases:
            signals = case["signals"]
            lines.append(" ".join(map(str, [case["name"], case["bus"], 1_000_000,
                                            len(signals), len(signals[0]), *case["config"]])))
            lines.extend(" ".join(map(str, line)) for line in signals)
        result = subprocess.run([str(exe)], input="\n".join(lines) + "\n", text=True,
                                capture_output=True, check=True, env=env)

    decoded = result.stdout.splitlines()
    if len(decoded) != len(cases):
        print(f"Expected {len(cases)} results, got {len(decoded)}")
        return 1
    buses = ["uart", "i2c", "spi", "can", "lin"]
    passed = event_count = 0
    for case, record in zip(cases, decoded):
        name, valid, dropped, flags, baud, count, *fields = record.split()
        got = [list(map(int, fields[i:i + 9])) for i in range(0, len(fields), 9)]
        expected = [[buses.index(case["bus"]), *item] for item in case["expected"]]
        expected_flags = 0
        for item in expected:
            expected_flags |= item[-1]
        timing_ok = all(len(item) == 9 and 0 <= item[7] <= item[8] < len(case["signals"][0])
                        for item in got)
        ok = (name == case["name"] and valid == "1" and dropped == "0" and
              int(count) == len(expected) and [item[:7] for item in got] == expected and
              int(flags) == expected_flags and timing_ok and
              math.isclose(float(baud), case["baud"], rel_tol=0.06))
        if not ok:
            print(f"{case['name']} FAIL")
            print(f"  expected {expected} flags={expected_flags} baud={case['baud']}")
            print(f"  observed {got} flags={flags} baud={baud} timing_ok={timing_ok}")
        else:
            passed += 1
            event_count += len(expected)
    print(f"Protocol golden vectors: {passed}/{len(cases)} passed, {event_count} matching events")
    return int(passed != len(cases))


if __name__ == "__main__":
    sys.exit(main())
