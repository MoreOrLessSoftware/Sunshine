# Sunshine Launch for Playnite

A Playnite 10 extension that lets Sunshine's Playnite plugin start a game and learn when it ends. Sunshine's plugin
installs it.

It serves the named pipe `Sunshine.Playnite` to programs of the same user, with one JSON object per line.

| To the extension | |
|---|---|
| `{"type":"start","game":"Tinykin"}` | Start a game, and follow it on this connection. |
| `{"type":"stop","game":"Tinykin"}` | Close a game that a `start` launched, and follow it. |

`game` is a Playnite ID, the game's ID in its store (such as a Steam app ID) or its name, in that order. Case is
ignored in names. When several games match, installed ones win, then the most recently played.

| From the extension | |
|---|---|
| `{"type":"found","id":"...","name":"..."}` | The game the request is about. |
| `{"type":"started","pid":1234}` | It's running; `pid` is 0 when Playnite doesn't know it. |
| `{"type":"shown"}` | Its window is on the screen. Sent after `started`, at most two minutes later. |
| `{"type":"stopped","restoring":false}` | It ended, or for `stop`, there was nothing to close. `restoring` is true while Playnite turns HDR off after it. |
| `{"type":"cancelled"}` | It didn't start. |
| `{"type":"error","message":"..."}` | The request can't be carried out. |

Run `build.ps1` to test it and make `dist/SunshineLaunch.pext`.
