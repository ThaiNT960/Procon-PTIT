param(
    [Parameter(Mandatory=$true)][ValidatePattern('^[A-Za-z0-9_-]{1,128}$')][string]$Match,
    [string]$Origin = 'https://procon.ptit.edu.vn',
    [string]$Token = '',
    [ValidateSet('auto','relay')][string]$Transport = 'auto',
    [switch]$CheckOnly
)
$ErrorActionPreference = 'Stop'
$diagnosticClock = [Diagnostics.Stopwatch]::StartNew()
$launchDirectory = $null
$launchStage = 'initializing'
$previousLaunchLog = $env:HEXUDON_LAUNCH_LOG
$previousRelayLog = $env:HEXUDON_RELAY_LOG
function Write-LaunchEvent([string]$Event, [hashtable]$Fields = @{}) {
    if (!$launchDirectory) { return }
    try {
        $record = @{event=$Event; utc=[DateTime]::UtcNow.ToString('o'); elapsedMs=$diagnosticClock.ElapsedMilliseconds}
        foreach($entry in $Fields.GetEnumerator()) { $record[$entry.Key]=$entry.Value }
        $line = ConvertTo-Json -InputObject $record -Compress -Depth 5
        [IO.File]::AppendAllText((Join-Path $launchDirectory 'launcher.jsonl'),$line+[Environment]::NewLine,[Text.UTF8Encoding]::new($false))
    } catch { Write-Warning 'Launcher diagnostic write failed; continuing without this event.' }
}
try {
    $launchDirectory = Join-Path $PSScriptRoot ('telemetry/_launches/'+$Match+'-'+[guid]::NewGuid().ToString('N'))
    $null = New-Item -ItemType Directory -Path $launchDirectory -Force
    $env:HEXUDON_LAUNCH_LOG = Join-Path $launchDirectory 'launcher.jsonl'
    $env:HEXUDON_RELAY_LOG = Join-Path $launchDirectory 'relay.jsonl'
    Write-LaunchEvent 'launcher-start' @{match=$Match; transport=$Transport; checkOnly=[bool]$CheckOnly; project=$PSScriptRoot}
    Write-Output "Launch diagnostics: $launchDirectory"
} catch { $launchDirectory=$null; Write-Warning 'Cannot create launcher diagnostics; continuing.' }
try {
$launchStage = 'load-config'

# Tự động đọc file .env nếu tồn tại
$envFile = Join-Path $PSScriptRoot '.env'
if (Test-Path $envFile) {
    Get-Content $envFile | ForEach-Object {
        $line = $_.Trim()
        if ($line -and !$line.StartsWith('#') -and $line.Contains('=')) {
            $parts = $line.Split('=', 2)
            $key = $parts[0].Trim()
            $val = $parts[1].Trim().Trim('"').Trim("'")
            if ($key -and [string]::IsNullOrWhiteSpace([System.Environment]::GetEnvironmentVariable($key))) {
                [System.Environment]::SetEnvironmentVariable($key, $val)
            }
        }
    }
}

if (![string]::IsNullOrWhiteSpace($Token)) {
    $env:HEXUDON_TOKEN = $Token
}

$parsedOrigin = [uri]$Origin
if ($parsedOrigin.Scheme -ne 'https' -or $parsedOrigin.UserInfo -or
    $parsedOrigin.AbsolutePath -ne '/' -or $parsedOrigin.Query -or $parsedOrigin.Fragment) {
    throw 'Use an HTTPS origin without credentials or path.'
}
if (!$CheckOnly -and [string]::IsNullOrWhiteSpace($env:HEXUDON_TOKEN)) {
    throw 'Set HEXUDON_TOKEN in .env or via -Token parameter before running the bot.'
}
Write-LaunchEvent 'configuration-ready' @{origin=$parsedOrigin.GetLeftPart([UriPartial]::Authority); tokenPresent=![string]::IsNullOrWhiteSpace($env:HEXUDON_TOKEN)}
Push-Location $PSScriptRoot
$relay = $null
$oldRelayKey = $env:HEXUDON_RELAY_KEY
$oldToken = $env:HEXUDON_TOKEN
$oldTelemetryDirectory = $env:HEXUDON_TELEMETRY_DIR
try {
    if ([string]::IsNullOrWhiteSpace($env:HEXUDON_TELEMETRY_DIR)) {
        $env:HEXUDON_TELEMETRY_DIR = Join-Path $PSScriptRoot 'telemetry'
    }
    if (!(Test-Path build/HexaUdon.exe) -or !(Test-Path build/http_probe.exe)) {
        throw 'Run ./build.ps1 before creating a match.'
    }
    Write-LaunchEvent 'executables-ready' @{botWriteUtc=(Get-Item build/HexaUdon.exe).LastWriteTimeUtc.ToString('o')}
    Write-Output "Connecting to $Origin for $Match (transport=$Transport)"
    $probe = @{error=12185; timeout=$false; status=0}
    if ($Transport -eq 'auto') {
        $launchStage = 'direct-probe'
        Write-LaunchEvent 'probe-start'
        $probeText = & ./build/http_probe.exe $Origin / 5000
        $probe = $probeText | ConvertFrom-Json
        Write-LaunchEvent 'probe-finished' @{status=$probe.status; error=$probe.error; timeout=$probe.timeout; stage=$probe.stage; serverDate=$probe.serverDate}
    }
    if ($probe.error -eq 0 -and !$probe.timeout -and $probe.status -gt 0) {
        if ($CheckOnly) { Write-Output 'WinHTTP direct HTTPS ready'; return }
        $launchStage = 'bot-direct'
        Write-LaunchEvent 'bot-start' @{transport='direct'}
        & ./build/HexaUdon.exe --http $Origin $Match
        $botExit = $LASTEXITCODE
        Write-LaunchEvent 'bot-exit' @{exitCode=$botExit}
        exit $botExit
    }
    if ($probe.error -notin @(12185,12186)) {
        throw "WinHTTP preflight failed with error $($probe.error)."
    }
    $env:HEXUDON_RELAY_KEY = [guid]::NewGuid().ToString('N')
    if ($CheckOnly) { $env:HEXUDON_TOKEN = 'preflight-unused' }
    $readyPath = Join-Path $PSScriptRoot ('build/relay-' + [guid]::NewGuid().ToString('N') + '.ready')
    $arguments = @('tools/https_relay.py','--origin',$Origin,'--match',$Match,'--port','0')
    $launchStage = 'relay-start'
    Write-LaunchEvent 'relay-start' @{stderrPath=($readyPath+'.err')}
    $relay = Start-Process python -ArgumentList $arguments -PassThru -WindowStyle Hidden -RedirectStandardOutput $readyPath -RedirectStandardError ($readyPath + '.err')
    $readyEnd = [DateTime]::UtcNow.AddSeconds(8)
    $port = 0
    while ([DateTime]::UtcNow -lt $readyEnd -and !$relay.HasExited) {
        if (Test-Path $readyPath) {
            $ready = Get-Content -LiteralPath $readyPath -Raw
            if ($ready -and [int]::TryParse($ready.Trim(), [ref]$port) -and $port -gt 0) { break }
        }
        Start-Sleep -Milliseconds 100
    }
    if ($port -le 0 -or $relay.HasExited) { throw "HTTPS relay preflight failed; see $readyPath.err" }
    Write-LaunchEvent 'relay-ready' @{port=$port}
    Write-Output "Verified HTTPS relay ready (transport=$Transport)."
    if ($CheckOnly) { return }
    $env:HEXUDON_TOKEN = $env:HEXUDON_RELAY_KEY
    $launchStage = 'bot-relay'
    Write-LaunchEvent 'bot-start' @{transport='relay'}
    & ./build/HexaUdon.exe --http "http://127.0.0.1:$port" $Match
    $botExit = $LASTEXITCODE
    Write-LaunchEvent 'bot-exit' @{exitCode=$botExit}
    exit $botExit
} finally {
    if ($null -ne $relay -and !$relay.HasExited) { Stop-Process -Id $relay.Id }
    $env:HEXUDON_RELAY_KEY = $oldRelayKey
    $env:HEXUDON_TOKEN = $oldToken
    $env:HEXUDON_TELEMETRY_DIR = $oldTelemetryDirectory
    Pop-Location
}
} catch {
    # Do not serialize ErrorRecord/command text: it can contain a -Token argument.
    Write-LaunchEvent 'launcher-error' @{stage=$launchStage; exceptionType=$_.Exception.GetType().FullName; line=$_.InvocationInfo.ScriptLineNumber}
    throw
} finally {
    Write-LaunchEvent 'launcher-end' @{stage=$launchStage}
    $env:HEXUDON_LAUNCH_LOG = $previousLaunchLog
    $env:HEXUDON_RELAY_LOG = $previousRelayLog
}
