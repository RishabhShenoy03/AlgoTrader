"""Schedule CSV line endings and malformed headers via the real CLI."""
from pathlib import Path
import subprocess
import sys
import tempfile

binary, root = sys.argv[1:]
with tempfile.TemporaryDirectory() as tmpdir:
    tmp = Path(tmpdir)
    data = tmp / "bars.csv"
    data.write_text("date,ticker,open,high,low,close\n"
                    "2026-01-05T23:00:00Z,1,105,110,100,106\n")
    common = [binary, "crt-clock", "--instruments", str(Path(root) / "examples/ibkr-aapl.csv"),
              "--data", str(data), "--output", str(tmp / "out")]
    cases = [
        ("utc", "session_id,start_utc,end_utc\n"
                "one,2026-01-05T23:00:00Z,2026-01-06T22:00:00Z\n",
         ["--utc-session-schedule", "--buckets", "0:240,240:240"]),
        ("local", "date,start_minute,end_minute\n2026-01-05,570,1440\n",
         ["--hold-within-session", "--session-schedule"]),
    ]
    for name, content, flags in cases:
        for ending in ("\n", "\r\n"):
            schedule = tmp / f"{name}-{len(ending)}.csv"
            schedule.write_bytes(content.replace("\n", ending).encode())
            if name == "utc":
                args = [flags[0], str(schedule), *flags[1:]]
            else:
                args = [*flags, str(schedule)]
            result = subprocess.run(common + args, text=True, capture_output=True)
            assert result.returncode == 0, (name, repr(ending), result.stderr)
        schedule.write_bytes(b"wrong,header\r\n")
        result = subprocess.run(common + args, text=True, capture_output=True)
        assert result.returncode != 0 and "header" in result.stderr, (name, result.stderr)

print("Schedule CLI accepts LF and CRLF and rejects malformed headers")
