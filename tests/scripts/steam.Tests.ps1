# Runs the Steam plugin's scripts against a made-up Steam: its registry key, two libraries, a stand-in for steam.exe and
# a game that opens a window off the screen.

BeforeAll {
    $script:plugin = Join-Path $PSScriptRoot '..\..\src_assets\windows\assets\plugins\steam'
    $script:key = "HKCU:\Software\SunshineSteamTest-$([guid]::NewGuid())"
    $script:steam = Join-Path $TestDrive 'Steam'
    $script:library = Join-Path $TestDrive 'Second Library'
    $script:gameFolder = Join-Path $library 'steamapps\common\Star Racer'
    $script:data = Join-Path $TestDrive 'data'
    $script:started = Join-Path $data 'launch\started.txt'
    New-Item -ItemType Directory -Force "$steam\steamapps", $gameFolder, "$data\launch" | Out-Null

    function Set-Manifest([string]$root, [string]$id, [string]$name, [string]$folder) {
        [IO.File]::WriteAllText("$root\steamapps\appmanifest_$id.acf", "`"AppState`"`n{`n`t`"appid`"`t`t`"$id`"`n`t`"name`"`t`t`"$name`"`n`t`"installdir`"`t`t`"$folder`"`n}`n")
    }
    [IO.File]::WriteAllText("$steam\steamapps\libraryfolders.vdf", "`"libraryfolders`"`n{`n`t`"0`"`n`t{`n`t`t`"path`"`t`t`"$($steam.Replace('\', '\\'))`"`n`t}`n`t`"1`"`n`t{`n`t`t`"path`"`t`t`"$($library.Replace('\', '\\'))`"`n`t}`n`t`"2`"`n`t{`n`t`t`"path`"`t`t`"Q:\\Missing`"`n`t}`n}`n")
    Set-Manifest $steam 10 'Plain Game' 'Plain'
    Set-Manifest $steam 11 '20' 'Numbers'
    Set-Manifest $steam 12 'Escape' '..\\..'
    Set-Manifest $library 20 "STAR WARS: Star  Racer$([char]0x2122)" 'Star Racer'

    # Shows a window for some seconds; "stubborn" doesn't close when asked, "hidden" shows none
    $source = Join-Path $TestDrive 'game.cs'
    Set-Content -LiteralPath $source -Value @'
using System;
using System.Drawing;
using System.Windows.Forms;
class Game : Form {
    static void Main(string[] args) {
        if (args[1] == "hidden") { System.Threading.Thread.Sleep(int.Parse(args[0]) * 1000); return; }
        var game = new Game { StartPosition = FormStartPosition.Manual, Location = new Point(-5000, -5000), ClientSize = new Size(800, 600), ShowInTaskbar = false };
        bool done = false;
        game.FormClosing += (s, e) => e.Cancel = args[1] == "stubborn" && !done;
        var timer = new Timer { Interval = int.Parse(args[0]) * 1000, Enabled = true };
        timer.Tick += (s, e) => { done = true; game.Close(); };
        Application.Run(game);
    }
}
'@
    $script:gameExe = Join-Path $gameFolder 'game.exe'
    & powershell.exe -NoProfile -Command "Add-Type -Path '$source' -OutputAssembly '$gameExe' -OutputType WindowsApplication -ReferencedAssemblies System.Windows.Forms, System.Drawing"

    # Runs a script as Sunshine does. $steamDoes is what the stand-in for steam.exe does once it's asked for a game.
    function Invoke-Steam([string]$name, [string]$game, [string]$steamDoes = '', [hashtable]$variables = @{}) {
        $registry = $key.Replace('HKCU:', 'HKCU')
        Set-Content -LiteralPath "$steam\steam.cmd" -Encoding ascii -Value ("@echo off`r`necho %1> `"$TestDrive\asked.txt`"`r`n" + $steamDoes.Replace('RUNNING', "reg add `"$registry\Apps\20`" /v Running /t REG_DWORD /f /d").Replace('GAME', "`"$gameExe`""))
        Remove-Item -LiteralPath "$TestDrive\asked.txt" -ErrorAction SilentlyContinue
        $all = @{
            SUNSHINE_STEAM_KEY = $key
            SUNSHINE_PLUGIN_DATA_DIR = $data
            SUNSHINE_PLUGIN_LAUNCH_ARGS = (@{ game = $game } | ConvertTo-Json -Compress -EscapeHandling EscapeNonAscii)
            SUNSHINE_PLUGIN_READY_FILE = "$data\launch\ready"
            SUNSHINE_PLUGIN_OPT_SHOW_WAIT = '20'
            SUNSHINE_PLUGIN_OPT_START_TIMEOUT = '20'
            SUNSHINE_PLUGIN_OPT_CLOSE_GAME = 'true'
        }
        foreach ($variable in $variables.Keys) { $all[$variable] = $variables[$variable] }
        foreach ($variable in $all.Keys) { Set-Item "env:$variable" $all[$variable] }
        try {
            $output = & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File (Join-Path $plugin $name) 2>&1 | Out-String
            $code = $LASTEXITCODE
        } finally {
            foreach ($variable in $all.Keys) { Remove-Item "env:$variable" -ErrorAction SilentlyContinue }
        }
        [pscustomobject]@{ Code = $code; Output = $output -replace '\s+', ' '; Asked = "$(Get-Content "$TestDrive\asked.txt" -ErrorAction SilentlyContinue)".Trim() }
    }

    function Stop-Game { Get-Process game -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $gameExe } | Stop-Process -Force }
}

