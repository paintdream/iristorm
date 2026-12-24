param(
    [string]$Distro = "Debian-WSL1",
    [string]$Model = "rc11",
    [string]$Test = ""
)

$ErrorActionPreference = "Stop"
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot  = (Resolve-Path (Join-Path $scriptDir "..\..")).Path

function Convert-ToWslPath([string]$winPath) {
    $drive = $winPath.Substring(0, 1).ToLower()
    $rest  = $winPath.Substring(2).Replace("\", "/")
    return "/mnt/$drive$rest"
}

$wslRepo = Convert-ToWslPath $repoRoot
$wslDir  = "$wslRepo/verify/genmc"
$wslSrc  = "$wslRepo/src"

$tests = if (-not [string]::IsNullOrWhiteSpace($Test)) {
    @((Get-Item (Join-Path $scriptDir $Test)))
} else {
    Get-ChildItem -Path $scriptDir -Filter "test_*.cpp" | Sort-Object Name
}

foreach ($t in $tests) {
    $name = $t.BaseName
    $extraFlags = ""
    $flagLine = Select-String -Path $t.FullName -Pattern "^\s*//\s*GENMC_FLAGS:\s*(.+)$" | Select-Object -First 1
    if ($flagLine) {
        $extraFlags = $flagLine.Matches[0].Groups[1].Value.Trim()
    }
    Write-Host "=== Running GenMC (--$Model): $name ==="
    $cmd = "set -e; " +
           "clang++ -std=c++17 -O0 -Xclang -disable-O0-optnone -fno-exceptions -fno-use-cxa-atexit -emit-llvm -S -I$wslSrc -I$wslDir $wslDir/$($t.Name) -o /tmp/${name}_raw.ll; " +
           "opt-19 -S -inline-threshold=10000 -passes='cgscc(inline),function(lower-constant-intrinsics,sroa,sccp,simplifycfg,dce)' /tmp/${name}_raw.ll -o /tmp/${name}_opt.ll; " +
           "python3 $wslDir/lower_mem_intrinsics.py /tmp/${name}_opt.ll /tmp/${name}.ll; " +
           "genmc --$Model --disable-estimation $extraFlags /tmp/${name}.ll"
    wsl -d $Distro -- bash -c $cmd
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
}

Write-Host "ALL $($tests.Count) GENMC TESTS PASSED (--$Model)."
