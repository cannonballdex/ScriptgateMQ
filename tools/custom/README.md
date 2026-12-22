# tools/custom

Release tooling for Scriptgate MQ.

| File | What it is |
|---|---|
| `Build-Release.ps1` | Builds `src\MacroQuest.sln` and the extra plugins shipped in the zip (MQ2DanNet), Release x64, from a clean checkout in a neutral folder (default `C:\src\ScriptgateMQ`). |
| `Package-Release.ps1` | Makes the release zip from that build: program files and default data only, plus the player plugin installer, and checks every file before the zip is made. |
| `plugin-commits.txt` | `folder \| commit \| remote` for each plugin repository the release was built and tested with. The player plugin installer (`tools\player\Install-Plugins.ps1`) builds each plugin at the commit recorded here. |

## Building a release

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\custom\Build-Release.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tools\custom\Package-Release.ps1 -Version 2026.12.21
```

The extra plugins must be cloned into `plugins\` at the commits in `plugin-commits.txt` first.
