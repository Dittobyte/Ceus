# RomFS startup recovery

If Ceus says **Ceus couldn't read the game directory**, open Dittobyte Launcher,
choose **Set up** and re-import your unmodified base game and 1.1.1 update.
If the error returns, make a fresh copy from your console. Keep your saves.
For Link's Awakening, use that game's supported files instead.

## What happens at startup

RomFS is the filesystem the game reads. Even a complete file count can hide
a broken directory index. Before exposing the image to the game, Ceus checks
the header, table sizes and ranges, and whether the directory lookup reaches
the root. These checks run automatically and have no settings.

* `dir_hash=ok` means the root was reachable.
* `dir_hash=recovered` means the root bucket pointed at another bucket's
  first entry. Ceus rebuilt the bucket heads from the packed directory records.
  It accepted the correction only when every collision link and every other
  bucket agreed and the corrected chain reached the root. For example, a
  `Recovered RomFS root in memory` line shows the bucket, original entry and
  restored entry. Play can continue. Re-import for a permanent fix.
* `Invalid RomFS index:` means Ceus stopped the mount. The log gives the
  reason and the dialog gives the recovery steps above.

Recovery lasts until the filesystem resets. Added mod directories use the
corrected table too. Ceus never rewrites the installed image or saves as part
of recovery. This check cannot verify all file contents, repair arbitrary
metadata damage or identify what damaged the source.

## Regression tests

From the repository root in PowerShell with Python, Clang, SDL3 headers and
pthreads on the build path, run the following commands. The standalone tests
take no arguments. The mod loader suite uses `CC` and `CFLAGS` if set.

```powershell
python -B tools/test_modloader.py
foreach ($test in 'test_crash_explain','test_romfs_perf') {
    $exe = Join-Path $env:TEMP "$test-$PID.exe"
    try {
        clang -std=gnu11 -O2 -Wall -Wextra -Werror -Iruntime "tools/$test.c" -o $exe -lpthread
        if ($LASTEXITCODE) { throw "Compile failed for $test" }
        & $exe
        if ($LASTEXITCODE) { throw "Failed $test" }
    } finally {
        if (Test-Path $exe) { Remove-Item -LiteralPath $exe }
    }
}
```

The mod loader suite mounts synthetic images through the runtime, compares
recovered bytes with the original, checks that the source stays unchanged,
adds a mod directory and reboots. It rejects truncated headers, invalid or
overlapping tables, empty roots, cycles, bad names, invalid roots and multiple
damaged buckets. Its test host uses `TEST_INVALID_ROMFS=1` internally to turn
an expected index failure into exit code 42 before storage is returned.
The dialog test prints an intentional fatal line and checks the recovery text
for both games. The [RomFS performance suite](textures-fs-performance.md)
checks chain bounds, gap handling and concurrent reads. Expect pass messages
and zero exit codes. None of these tests boots the game.
