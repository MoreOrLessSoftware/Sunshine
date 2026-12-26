# Publisher, links and update source of this build. The values come from a file in the branding folder, see
# branding/README.md. A value set on the command line, such as -DSUNSHINE_PUBLISHER_NAME=..., wins over the file.

set(SUNSHINE_BRANDING "mlsoft"
        CACHE STRING "Branding to build with: the name of a file in the branding folder, or the path of another one.")

if(IS_ABSOLUTE "${SUNSHINE_BRANDING}")
    set(BRANDING_FILE "${SUNSHINE_BRANDING}")
else()
    set(BRANDING_FILE "${CMAKE_SOURCE_DIR}/branding/${SUNSHINE_BRANDING}.cmake")
endif()
if(NOT EXISTS "${BRANDING_FILE}")
    message(FATAL_ERROR "Branding file not found: ${BRANDING_FILE}. Set SUNSHINE_BRANDING to the name of a file in "
            "the branding folder, or to the full path of one.")
endif()
include("${BRANDING_FILE}")

# Declare an override for a branding value and settle on the value to use.
macro(branding_value name branding_name description)
    set(${name} "" CACHE STRING "${description} Empty uses the branding file's.")
    if("${${name}}" STREQUAL "")
        set(${name} "${${branding_name}}")
    endif()
endmacro()

branding_value(SUNSHINE_PUBLISHER_NAME BRANDING_PUBLISHER_NAME
        "The name of the publisher (not developer) of the application.")
branding_value(SUNSHINE_GITHUB_REPO BRANDING_GITHUB_REPO
        "The project's GitHub repository, as owner/name. The update check reads its releases.")
branding_value(SUNSHINE_PLUGIN_CATALOG_URL BRANDING_PLUGIN_CATALOG_URL
        "The https:// address of the catalog the bundled plugins are updated from.")
branding_value(SUNSHINE_PUBLISHER_WEBSITE BRANDING_WEBSITE_URL
        "The URL of the publisher's website.")
branding_value(SUNSHINE_PUBLISHER_ISSUE_URL BRANDING_SUPPORT_URL
        "The URL of the publisher's support site or issue tracker.")
branding_value(SUNSHINE_DOCS_URL BRANDING_DOCS_URL
        "The URL of a documentation site built from the docs folder.")
branding_value(SUNSHINE_DISCORD_URL BRANDING_DISCORD_URL
        "The URL of a Discord invite.")
branding_value(SUNSHINE_DISCUSSIONS_URL BRANDING_DISCUSSIONS_URL
        "The URL of a discussion forum.")
branding_value(SUNSHINE_UPSTREAM_NAME BRANDING_UPSTREAM_NAME
        "The project this one is based on.")
branding_value(SUNSHINE_UPSTREAM_URL BRANDING_UPSTREAM_URL
        "The URL of the project this one is based on.")

if("${SUNSHINE_PUBLISHER_NAME}" STREQUAL "")
    message(FATAL_ERROR "${BRANDING_FILE} must set BRANDING_PUBLISHER_NAME")
endif()
if(NOT "${SUNSHINE_GITHUB_REPO}" MATCHES "^[A-Za-z0-9._-]+/[A-Za-z0-9._-]+$")
    message(FATAL_ERROR "${BRANDING_FILE} must set BRANDING_GITHUB_REPO as owner/name")
endif()

set(SUNSHINE_PROJECT_URL "https://github.com/${SUNSHINE_GITHUB_REPO}")
if("${SUNSHINE_PUBLISHER_ISSUE_URL}" STREQUAL "")
    set(SUNSHINE_PUBLISHER_ISSUE_URL "${SUNSHINE_PROJECT_URL}")
endif()

# HEAD is the repository's default branch, whatever its name
if("${SUNSHINE_DOCS_URL}" STREQUAL "")
    set(SUNSHINE_CONFIGURATION_DOCS_URL "${SUNSHINE_PROJECT_URL}/blob/HEAD/docs/configuration.md")
else()
    set(SUNSHINE_CONFIGURATION_DOCS_URL "${SUNSHINE_DOCS_URL}/latest/md_docs_2configuration.html")
endif()

# The web UI is built with these, see vite.config.js
set(SUNSHINE_BRANDING_JSON "${CMAKE_BINARY_DIR}/branding.json")
file(CONFIGURE OUTPUT "${SUNSHINE_BRANDING_JSON}" CONTENT [[{
  "githubRepo": "@SUNSHINE_GITHUB_REPO@",
  "publisherName": "@SUNSHINE_PUBLISHER_NAME@",
  "websiteUrl": "@SUNSHINE_PUBLISHER_WEBSITE@",
  "docsUrl": "@SUNSHINE_DOCS_URL@",
  "discordUrl": "@SUNSHINE_DISCORD_URL@",
  "discussionsUrl": "@SUNSHINE_DISCUSSIONS_URL@",
  "upstreamName": "@SUNSHINE_UPSTREAM_NAME@",
  "upstreamUrl": "@SUNSHINE_UPSTREAM_URL@"
}
]] @ONLY)

message(STATUS "Branding: ${SUNSHINE_PUBLISHER_NAME} (${SUNSHINE_GITHUB_REPO})")
