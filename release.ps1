param([Parameter(Mandatory)][string]$Tag)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    if ($Tag -cnotmatch '^v(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})\.(0|[1-9][0-9]{0,2})$' -or $Tag -eq 'v0.0.0') {
        throw 'Expected vMAJOR.MINOR.PATCH'
    }
    $version = $Tag.Substring(1)
    $defs = Get-Content -LiteralPath '.\src\version.h'
    if ($defs -cnotcontains ('#define FC_VERSION "' + $version + '"') -or
        $defs -cnotcontains ('#define FC_RESOURCE_VERSION ' + $version.Replace('.', ',') + ',0')) {
        throw 'Release tag must match both version definitions in src/version.h'
    }
    $target = & g++ -dumpmachine
    if ($LASTEXITCODE -or $target -notlike 'x86_64*w64*mingw*') { throw 'Expected MinGW-w64 x64' }
    & .\build.ps1 -Test -Stage
    if ($LASTEXITCODE) { throw 'Native build or regression tests failed' }
    & python -B -X utf8 -m unittest -v test_review
    if ($LASTEXITCODE) { throw 'Log review tests failed' }
    & python -B -X utf8 .\data\check.py
    if ($LASTEXITCODE) { throw 'Invalid public dataset' }
    $exe = Get-Item -LiteralPath '.\build\FonControl.exe'
    if ($exe.VersionInfo.FileVersion -cne $version) { throw 'EXE version mismatch' }
    $null = New-Item -ItemType Directory -Force -Path '.\dist'
    $name = "FonControl-$Tag-win64.zip"
    $zip = Join-Path $PWD "dist\$name"
    Compress-Archive -LiteralPath $exe.FullName,'.\LICENSE','.\README.md' -DestinationPath $zip -Force
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zip).Hash.ToLowerInvariant()
    "$hash  $name" | Set-Content -Encoding ascii -LiteralPath "$zip.sha256"
    Write-Output "Built $name ($hash)"
} finally { Pop-Location }
