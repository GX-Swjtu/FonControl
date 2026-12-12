param([switch]$Test,[switch]$Icon,[switch]$Stage,[switch]$Preview)
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    if ($Icon -or !(Test-Path -LiteralPath '.\src\fan.ico')) { & .\src\icon.ps1 }
    $flags = @('-std=c++17','-Os','-s','-static','-Wall','-Wextra','-Wno-cast-function-type','-DNOMINMAX','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-finput-charset=UTF-8','-fexec-charset=UTF-8')
    $libs = @('-lgdiplus','-lhid','-lcfgmgr32','-lshell32','-ladvapi32','-lgdi32','-luser32','-lcomctl32','-ldwmapi')
    $null = New-Item -ItemType Directory -Force -Path '.\build'
    if ($Test) {
        & g++ @flags tests.cpp -o build/tests.exe @libs
        if ($LASTEXITCODE) { throw 'Tests could not be built' }
        & .\build\tests.exe
        if ($LASTEXITCODE) { throw 'Tests failed' }
    }
    & windres src/fan.rc -O coff -o build/fan.res
    if ($LASTEXITCODE) { throw 'Resource build failed' }
    if ($Preview) {
        & g++ @flags -DPANEL_TEST -municode -mwindows src/main.cpp build/fan.res -o build/preview-ui.exe @libs
        if ($LASTEXITCODE) { throw 'Preview build failed' }
        $previewProcess = Start-Process -FilePath '.\build\preview-ui.exe' -WorkingDirectory $PSScriptRoot -PassThru -Wait -WindowStyle Hidden
        if ($previewProcess.ExitCode) { throw "Preview failed ($($previewProcess.ExitCode))" }
        if ((Get-Item -LiteralPath '.\build\layout-check.txt').Length) {
            Get-Content -LiteralPath '.\build\layout-check.txt'
            throw 'Text overflow in preview'
        }
        Write-Output 'PASS native rendering and text bounds'
    }
    $out = if ($Stage) { 'build\FonControl.exe' } else { 'FonControl.exe' }
    & g++ @flags -municode -mwindows src/main.cpp build/fan.res -o $out @libs
    if ($LASTEXITCODE) { throw 'Build failed' }
    Get-Item -LiteralPath $out | Select-Object FullName,Length
} finally { Pop-Location }
