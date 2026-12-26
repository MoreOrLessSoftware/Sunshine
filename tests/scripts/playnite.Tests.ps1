# Runs the Playnite plugin's scripts against a stand-in for its extension's pipe.

BeforeAll {
    $script:plugin = Join-Path $PSScriptRoot '..\..\src_assets\windows\assets\plugins\playnite'

    # Runs a script while a server answers its request with the given lines, then closes. WAIT pauses the server.
    function Invoke-WithPlaynite([string]$name, [string[]]$answers, [hashtable]$variables = @{}) {
        $pipe = "Sunshine.Playnite.Test.$([guid]::NewGuid())"
        $server = Start-Job -ArgumentList $pipe, $answers {
            param($pipe, $answers)
            $stream = New-Object System.IO.Pipes.NamedPipeServerStream($pipe, 'InOut', 1, 'Byte', 'Asynchronous')
            $stream.WaitForConnection()
            $request = (New-Object System.IO.StreamReader($stream)).ReadLine()
            foreach ($answer in $answers) {
                if ($answer -eq 'WAIT') {
                    Start-Sleep -Seconds 3
                    continue
                }
                $bytes = [Text.Encoding]::UTF8.GetBytes("$answer`n")
                $stream.Write($bytes, 0, $bytes.Length)
            }
            try { $stream.WaitForPipeDrain() } catch { }
            $stream.Dispose()
            $request
        }
        $all = @{
            SUNSHINE_PLAYNITE_PIPE = $pipe
            SUNSHINE_PLUGIN_LAUNCH_ARGS = '{"game":"Pok\u00e9mon"}'
            SUNSHINE_PLUGIN_OPT_START_TIMEOUT = '30'
            SUNSHINE_PLUGIN_OPT_CLOSE_GAME = 'true'
        }
        foreach ($key in $variables.Keys) { $all[$key] = $variables[$key] }
        foreach ($key in $all.Keys) { Set-Item "env:$key" $all[$key] }
        try {
            # Without the pipe, the script would start Playnite
            $until = (Get-Date).AddSeconds(20)
            while (-not ([IO.Directory]::GetFiles('\\.\pipe\') -like "*$pipe")) {
                if ((Get-Date) -gt $until) { throw 'The stand-in for Playnite did not start' }
                Start-Sleep -Milliseconds 100
            }
            $output = & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $plugin $name) 2>&1 | Out-String
            $code = $LASTEXITCODE
        } finally {
            foreach ($key in $all.Keys) { Remove-Item "env:$key" }
        }
        # Windows PowerShell wraps error lines
        $output = $output -replace '\s+', ' '
        [pscustomobject]@{ Code = $code; Output = $output; Request = ($server | Wait-Job -Timeout 10 | Receive-Job | ConvertFrom-Json) }
        $server | Remove-Job -Force
    }
}

Describe 'launch.ps1' {
    It 'ends when the game does' {
        $run = Invoke-WithPlaynite 'launch.ps1' '{"type":"found","id":"1","name":"X"}', '{"type":"started","pid":0}', '{"type":"stopped"}'
        $run.Code | Should -Be 0
        $run.Request.type | Should -Be 'start'
        $run.Request.game | Should -Be "Pok$([char]0xe9)mon"
        $run.Output | Should -Match 'The game ended'
    }

    It 'gives Playnite time to turn HDR off only when it does' {
        (Invoke-WithPlaynite 'launch.ps1' '{"type":"started","pid":0}', '{"type":"stopped","restoring":false}').Output | Should -Not -Match 'HDR'
        $run = Invoke-WithPlaynite 'launch.ps1' '{"type":"started","pid":0}', '{"type":"stopped","restoring":true}'
        $run.Code | Should -Be 0
        $run.Output | Should -Match 'turn HDR off'
    }

    It 'fails with the reason Playnite gives' {
        $run = Invoke-WithPlaynite 'launch.ps1' '{"type":"error","message":"No such game"}'
        $run.Code | Should -Not -Be 0
        $run.Output | Should -Match 'No such game'
    }

    It 'fails when the start is cancelled' {
        (Invoke-WithPlaynite 'launch.ps1' '{"type":"cancelled"}').Code | Should -Not -Be 0
    }

    It 'fails when the game takes too long to start' {
        $run = Invoke-WithPlaynite 'launch.ps1' '{"type":"found","id":"1","name":"X"}', 'WAIT' @{ SUNSHINE_PLUGIN_OPT_START_TIMEOUT = '1' }
        $run.Code | Should -Not -Be 0
        $run.Output | Should -Match "didn't start within"
    }

    It 'waits for the game itself when Playnite closes' {
        $game = Start-Process ping.exe '-n 8 127.0.0.1' -PassThru -WindowStyle Hidden
        $run = Invoke-WithPlaynite 'launch.ps1' "{`"type`":`"started`",`"pid`":$($game.Id)}"
        $run.Code | Should -Be 0
        $run.Output | Should -Match 'waiting for the game itself'
        $game.HasExited | Should -BeTrue
    }
}

Describe 'launch.ps1 holding the stream back' {
    BeforeEach { $script:readyFile = Join-Path $TestDrive "ready-$([guid]::NewGuid())" }

    It 'lets it start once the game shows' {
        $run = Invoke-WithPlaynite 'launch.ps1' '{"type":"started","pid":0}', '{"type":"shown"}', '{"type":"stopped"}' @{ SUNSHINE_PLUGIN_READY_FILE = $readyFile; SUNSHINE_PLUGIN_OPT_SHOW_WAIT = '30' }
        $run.Code | Should -Be 0
        $run.Output | Should -Match 'The game is on the screen'
        $readyFile | Should -Exist
    }

    It 'lets it start when the game takes too long, and still sees the game end' {
        $run = Invoke-WithPlaynite 'launch.ps1' '{"type":"started","pid":0}', 'WAIT', '{"type":"stopped"}' @{ SUNSHINE_PLUGIN_READY_FILE = $readyFile; SUNSHINE_PLUGIN_OPT_SHOW_WAIT = '1' }
        $run.Code | Should -Be 0
        $run.Output | Should -Match "isn't on the screen after 1 seconds.*The game ended"
        $readyFile | Should -Exist
    }

    It 'does not let it start when the game fails' {
        $run = Invoke-WithPlaynite 'launch.ps1' '{"type":"cancelled"}' @{ SUNSHINE_PLUGIN_READY_FILE = $readyFile; SUNSHINE_PLUGIN_OPT_SHOW_WAIT = '30' }
        $run.Code | Should -Not -Be 0
        $readyFile | Should -Not -Exist
    }
}

Describe 'Stop-Playnite' {
    BeforeAll { . (Join-Path $plugin 'common.ps1') }
    BeforeEach {
        # Never the real Playnite of whoever runs the tests
        $script:standIn = Start-Process ping.exe '-n 60 127.0.0.1' -PassThru -WindowStyle Hidden
        Mock Get-PlayniteProcess { Get-Process -Id $standIn.Id -ErrorAction SilentlyContinue }
    }
    AfterEach { Stop-Process -Id $standIn.Id -Force -ErrorAction SilentlyContinue }

    It 'asks Playnite to exit' {
        Mock Start-Process { $standIn.Kill() } -ParameterFilter { $ArgumentList -eq '--shutdown' }
        Mock Stop-Process { }
        Stop-Playnite 10 | Should -Be 'Closing Playnite'
        Should -Invoke Start-Process -Times 1 -Exactly
        Should -Invoke Stop-Process -Times 0 -Exactly
        $standIn.HasExited | Should -BeTrue
    }

    It 'ends it when it does not exit' {
        Mock Start-Process { }
        Stop-Playnite 1 | Select-Object -Last 1 | Should -Match "didn't exit by itself"
        $standIn.WaitForExit(5000) | Should -BeTrue
    }

    It 'ends it when it cannot be asked' {
        Mock Start-Process { throw 'no' }
        Stop-Playnite 1 | Out-Null
        $standIn.WaitForExit(5000) | Should -BeTrue
    }

    It 'fails when it stays open' {
        Mock Start-Process { }
        Mock Stop-Process { }
        Mock Wait-Process { }
        { Stop-Playnite 1 } | Should -Throw "*couldn't be closed*"
    }

    It 'does nothing when Playnite is not open' {
        Mock Get-PlayniteProcess { }
        Mock Start-Process { }
        Stop-Playnite | Should -BeNullOrEmpty
        Should -Invoke Start-Process -Times 0 -Exactly
    }
}

Describe 'undo.ps1' {
    It 'asks for the game to be closed and waits' {
        $run = Invoke-WithPlaynite 'undo.ps1' '{"type":"found","id":"1","name":"X"}', '{"type":"stopped"}'
        $run.Code | Should -Be 0
        $run.Request.type | Should -Be 'stop'
        $run.Output | Should -Match 'stopped'
    }

    It 'does nothing without a game or with the option off' {
        $undo = Join-Path $plugin 'undo.ps1'
        $env:SUNSHINE_PLAYNITE_PIPE = 'Sunshine.Playnite.Test.None'
        try {
            & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $undo | Should -BeNullOrEmpty
            $env:SUNSHINE_PLUGIN_LAUNCH_ARGS = '{"game":"x"}'
            $env:SUNSHINE_PLUGIN_OPT_CLOSE_GAME = 'false'
            & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $undo | Should -BeNullOrEmpty
        } finally {
            Remove-Item env:SUNSHINE_PLAYNITE_PIPE, env:SUNSHINE_PLUGIN_LAUNCH_ARGS, env:SUNSHINE_PLUGIN_OPT_CLOSE_GAME -ErrorAction SilentlyContinue
        }
    }
}

Describe 'The list of games' {
    BeforeEach {
        # A portable Playnite
        $script:playnite = Join-Path $TestDrive "Playnite $([guid]::NewGuid())"
        $script:data = "$playnite\ExtensionsData\6f0c1d1e-4a57-4c39-9a57-0f3f5b0f5a21"
        New-Item -ItemType Directory -Force $data | Out-Null
        Set-Content "$playnite\Playnite.DesktopApp.exe" ''
        $env:SUNSHINE_PLUGIN_OPT_PLAYNITE_FOLDER = $playnite
        $env:SUNSHINE_PLUGIN_GAMES_FILE = "$playnite\out.json"
    }
    AfterEach { Remove-Item env:SUNSHINE_PLUGIN_OPT_PLAYNITE_FOLDER, env:SUNSHINE_PLUGIN_GAMES_FILE }

    It 'is the one the extension keeps' {
        $list = "{`"games`":[{`"id`":`"1`",`"name`":`"Pok$([char]0xe9)mon`"}]}"
        [IO.File]::WriteAllText("$data\games.json", $list)
        & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $plugin 'games.ps1') | Should -Match 'Listed the games'
        $LASTEXITCODE | Should -Be 0
        [IO.File]::ReadAllText("$playnite\out.json") | Should -BeExactly $list
    }

    It 'fails when the extension has not made one' {
        $output = & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $plugin 'games.ps1') 2>&1 | Out-String
        $LASTEXITCODE | Should -Not -Be 0
        $output -replace '\s+', ' ' | Should -Match "hasn't listed its games yet"
        "$playnite\out.json" | Should -Not -Exist
    }
}

