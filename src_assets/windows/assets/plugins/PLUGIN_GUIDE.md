# Plugin guide
A plugin is a folder containing a `plugin.json` manifest and the PowerShell scripts it references. Plugins are
supported on Windows only.

## Developing a plugin
Sunshine loads custom plugins from the `plugins` folder inside its config directory (by default
`C:\Program Files\Sunshine\config\plugins`). Install and action scripts run as administrator, so only administrators
can change that folder. Keep it that way, and develop a plugin somewhere else:

1. Create a folder for the plugin that you can write to, such as `Documents\SunshinePlugins\my-plugin`.
2. Add a `plugin.json` and its scripts.
3. On the **Plugins** page, select *Import plugin* and enter the folder's full path. Sunshine checks the plugin and
   copies it into the `plugins` folder, leaving out anything whose name starts with a dot, such as `.git`.
4. Select the plugin in the sidebar, then *Install & Activate*.

After changing a plugin, import it again. It replaces the previous copy and keeps the plugin's installed state and
options. If the new copy has a different `version`, the plugin shows *Reinstall needed* and sits out of streams until
you select *Reinstall*, which runs its install script again. So change the version whenever what the install script
sets up changes. *Reinstall* is also there for any installed plugin. A custom plugin cannot reuse the ID of a bundled
plugin.

## Publishing a plugin
Others can import a published plugin by entering a URL under *Import plugin* instead of a folder. Sunshine downloads
the plugin's update feed, a `latest.json` file like this:

```json
{
  "version": "1.0.0",
  "url": "my-plugin-1.0.0.zip",
  "sha256": "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08"
}
```

| Field     | Description                                                                                         |
|-----------|-----------------------------------------------------------------------------------------------------|
| `version` | The plugin's version, which must match the `version` in the zip file's `plugin.json`.               |
| `url`     | The zip file holding the plugin: an `https://` address, or a path relative to the feed's address.   |
| `sha256`  | The zip file's SHA-256 checksum, as 64 hex digits. Sunshine refuses a zip file that doesn't match.  |

The zip file holds `plugin.json` at its top level, or inside a single top-level folder. It can be up to 20 MB, and
its entries must be stored or deflated, without encryption. Both files must be served over HTTPS.

On GitHub, attach `latest.json` and the zip file to a release. Users can then enter the repository's address, such as
`https://github.com/me/my-plugin`: Sunshine reads `latest.json` from the latest release, and a relative `url` points to
that release's zip file. This builds both files from the plugin's folder:

```powershell
$version = (Get-Content .\my-plugin\plugin.json -Raw | ConvertFrom-Json).version
$zip = "my-plugin-$version.zip"
Compress-Archive -Path .\my-plugin\* -DestinationPath $zip -Force
$sha256 = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLower()
@{version = $version; url = $zip; sha256 = $sha256} | ConvertTo-Json | Set-Content latest.json
```

Sunshine remembers the address a plugin was imported from, and shows it on the plugin's page. *Check for updates* on
the **Plugins** page reads the feed of every plugin imported from a URL, and a plugin whose feed has a different
`version` offers *Update to* that version, which downloads it like an import. So publish a new release, with a new
`version`, whenever you change the plugin. An installed plugin then needs *Reinstall*, as with any new version.

## Manifest

```json
{
  "id": "my-plugin",
  "name": "My Plugin",
  "version": "1.0.0",
  "summary": "One sentence about the plugin.",
  "description": "What the plugin does.",
  "author": "Me",
  "homepage": "https://example.com",
  "order": 500,
  "elevated": false,
  "scripts": {
    "install": "install.ps1",
    "uninstall": "uninstall.ps1",
    "do": "do.ps1",
    "undo": "undo.ps1"
  },
  "actions": [
    {
      "id": "test",
      "label": "Run a test",
      "description": "Shown as the button's tooltip.",
      "script": "test.ps1"
    }
  ],
  "panel": {
    "file": "panel.html",
    "port": 8008,
    "height": 360
  },
  "icon": "material:extension",
  "client_commands": [
    {
      "id": "toggle",
      "label": "Toggle Something",
      "icon": "material:toggle_on",
      "top_level": true,
      "script": "toggle.ps1",
      "args": ["on"]
    }
  ],
  "options": [
    {
      "id": "level",
      "type": "number",
      "label": "Level",
      "description": "Shown under the field in the web UI.",
      "default": 1,
      "min": 0,
      "max": 10,
      "step": 1
    }
  ]
}
```