AfterAll {
    Stop-Game
    Remove-Item -LiteralPath $key -Recurse -Force -ErrorAction SilentlyContinue
}

Describe 'Steam plugin' {
    BeforeEach {
        New-Item -Path "$key\Apps\20", "$key\ActiveProcess" -Force | Out-Null
        Set-ItemProperty $key SteamPath $steam.Replace('\', '/')
        Set-ItemProperty $key SteamExe "$steam\steam.cmd".Replace('\', '/')
        Set-ItemProperty "$key\Apps\20" Running 0
        Set-ItemProperty "$key\ActiveProcess" pid $PID
        Set-ItemProperty "$key\ActiveProcess" ActiveUser 1
        Remove-Item "$data\launch\ready", $started -ErrorAction SilentlyContinue
    }
    AfterEach { Stop-Game }

    Context 'finding a game' {
        BeforeAll {
            $env:SUNSHINE_STEAM_KEY = $key
            # A folder that isn't there: a type compiled into the test folder would stop Pester deleting it
            $env:SUNSHINE_PLUGIN_DATA_DIR = Join-Path $TestDrive 'none'
            . (Join-Path $plugin 'common.ps1')
        }
        AfterAll { Remove-Item env:SUNSHINE_STEAM_KEY, env:SUNSHINE_PLUGIN_DATA_DIR }

        It 'finds <Wanted>' -TestCases @(
            @{ Wanted = '10'; Id = '10' }
            @{ Wanted = 'plain game'; Id = '10' }
            @{ Wanted = 'Star Wars: Star Racer'; Id = '20' }
            @{ Wanted = '20'; Id = '20' }
        ) {
            (Find-SteamGame $Wanted).Id | Should -Be $Id
        }

        It 'gives the folder in its library' {
            (Find-SteamGame '20').Folder | Should -Be $gameFolder
        }

        It 'leaves out a game whose folder is not its own, and unknown ones' {
            { Find-SteamGame '12' } | Should -Throw '*no installed game*'
            { Find-SteamGame 'Star' } | Should -Throw '*no installed game*'
        }
    }

    Context 'launch.ps1' {
        It 'starts the game, says when it shows and ends with it' {
            $run = Invoke-Steam 'launch.ps1' 'star wars: star racer' "RUNNING 1`r`nstart /wait `"`" GAME 4 normal`r`nRUNNING 0"
            $run.Code | Should -Be 0 -Because $run.Output
            $run.Asked | Should -Be 'steam://rungameid/20'
            $run.Output | Should -Match 'The game started.*The game is on the screen.*The game ended'
            "$data\launch\ready" | Should -Exist
            $started | Should -Not -Exist
        }

        It 'follows a game Steam does not report' {
            $run = Invoke-Steam 'launch.ps1' '20' "start `"`" GAME 3 normal"
            $run.Code | Should -Be 0 -Because $run.Output
            $run.Output | Should -Match 'The game is on the screen.*The game ended'
        }

        It 'ends although a program of the game stays behind' {
            $run = Invoke-Steam 'launch.ps1' '20' "start `"`" GAME 60 hidden`r`nRUNNING 1`r`nping -n 3 127.0.0.1 > nul`r`nRUNNING 0"
            $run.Code | Should -Be 0 -Because $run.Output
            $run.Output | Should -Match 'The game ended'
        }

        It 'lets the stream start when the game takes too long to show' {
            $run = Invoke-Steam 'launch.ps1' '20' "RUNNING 1`r`nstart /wait `"`" GAME 4 hidden`r`nRUNNING 0" @{ SUNSHINE_PLUGIN_OPT_SHOW_WAIT = '1' }
            $run.Code | Should -Be 0
            $run.Output | Should -Match "isn't on the screen after 1 seconds.*The game ended"
            "$data\launch\ready" | Should -Exist
        }

        It 'fails when the game does not start' {
            $run = Invoke-Steam 'launch.ps1' '20' '' @{ SUNSHINE_PLUGIN_OPT_START_TIMEOUT = '2' }
            $run.Code | Should -Not -Be 0
            $run.Output | Should -Match "didn't start within 2 seconds"
            "$data\launch\ready" | Should -Not -Exist
        }

        It 'fails for a game that is not installed, without asking Steam' {
            $run = Invoke-Steam 'launch.ps1' '999'
            $run.Code | Should -Not -Be 0
            $run.Output | Should -Match "no installed game '999'"
            $run.Asked | Should -BeNullOrEmpty
        }

        It 'follows a game that is already running, which is not its to close' {
            Set-ItemProperty "$key\Apps\20" Running 1
            $job = Start-Job -ArgumentList $key { param($key) Start-Sleep 4; Set-ItemProperty "$key\Apps\20" Running 0 }
            $run = Invoke-Steam 'launch.ps1' '20'
            $job | Remove-Job -Force
            $run.Code | Should -Be 0
            $run.Output | Should -Match 'already running.*The game ended'
            $run.Asked | Should -BeNullOrEmpty
            $started | Should -Not -Exist
        }
    }

    Context 'undo.ps1' {
        It 'closes the game the stream started' {
            $game = Start-Process $gameExe '60 normal' -PassThru
            Start-Sleep -Seconds 1
            Set-Content $started '20'
            $run = Invoke-Steam 'undo.ps1' '20'
            $run.Code | Should -Be 0
            $run.Output | Should -Match 'Closing STAR WARS'
            $run.Output | Should -Not -Match 'ending it'
            $game.HasExited | Should -BeTrue
            $started | Should -Not -Exist
        }

        It 'ends a game that does not close by itself' {
            $game = Start-Process $gameExe '60 stubborn' -PassThru
            Start-Sleep -Seconds 1
            Set-Content $started '20'
            (Invoke-Steam 'undo.ps1' '20').Output | Should -Match "didn't close by itself, so ending it"
            $game.HasExited | Should -BeTrue
        }

        It 'leaves the game open with the option off, or when the stream did not start it' {
            $game = Start-Process $gameExe '60 normal' -PassThru
            Start-Sleep -Seconds 1
            (Invoke-Steam 'undo.ps1' '20').Output | Should -BeNullOrEmpty
            Set-Content $started '20'
            (Invoke-Steam 'undo.ps1' '20' '' @{ SUNSHINE_PLUGIN_OPT_CLOSE_GAME = 'false' }).Output | Should -BeNullOrEmpty
            $game.HasExited | Should -BeFalse
        }
    }
}
