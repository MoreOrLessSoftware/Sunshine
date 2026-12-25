# Shared helpers for the Steam plugin.
#
# Steam keeps a Running value for each game in the registry, and lists its libraries and their games in text files.

# Tests use a key of their own
$steamKey = if ($env:SUNSHINE_STEAM_KEY) { $env:SUNSHINE_STEAM_KEY } else { 'HKCU:\Software\Valve\Steam' }
$launchFolder = Join-Path $env:SUNSHINE_PLUGIN_DATA_DIR 'launch'
# Holds the app ID of the game launch.ps1 started, which undo.ps1 may close
$startedFile = Join-Path $launchFolder 'started.txt'

. $(if ($env:SUNSHINE_PLUGIN_HELPERS) { $env:SUNSHINE_PLUGIN_HELPERS } else { Join-Path (Split-Path $PSScriptRoot) 'PluginHelpers.ps1' })
Import-CompiledType 'SunshineSteamGame' @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

public static class SunshineSteamGame {
    [StructLayout(LayoutKind.Sequential)] private struct Rect { public int Left, Top, Right, Bottom; }
    private delegate bool EnumWindowsProc(IntPtr window, IntPtr param);
    [DllImport("user32.dll")] private static extern bool EnumWindows(EnumWindowsProc callback, IntPtr param);
    [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] private static extern bool IsIconic(IntPtr window);
    [DllImport("user32.dll")] private static extern bool GetClientRect(IntPtr window, out Rect rect);
    [DllImport("user32.dll")] private static extern int GetWindowThreadProcessId(IntPtr window, out int pid);
    [DllImport("user32.dll")] private static extern bool PostMessage(IntPtr window, int message, IntPtr wParam, IntPtr lParam);
    [DllImport("kernel32.dll")] private static extern IntPtr OpenProcess(int access, bool inherit, int pid);
    [DllImport("kernel32.dll")] private static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] private static extern bool QueryFullProcessImageName(IntPtr process, int flags, StringBuilder name, ref int size);

    // Also works for programs that run as administrator, unlike Process.MainModule
    private static bool IsInside(int pid, string folder) {
        IntPtr handle = OpenProcess(0x1000, false, pid);
        if (handle == IntPtr.Zero) return false;
        try {
            var name = new StringBuilder(32768);
            int size = name.Capacity;
            return QueryFullProcessImageName(handle, 0, name, ref size) &&
                name.ToString().StartsWith(Path.GetFullPath(folder).TrimEnd('\\') + "\\", StringComparison.OrdinalIgnoreCase);
        } finally { CloseHandle(handle); }
    }

    // The programs running from the game's folder
    public static int[] Find(string folder) {
        var found = new List<int>();
        foreach (Process process in Process.GetProcesses()) {
            using (process) { if (IsInside(process.Id, folder)) found.Add(process.Id); }
        }
        return found.ToArray();
    }

    // Whether the game has a window on the screen of at least a size, which leaves out splash screens
    public static bool IsShown(string folder, int minWidth, int minHeight) {
        bool shown = false;
        EnumWindows((window, param) => {
            Rect rect;
            if (IsWindowVisible(window) && !IsIconic(window) && GetClientRect(window, out rect) && rect.Right >= minWidth && rect.Bottom >= minHeight) {
                int pid;
                GetWindowThreadProcessId(window, out pid);
                shown = IsInside(pid, folder);
            }
            return !shown;
        }, IntPtr.Zero);
        return shown;
    }

    // Asks the game's windows to close
    public static void AskToClose(string folder) {
        EnumWindows((window, param) => {
            int pid;
            GetWindowThreadProcessId(window, out pid);
            if (IsWindowVisible(window) && IsInside(pid, folder)) PostMessage(window, 0x0010, IntPtr.Zero, IntPtr.Zero);
            return true;
        }, IntPtr.Zero);
    }
}
'@ $launchFolder

# Returns the game the client asked for, or an empty string.
function Get-RequestedGame {
    if (-not $env:SUNSHINE_PLUGIN_LAUNCH_ARGS) {
        return ''
    }
    return "$(($env:SUNSHINE_PLUGIN_LAUNCH_ARGS | ConvertFrom-Json).game)".Trim()
}

# Returns the values of a name in one of Steam's text files.
function Get-SteamValue([string]$text, [string]$name) {
    [regex]::Matches($text, "(?m)^\s*`"$name`"\s+`"((?:[^`"\\]|\\.)*)`"") | ForEach-Object { $_.Groups[1].Value -replace '\\(.)', '$1' }
}

# Returns the installed games of every library, with their app ID, name and folder.
function Get-SteamGame {
    $steam = (Get-ItemProperty -LiteralPath $steamKey -ErrorAction SilentlyContinue).SteamPath
    if (-not $steam) {
        throw "Steam isn't installed for this user"
    }
    $libraries = @($steam)
    $list = Join-Path $steam 'steamapps\libraryfolders.vdf'
    if (Test-Path -LiteralPath $list) {
        $libraries += Get-SteamValue ([IO.File]::ReadAllText($list)) 'path'
    }
    $seen = @{}
    foreach ($library in $libraries) {
        # A library on a drive that isn't connected is skipped
        $apps = [IO.Path]::Combine($library, 'steamapps')
        if (-not [IO.Directory]::Exists($apps)) {
            continue
        }
        foreach ($manifest in [IO.Directory]::GetFiles($apps, 'appmanifest_*.acf')) {
            $text = [IO.File]::ReadAllText($manifest)
            $id = Get-SteamValue $text 'appid' | Select-Object -First 1
            $folder = Get-SteamValue $text 'installdir' | Select-Object -First 1
            # Only ever a folder of its own, since undo.ps1 closes what runs from it
            if ($id -notmatch '^\d+$' -or -not $folder -or $folder -match '[\\/:]|^\.+$' -or $seen[$id]) {
                continue
            }
            $seen[$id] = $true
            [pscustomobject]@{
                Id = $id
                Name = Get-SteamValue $text 'name' | Select-Object -First 1
                Folder = [IO.Path]::Combine($apps, 'common', $folder)
            }
        }
    }
}

# Returns a name without what people leave out when they type it: case, trademark signs and extra spaces.
function Get-PlainName([string]$name) {
    return ($name -replace '[\u2122\u00ae\u00a9]', '' -replace '\s+', ' ').Trim().ToLowerInvariant()
}

# Returns the installed game with an app ID or name.
function Find-SteamGame([string]$wanted) {
    $games = @(Get-SteamGame)
    $match = @($games | Where-Object { $_.Id -eq $wanted })
    if (-not $match) {
        $plain = Get-PlainName $wanted
        $match = @($games | Where-Object { (Get-PlainName $_.Name) -eq $plain })
    }
    if (-not $match) {
        throw "Steam has no installed game '$wanted'"
    }
    return $match[0]
}

function Test-SteamRunning([string]$id) {
    return (Get-ItemProperty -LiteralPath "$steamKey\Apps\$id" -ErrorAction SilentlyContinue).Running -eq 1
}

# Returns whether Steam is open with a user signed in, so it can start a game.
function Test-SteamReady {
    $active = Get-ItemProperty -LiteralPath "$steamKey\ActiveProcess" -ErrorAction SilentlyContinue
    return $active.pid -and $active.ActiveUser -and (Get-Process -Id $active.pid -ErrorAction SilentlyContinue)
}
