# Check The Download

Extract the **whole install ZIP** into a new folder on your computer. Leave the `.vpk` intact. The ZIP's `SHA256SUMS` lists every bundled file, including the VPK, the guides and the source.

## Optional Offline Checker

If you have Python 3, open Terminal or PowerShell in the extracted folder and run:

```powershell
# Windows
py -3 tools\check-files.py
```

```sh
# macOS or Linux
python3 tools/check-files.py
```

The checker reads local files only. It doesn't connect to the internet or the Vita, install anything, repair files, or touch games or saves. `PASS` means every file listed in `SHA256SUMS` matches. If a file is missing or changed, extract a fresh copy into a new folder before installing.

## Without Python

Check the VPK with your computer's built-in command and compare the result with its line in `SHA256SUMS` (letter case doesn't matter):

| Computer | Command, from the extracted folder |
| --- | --- |
| Windows PowerShell | `Get-FileHash -Algorithm SHA256 Melee-HD-Vita.vpk` |
| macOS Terminal | `shasum -a 256 Melee-HD-Vita.vpk` |
| Linux Terminal | `sha256sum Melee-HD-Vita.vpk` |

A matching checksum shows the files are the ones that were published; it doesn't check your game file. Get packages only from the project's [release page](https://github.com/CBOC-Vita-Lab/melee-hd/releases/latest).
