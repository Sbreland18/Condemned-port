# Rebuild XenonRecomp (tools/XenonRecomp) and regenerate recomp/generated.
# Prints a summary of unsupported instructions and other recompiler errors.
param([switch]$NoBuild)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$vc   = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
$bld  = Join-Path $root 'build\xenonrecomp'
$out  = Join-Path $root 'recomp\generated'
$log  = Join-Path $root 'build\xenonrecomp_run.log'

if (-not $NoBuild) {
    $cmd = "call `"$vc`" >nul && set PATH=C:\Program Files\LLVM\bin;%PATH% && cmake --build `"$bld`" --config Release"
    cmd /c $cmd | Select-Object -Last 3
    if ($LASTEXITCODE -ne 0) { throw "XenonRecomp build failed" }
}

if (Test-Path $out) { Get-ChildItem -LiteralPath $out -File | Remove-Item -Force }
New-Item -ItemType Directory -Force $out | Out-Null

Push-Location (Join-Path $root 'tools')
& (Join-Path $bld 'XenonRecomp\XenonRecomp.exe') (Join-Path $root 'tools\config.toml') (Join-Path $root 'tools\XenonRecomp\XenonUtils\ppc_context.h') *> $log
$code = $LASTEXITCODE
Pop-Location

$lines = Get-Content $log | Where-Object { $_ -notmatch '^Recompiling functions' }
$u  = $lines | Select-String 'Unrecognized instruction at \w+: (\S+)' | ForEach-Object { $_.Matches[0].Groups[1].Value }
$sw = $lines | Select-String 'Switch case at (\w+)' | ForEach-Object { $_.Matches[0].Groups[1].Value }
$funcs = (Select-String -Path (Join-Path $out 'ppc_func_mapping.cpp') -Pattern '^\s*\{ 0x[0-9A-F]+, ').Count
$sub0  = (Select-String -Path (Join-Path $out 'ppc_func_mapping.cpp') -Pattern '\{ 0x0, sub_0 \}').Count
"exit=$code  functions=$funcs  sub_0=$sub0"
"unrecognized: $($u.Count) total, $(($u | Sort-Object -Unique).Count) distinct"
($u | Group-Object | Sort-Object Count -Descending | ForEach-Object { "$($_.Name)=$($_.Count)" }) -join ', '
"switch errors: $($sw.Count) ($(($sw | Sort-Object -Unique).Count) tables)"
"undecodable: $(($lines | Select-String 'Unable to decode').Count)"
$other = $lines | Where-Object { $_ -notmatch 'Unrecognized instruction|Switch case at|Unable to decode' }
if ($other) { "other output:"; $other | Select-Object -First 10 }
