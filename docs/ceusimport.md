# `ceusimport` — Switch Package Importer

`ceusimport` extracts the game files Ceus runs from—ExeFS, patched RomFS, and any DLC RomFS images—from your own Nintendo Switch **Pokémon Legends: Arceus** packages (`.xci`, `.nsp`, `.nsz`, `.xcz`) and console keys.

It targets **Pokémon Legends: Arceus** (`01001F5010DFA000`) exclusively and ignores packages belonging to other Switch games in the same folder.

## Usage

```text
ceusimport [--title-keys <title.keys>] <prod.keys> <out dir> <package.xci|nsp|nsz|xcz>...
```

### Working example

```powershell
dotnet run --project tools/ceusimport -- `
  --title-keys "D:\Switch\title.keys" `
  "D:\Switch\prod.keys" `
  "extracted" `
  "D:\Switch\Pokemon Legends Arceus[01001F5010DFA000][US][v0].nsp" `
  "D:\Switch\Pokemon Legends Arceus [01001F5010DFA800][v262144].nsp"
```

> [!NOTE]
> `tools/ceusimport/ceusimport.csproj` targets `net8.0`. If only a newer .NET runtime (such as .NET 10 or 11) is installed locally, set `DOTNET_ROLL_FORWARD=Major` in your shell before invoking `dotnet run` or the built DLL.

## Options and arguments

| Argument | Required | Description |
|---|---|---|
| `--title-keys <file>` | No | Explicit path to a `title.keys` file. When omitted, `ceusimport` uses tickets embedded in the packages first, then falls back to `title.keys` or `title.keys.txt` next to `<prod.keys>`. |
| `<prod.keys>` | Yes | Path to a complete `prod.keys` dumped from your Switch (must contain `header_key` and the master keys required by the base game and update). |
| `<out dir>` | Yes | Output directory where extracted game data is written. Created automatically if it does not exist. |
| `<package>...` | Yes (1+) | One or more `.xci`, `.nsp`, `.nsz`, or `.xcz` package paths (base game, update, and optional DLC). |

## Package filtering and error handling

`ceusimport` is designed to work safely when pointed at a folder that contains multiple games or incomplete files:

- **Arceus-only selection**: Only NCAs whose base title ID is `01001F5010DFA000` (base game, update `+0x800`, and DLC `+0x1000 + n`) are imported. Other Switch titles in the same folder—including Pokémon Legends Z-A (`0100F43008C44000`)—are ignored.
- **Per-package resilience**: Errors while opening or reading a package (corrupt or truncated `.xci`/`.nsp`/`.nsz`/`.xcz`, missing keys, I/O errors) are caught per package, logged as `skipping <filename>: <reason>`, and recorded while `ceusimport` continues scanning the remaining packages.
- **Fast `.ncz` header peeking**: Before decompressing an `.ncz` entry, `ceusimport` reads its unencrypted-layout `0x4000`-byte NCA header to check the title ID. `.ncz` entries that do not belong to Pokémon Legends: Arceus are skipped without decompressing them to disk.
- **Clear failure reporting**:
  - If the Arceus base game is not found, `ceusimport` exits `1` and includes the names and reasons of any skipped packages in the final `error:` line.
  - If the Arceus base game is found without a readable update, and a skipped package looks like an Arceus update (by peeked title ID `01001F5010DFA800`, patch NCA header, filename matching `01001f5010dfa800` or `arceus` + `update`/`v262144`/`1.1.1`, or a missing-key error on an Arceus-named file), `ceusimport` exits `1` and names the damaged update rather than silently importing the unpatched base game.

## Output

On success (`exit 0`), `ceusimport` writes:

- `<out dir>/exefs/` — extracted ExeFS files (`main`, `sdk`, `subsdk0`, `subsdk1`, `main.npdm`, etc.), taken from the update when one is present, otherwise from the base game.
- `<out dir>/romfs.bin` — the base RomFS image, with the update BKTR patch applied when an update package is present.
- `<out dir>/aoc/<title id>.bin` — one RomFS image per DLC package, created only when DLC is present.

### Stdout protocol

- `skipping <filename>: <reason>` — emitted when an unreadable or damaged package is skipped during scanning.
- `progress <bytes done> <bytes total>` — progress updates emitted while expanding `.ncz` files and writing `romfs.bin` / DLC images.
- `done: update <applied|none>, <n> DLC` — final line on success.
- `error: <reason>` — final line on failure (paired with exit code `1`).

## Testing

Run the automated end-to-end test suite:

```powershell
python tools/test_ceusimport.py
```

`tools/test_ceusimport.py` builds `tools/ceusimport/ceusimport.csproj` (requiring zero warnings) and runs the compiled binary against temporary synthetic Switch packages to verify CLI validation, `prod.keys` checks, Arceus-over-other-games selection, `.ncz` header peeking, skipping damaged unrelated packages, and failing cleanly when a damaged Arceus update is present.

## Limits

- Only **Pokémon Legends: Arceus** (`01001F5010DFA000`) is supported.
- Standalone game updates must be provided as `.nsp` or `.nsz` (a cartridge `.xci`/`.xcz` update is accepted only when bundled with the base game in the same cartridge image).
- Temporary files created during `.ncz` decompression are placed in `<out dir>` and deleted automatically on close; `<out dir>` must have enough free disk space for any compressed Arceus `.ncz` being expanded.
- Encrypted packages without an embedded ticket require `title.keys` (via `--title-keys` or alongside `prod.keys`).
