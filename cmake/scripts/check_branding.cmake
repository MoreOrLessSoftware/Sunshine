# Fails when the built web UI links to upstream Sunshine's sites although the build has other branding, such as
# after merging new pages from upstream. Run in script mode:
#   cmake -DWEB_DIR=<built web UI> -DGITHUB_REPO=<owner/name> [-DUPSTREAM_URL=<url>] -P check_branding.cmake

if("${GITHUB_REPO}" MATCHES "^LizardByte/")
    return()
endif()

# Content and projects that belong to LizardByte, whatever the branding
set(ALLOWED
        "https://app.lizardbyte.dev/app-directory"
        "https://github.com/LizardByte/libvirtualhid"
        "https://raw.githubusercontent.com/LizardByte/GameDB")

file(GLOB_RECURSE FILES "${WEB_DIR}/*.html" "${WEB_DIR}/*.js" "${WEB_DIR}/*.json")
if(NOT FILES)
    message(FATAL_ERROR "No web UI files found in ${WEB_DIR}")
endif()

set(FOUND)
foreach(FILE IN LISTS FILES)
    file(READ "${FILE}" CONTENT)
    string(REGEX MATCHALL "https?://[A-Za-z0-9./_-]*[Ll]izard[Bb]yte[A-Za-z0-9./_-]*" LINKS "${CONTENT}")
    foreach(LINK IN LISTS LINKS)
        set(LINK_ALLOWED FALSE)
        if(NOT "${UPSTREAM_URL}" STREQUAL "" AND "${LINK}" STREQUAL "${UPSTREAM_URL}")
            set(LINK_ALLOWED TRUE)
        endif()
        foreach(PREFIX IN LISTS ALLOWED)
            string(FIND "${LINK}" "${PREFIX}" POSITION)
            if(POSITION EQUAL 0)
                set(LINK_ALLOWED TRUE)
            endif()
        endforeach()
        if(NOT LINK_ALLOWED)
            file(RELATIVE_PATH NAME "${WEB_DIR}" "${FILE}")
            list(APPEND FOUND "${NAME}: ${LINK}")
        endif()
    endforeach()
endforeach()

if(FOUND)
    list(REMOVE_DUPLICATES FOUND)
    list(JOIN FOUND "\n  " FOUND)
    message(FATAL_ERROR "The web UI links to upstream's sites. Use src_assets/common/assets/web/branding.js for "
            "them, or allow them in cmake/scripts/check_branding.cmake:\n  ${FOUND}")
endif()
