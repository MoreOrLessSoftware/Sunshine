# Run by Sunshine once a traced session's trace is complete, with the client's pacing trace in it when the client sent
# one. Analyses each latency test filmed during the session again, now with the session's frame log and the client's
# trace, so the report breaks the latency down by stage, and attaches the reports to the session.

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'common.ps1')

$traceId = $env:SUNSHINE_SESSION_TRACE_ID
$traceDir = $env:SUNSHINE_SESSION_TRACE_DIR
$outDir = $env:SUNSHINE_SESSION_TRACE_OUTPUT_DIR
$analyzer = Join-Path $dataDir 'latency-analyzer.exe'

# A name Sunshine keeps in an attachment: letters, digits, '.', '-' and '_', not starting with '.'
function ConvertTo-SafeName([string]$name) {
    $safe = $name -replace '[^A-Za-z0-9._-]', '_'
    if ($safe.StartsWith('.')) { $safe = '_' + $safe.Substring(1) }
    return $safe
}

# A summary figure in ms to show, with its 90th percentile as the detail when there is one
function New-Value([string]$label, $median, $p90) {
    $value = @{ label = $label; value = ('{0:0.0} ms' -f [double]$median) }
    if ($null -ne $p90) { $value.detail = 'p90 {0:0.0} ms' -f [double]$p90 }
    return $value
}

function Write-Result($items) {
    $result = @{ title = 'Latency test'; link_label = 'Open report'; items = @($items) }
    ConvertTo-Json -InputObject $result -Depth 6 -Compress | Set-Content -LiteralPath $env:SUNSHINE_PLUGIN_RESULT_FILE -Encoding UTF8
}

# When the session ran, for recordings made without a note of it (the test app wasn't started for this session)
$session = Get-Content -LiteralPath (Join-Path $traceDir 'session.json') -Raw | ConvertFrom-Json
$started = [DateTimeOffset]::FromUnixTimeMilliseconds([long]$session.started_unix_ms).LocalDateTime
$ended = if ($session.ended_unix_ms) { [DateTimeOffset]::FromUnixTimeMilliseconds([long]$session.ended_unix_ms).LocalDateTime } else { Get-Date }

# The test app saves results next to itself when it can write there, otherwise in Documents\Latency Cam
$roots = @(
    (Join-Path $dataDir 'results'),
    (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'Latency Cam')
) | Where-Object { Test-Path -LiteralPath $_ -PathType Container }

$runs = @()
foreach ($root in $roots) {
    foreach ($dir in Get-ChildItem -LiteralPath $root -Directory) {
        $video = Get-ChildItem -LiteralPath $dir.FullName -Filter '*.mp4' | Where-Object {
            Test-Path -LiteralPath (Join-Path $dir.FullName ($_.BaseName + '.camera.json'))
        } | Select-Object -First 1
        if (-not $video) { continue }

        $notePath = Join-Path $dir.FullName ($video.BaseName + '.session-trace.json')
        if (Test-Path -LiteralPath $notePath) {
            $note = Get-Content -LiteralPath $notePath -Raw | ConvertFrom-Json
            if ($note.id -ne $traceId) { continue }
        } elseif ($video.LastWriteTime -ge $started -and $video.LastWriteTime -le $ended.AddMinutes(1)) {
            # Filmed during the session: note it, so the analyzer finds the session now and later
            $note = @{ id = $traceId; dir = $traceDir }
            ConvertTo-Json -InputObject $note -Compress | Set-Content -LiteralPath $notePath -Encoding UTF8
        } else {
            continue
        }
        $runs += [pscustomobject]@{ Dir = $dir; Video = $video }
    }
}

if ($runs.Count -eq 0) {
    Write-Output "No latency test was filmed during session $traceId"
    Write-Result @()
    exit 0
}
if (-not (Test-Path -LiteralPath $analyzer)) {
    throw "latency-analyzer isn't installed at $analyzer; uninstall and reinstall this plugin"
}

# Built from its code, as Windows PowerShell reads this file as ANSI
$arrow = [char]0x2192

$items = @()
foreach ($run in $runs) {
    $name = $run.Video.BaseName
    Write-Output "Analysing $name again with session $traceId"
    # The analyzer reports its progress on stderr, which Windows PowerShell turns into errors that 'Stop' would end
    # this script on
    $ErrorActionPreference = 'Continue'
    & $analyzer $run.Dir.FullName --session-trace $traceDir 2>&1 | ForEach-Object { "$_" }
    $exitCode = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    if ($exitCode -ne 0) {
        Write-Output "The analysis of $name failed with exit code $exitCode"
        continue
    }

    # The report and what it shows, under names Sunshine keeps; the report refers to its images by name
    $safeRun = ConvertTo-SafeName $name
    $target = Join-Path $outDir $safeRun
    New-Item -ItemType Directory -Path $target -Force | Out-Null
    $report = Join-Path $run.Dir.FullName "$name.report.html"
    $html = if (Test-Path -LiteralPath $report) { Get-Content -LiteralPath $report -Raw -Encoding UTF8 } else { $null }
    foreach ($file in Get-ChildItem -LiteralPath $run.Dir.FullName -File | Where-Object { $_.Extension -in '.png', '.jpg', '.json' -and $_.Name -notlike '*.camera.json' }) {
        $safeFile = ConvertTo-SafeName $file.Name
        Copy-Item -LiteralPath $file.FullName -Destination (Join-Path $target $safeFile)
        if ($html -and $safeFile -ne $file.Name) {
            $html = $html.Replace($file.Name, $safeFile)
        }
    }
    $link = $null
    if ($html) {
        $reportName = ConvertTo-SafeName "$name.report.html"
        [IO.File]::WriteAllText((Join-Path $target $reportName), $html, [Text.UTF8Encoding]::new($false))
        $link = "$safeRun/$reportName"
    }

    $values = @()
    $summaryPath = Join-Path $run.Dir.FullName "$name.summary.json"
    if (Test-Path -LiteralPath $summaryPath) {
        $summary = Get-Content -LiteralPath $summaryPath -Raw | ConvertFrom-Json
        if ($summary.frames) {
            $values += New-Value "host present $arrow photon" $summary.frames.median $summary.frames.p90
        }
        $stages = @{}
        if ($summary.pipeline) {
            foreach ($stage in $summary.pipeline.stages) { $stages[$stage.label] = $stage }
        }
        foreach ($wanted in @(
            @{ label = "capture $arrow client present"; stage = "capture -> client present (Moonlight's capture to present)" },
            @{ label = 'network'; stage = 'network: last sent -> last packet' },
            @{ label = "client present $arrow photon"; stage = 'client present -> photon, to white' }
        )) {
            $stage = $stages[$wanted.stage]
            if ($stage) { $values += New-Value $wanted.label $stage.median $stage.p90 }
        }
    }
    $items += @{ name = $name; values = $values; link = $link }
}

Write-Result $items
