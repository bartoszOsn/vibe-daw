# cmake -DSOURCE=<mcp-server/dist> -DDESTINATION=<app mcp-server/dist folder> -P CopyMcpServer.cmake
# T-100: replaces DESTINATION with the self-contained MCP server bundle (main.js, runs with plain `node` without
# node_modules) and its third-party license notices; the source map stays out of the app. Only warns if SOURCE has no
# main.js (MCP server not built): the "Connect AI" dialog then explains how to get it.
if(NOT EXISTS "${SOURCE}/main.js")
  message(WARNING "MCP server bundle not found in ${SOURCE}; run `pnpm --filter @vibe-daw/mcp-server build` and build "
                  "again. The desktop app's \"Connect AI\" dialog shows a hint instead of the server path.")
  return()
endif()
file(REMOVE_RECURSE "${DESTINATION}")
file(COPY "${SOURCE}/main.js" DESTINATION "${DESTINATION}")
if(EXISTS "${SOURCE}/THIRD_PARTY_LICENSES.txt")
  file(COPY "${SOURCE}/THIRD_PARTY_LICENSES.txt" DESTINATION "${DESTINATION}")
endif()
