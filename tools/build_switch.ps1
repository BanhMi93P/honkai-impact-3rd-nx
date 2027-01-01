$ErrorActionPreference = 'Stop'

$proj = Split-Path -Parent $PSScriptRoot
$tmp  = Join-Path $proj '.tmp'
$outDir = Join-Path $proj 'switch\Honkai-Impact-3rd-nx'
New-Item -ItemType Directory -Force -Path $tmp, (Join-Path $tmp 'build-deko3d'), $outDir | Out-Null

$env:TMP = $tmp
$env:TEMP = $tmp
$env:DEVKITPRO = '/opt/devkitpro'
$env:PATH = "C:\devkitPro\devkitA64\bin;C:\devkitPro\tools\bin;C:\devkitPro\msys2\usr\bin;$env:PATH"

$jpgPath = Join-Path $proj 'resources\icon_256.jpg'
if (-not (Test-Path -LiteralPath $jpgPath)) {
    python (Join-Path $PSScriptRoot 'prep_assets.py')
    if ($LASTEXITCODE -ne 0) { throw "prep_assets.py failed" }
}

# Map virtual drive K: to avoid spaces / '!' in GNU make paths
if (-not (Test-Path 'K:\Makefile')) {
    & subst.exe K: $proj
    if ($LASTEXITCODE -ne 0) { throw "subst K: failed" }
}

Push-Location 'K:\'
try {
    & make -j8 @args
    if ($LASTEXITCODE -ne 0) { throw "make failed with exit code $LASTEXITCODE" }

    $nacp = Join-Path $tmp 'Honkai-Impact-3rd-nx.nacp'
    $elf  = Join-Path $tmp 'Honkai-Impact-3rd-nx.elf'
    $nro  = Join-Path $outDir 'Honkai-Impact-3rd-nx.nro'

    if ((Test-Path -LiteralPath $nacp) -and (Test-Path -LiteralPath $elf)) {
        # Patch exact UTF-8 Title ("Honkai Impact 3rd") and Author ("Bánh Mì") in all 16 NACP slots
        $nacpBytes   = [System.IO.File]::ReadAllBytes($nacp)
        $titleBytes  = [System.Text.Encoding]::UTF8.GetBytes("Honkai Impact 3rd")
        $authorBytes = [byte[]](0x42, 0xC3, 0xA1, 0x6E, 0x68, 0x20, 0x4D, 0xC3, 0xAC)
        for ($i = 0; $i -lt 16; $i++) {
            $tOff = $i * 0x300
            [Array]::Clear($nacpBytes, $tOff, 0x200)
            [Array]::Copy($titleBytes, 0, $nacpBytes, $tOff, $titleBytes.Length)
            $aOff = $tOff + 0x200
            [Array]::Clear($nacpBytes, $aOff, 0x100)
            [Array]::Copy($authorBytes, 0, $nacpBytes, $aOff, $authorBytes.Length)
        }
        [System.IO.File]::WriteAllBytes($nacp, $nacpBytes)

        # Rewrite Windows GCC / MSYS2 .gcda paths to FAT32-safe forward-slash Switch paths
        @'
import re, sys
elf_path = sys.argv[1]
data = open(elf_path, "rb").read()
pat = re.compile(rb"(?:[A-Za-z]:[/\\]devkitPro[/\\]msys2)?/switch/Honkai-Impact-3rd-nx/pgo[/\\][^\x00]+\.gcda\x00")
cnt = 0
def repl(m):
    global cnt
    orig = m.group(0)
    raw_name = orig[:-1]
    base = raw_name.rsplit(b"\\", 1)[-1].rsplit(b"/", 1)[-1]
    fixed = b"/switch/Honkai-Impact-3rd-nx/pgo/" + base + b"\x00"
    if len(fixed) > len(orig):
        raise SystemExit(f"PGO path too long: {fixed!r} > {len(orig)}")
    if fixed != orig[:-len(orig)+len(fixed)]:
        cnt += 1
    elif len(orig) != len(fixed):
        cnt += 1
    return fixed + b"\x00" * (len(orig) - len(fixed))
new_data = pat.sub(repl, data)
if cnt > 0:
    bad = re.findall(rb"[A-Za-z0-9_./:\\! -]*[\\:][A-Za-z0-9_./:\\! -]*\.gcda\x00", new_data)
    if bad:
        raise SystemExit(f"PGO bad remaining .gcda paths: {bad[:5]}")
    open(elf_path, "wb").write(new_data)
    print(f"PGO_PATCHED={cnt} .gcda paths -> /switch/Honkai-Impact-3rd-nx/pgo/<name>.gcda")
'@ | python - $elf
        if ($LASTEXITCODE -ne 0) { throw "PGO .gcda path patch failed" }

        & elf2nro $elf $nro "--icon=$jpgPath" "--nacp=$nacp"
        if ($LASTEXITCODE -ne 0) { throw "elf2nro failed with exit code $LASTEXITCODE" }
    }

    if (Test-Path -LiteralPath $nro) {
        $sz = (Get-Item -LiteralPath $nro).Length / 1MB
        Write-Output ("BUILD OK: {0} ({1:N2} MB)" -f $nro, $sz)
    }
} finally {
    Pop-Location
}