| Field         | Required | Description                                                                                                         |
|---------------|----------|---------------------------------------------------------------------------------------------------------------------|
| `id`          | Yes      | 1 to 64 lowercase letters, digits, `.`, `_` or `-`, starting with a letter or digit.                                |
| `name`        | No       | Display name. Defaults to `id`.                                                                                     |
| `version`     | No       | Shown in the web UI. When it changes, an installed plugin needs its install script to run again; see [Notes for coding agents](#notes-for-coding-agents). |
| `requires_api` | No      | Level of plugin support the plugin needs, from 1; see [Plugin support levels](#plugin-support-levels). Defaults to 1. |
| `summary`     | No       | One sentence shown on the plugin's card in the overview. Defaults to `description`.                                 |
| `description` | No       | Shown in the web UI. A blank line (`\n\n`) starts a new paragraph.                                                  |
| `author`      | No       | Shown in the web UI.                                                                                                |
| `homepage`    | No       | Linked from the web UI.                                                                                             |
| `notice`      | No       | Something users must know or do before the plugin works, shown in a box on its page even before it is installed. |
| `notice_url`  | No       | An `https://` page with more about `notice`, linked after it.                                                      |
| `order`       | No       | Plugins with a lower order run first. Defaults to 1000. The bundled plugins use 50 to 500.                          |
| `elevated`    | No       | Run the do, undo, connect and disconnect scripts as administrator. Defaults to `false`. Install and uninstall always run as administrator. |
| `parallel`    | No       | `true` when the do and undo scripts don't depend on any other plugin's, and no other plugin's depend on them. They then start as soon as a stream starts or ends and run alongside the other plugins' scripts, instead of waiting their turn, and the stream starts once all do scripts have finished. Connect and disconnect scripts still run in turn. Defaults to `false`. |
| `manages_display` | No   | `true` when the plugin creates or arranges displays itself. While it is active for an application, Sunshine skips its *Device configuration* setting when a stream starts or resumes. When several such plugins are active for an application, only the first in plugin order runs, and activating one turns it off for the applications another such plugin already serves. Defaults to `false`. |
| `launch_wait` | No       | Keeps the client waiting, for up to this many seconds (at most 75), until the plugin's `launch` script says the stream can start; see [Launch arguments](#launch-arguments). Defaults to `0`, which starts the stream right away. |
| `idle_only`   | No       | `true` when installing or uninstalling the plugin must wait until no stream is running, such as for a plugin that installs a driver a stream may be using. Defaults to `false`. |
| `restart_after_change` | No | `true` when Sunshine must restart after the plugin is installed or uninstalled for the change to take effect, such as for a driver Sunshine looks for when it starts. The web UI then offers to restart Sunshine. Defaults to `false`. |
| `default_active` | No    | `true` for a bundled plugin that Sunshine installs and activates the first time it starts with it. A user who uninstalls it keeps it uninstalled, and an install that fails isn't tried again. Custom plugins ignore it. Defaults to `false`. |
| `uninstall_with_sunshine` | No | `true` when uninstalling Sunshine should uninstall the plugin first, such as to remove a driver its install script installed. Sunshine's uninstaller runs the uninstall script with the plugin's saved options, after the service is stopped, as `sunshine.exe --uninstall-plugins` does. Upgrading Sunshine leaves the plugin installed. Defaults to `false`. |
| `scripts`     | No       | Any of `install`, `uninstall`, `do`, `undo`, `connect`, `disconnect`, `apply`, `status`, `session_trace`, `restore_displays`, `launch` and `games`. Each must be a `.ps1` file directly inside the plugin folder. See [Applying options](#applying-options) for `apply`, [Status and notices](#status-and-notices) for `status`, [Session traces](#session-traces) for `session_trace`, [Restoring displays](#restoring-displays) for `restore_displays` and [Launch arguments](#launch-arguments) for `launch` and [Listing games](#listing-games) for `games`. |
| `options`     | No       | Options shown in the web UI.                                                                                        |
| `actions`     | No       | Buttons shown on the plugin's card once it is installed. Each has an `id` (like an option ID), a `script` (a `.ps1` file directly inside the plugin folder), and optionally a `label` and `description`. Action scripts always run as administrator. |
| `panel`       | No       | A page shown on the plugin's card once it is installed: `file` (an `.html` file directly inside the plugin folder), and optionally `port` and `height`: in pixels from 100 to 2000 (default 360), or `"auto"` to grow and shrink with the page's content, which then shouldn't set its own height to fill the frame. The panel also shows on the plugin's page in Sunshine's *Configuration* unless `config_page` is `false`, for a panel only useful while setting the plugin up. |
| `client_commands` | No   | Commands added to Moonlight's in-stream menu while the plugin is active; see [Client commands](#client-commands). |
| `icon`        | No       | Icon of the plugin's group of client commands in the menu, such as `material:extension` (a [Material Symbols](https://fonts.google.com/icons) name). |
| `menu_label`  | No       | Label of the plugin's group of client commands in the menu. Defaults to `name`.                                     |
| `menu_status` | No       | A path on the panel's `port`, such as `/_status`. As a client opens its menu, Sunshine GETs it (waiting at most half a second) and offers the plugin's client commands only if the answer is a JSON object that doesn't set `"hidden": true`. No answer, an error or anything else hides them too, since a service that can't answer can't run them either. Use it to show the commands only while they can do something, such as while a device is connected. |
| `mute_stream_file` | No | A JSON file name in the plugin's data folder. While it holds `{"muted": true}`, clients get silence in place of the stream's audio; the host's own playback is unchanged. Sunshine reads it once the plugins' do scripts have run when a stream starts, once the undo scripts have run, and after any client command ran (waiting up to 4 seconds for this plugin's script commands to end). A program the plugin runs can also change it at any time and then send the line `{"type":"stream_mute"}` on the pipe `\\.\pipe\Sunshine.RemoteMenu` (SYSTEM and administrators only), which makes Sunshine read it again. Nothing watches it otherwise, so change it from those scripts or say so on the pipe. Write it whole (to a temporary file, then rename) so Sunshine never reads half of it. |
| `user_writable` | No | Folders in the plugin's data folder that the local Users group may change, such as `["."]` for the data folder itself or `["session-trace"]`. Each is `.` or folder names separated by `/`, of letters, digits, `.`, `-` and `_`, not starting with `.`. Sunshine creates them and lets users change them, subfolders and files included, before and after the install script runs and every time it starts, so they keep the access after another program's installer resets the permissions. The data folder is otherwise writable only by administrators, so a script that runs as the signed-in user, such as a choices, status or session trace script, needs its folder listed here. |
| `config_section` | No    | While the plugin is on, its options and panel also appear on its own page in Sunshine's *Configuration*: under *Input* for `input`, under *Video* for `video`, and otherwise in the *Plugins* section. |

Each option has an `id` (lowercase letters, digits and `_`, starting with a letter), a `type`, and optionally a
`label`, `description`, `default`, `apply` and `scope`.

| Type      | Value                                    | Extra fields                                                                                  |
|-----------|------------------------------------------|-----------------------------------------------------------------------------------------------|
| `boolean` | `true` or `false`                        |                                                                                               |
| `number`  | A number                                 | `min`, `max` and `step`                                                                       |
| `string`  | Text                                     |                                                                                               |
| `choice`  | One of the listed values                 | `choices`: an array of strings, or of objects with a `value`, a `label` and a `group`; and `choices_script` |

A choice option can list more values when the web UI shows it, such as the devices or files on this host, by naming a
`choices_script` (a `.ps1` file directly inside the plugin folder). See [Listing choices](#listing-choices).

### Plugin support levels

Sunshine versions differ in what plugins can do. A plugin that uses something from a level above 1 sets that level as
`requires_api`. A Sunshine with a lower level doesn't load it, and says that it needs a newer version.

| Level | Adds |
|-------|------|
| 1     | Everything in this guide. |

## Listing choices
When the web UI shows a choice option with a `choices_script`, Sunshine runs the script as the signed-in user,
without elevation, and the select offers the option's `choices` followed by the values the script lists. A refresh
button next to the select runs the script again. The plugin must be installed first.

The script gets the [script environment](#script-environment) with the plugin's own option values, and two more
variables: `SUNSHINE_PLUGIN_CHOICE_OPTION`, the ID of the option, so one script can serve several options, and
`SUNSHINE_PLUGIN_CHOICES_FILE`, the file to write the list to. The list is a JSON array in the same form as
`choices`; choices with a `group` are listed under it, after those without one. A value can't be empty, longer than
512 bytes or hold control characters, and the list can't hold more than 1000 choices or 256 KiB. The script has 15
seconds to exit with 0, and its output goes to `.choices.log` in its data folder. The list file is in the data
folder too, which only administrators can write to by default, so let users write to it with `"user_writable": ["."]`
in the manifest.

```powershell
$choices = Get-ChildItem "$env:windir\System32\spool\drivers\color" -Filter *.icc |
    ForEach-Object { @{ value = $_.Name; label = $_.BaseName; group = 'Installed' } }
ConvertTo-Json -InputObject @($choices) -Compress | Set-Content -LiteralPath $env:SUNSHINE_PLUGIN_CHOICES_FILE -Encoding UTF8
```

`choices` must still list at least one value, which the option uses until the list is in and when the script lists
nothing; something like "Don't change" works well. Since the script's list can change, the option accepts any value
the script could list, and a saved value the script no longer lists stays selected, marked as not found. The do and
undo scripts should handle such a value, for example by logging a warning and leaving things as they are.

## Status and notices
A plugin can report its state, such as the version of a driver it manages, with a `status` script. Sunshine runs it
when the plugin's panel asks for `/api/plugins/status?id=<id>` and, for every installed and active plugin, when the home
page loads. Like a [choices script](#listing-choices), it runs as the signed-in user, without elevation, with the
[script environment](#script-environment) and the plugin's own option values. It gets one more variable,
`SUNSHINE_PLUGIN_STATUS_FILE`, the file to write the status to as a JSON object. It has 15 seconds to exit with 0,
the file can't be larger than 256 KiB, and its output goes to `.status.log` in its data folder. The status file is in
the data folder too, so list it in `user_writable` as for choices scripts.

The object can hold anything the panel needs. Its `notices`, an array of at most 10, are shown on the home page:

| Field    | Required | Description                                                                                      |
|----------|----------|--------------------------------------------------------------------------------------------------|
| `title`  | Yes      | Up to 200 bytes.                                                                                 |
| `text`   | No       | Up to 2000 bytes.                                                                                |
| `level`  | No       | `info` (the default) or `warning`.                                                               |
| `href`   | No       | A page of the web UI starting with `./`, such as `./plugins`, or an `https://` page.             |
| `action` | No       | Text of the button that opens `href`, up to 64 bytes. Defaults to *Open*.                        |

```powershell
$status = @{ version = $version; notices = @() }
if ($outdated) {
    $status.notices += @{ level = 'warning'; title = 'Driver outdated'; text = "Version $version is too old."; href = './plugins' }
}
ConvertTo-Json -InputObject $status -Depth 4 -Compress | Set-Content -LiteralPath $env:SUNSHINE_PLUGIN_STATUS_FILE -Encoding UTF8
```

A status that isn't an object, or that has an invalid notice, is rejected as a whole, and the plugin shows no notices.
Keep the script quick, since the home page waits for it.

## Session traces
A traced session (see `latency_log` in the configuration docs) keeps where its frames spent their time on the host and
the client in a folder of its own. A plugin can add to it with a `session_trace` script, such as the analysis of a
latency test run during the session. Sunshine runs the script of every installed and active plugin that has one once
the session's trace is complete: when the client's log arrives, when the session ends if the client didn't ask for the
trace, or 15 minutes after the end if the client never sent its log. Like a [status script](#status-and-notices), it
runs as the signed-in user, without elevation, with the [script environment](#script-environment) and its options. It
gets:

| Variable                             | Value                                                                              |
|--------------------------------------|------------------------------------------------------------------------------------|
| `SUNSHINE_SESSION_TRACE_ID`          | The session trace's ID.                                                            |
| `SUNSHINE_SESSION_TRACE_DIR`         | The session's folder, to read: `session.json`, `host-frames.csv`, `client-pacing.csv` and the rest. |
| `SUNSHINE_SESSION_TRACE_OUTPUT_DIR`  | An empty folder, `output` in the `session-trace` folder. What the script puts here is attached to the session. |
| `SUNSHINE_PLUGIN_RESULT_FILE`        | The file to write a JSON object to, describing what the script attached.           |

It runs in the `session-trace` folder of its data folder, where its result file and output folder are, so the
manifest must let users write there with `"user_writable": ["session-trace"]`.

It has 15 minutes to exit with 0, the result file can't be larger than 64 KiB, and its output goes to
`.session_trace.log` in that folder. Sunshine copies the output folder, subfolders included, to
`attachments\<plugin ID>\` in the session's folder: at most 100 files and 256 MiB, without links, with names of
letters, digits, `.`, `-` and `_`. The object is kept in `session.json` under `attachments`, with `files` listing what
was copied, and the Troubleshooting page shows a line for each of its `items`:

| Field        | Description                                                                                            |
|--------------|--------------------------------------------------------------------------------------------------------|
| `title`      | What the plugin added, such as *Latency test*. Defaults to the plugin ID.                              |
| `items`      | An array, each with a `name`, `values` (an array of `label` and `value` strings to show, each with an optional `detail` shown smaller under it), and `link`: an attached file to open, as a path in the output folder with `/` between folders. |
| `link_label` | Text of an item's link. Defaults to *Open*.                                                            |

```powershell
$out = $env:SUNSHINE_SESSION_TRACE_OUTPUT_DIR
Copy-Item report.html (Join-Path $out 'report.html')
$result = @{ title = 'My analysis'; items = @(@{ name = 'Run 1'; values = @(@{ label = 'latency'; value = '12.3 ms'; detail = 'p90 14.0 ms' }); link = 'report.html' }) }
ConvertTo-Json -InputObject $result -Depth 5 -Compress | Set-Content -LiteralPath $env:SUNSHINE_PLUGIN_RESULT_FILE -Encoding UTF8
```

An attached page opens sandboxed: its scripts run, but can't use the web UI's API.

## Restoring displays
A plugin that changes the displays, such as one that is `manages_display`, can have a `restore_displays` script. It
runs when the user selects *Restore Displays* on the Troubleshooting page, which is for displays left in the wrong
state, such as by a stream that didn't end cleanly. The script should put back whatever the plugin did to the
displays and remove anything it created, such as a virtual display. It is often the undo script itself, which must
already be safe to run when there's nothing to undo. It doesn't run for a stream, so it gets the plugin's options but
none of the variables that describe the application and the client, such as `SUNSHINE_CLIENT_FPS`: an undo script
that reads them needs to cope with them being unset.

Sunshine first ends any session, which runs the undo scripts. Then it runs the `restore_displays` script of every
installed plugin that has one, active or not, in plugin order, the way the undo script runs: as the signed-in user unless
the plugin is `elevated`, with the plugin's options and its output added to its log. Each has a minute to finish. Last,
Sunshine clears its own saved display settings and turns on every connected display.

## Launch arguments
A client can send arguments for plugins when it starts a stream, such as which game to run. They are a JSON object that
maps plugin IDs to an object of arguments, at most 8 KB in all:

```json
{"my-plugin": {"game": "1234"}}
```

The plugin's do, undo, connect, disconnect and launch scripts get its own arguments as JSON in
`SUNSHINE_PLUGIN_LAUNCH_ARGS`, which isn't set when the client sent none for it. Sunshine doesn't check what's inside, so
validate it, and never build a command line from it. Arguments appear in Sunshine's debug log, so they mustn't hold secrets.

A plugin with a `launch` script runs it in place of the application when it gets arguments. The script starts once every
plugin's do script and the preparation commands have run, and has no time limit: the stream ends when it exits, so it
should wait for whatever it starts. When the client quits instead, Sunshine ends the script and the programs it started,
then runs the undo scripts. When several plugins could launch, only the first in plugin order does. Without arguments the
application runs as usual.

The script has no console window, and is ended without warning when the client quits, so clean up in the undo script.

To keep the desktop out of sight until there's something to show, set `launch_wait` in the manifest and list `launch` in
`user_writable`. The launch script then gets a path in `SUNSHINE_PLUGIN_READY_FILE`, and the stream starts once it makes
a file there. The client shows that it's starting until then. The stream starts anyway when `launch_wait` runs out, and
the client gets an error if the script fails first. Clients give up after about two minutes, do scripts included.

A client that resumes with other arguments than the running application was started with gets an error, so it can quit
the application first. Clients can tell that a host takes arguments by `MlLaunchArgs` in `/serverinfo`, which
also gives paired clients the running application's arguments as `MlCurrentLaunchArgs`; they send them,
URL-encoded, as `launchArgs` in `/launch` and `/resume`, and `launchArgsPlugins` in the response lists the plugins that
got theirs.

## Listing games
A plugin whose `launch` script starts games can list them for clients to choose from, with a `games` script. The script
runs as the signed-in user, without elevation, and has 15 seconds to write the list to the file
`SUNSHINE_PLUGIN_GAMES_FILE` names and exit with 0. Its output goes to `games\.games.log` in the plugin's data folder.

```json
{"games": [
  {"id": "1234", "name": "Star Racer", "categories": ["Racing"], "favorite": true, "lastPlayed": 1798221678}
]}
```

Only `id` and `name` are needed. The client sends the ID as the plugin's `game` launch argument, so the launch script
must take it. Categories are the user's own, and clients show the games under them. `lastPlayed` is in seconds since
1970. Texts can't be empty, longer than 512 bytes or hold control characters, and the list can't hold more than 10000
games or 4 MiB. Leave out games that aren't installed or that the user hid. Every paired client can see the list, unless
the plugin is turned off for it.

The list is made for the application the client would stream: the script gets the option values of that application and
client, and doesn't run when the plugin is turned off for either. Sunshine remembers the list, and answers with it while
the script makes a new one, which it does when a client asks and the list is over a minute old. Listing games mustn't
open the program they're from.

Clients can tell that a host lists games by `MlGames` in `/serverinfo`. `/games?appid=<ID>` answers with JSON, whose
`libraries` has an object for each plugin:

| Field    | Description |
|----------|-------------|
| `plugin` | The plugin's ID, to send the launch argument to. |
| `name`   | The plugin's name. |
| `status` | `ok`, `failed` when the script did, or `no_user` when nobody is signed in to the host. |
| `stale`  | Whether a new list is being made, so asking again soon gives it. |
| `games`  | The games, as the script listed them. |

Adding `&refresh=1` waits for new lists. Clients should ignore fields they don't know, as there may be more later.

## Applying options
An option that needs more than a new value at the next stream, such as a driver setting, can set `"apply": true`.
The manifest must then have an `apply` script. When *Save options* changes such an option on an installed plugin,
the script runs as administrator with the new values in the [script environment](#script-environment).

Every new value of that save is stored only if the script exits with 0. If it fails, the old values stay and the
user can select *Save options* again, so the script should leave things as they were before it exits with an error.
Saves that change no such option don't run the script. An option changed before the plugin is installed doesn't
run it either, so the install script should read the option too.

## Overriding options
Each application and each client can override a plugin's options for their streams. The values are combined in
this order, the last one that sets an option winning: the plugin's own value, then the application's, then the
client's. A client can also turn the plugin off for its streams. The do, undo, connect and disconnect scripts and the
client commands' scripts get the combined values; install, uninstall, action and apply scripts and the panel always
get the plugin's own.

An option marked `apply` can't be overridden, as it changes the host itself. Set `"scope": "host"` on any other
option that only makes sense for the whole host, such as a cache size or a setting the install script uses, to keep
applications and clients from overriding it. The default, `"stream"`, lets them.

The do and undo scripts run with the values of the client that launched the application, even when another client
resumes it later. The connect and disconnect scripts run with the values of the client resuming it.

## Client commands
A plugin can add commands that Moonlight clients show in their in-stream menu, which run on this host. They're offered while the plugin is installed and active and not turned off for the application being
streamed. By default a plugin's commands are on a page of their own in the menu, opened by a button named after the
plugin (or its `menu_label`); a command with `"top_level": true` is shown with the menu's own commands instead.

| Field        | Required | Description                                                                                        |
|--------------|----------|----------------------------------------------------------------------------------------------------|
| `id`         | Yes      | Like an option ID, unique within the plugin.                                                       |
| `label`      | No       | The button's text. Defaults to `id`.                                                               |
| `icon`       | No       | The button's icon, such as `material:pause_circle`.                                                |
| `script`     | One of   | A `.ps1` file directly inside the plugin folder, run with the [script environment](#script-environment) in the plugin folder, without a console window, and left running. |
| `action`     | One of   | Reserved for plugins that come with Sunshine: an action Sunshine itself runs, such as the xgpad plugin's switch between Xbox and DualSense controllers, or `plugin.port_status` and `plugin.port_post` (see below). Imported plugins can't use it. |
| `args`       | No       | Arguments passed to `script` or `action`.                                                          |
| `steps`      | One of   | Key chords to type instead of running a script: an array of chords, each an array of Windows virtual-key codes, such as `[[162, 160, 27]]` for Ctrl+Shift+Esc. Each chord's keys are pressed in order, 50 ms apart, then released in reverse; the next chord starts 100 ms later. |
| `elevated`   | No       | Whether `script` runs as administrator. Defaults to the plugin's `elevated`.                       |
| `top_level`  | No       | Show the command with the menu's own commands rather than on the plugin's page. Defaults to `false`. |
| `close_menu` | No       | Whether the client closes its menu after running the command. Defaults to `true`.                  |
| `programs`   | No       | File names of programs, such as `["photoshop.exe"]`. The `.exe` is optional. The command is then only offered while one of them is in the foreground on this host when the client opens its menu, or, for a name starting with `~` such as `~obs64.exe`, while that program is running at all. A name starting with `-`, such as `-game.exe`, hides the command while that program is in the foreground; a list of only `-` names offers it with every other program. Windows only for now. |
| `status_file` | No      | A JSON file name in the plugin's data folder. While it exists, its `label` and `icon` replace the command's, so a script can show what the command will do next, such as *Resume* after a *Suspend*. Sunshine reads it each time a client opens its menu. When the command keeps the menu open (`close_menu` is `false`, or the user chose that), Sunshine waits up to 4 seconds for the script to end before telling the client it ran, and clients that reload their menu then show the new label and icon straight away. |

Client commands only run while a stream is running, so they can rely on the plugin's do script having run.

A bundled plugin with a local service can show that service's state on a command with the `plugin.port_status`
action and `"args": ["<plugin id>", "<path>"]`. Each time a client opens its menu, Sunshine requests the path on the
plugin's panel `port` and applies the `label`, `icon` and `hidden` of the JSON object it answers with; when nothing
answers within half a second, the command shows as the manifest defines it. Running the command does nothing, so with
`"close_menu": false` it refreshes what it shows. The Stadia Controller plugin shows the controllers' battery this way.

A bundled plugin can also change its service's state from a command with the `plugin.port_post` action and
`"args": ["<plugin id>", "<path>", "<JSON body>", "<status path>"]`. Running the command POSTs the body to the path on
the plugin's panel `port`; an answer outside 2xx fails the command, with the service's `error` when it answers with
`{"error": "..."}`. The optional status path shows the command's label and icon as for `plugin.port_status`, so with
`"close_menu": false` the command shows its new state as soon as it has run. The Stadia Controller plugin's
*Volume up* and *Volume down* work this way.

## Panels
A panel is an HTML page from the plugin folder that the web UI shows in a frame on the plugin's card, for example a
live view of a service the plugin starts. It is served from `/api/plugins/panel?id=<id>` and can only be framed by
Sunshine's own pages.

A panel cannot reach local services directly, since the web UI is served over HTTPS. When the manifest sets a
`port`, the panel can read from that port on this computer through Sunshine instead:

```js
const response = await fetch('./proxy?id=my-plugin&path=' + encodeURIComponent('/status'));
```

Sunshine forwards the GET request to `http://127.0.0.1:<port>/status` and returns the response, or answers
`502 Bad Gateway` when nothing is listening. Only GET requests are forwarded, only to the declared port.

To receive updates as they happen instead of polling, have the service send
[server-sent events](https://developer.mozilla.org/en-US/docs/Web/API/Server-sent_events) and add `stream=1`:

```js
const events = new EventSource('./proxy?id=my-plugin&stream=1&path=' + encodeURIComponent('/events'));
events.addEventListener('message', (event) => console.log(event.data));
```

A `text/event-stream` response is passed on as it arrives. Sunshine ends the stream after a few minutes, and
`EventSource` reconnects on its own; a service can send `retry: 250` to make that reconnect quick.

A panel can offer to restart Sunshine, for example after the user installs something Sunshine looks for when it
starts. The web UI shows the restart until Sunshine is back, and the promise resolves with `true` once it is, so the
panel can show what changed:

```js
const restart = window.parent.sunshine?.restart;
if (restart) {
  restart().then((restarted) => restarted && refresh()).catch((error) => console.error(error));
}
```

## Script environment
Scripts run with `powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File <script>`. A script fails
when it exits with a non-zero code, including when it throws. Every script receives:

| Variable                     | Value                                                                                         |
|------------------------------|-----------------------------------------------------------------------------------------------|
| `SUNSHINE_PLUGIN_ID`         | The plugin ID.                                                                                |
| `SUNSHINE_PLUGIN_DIR`        | The plugin folder. `$PSScriptRoot` gives the same path.                                       |
| `SUNSHINE_PLUGIN_DATA_DIR`   | A folder for downloaded dependencies and saved state. It is deleted after a successful uninstall. |
| `SUNSHINE_PLUGIN_HELPERS`    | A script of [helper functions](#helper-functions) that ships with Sunshine, to dot-source. |
| `SUNSHINE_PLUGIN_OPT_<ID>`   | The value of each option, with the option ID in upper case. Booleans are `true` or `false`. Stream scripts get the values the application and client [override](#overriding-options). |

The data folder is created when the plugin is installed, and only administrators can write to it by default. If a do
or undo script that is not elevated needs to write there, grant users access to it in the install script.

The do, undo, connect and disconnect scripts also receive these, which describe the application and the client that
most recently launched or resumed it:

| Variable                               | Value                                                                       |
|----------------------------------------|-----------------------------------------------------------------------------|
| `SUNSHINE_APP_ID`, `SUNSHINE_APP_NAME` | The application being streamed.                                             |
| `SUNSHINE_CLIENT_NAME`                 | The client's name.                                                          |
| `SUNSHINE_CLIENT_WIDTH`, `SUNSHINE_CLIENT_HEIGHT` | The client's resolution.                                         |
| `SUNSHINE_CLIENT_FPS`                  | The client's frame rate, as a whole number.                                 |
| `SUNSHINE_CLIENT_FPS_X100`, `SUNSHINE_CLIENT_FPS_X1000` | The frame rate times 100 or 1000, for fractional rates.    |
| `SUNSHINE_CLIENT_FPS_LIMIT_X1000`      | The frame rate limit for games the client asked for, times 1000. Not set when it asked for none. |
| `SUNSHINE_CLIENT_HDR`                  | `true` or `false`.                                                          |
| `SUNSHINE_CLIENT_GCMAP`                | The bitmap of connected gamepads.                                           |
| `SUNSHINE_CLIENT_HOST_AUDIO`           | `true` when audio plays on this host.                                       |
| `SUNSHINE_CLIENT_ENABLE_SOPS`          | `true` when the client asked for optimized game settings.                   |
| `SUNSHINE_CLIENT_AUDIO_CONFIGURATION`  | `2.0`, `5.1` or `7.1`.                                                      |
| `SUNSHINE_CLIENT_AUDIO_SURROUND_PARAMS` | The surround channel parameters.                                           |
| `SUNSHINE_SESSION_TRACE_ID`, `SUNSHINE_SESSION_TRACE_DIR` | When the session is traced, its trace's ID and folder (see [Session traces](#session-traces)), which programs the script starts inherit. |

They receive `SUNSHINE_PLUGIN_LAUNCH_ARGS` as well when the client sent [launch arguments](#launch-arguments) for the
plugin. The launch script receives all of these too.

A client command's script receives `SUNSHINE_CLIENT_COMMAND_ID`, `SUNSHINE_CLIENT_COMMAND_LABEL`,
`SUNSHINE_CLIENT_NAME`, `SUNSHINE_APP_ID` and `SUNSHINE_APP_NAME`, and `SUNSHINE_SESSION_TRACE_ID` and
`SUNSHINE_SESSION_TRACE_DIR` when the client's session is traced.

### Helper functions
Dot-source `$env:SUNSHINE_PLUGIN_HELPERS` to use these:

* `Import-CompiledType <name> <source>` loads a C# type, such as one that declares Windows API functions with
  `DllImport`. `Add-Type -TypeDefinition` compiles the source on every run, which adds a quarter of a second or more to
  each script; this compiles it once into the data folder and loads it from there afterwards. It compiles in memory
  instead when the script can't write to the data folder.

```powershell
. $env:SUNSHINE_PLUGIN_HELPERS
Import-CompiledType 'MyPluginNative' @'
using System.Runtime.InteropServices;
public static class MyPluginNative {
    [DllImport("user32.dll")] public static extern int GetSystemMetrics(int index);
}
'@
[MyPluginNative]::GetSystemMetrics(0)
```

## Logs
The output of install, uninstall, action, apply, client command, do, undo, connect and disconnect scripts goes to
`<id>.log` in the `plugin-data` folder of the config directory, and *View log* on the plugin's page shows it. Each run
of a do, undo, connect or disconnect script starts with a line naming it, the application and the time, and the log
starts over once it grows past 1 MB. Installing, uninstalling, applying options or running an action also starts it
over. The output of a choices script goes to `.choices.log` and that of a status script to `.status.log`, both in
the plugin's data folder. A restore displays script adds to `<id>.log`, after a line saying it is restoring the
displays.

## Notes for coding agents
If you are an AI coding agent writing a plugin, follow these as well as the reference above.

* Work in a folder the user can write to, such as one under their Documents folder. Don't write to the Sunshine
  install folder, and don't change its permissions: that would let any account on the computer run code as
  administrator.
* You can't finish the install yourself. Tell the user the folder you built the plugin in, and that they need to
  select *Import plugin* on the **Plugins** page, enter that folder, and then select *Install & Activate*.
* Scripts run under Windows PowerShell 5.1, not PowerShell 7. Avoid syntax it doesn't have, such as `&&`, `||`, `?:`
  and `??`. Keep scripts to ASCII, or save them as UTF-8 with a BOM, because 5.1 misreads UTF-8 without one.
* Every script must be a `.ps1` file directly inside the plugin folder, including ones you dot-source for shared code.
* Run each script on its own before handing over. Set the variables it reads first, for example
  `$env:SUNSHINE_PLUGIN_DATA_DIR`, `$env:SUNSHINE_PLUGIN_OPT_LEVEL` and `$env:SUNSHINE_CLIENT_FPS`.
* A do script that exits with a non-zero code stops the application from starting, so catch failures in anything
  optional and carry on with a warning.
* Do scripts and undo scripts come in pairs. Undo must put back what do changed, and must be safe to run when do
  didn't finish or when there's nothing to undo.
* A plugin that changes the displays should have a `restore_displays` script, usually its undo script, so *Restore
  Displays* can put things back after a stream that didn't end cleanly.
* Do, undo, connect and disconnect scripts have 30 seconds to finish. One still running then is ended, and the stream
  carries on as if it had finished, so its undo script still runs later. Keep any wait an option sets well under
  that limit.
* Only set `elevated` when the scripts need it. Do scripts that aren't elevated run as the signed-in user, which is
  what most things on the desktop need.
* Download dependencies in the install script. Pin an exact version and verify a SHA-256 checksum, and retry, since
  downloads can fail briefly.
* The install script must work when it runs over an earlier install, since a new `version` runs it again without
  running the old uninstall script first. Replace files in place rather than deleting folders that also hold settings
  or state, stop anything the plugin left running that holds its files, and remove a firewall rule or scheduled task
  before adding it again. If the new version no longer needs something an earlier one set up, remove it here.
  Bundled plugins are reinstalled this way automatically when Sunshine starts after an update, or when they're updated
  on the **Plugins** page; custom plugins wait for *Reinstall*.
* Don't assume a command is on `PATH` or what the working directory is. Build paths from `$PSScriptRoot` and
  `$env:SUNSHINE_PLUGIN_DATA_DIR`.
