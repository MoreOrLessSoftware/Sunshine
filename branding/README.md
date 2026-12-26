# Branding

The `.cmake` files here decide whose build this is: the publisher and links in the web UI, the program's file
properties, the log and the Windows installer, and the GitHub repository whose releases the update check reads.

## Use your own

1. Copy `mlsoft.cmake` to `<your-org>.cmake` and fill in your values. `lizardbyte.cmake` is a template that sets
   every value; it isn't used unless selected.
2. Select it when configuring, with `-DSUNSHINE_BRANDING=<your-org>`. To make it your fork's default, change the default
   of `SUNSHINE_BRANDING` in `cmake/prep/branding.cmake`.

`SUNSHINE_BRANDING` also takes the path of a file kept outside the repository.

## Values

Only the first two are required. Leave out a link, or set it to an empty string, to hide it.

| Value                         | Used for                                                                                |
|-------------------------------|-----------------------------------------------------------------------------------------|
| `BRANDING_PUBLISHER_NAME`     | Company name in the program's properties, the installer and the log                     |
| `BRANDING_GITHUB_REPO`        | `owner/name` of the project: its link, license, releases for the update check           |
| `BRANDING_PLUGIN_CATALOG_URL` | Catalog the bundled plugins are updated from; they only update with Sunshine when empty |
| `BRANDING_WEBSITE_URL`        | Website button in the web UI                                                            |
| `BRANDING_SUPPORT_URL`        | Support link in the log and the installer; the project page when empty                  |
| `BRANDING_DOCS_URL`           | Documentation site built from `docs`; the files on GitHub are linked when empty         |
| `BRANDING_DISCORD_URL`        | Discord button in the web UI                                                            |
| `BRANDING_DISCUSSIONS_URL`    | Discussions button in the web UI                                                        |
| `BRANDING_UPSTREAM_NAME`      | Project credited as "Based on ..." in the web UI                                        |
| `BRANDING_UPSTREAM_URL`       | Link for that credit                                                                    |

A single value can also be overridden with the CMake option of the same name, such as
`-DSUNSHINE_PUBLISHER_NAME="My Name"`. See `cmake/prep/branding.cmake`.

Sunshine is licensed under the GPL, so keep `LICENSE`, `NOTICE` and existing copyright notices, whatever the branding.

## What isn't covered

- GitHub reads `.github/ISSUE_TEMPLATE` straight from the repository, so edit those files by hand.
- The Linux, macOS and Docker packaging under `packaging` and `docker` still names LizardByte.
- The app ID, `dev.lizardbyte.app.Sunshine`, is part of file names and stays the same.
- Links to projects Sunshine uses, such as the cover art database, the Featured page's app directory and libvirtualhid,
  stay with their owners. `cmake/scripts/check_branding.cmake` lists the ones allowed in the web UI, and fails the build
  when another upstream link appears, such as after merging from upstream.
