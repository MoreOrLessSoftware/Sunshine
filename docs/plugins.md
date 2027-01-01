# Plugins
Plugins automate setup that would otherwise be done with
[preparation commands](configuration.md#global_prep_cmd). A plugin bundles the scripts that run when a stream
starts and stops, a step that downloads whatever the scripts depend on, and a set of options you can change from
the web UI.

> [!NOTE]
> Plugins currently run PowerShell scripts and are only supported on Windows.

## Using plugins
Open the **Plugins** page in the web UI. Each plugin can be:

* **Installed** — *Install & Activate* runs the plugin's install script, which downloads its dependencies, and
  activates the plugin once the script succeeds. The output is shown under *View log*.
* **Activated** — an active plugin runs for every application. Use the *Active* switch to turn it off or back on
  without uninstalling. To skip a plugin for one application, uncheck it under *Plugins* when editing that
  application, or select *Apps & plugins* to see every application against every active plugin. In that grid,
  the checkbox next to an application or under a plugin changes the whole row or column.
* **Configured** — change the plugin's options and select *Save options*. The new values apply to the next stream.
  Some options take effect right away by running a script as administrator. If that script fails, the card shows the
  failure, nothing is saved, and you can select *Save options* again once the problem is fixed.
* **Tested** — some plugins add buttons to their card, such as *Start test*, and a live view below them. A button
  runs one of the plugin's scripts right away, as administrator; its output is shown under *View log*.
* **Reinstalled** — *Reinstall* runs an installed plugin's install script again, keeping its options and whether it's
  active. A plugin needs this when its version changes: its page shows *Reinstall needed*, and it doesn't run for
  streams or add client commands until it's reinstalled. When a bundled plugin changed with an update of Sunshine,
  Sunshine reinstalls it itself when it starts, once someone is signed in. If that fails, the plugin's page shows the
  failure and its log, and you can select *Reinstall* to try again. A custom plugin imported again with a new version
  waits for you to select *Reinstall*.
* **Updated** — bundled plugins can be updated without updating Sunshine; see [Updating plugins](#updating-plugins).
* **Uninstalled** — deactivates the plugin, runs its uninstall script, and deletes the files it downloaded.

Active plugins run before the global and application preparation commands, in plugin order. Their undo scripts
run after the preparation commands are undone, in reverse order. If a plugin's do script fails, the application is
not started, just as with a failing preparation command.

A plugin can also have connect and disconnect scripts, which run like preparation commands with the `connect`
type: the connect script runs when a client resumes the running application, and the disconnect script runs when
the last client leaves it running. They see the frame rate and other `SUNSHINE_CLIENT_*` values of the client that
is resuming.

### Settings for one application or client
A plugin's options can differ for an application or a client:

* **For an application** — when editing the application, select *Settings* next to the plugin under *Plugins*.
* **For a client** — on the **Clients + PIN** page, select *Edit* next to the device, then *Settings* next to the
  plugin. Uncheck a plugin there to turn it off for the device's streams.

Turn on *Override* next to an option to give it a value of its own. The plugin's own value applies unless the
application overrides it, and the client's value wins over both. The Plugins page marks the options that are overridden
somewhere with `*` and says how many applications and clients override them. Some options can't be overridden, such as
those that change a driver or only make sense for the whole host.

The do and undo scripts use the settings of the client that started the application, even when another client resumes
it later. The connect and disconnect scripts use the settings of the client resuming it. Unpairing a client removes its
settings.

## Bundled plugins

| Plugin           | What it does                                                                                                                                                                                                                                          |
|------------------|-------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------|
| Virtual Display  | Creates a virtual display matching the client's resolution and frame rate using [sunshine-vdisplay](https://github.com/Zayrick/sunshine-vdisplay), and removes it when the stream ends. The refresh rate can be a multiple of the client frame rate. When a client resumes at another resolution or a higher frame rate, the display switches to that mode, unless *Match the resolution when a client resumes* is off. If the display doesn't have the mode, it is removed and created again, which takes a few seconds and can move or minimize the application's window. Each client gets its own virtual monitor unless *Shared virtual monitor for all clients* is on. *Start the stream on a new desktop* creates a temporary Windows desktop first using the [VirtualDesktop](https://github.com/MScholtes/PSVirtualDesktop) PowerShell module, and removes it when the stream ends. If you installed this plugin before that option existed, select *Reinstall* on its page to add the module. *10-bit SDR* sets the driver's `sdrBits` registry value and turns on Windows' Auto Color Management for the virtual monitor at the start of each stream, since Windows otherwise keeps composing the desktop in 8 bits. Saving a change reloads the driver, so end any stream first. Turning the option off leaves Auto Color Management as it is on monitors that already have it. |
| Display Manager  | Sets a physical display to the client's resolution while it streams, and makes it the primary display. If the display doesn't support the client's resolution, its resolution and refresh rate are left as they are. Otherwise it gets the refresh rate that matches the client's frame rate, or the *FPS limit* chosen in MoreOrLessSoftware Moonlight when that is lower. *When the exact refresh rate isn't available* picks the next lower rate (the default, recommended with V-Sync off) or the next higher one; when there is none on that side, the closest one on the other side is used. For example, a 100 FPS stream limited to 97 FPS gets 97 Hz; on a display with only 60 and 100 Hz it gets 60 Hz, or 100 Hz with the next higher one. The rate stays the same when a client resumes with another limit. *Primary display* picks the display, turning it on if it's off; *Don't change* uses the current primary display. *Turn off other displays* and *Start the stream on a new desktop* work as in *Virtual Display*. The previous layout, resolutions and refresh rates come back when the application quits. |
| RTSS Frame Limit | Sets the [RivaTuner Statistics Server](https://www.guru3d.com/download/rtss-rivatuner-statistics-server-download/) frame rate limit to the client frame rate, or to the *FPS limit* chosen in MoreOrLessSoftware Moonlight, and restores the previous limit afterwards. RTSS 7.3.7 or newer must already be installed. If RTSS isn't running, it is started for the stream and closed afterwards. The limit is set again when a client resumes, using that client's frame rate or FPS limit, unless *Re-apply the limit when a client resumes* is off. |
| Nyrna            | Adds a *Suspend* command to the [client commands](client_commands.md) in Moonlight's in-stream menu. It suspends the game or application in the foreground with [Nyrna](https://nyrna.merritt.codes/). While it's suspended, a notification on this PC shows a picture of it with a *Resume* button, and the command becomes *Resume (name)*, which you can change with the *Resume command label* option. If Nyrna is already running here (installed, with its tray icon), the command presses its hotkey, set in the plugin's options. Nyrna runs through scheduled tasks in the *Sunshine* folder of Task Scheduler, as the signed-in user with full rights, so it can also resume games that run as administrator. Games with anti-cheat usually can't be suspended. |
| Stadia Controller | Runs the [Stadiacast](https://github.com/MoreOrLessSoftware/stadiacast) receiver while a stream is running, so a Stadia Controller in Wi-Fi mode becomes a virtual Xbox Series controller (with the *Virtual Controllers* plugin) or Xbox 360 controller (with ViGEmBus). Wake the controller once the stream has started. *Start test* runs the receiver without a stream, and the card shows the controller connecting and every button, stick and trigger live. *Headset audio* plays this PC's sound on a headset plugged into the controller, and a *Headset audio* command in Moonlight's menu switches it on or off for the rest of the stream. *Mute the stream while headset audio is on* sends Moonlight silence while the headset plays, so the sound isn't heard twice. It needs [ffmpeg](https://ffmpeg.org/) with libopus: *Download ffmpeg for headset audio* fetches a copy, or install it yourself, for example with `winget install Gyan.FFmpeg`. The controller must first be set up for Wi-Fi with `stadiacast-provision`, as the [original Stadiacast project](https://github.com/jkfran/stadiacast#quick-start) explains, and must use this PC as its DNS server; see the [Stadiacast setup guide](https://github.com/MoreOrLessSoftware/stadiacast/blob/main/docs/setup.md). |
| Virtual Controllers | Installs the Sunshine Gamepad Driver (xgpad), which presents the client's controllers as Xbox Series X\|S or DualSense controllers. *Controller type* picks which, per application and client: Automatic makes PlayStation controllers, and controllers with motion sensors or a touchpad, DualSense controllers. Clients switch their controllers between *Xbox* and *DualSense* from the plugin's page of the [client commands](client_commands.md), until the stream ends; switching reconnects the controllers. Windows only. |
| Latency Test     | Adds a *Latency Test* command to the [client commands](client_commands.md) in Moonlight's in-stream menu. It runs a test pattern that the Latency Cam phone app films to measure the stream's latency and pacing: scan the QR code it shows with the phone. Results are saved in *Documents\Latency Cam*. Installing it downloads the [latency-analyzer](https://github.com/MoreOrLessSoftware/latency-analyzer) tools and adds a firewall rule that lets a phone on the local network reach port 48100, which uninstalling removes. A *Close Latency Test* command appears while the test is in the foreground. *Launch Latency Test* on the plugin's page opens the test on this PC without a client command. |
| Playnite         | Starts a game from this PC's [Playnite](https://playnite.link/) library in place of the application when the client asks for one, and ends the stream when the game ends. In Moonlight, add `--launch-arg playnite.game=<game>` to the command that starts the stream, where the game is its name, its ID in its store (such as a Steam app ID) or its Playnite ID. *Close the game when the session is quit* closes a game the stream started; disconnecting leaves it running. The stream starts once the game's window is on the screen, or after *Wait for the game to show*. Installing it adds the Sunshine Launch extension, which comes with the plugin, to Playnite 10, and closes Playnite if it's open. |
| Steam            | Starts one of this PC's installed Steam games in place of the application when the client asks for one, and ends the stream when the game ends. In Moonlight, add `--launch-arg steam.game=<game>` to the command that starts the stream, where the game is its name or its Steam app ID. *Close the game when the session is quit* closes a game the stream started; disconnecting leaves it running. The stream starts once the game's window is on the screen, or after *Wait for the game to show*. |
| V-Sync Toggle    | Changes the graphics driver's global V-Sync setting and restores the previous setting afterwards. On NVIDIA GPUs it uses [vsync-toggle](https://github.com/xanderfrangos/vsync-toggle). On AMD GPUs it sets the driver's *Wait for Vertical Refresh* setting, which applies to games started after the change. |

Using *Virtual Display* with a refresh rate multiplier together with *RTSS Frame Limit* runs the display faster than
the stream while keeping games capped at the client frame rate.

While *Virtual Display* or *Display Manager* runs for an application, Sunshine skips its *Device configuration* setting
(Video > Built-in Device Config) for that stream, so the plugin alone sets up the displays. Only one plugin that sets up the displays runs
for a stream: when both are active for an application, the first in plugin order runs and the other is skipped, unless
the client turned the first one off. Exclude the one you don't want from the application, or turn it off for a client. Applications that exclude the plugin use *Device configuration*
as usual.

## Updating plugins
The **Plugins** page looks for newer versions of the plugins when you open it, at most once a day, and when you select
*Check for updates*. Nothing is installed by itself: a plugin with a newer version shows *Update available* and a blue
dot in the sidebar, and *Update to* on its page downloads it. Each plugin is updated on its own.

Bundled plugins come with Sunshine, and their updates from a catalog on GitHub. Sunshine checks each download against
the checksum in the catalog, and reinstalls the plugin right away if it's installed, keeping its options. This isn't
possible while a stream or its app is running. An update that needs a newer Sunshine says so instead.

An updated plugin replaces the one that came with Sunshine until a later Sunshine comes with that version or a higher
one. To go back sooner, select *Use the bundled version* on the plugin's page. Some plugins, such as xgpad, depend on
files that are built with Sunshine, and only update with it.

## Custom plugins
*Import plugin* on the **Plugins** page adds a plugin that doesn't come with Sunshine. Enter the full path of a folder
on this PC that holds the plugin's `plugin.json`, or the `https://` address of the plugin's GitHub repository or update
feed. Sunshine downloads the plugin's latest release, checks it against the checksum in the feed, and copies it into
its plugins folder. The plugin's page shows where it was imported from.

Plugins imported from a URL are [updated](#updating-plugins) from there. If the plugin is installed, select *Reinstall*
after updating it to run its new install script. A plugin imported from a folder is updated by importing the folder
again.

## Writing a plugin
The [plugin guide](../src_assets/windows/assets/plugins/PLUGIN_GUIDE.md) explains how to build your own, step by step and for coding agents, and describes everything a plugin can do. Sunshine ships with it, under *Plugin guide* on the **Plugins** page.

<div class="section_buttons">

| Previous                        |                                    Next |
|:--------------------------------|----------------------------------------:|
| [App Examples](app_examples.md) | [Awesome-Sunshine](awesome_sunshine.md) |

</div>

<details style="display: none;">
  <summary></summary>
  [TOC]
</details>