Describe 'install.ps1' {
    BeforeEach {
        # A portable Playnite
        $script:playnite = Join-Path $TestDrive "Playnite $([guid]::NewGuid())"
        $script:data = Join-Path $TestDrive "data $([guid]::NewGuid())"
        New-Item -ItemType Directory -Force $playnite, $data | Out-Null
        Set-Content "$playnite\Playnite.DesktopApp.exe" ''
        $env:SUNSHINE_PLUGIN_OPT_PLAYNITE_FOLDER = $playnite
        $env:SUNSHINE_PLUGIN_DATA_DIR = $data
        # Never closes the real Playnite of whoever runs the tests
        $script:copy = Join-Path $TestDrive "plugin $([guid]::NewGuid())"
        Copy-Item $plugin $copy -Recurse
        Add-Content "$copy\common.ps1" "`nfunction Get-PlayniteProcess { }"
    }
    AfterEach { Remove-Item env:SUNSHINE_PLUGIN_OPT_PLAYNITE_FOLDER, env:SUNSHINE_PLUGIN_DATA_DIR }

    It 'adds the extension that comes with the plugin, and uninstall.ps1 removes it' {
        $extension = "$playnite\Extensions\SunshineLaunch_6f0c1d1e-4a57-4c39-9a57-0f3f5b0f5a21"
        & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$copy\install.ps1" | Out-String | Should -Match 'Installed the extension'
        $LASTEXITCODE | Should -Be 0
        "$extension\SunshineLaunch.dll" | Should -Exist
        "$data\SunshineLaunch.zip" | Should -Not -Exist
        # Built from the source in the repository
        $source = Get-Content (Join-Path $PSScriptRoot '..\..\tools\playnite-extension\src\extension.yaml')
        Get-Content "$extension\extension.yaml" | Should -Be $source

        & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$copy\uninstall.ps1" | Out-Null
        $LASTEXITCODE | Should -Be 0
        $extension | Should -Not -Exist
    }
}
