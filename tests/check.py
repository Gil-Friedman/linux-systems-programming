"""Build first with make. All files created by this test live in a temporary directory."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def execute(name, *args, success=True):
    result = subprocess.run([ROOT / "build" / name, *args], capture_output=True, timeout=15)
    if (result.returncode == 0) != success:
        raise AssertionError((name, result.returncode, result.stderr))
    return result.stdout


def validate(data, pattern, lines):
    records = data.split(b"\n")
    assert records.pop() == b""
    assert len(records) == len(lines)
    for record, expected in zip(records, lines):
        match = re.fullmatch(pattern, record)
        assert match and match[1] == expected, record[:80]


with tempfile.TemporaryDirectory() as folder:
    target = Path(folder) / "input"
    output = Path(folder) / "output"
    cases = [b"", b"last line", b"same\nsame\n", b"\n", b"one\r\n\r\nend\r\n",
             "שלום\n世界".encode(), b"x" * 131072,
             b"\n".join(str(i).encode() for i in range(10000))]
    for data in cases:
        target.write_bytes(data)
        stdout = execute("ordered_ipc", target, output)
        validate(stdout, rb"Reader #(?:[1-9]|10): (.*)", data.splitlines())
        validate(output.read_bytes(), rb"Writer #[12]: (.*)", data.splitlines())
        output.unlink()
    output.write_bytes(b"keep")
    execute("ordered_ipc", target, output, success=False)
    assert output.read_bytes() == b"keep"
    output.unlink()
    target.write_bytes(b"not\x00text")
    execute("ordered_ipc", target, output, success=False)
    assert not output.exists()
print("PASS  ordered IPC: 8 text workloads, existing file and binary input")
for count in (1, 4, 5, 100000):
    result = execute("monitor", str(count))
    assert result.startswith(f"Verified {count} items".encode())
execute("monitor", "0", success=False)
print("PASS  monitor: single item, full capacity, wraparound, 100000 items and invalid count")
