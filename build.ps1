# Script biên dịch tự động tối ưu hóa (incremental build) cho HexaUdon và http_probe
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    New-Item -ItemType Directory -Force build | Out-Null
    $flags = @('-std=c++17','-O2','-g','-Wall','-Wextra','-Wpedantic','-Iinclude','-Ithird_party')
    $sources = @(Get-ChildItem src/io/*.cpp,src/map/*.cpp,src/solver/*.cpp,src/transport/*.cpp | Sort-Object FullName)
    $linkFlags = @('-static','-static-libgcc','-static-libstdc++','-lwinhttp')
    $headers = @(Get-ChildItem include -Recurse -Filter *.hpp)
    $latestHeader = ($headers | Sort-Object LastWriteTime -Descending | Select-Object -First 1).LastWriteTime
    $objects = @()

    # 1. Biên dịch từng file nguồn thành file object (.o) nếu có thay đổi
    foreach ($source in $sources) {
        $object = Join-Path 'build' ($source.BaseName + '.o')
        if (!(Test-Path $object) -or (Get-Item $object).LastWriteTime -lt $source.LastWriteTime -or (Get-Item $object).LastWriteTime -lt $latestHeader) {
            & g++ @flags -c $source.FullName -o $object
            if ($LASTEXITCODE -ne 0) { throw "Compile failed: $($source.Name)" }
        }
        $objects += $object
    }
    
    # 2. Liên kết HexaUdon.exe (Bot thi đấu chính)
    $mainSource = 'src/main.cpp'
    $mainExe = 'build/HexaUdon.exe'
    if (!(Test-Path $mainExe) -or (Get-Item $mainExe).LastWriteTime -lt (Get-Item $mainSource).LastWriteTime -or (Get-Item $mainExe).LastWriteTime -lt $latestHeader) {
        & g++ @flags $mainSource @objects @linkFlags -o $mainExe
        if ($LASTEXITCODE -ne 0) { throw 'Main build failed' }
    }

    # 3. Liên kết http_probe.exe (Công cụ kiểm tra mạng trước trận)
    $probeSource = 'tools/http_probe.cpp'
    $probeExe = 'build/http_probe.exe'
    if (!(Test-Path $probeExe) -or (Get-Item $probeExe).LastWriteTime -lt (Get-Item $probeSource).LastWriteTime -or (Get-Item $probeExe).LastWriteTime -lt $latestHeader) {
        & g++ @flags $probeSource @objects @linkFlags -o $probeExe
        if ($LASTEXITCODE -ne 0) { throw 'HTTP probe build failed' }
    }
    Write-Output 'Build successful: build/HexaUdon.exe and build/http_probe.exe'
} finally { Pop-Location }
