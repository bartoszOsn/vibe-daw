# cmake -DSOURCE=<ui/dist> -DDESTINATION=<app ui folder> [-DLICENSE_SOURCE=.. -DLICENSE_DESTINATION=..] -P CopyUi.cmake
# Replaces DESTINATION with a copy of SOURCE. Only warns if SOURCE has no index.html (UI not built).
if(NOT EXISTS "${SOURCE}/index.html")
  message(WARNING "Built UI not found in ${SOURCE}; run `pnpm --filter ui build` and build again. "
                  "The desktop app shows an explanation page instead of the UI.")
else()
  file(REMOVE_RECURSE "${DESTINATION}")
  file(COPY "${SOURCE}/" DESTINATION "${DESTINATION}")
endif()
if(LICENSE_SOURCE AND LICENSE_DESTINATION)
  configure_file("${LICENSE_SOURCE}" "${LICENSE_DESTINATION}" COPYONLY)
endif()
