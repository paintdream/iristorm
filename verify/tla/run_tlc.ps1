param(
    [string]$Config = "iris_warp_v1.cfg",
    [string]$Spec = "",
    [string]$JarPath = "",
    [int]$Workers = 8,
    [switch]$All
)

$ErrorActionPreference = "Stop"
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path

if ([string]::IsNullOrWhiteSpace($JarPath)) {
    $cacheDir = Join-Path $env:LOCALAPPDATA "iris-verify"
    New-Item -ItemType Directory -Force -Path $cacheDir | Out-Null
    $JarPath = Join-Path $cacheDir "tla2tools.jar"
    if (-not (Test-Path $JarPath)) {
        Write-Host "Downloading tla2tools.jar to $JarPath ..."
        curl.exe -fSL "https://github.com/tlaplus/tlaplus/releases/latest/download/tla2tools.jar" -o $JarPath
    }
}

function Invoke-TlcConfig([string]$cfgPath, [string]$specOverride) {
    $cfgName = [System.IO.Path]::GetFileNameWithoutExtension($cfgPath)
    $specPath = $specOverride
    if ([string]::IsNullOrWhiteSpace($specPath)) {
        if ($cfgName -like "iris_warp_2warp*") {
            $specPath = Join-Path $scriptDir "iris_warp_2warp.tla"
        } elseif ($cfgName -like "iris_worker_wake*") {
            $specPath = Join-Path $scriptDir "iris_worker_wake.tla"
        } elseif ($cfgName -like "iris_lua_object*") {
            $specPath = Join-Path $scriptDir "iris_lua_object.tla"
        } elseif ($cfgName -like "iris_lua_coro*") {
            $specPath = Join-Path $scriptDir "iris_lua_coro.tla"
        } else {
            $specPath = Join-Path $scriptDir "iris_warp.tla"
        }
    } elseif (-not (Test-Path $specPath)) {
        $specPath = Join-Path $scriptDir $specPath
    }

    $metaDir = Join-Path ([System.IO.Path]::GetTempPath()) ("tlc_meta_" + $cfgName)
    $workerArg = if ($Workers -gt 0) { "$Workers" } else { "8" }

    Write-Host "=== Running TLC: spec=$specPath cfg=$cfgPath workers=$workerArg ==="
    java -Xmx4G -XX:+UseParallelGC -cp $JarPath tlc2.TLC `
        -workers $workerArg `
        -deadlock `
        -cleanup `
        -metadir $metaDir `
        -config $cfgPath `
        $specPath

    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
}

if ($All) {
    $configs = Get-ChildItem -Path $scriptDir -Filter "*.cfg" | Sort-Object Name
    foreach ($c in $configs) {
        Invoke-TlcConfig -cfgPath $c.FullName -specOverride ""
    }
    Write-Host "ALL $($configs.Count) TLC CONFIGS PASSED."
    exit 0
}

$cfgFile = if (Test-Path $Config) { $Config } else { Join-Path $scriptDir $Config }
if (-not (Test-Path $cfgFile)) {
    throw "Config file not found: $cfgFile"
}
Invoke-TlcConfig -cfgPath $cfgFile -specOverride $Spec
