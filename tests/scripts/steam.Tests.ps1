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

    # Whether each of Steam's users wants Offline Mode, of which the second signs in by itself
    function Set-Users([string]$first, [string]$second) {
        New-Item -ItemType Directory -Force "$steam\config" | Out-Null
        [IO.File]::WriteAllText("$steam\config\loginusers.vdf", "`"users`"`n{`n`t`"1`"`n`t{`n`t`t`"WantsOfflineMode`"`t`t`"$first`"`n`t`t`"AutoLogin`"`t`t`"0`"`n`t}`n`t`"2`"`n`t{`n`t`t`"WantsOfflineMode`"`t`t`"$second`"`n`t`t`"AutoLogin`"`t`t`"1`"`n`t}`n}`n")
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

        It 'waits for a user, or for Steam to start in Offline Mode' {
            Test-SteamReady | Should -BeTrue
            Set-ItemProperty "$key\ActiveProcess" ActiveUser 0
            Test-SteamReady | Should -BeFalse
            # The user who doesn't sign in by itself
            Set-Users '1' '0'
            Test-SteamReady | Should -BeFalse
            Set-Users '0' '1'
            Mock Get-Process { [pscustomobject]@{ StartTime = (Get-Date).AddSeconds(-11) } }
            Test-SteamReady | Should -BeTrue
            Mock Get-Process { [pscustomobject]@{ StartTime = (Get-Date).AddSeconds(-5) } }
            Test-SteamReady | Should -BeFalse
            Mock Get-Process { }
            Test-SteamReady | Should -BeFalse
            Remove-Item "$steam\config" -Recurse
        }

        It 'leaves out a game whose folder is not its own, and unknown ones' {
            { Find-SteamGame '12' } | Should -Throw '*no installed game*'
            { Find-SteamGame 'Star' } | Should -Throw '*no installed game*'
        }
    }

    Context 'games.ps1' {
        BeforeAll {
            # Runs the script and returns the list it wrote
            function Get-List {
                $file = "$TestDrive\games.json"
                Remove-Item -LiteralPath $file -ErrorAction SilentlyContinue
                $run = Invoke-Steam 'games.ps1' '' '' @{ SUNSHINE_PLUGIN_GAMES_FILE = $file }
                $run.Code | Should -Be 0 -Because $run.Output
                ([IO.File]::ReadAllText($file) | ConvertFrom-Json).games
            }
            function Set-Collection([string]$user, [string]$text) {
                New-Item -ItemType Directory -Force "$steam\userdata\$user\config\cloudstorage" | Out-Null
                [IO.File]::WriteAllText("$steam\userdata\$user\config\cloudstorage\cloud-storage-namespace-1.json", $text)
            }
            # As Steam stores them: a list of keys and entries, with each collection as JSON in a string
            function Get-Entry([string]$id, [string]$name, [string]$added) {
                $value = "{`"id`":`"$id`",`"name`":`"$name`",`"added`":[$added],`"removed`":[]}" | ConvertTo-Json
                "[`"user-collections.$id`",{`"key`":`"user-collections.$id`",`"timestamp`":1,`"value`":$value}]"
            }
        }
        AfterEach { Remove-Item -LiteralPath "$steam\userdata", "$steam\steamapps\appmanifest_30.acf", "$steam\steamapps\appmanifest_228980.acf" -Recurse -Force -ErrorAction SilentlyContinue }

        It 'lists installed games with their collections' {
            [IO.File]::WriteAllText("$steam\steamapps\appmanifest_30.acf", "`"AppState`"`n{`n`t`"appid`"`t`t`"30`"`n`t`"name`"`t`t`"Played`"`n`t`"StateFlags`"`t`t`"6`"`n`t`"installdir`"`t`t`"Played`"`n`t`"LastPlayed`"`t`t`"1798221678`"`n}`n")
            Set-Collection 1 "[$(Get-Entry 'uc-a' "Caf$([char]0xE9)" '20,30,99'),$(Get-Entry 'uc-b' 'Racing' '20'),$(Get-Entry 'favorite' 'Favorites' '20'),[`"user-collections.uc-c`",{`"is_deleted`":true}],[`"other`",{`"value`":`"x`"}]]"
            Set-Collection 2 "[$(Get-Entry 'uc-a' 'Someone else' '20')]"

            $games = @(Get-List | Sort-Object id)
            $games.id | Should -Be '10', '11', '20', '30'
            $games[2].name | Should -Be "STAR WARS: Star  Racer$([char]0x2122)"
            $games[2].categories | Should -Be "Caf$([char]0xE9)", 'Racing'
            $games[2].favorite | Should -BeTrue
            $games[3].categories -is [array] | Should -BeTrue
            $games[3].lastPlayed | Should -Be 1798221678
            $games[0].categories.Count | Should -Be 0
            $games[0].favorite | Should -BeFalse
            $games[0].PSObject.Properties.Name | Should -Not -Contain 'lastPlayed'
        }

        It 'leaves out hidden games, redistributables and those not installed yet' {
            Set-Manifest $steam 228980 'Steamworks Common Redistributables' 'Steamworks Shared'
            [IO.File]::WriteAllText("$steam\steamapps\appmanifest_30.acf", "`"AppState`"`n{`n`t`"appid`"`t`t`"30`"`n`t`"name`"`t`t`"Downloading`"`n`t`"StateFlags`"`t`t`"1026`"`n`t`"installdir`"`t`t`"Downloading`"`n}`n")
            Set-Collection 1 "[$(Get-Entry 'hidden' 'Hidden' '10')]"
            @(Get-List).id | Sort-Object | Should -Be '11', '20'
        }

        It 'uses the newest collections while Steam is closed' {
            Set-ItemProperty "$key\ActiveProcess" ActiveUser 0
            Set-Collection 1 "[$(Get-Entry 'uc-a' 'Old' '20')]"
            Set-Collection 2 "[$(Get-Entry 'uc-a' 'New' '20')]"
            (Get-Item "$steam\userdata\1\config\cloudstorage\*.json").LastWriteTime = (Get-Date).AddDays(-1)
            (Get-List | Where-Object id -eq '20').categories | Should -Be 'New'
        }

        It 'lists the games without categories when the collections are not as expected' {
            Set-Collection 1 'not json'
            @(Get-List).Count | Should -Be 3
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

        It 'fails right away with the error Steam gives' {
            New-Item -ItemType Directory -Force "$steam\logs" | Out-Null
            # An older error, and another game's
            Set-Content "$steam\logs\console_log.txt" '[2026-12-25 16:36:43] GameAction [AppID 20, ActionID 1] : LaunchApp failed with AppError_1 with ""'
            $run = Invoke-Steam 'launch.ps1' '20' "echo GameAction [AppID 200, ActionID 2] : LaunchApp failed with AppError_2 with `"`" >> `"$steam\logs\console_log.txt`"`r`necho GameAction [AppID 20, ActionID 3] : LaunchApp failed with AppError_33 with `"`" >> `"$steam\logs\console_log.txt`""
            Remove-Item "$steam\logs" -Recurse
            $run.Code | Should -Not -Be 0
            $run.Output | Should -Match 'AppError_33'
            $run.Output | Should -Not -Match 'Offline Mode|AppError_[12]\b'
            "$data\launch\ready" | Should -Not -Exist
            $started | Should -Not -Exist
        }

        It 'starts a game in Offline Mode' {
            Set-ItemProperty "$key\ActiveProcess" ActiveUser 0
            Set-Users '0' '1'
            $run = Invoke-Steam 'launch.ps1' '20' "RUNNING 1`r`nstart /wait `"`" GAME 2 normal`r`nRUNNING 0"
            Remove-Item "$steam\config" -Recurse
            $run.Code | Should -Be 0 -Because $run.Output
            $run.Output | Should -Match 'with Steam in Offline Mode.*The game ended'
            $run.Output | Should -Not -Match 'Starting Steam'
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
