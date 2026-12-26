# Third-party dependencies, pinned to exact commits and added with CPM.
#
# Set CPM_SOURCE_CACHE (environment or cache variable), e.g. ~/.cache/CPM, to share downloads
# between build directories and worktrees.
#
# Every dependency is fetched with vibe_fetch_git_commit(): a shallow (depth 1) fetch of exactly the
# pinned commit SHA, retried on failure and verified with `git rev-parse HEAD`. Full clones of JUCE
# and Tracktion Engine are large and failed transiently on CI runners. CPM/FetchContent's own
# GIT_SHALLOW is not used: JUCE is pinned to a commit that is not a tag, and CMake shallow-clones
# with --no-single-branch, which still downloads every branch tip and tagged commit.

include(CPM)
find_package(Git REQUIRED)

# Fails the configure step unless the git checkout in <source_dir> is at <commit>. Sources without
# git metadata are accepted: the CI CPM cache strips .git and is keyed on the hash of this file.
function(vibe_verify_git_commit name source_dir commit)
  if(NOT EXISTS "${source_dir}/.git")
    message(STATUS "${name}: no git metadata in ${source_dir}, commit not verified (cached sources)")
    return()
  endif()
  execute_process(
    COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
    WORKING_DIRECTORY "${source_dir}"
    OUTPUT_VARIABLE _head
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _result)
  if(NOT _result EQUAL 0 OR NOT _head STREQUAL commit)
    message(FATAL_ERROR "${name}: ${source_dir} is at '${_head}', expected pinned commit ${commit}. "
                        "Delete that directory and configure again.")
  endif()
endfunction()

# Shallow-fetches <repository> at exactly <commit> (git fetch --depth 1 <repository> <commit>, retried)
# into the CPM source cache (or the build tree without one) and returns the directory in <out_var>.
# No submodules are fetched. A finished checkout is marked with .vibe-commit and reused.
function(vibe_fetch_git_commit name repository commit out_var)
  string(TOLOWER "${name}" _lower)
  string(SUBSTRING "${commit}" 0 12 _short)
  if(CPM_SOURCE_CACHE)
    set(_dir "${CPM_SOURCE_CACHE}/${_lower}/git-${_short}")
  else()
    set(_dir "${CMAKE_BINARY_DIR}/_deps/${_lower}-src")
  endif()
  set(${out_var} "${_dir}" PARENT_SCOPE)

  get_filename_component(_parent "${_dir}" DIRECTORY)
  file(MAKE_DIRECTORY "${_parent}")
  file(LOCK "${_dir}.lock" GUARD FUNCTION)

  if(EXISTS "${_dir}/.vibe-commit")
    file(READ "${_dir}/.vibe-commit" _marker)
    string(STRIP "${_marker}" _marker)
    if(_marker STREQUAL commit)
      vibe_verify_git_commit(${name} "${_dir}" ${commit})
      return()
    endif()
  endif()

  message(STATUS "${name}: fetching ${repository} at ${commit} (depth 1)")
  file(REMOVE_RECURSE "${_dir}")
  file(MAKE_DIRECTORY "${_dir}")
  execute_process(COMMAND "${GIT_EXECUTABLE}" -c init.defaultBranch=main init -q
                  WORKING_DIRECTORY "${_dir}" COMMAND_ERROR_IS_FATAL ANY)
  foreach(_attempt RANGE 1 3)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" fetch -q --depth 1 --no-tags "${repository}" ${commit}
      WORKING_DIRECTORY "${_dir}"
      RESULT_VARIABLE _result)
    if(_result EQUAL 0)
      break()
    endif()
    message(STATUS "${name}: git fetch attempt ${_attempt} failed (${_result})")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 10)
  endforeach()
  if(NOT _result EQUAL 0)
    message(FATAL_ERROR "${name}: could not fetch ${repository} at ${commit}")
  endif()
  execute_process(COMMAND "${GIT_EXECUTABLE}" -c advice.detachedHead=false checkout -q --detach FETCH_HEAD
                  WORKING_DIRECTORY "${_dir}" COMMAND_ERROR_IS_FATAL ANY)
  vibe_verify_git_commit(${name} "${_dir}" ${commit})
  file(WRITE "${_dir}/.vibe-commit" "${commit}\n")
endfunction()

# Tracktion Engine (GPLv3 / commercial). Pinned to tag v3.2.0 (VIBE_TRACKTION_COMMIT is the commit
# the tag points to).
# Its JUCE git submodule (modules/juce) uses an SSH URL (git@github.com:...), which fails on machines
# without GitHub SSH keys (CI). vibe_fetch_git_commit() never fetches submodules, and JUCE is added
# separately at exactly the commit the submodule points to in this release.
# VIBE_TRACKTION_VERSION and VIBE_TRACKTION_COMMIT must always be changed together (the version
# string is printed by `vibe-engine --version`); also update VIBE_JUCE_COMMIT to the new
# modules/juce submodule commit.
set(VIBE_TRACKTION_VERSION "3.2.0")
set(VIBE_TRACKTION_COMMIT "0a5f4e6a5f53d09c89b414a44386a12df7fa1ec6")

# JUCE 8 (AGPLv3 / commercial; GPLv3-compatible use) at the commit referenced by
# tracktion_engine v3.2.0 (modules/juce submodule).
set(VIBE_JUCE_COMMIT "19edd538429c93d277bf95b55aaa7e3eb545f951")

# This commit is 8.0.6-19-g19edd53842, not a release tag.
vibe_fetch_git_commit(JUCE https://github.com/juce-framework/JUCE.git ${VIBE_JUCE_COMMIT} _vibe_juce_dir)
CPMAddPackage(
  NAME JUCE
  SOURCE_DIR "${_vibe_juce_dir}"
  EXCLUDE_FROM_ALL YES
  OPTIONS "JUCE_BUILD_EXAMPLES OFF" "JUCE_BUILD_EXTRAS OFF" "JUCE_ENABLE_MODULE_SOURCE_GROUPS ON")

# JUCE's recommended config flags hard-code /Zi for MSVC Debug; use /Z7 like the rest of the build
# (see CMAKE_MSVC_DEBUG_INFORMATION_FORMAT in the top-level CMakeLists.txt) so ccache can cache it.
if(MSVC)
  get_target_property(_vibe_juce_config_flags juce_recommended_config_flags INTERFACE_COMPILE_OPTIONS)
  string(REPLACE "/Zi" "/Z7" _vibe_juce_config_flags "${_vibe_juce_config_flags}")
  set_target_properties(juce_recommended_config_flags PROPERTIES INTERFACE_COMPILE_OPTIONS
                                                                 "${_vibe_juce_config_flags}")
  unset(_vibe_juce_config_flags)
endif()

# Local patches of dependency sources (T-113, T-114): replaces the only occurrence of <old> in the variable <text_var>
# (read from <file_name>); the configure step fails if <old> is not found exactly once.
function(vibe_replace_exactly_once file_name text_var old new)
  string(LENGTH "${${text_var}}" _len)
  string(REPLACE "${old}" "" _without "${${text_var}}")
  string(LENGTH "${_without}" _len_without)
  string(LENGTH "${old}" _len_old)
  math(EXPR _matches "(${_len} - ${_len_without}) / ${_len_old}")
  if(NOT _matches EQUAL 1)
    message(FATAL_ERROR "Expected exactly one '${old}' in ${file_name} (found ${_matches}); "
                        "update the local patch in cmake/Dependencies.cmake")
  endif()
  string(REPLACE "${old}" "${new}" _patched "${${text_var}}")
  set(${text_var} "${_patched}" PARENT_SCOPE)
endfunction()

# Writes <content> to <path> only if it differs, so configuring again does not rebuild the file.
function(vibe_write_if_different path content)
  file(WRITE "${path}.tmp" "${content}")
  file(COPY_FILE "${path}.tmp" "${path}" ONLY_IF_DIFFERENT)
  file(REMOVE "${path}.tmp")
endfunction()

# Compiles patched copies of source files instead of the originals in a JUCE module. The files are #included by the
# module's unity file, so that is copied too, and the module target gets the copy as its source.
#   module      JUCE module target, e.g. tracktion_engine
#   module_dir  its source folder, with forward slashes (file(TO_CMAKE_PATH))
#   unity_file  the unity file in module_dir that includes the files
#   ARGN        every patched file of that unity file, relative to module_dir. The caller has already written each patched
#               copy to ${CMAKE_BINARY_DIR}/_vibe_patched/<module>/<file name>.
# Call it once per unity file (the .cpp, also where macOS compiles a .mm), with all its patched files: a second call no
# longer finds the original source. The configure step fails if the unity file does not include a patched file exactly
# once or is not a source of the module.
function(vibe_use_patched_files module module_dir unity_file)
  file(TO_CMAKE_PATH "${CMAKE_BINARY_DIR}/_vibe_patched/${module}" _patched_dir)
  file(READ "${module_dir}/${unity_file}" _unity)

  # The copy is in another folder: includes relative to the module folder get its path, the others are found on the
  # include path as before. Literal replacements, so no character of the path is an escape.
  string(REGEX MATCHALL "#include \"[^\"]+\"" _includes "${_unity}")
  list(REMOVE_DUPLICATES _includes)
  foreach(_include IN LISTS _includes)
    string(REGEX REPLACE "#include \"([^\"]+)\"" "\\1" _path "${_include}")
    if(NOT _path IN_LIST ARGN AND EXISTS "${module_dir}/${_path}")
      string(REPLACE "${_include}" "#include \"${module_dir}/${_path}\"" _unity "${_unity}")
    endif()
  endforeach()
  # The patched files are next to the copy.
  foreach(_file IN LISTS ARGN)
    get_filename_component(_name "${_file}" NAME)
    if(NOT EXISTS "${_patched_dir}/${_name}")
      message(FATAL_ERROR "${module}: no patched copy of ${_file} in ${_patched_dir}")
    endif()
    vibe_replace_exactly_once("${unity_file}" _unity "#include \"${_file}\"" "#include \"${_name}\"")
  endforeach()
  vibe_write_if_different("${_patched_dir}/${unity_file}" "${_unity}")

  # On macOS JUCE compiles <unity>.mm instead, if the module has one (the .cpp is then listed only as a header). It only
  # includes the unity file, so a copy next to the patched unity file includes that one.
  set(_compiled "${unity_file}")
  string(REGEX REPLACE "\\.cpp$" ".mm" _unity_mm "${unity_file}")
  if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND EXISTS "${module_dir}/${_unity_mm}")
    set(_compiled "${_unity_mm}")
    file(READ "${module_dir}/${_unity_mm}" _wrapper)
    string(FIND "${_wrapper}" "#include \"${unity_file}\"" _position)
    if(_position EQUAL -1)
      message(FATAL_ERROR "${module}: ${_unity_mm} does not include ${unity_file}; "
                          "update the local patch in cmake/Dependencies.cmake")
    endif()
    vibe_write_if_different("${_patched_dir}/${_unity_mm}" "${_wrapper}")
  endif()

  # The source is looked up by its normalised path, whatever slash form JUCE stored it with.
  get_target_property(_sources ${module} INTERFACE_SOURCES)
  set(_new_sources)
  set(_found FALSE)
  foreach(_source IN LISTS _sources)
    file(TO_CMAKE_PATH "${_source}" _normalised)
    if(_normalised STREQUAL "${module_dir}/${_compiled}")
      set(_source "${_patched_dir}/${_compiled}")
      set(_found TRUE)
    endif()
    list(APPEND _new_sources "${_source}")
  endforeach()
  if(NOT _found)
    message(FATAL_ERROR "${module}: ${_compiled} not found in the module's sources; "
                        "update the local patch in cmake/Dependencies.cmake")
  endif()
  set_property(TARGET ${module} PROPERTY INTERFACE_SOURCES ${_new_sources})
endfunction()

# Local patch (T-114), Linux only, applied to copies in the build tree (the cached sources stay pristine): JUCE's
# Linux event loop (juce_events/native/juce_Messaging_linux.cpp, InternalRunLoop::dispatchPendingEvents) collects the
# callbacks of every ready file descriptor, then calls them one after another, also a callback that an earlier one in
# the same batch has unregistered. The VST3 host's RunLoop (juce_VST3PluginFormat.cpp) registers one callback per
# descriptor of a JUCE-based plugin (its message pipe), capturing a shared RunLoop::Impl; when the message-queue
# callback destroys the last VST3 instance (project.new, device delete) while the plugin's descriptor is also ready,
# the next callback runs on the freed Impl: heap corruption, SIGSEGV/SIGABRT or a hang in the e2e tests' shared
# engine. Patched: a callback runs only while it is still registered. The configure step fails if the patched text
# no longer matches exactly (update this patch with JUCE).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  file(TO_CMAKE_PATH "${_vibe_juce_dir}/modules/juce_events" _vibe_je_module_dir)
  file(TO_CMAKE_PATH "${CMAKE_BINARY_DIR}/_vibe_patched/juce_events" _vibe_je_patched_dir)

  file(READ "${_vibe_je_module_dir}/native/juce_Messaging_linux.cpp" _vibe_je_messaging)
  # Single-line match: a checkout with CRLF line endings (Windows) patches the same way.
  vibe_replace_exactly_once(
    juce_Messaging_linux.cpp _vibe_je_messaging "(*fn)();"
    "if ([&] { const ScopedLock stillRegisteredLock (lock); return std::any_of (callbacks.begin(), callbacks.end(), [&fn] (const auto& entry) { return entry.second == fn; }); }()) (*fn)(); // Vibe DAW patch (T-114), see cmake/Dependencies.cmake"
  )
  # Marker for tests (tests/unit/LinuxEventLoopTests.cpp): the patched event loop is the one compiled in.
  string(APPEND _vibe_je_messaging
         "\n// Vibe DAW patch (T-114)\nextern \"C\" int vibeJuceLinuxEventLoopPatched() { return 1; }\n")
  vibe_write_if_different("${_vibe_je_patched_dir}/juce_Messaging_linux.cpp" "${_vibe_je_messaging}")

  vibe_use_patched_files(juce_events "${_vibe_je_module_dir}" juce_events.cpp native/juce_Messaging_linux.cpp)
  unset(_vibe_je_module_dir)
  unset(_vibe_je_patched_dir)
  unset(_vibe_je_messaging)
endif()

# Local patch (T-215), Windows only, same technique: a message loop that runs inside a message (live.getData, analysis
# commands, renders) delivers the messages posted before it started. Unpatched, InternalMessageQueue::dispatchMessages
# (juce_events/native/juce_Messaging_windows.cpp) takes all waiting messages out of the queue and calls them one after
# another. If one of them runs a message loop, the ones behind it wait until it returns. When that is the message of
# JUCE's timer thread, no timer of the process runs until the thread gives up on it after 300 ms: live data and meters
# stood still. Patched: every message stays in the queue until it is its turn, and a wake-up message (at most one from
# here) lets a nested loop go on with the rest. One dispatch still delivers all messages that were waiting when it began:
# loops that run for 1 ms between the parts of a batch (RpcServer::runInterlude) rely on it.
if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
  file(TO_CMAKE_PATH "${_vibe_juce_dir}/modules/juce_events" _vibe_je_module_dir)
  file(TO_CMAKE_PATH "${CMAKE_BINARY_DIR}/_vibe_patched/juce_events" _vibe_je_patched_dir)

  file(READ "${_vibe_je_module_dir}/native/juce_Messaging_windows.cpp" _vibe_je_messaging)
  # Single-line match: a checkout with CRLF line endings patches the same way.
  vibe_replace_exactly_once(
    juce_Messaging_windows.cpp _vibe_je_messaging "ReferenceCountedArray<MessageManager::MessageBase> messagesToDispatch;"
    "int waiting = 0; // Vibe DAW patch (T-215), see cmake/Dependencies.cmake"
  )
  vibe_replace_exactly_once(
    juce_Messaging_windows.cpp _vibe_je_messaging "messagesToDispatch.swapWith (messageQueue);"
    "waiting = messageQueue.size(); wakeUpPosted = false; // Vibe DAW patch (T-215), see cmake/Dependencies.cmake"
  )
  vibe_replace_exactly_once(
    juce_Messaging_windows.cpp _vibe_je_messaging "for (int i = 0; i < messagesToDispatch.size(); ++i)"
    "for (; waiting > 0; --waiting) // Vibe DAW patch (T-215), see cmake/Dependencies.cmake"
  )
  vibe_replace_exactly_once(
    juce_Messaging_windows.cpp _vibe_je_messaging "auto message = messagesToDispatch.getUnchecked (i);"
    "auto message = takeNextMessage(); if (message == nullptr) return; // Vibe DAW patch (T-215), see cmake/Dependencies.cmake"
  )
  vibe_replace_exactly_once(
    juce_Messaging_windows.cpp _vibe_je_messaging "ReferenceCountedArray<MessageManager::MessageBase> messageQueue;"
    "ReferenceCountedArray<MessageManager::MessageBase> messageQueue;
    bool wakeUpPosted = false; // Vibe DAW patch (T-215), see cmake/Dependencies.cmake

    ReferenceCountedObjectPtr<MessageManager::MessageBase> takeNextMessage()
    {
        const ScopedLock sl (lock);

        if (messageQueue.isEmpty())
            return nullptr;

        auto message = messageQueue.removeAndReturn (0);

        if (! messageQueue.isEmpty() && ! wakeUpPosted)
            wakeUpPosted = PostMessage (juce_messageWindowHandle, customMessageID, 0, 0) != 0;

        return message;
    }"
  )
  vibe_write_if_different("${_vibe_je_patched_dir}/juce_Messaging_windows.cpp" "${_vibe_je_messaging}")

  vibe_use_patched_files(juce_events "${_vibe_je_module_dir}" juce_events.cpp native/juce_Messaging_windows.cpp)
  unset(_vibe_je_module_dir)
  unset(_vibe_je_patched_dir)
  unset(_vibe_je_messaging)
endif()

# Local patch (T-215), macOS, same technique and same defect: MessageQueue (juce_events/native/juce_MessageQueue_mac.h)
# signals its run loop source when a message is posted and after every fourth message it delivers. The signal is used up
# when the source runs, so a message loop inside a message does not see the ones already waiting, until something new is
# posted. Patched: before a message is delivered, the source is signalled again if others wait behind it. Nothing else
# changes: messages leave the queue one at a time and in order, and after four of them other run loop sources get their
# turn. At most one more pass runs than before, which finds the queue empty.
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  file(TO_CMAKE_PATH "${_vibe_juce_dir}/modules/juce_events" _vibe_je_module_dir)
  file(TO_CMAKE_PATH "${CMAKE_BINARY_DIR}/_vibe_patched/juce_events" _vibe_je_patched_dir)

  file(READ "${_vibe_je_module_dir}/native/juce_MessageQueue_mac.h" _vibe_je_messaging)
  # A message posted between the check and the callback signals the source itself.
  vibe_replace_exactly_once(
    juce_MessageQueue_mac.h _vibe_je_messaging "nextMessage->messageCallback();"
    "if (messages.getFirst() != nullptr) wakeUp(); // Vibe DAW patch (T-215), see cmake/Dependencies.cmake
                nextMessage->messageCallback();"
  )
  vibe_write_if_different("${_vibe_je_patched_dir}/juce_MessageQueue_mac.h" "${_vibe_je_messaging}")

  vibe_use_patched_files(juce_events "${_vibe_je_module_dir}" juce_events.cpp native/juce_MessageQueue_mac.h)
  unset(_vibe_je_module_dir)
  unset(_vibe_je_patched_dir)
  unset(_vibe_je_messaging)
endif()

# Local patches (T-221, T-157) of JUCE's WebView code: no browser menu and shortcuts, DevTools in the staging app only, see
# cmake/WebViewDevTools.cmake. Written for both channels on every platform, so that the configure step fails anywhere when
# JUCE's code no longer matches and the tests "T-221 AC2 WebView2 patch" and "T-157 AC2 WebView patches" can check them;
# only the app on Windows or macOS compiles the copy of its channel.
include("${CMAKE_CURRENT_LIST_DIR}/WebViewDevTools.cmake")
file(TO_CMAKE_PATH "${_vibe_juce_dir}/modules/juce_gui_extra" _vibe_jge_module_dir)
file(TO_CMAKE_PATH "${CMAKE_BINARY_DIR}/_vibe_patched/juce_gui_extra" _vibe_jge_patched_dir)
foreach(_channel staging production)
  vibe_write_webview2_patch("${_vibe_jge_module_dir}/native/juce_WebBrowserComponent_windows.cpp" ${_channel}
                            "${_vibe_jge_patched_dir}/${_channel}/juce_WebBrowserComponent_windows.cpp")
  vibe_write_wkwebview_patch("${_vibe_jge_module_dir}/native/juce_WebBrowserComponent_mac.mm" ${_channel}
                             "${_vibe_jge_patched_dir}/${_channel}/juce_WebBrowserComponent_mac.mm")
endforeach()
if(WIN32 AND VIBE_BUILD_APP)
  file(COPY_FILE "${_vibe_jge_patched_dir}/${VIBE_CHANNEL}/juce_WebBrowserComponent_windows.cpp"
       "${_vibe_jge_patched_dir}/juce_WebBrowserComponent_windows.cpp" ONLY_IF_DIFFERENT)
  vibe_use_patched_files(juce_gui_extra "${_vibe_jge_module_dir}" juce_gui_extra.cpp
                         native/juce_WebBrowserComponent_windows.cpp)
elseif(APPLE AND VIBE_BUILD_APP)
  file(COPY_FILE "${_vibe_jge_patched_dir}/${VIBE_CHANNEL}/juce_WebBrowserComponent_mac.mm"
       "${_vibe_jge_patched_dir}/juce_WebBrowserComponent_mac.mm" ONLY_IF_DIFFERENT)
  vibe_use_patched_files(juce_gui_extra "${_vibe_jge_module_dir}" juce_gui_extra.cpp
                         native/juce_WebBrowserComponent_mac.mm)
endif()
unset(_vibe_jge_module_dir)
unset(_vibe_jge_patched_dir)

vibe_fetch_git_commit(tracktion_engine https://github.com/Tracktion/tracktion_engine.git
                      ${VIBE_TRACKTION_COMMIT} tracktion_engine_SOURCE_DIR)

# Register tracktion_core, tracktion_graph and tracktion_engine as JUCE modules
# (targets tracktion::tracktion_*).
add_subdirectory("${tracktion_engine_SOURCE_DIR}/modules" "${CMAKE_BINARY_DIR}/_deps/tracktion_modules"
                 EXCLUDE_FROM_ALL)

# Local patch (T-113, split from T-111; ADR-113), applied to copies in the build tree (the cached sources stay
# pristine, other build trees and worktrees sharing CPM_SOURCE_CACHE are not affected): CRASH_TRACER /
# CRASH_TRACER_PLUGIN record nothing.
# Unpatched, every CrashStackTracer pushes itself onto one process-wide juce::Array guarded by a juce::SpinLock, on
# the audio thread (every DeviceManager callback, ExternalPlugin::applyToBuffer) and thousands of times on the message
# thread while an Edit loads or is destroyed. A real-time thread spinning on that lock (sched_yield never yields to a
# normal thread) starves a preempted message thread that holds it until the kernel throttles real-time threads
# (~950 ms on Linux), and the array can allocate on the audio thread past 64 entries. Vibe never reads the stack
# (CrashStackTracer::dump / getCrashedPlugins / getCrashedPlugin / getCrashLocation; Tracktion itself does not call
# them either), so push and pop become no-ops: no lock, no allocation, on every thread and platform.
# tracktion_CrashTracer.cpp is #included by the module's unity file tracktion_engine_utils.cpp, so both are copied:
# see vibe_use_patched_files().
# The configure step fails if the patched text no longer matches exactly (update this patch with Tracktion).
# Forward slashes only (a Windows CPM_SOURCE_CACHE such as C:\Users\... may arrive with backslashes); the path is
# never part of a regex replacement, so no character in it is an escape.
file(TO_CMAKE_PATH "${tracktion_engine_SOURCE_DIR}/modules/tracktion_engine" _vibe_te_module_dir)
file(TO_CMAKE_PATH "${CMAKE_BINARY_DIR}/_vibe_patched/tracktion_engine" _vibe_te_patched_dir)

file(READ "${_vibe_te_module_dir}/utilities/tracktion_CrashTracer.cpp" _vibe_te_tracer)
# Single-line matches: a checkout with CRLF line endings (Windows) patches the same way.
vibe_replace_exactly_once(tracktion_CrashTracer.cpp _vibe_te_tracer "entries.add (c);"
                          "juce::ignoreUnused (c); // Vibe DAW patch (T-113), see cmake/Dependencies.cmake")
vibe_replace_exactly_once(tracktion_CrashTracer.cpp _vibe_te_tracer "entries.removeFirstMatchingValue (c);"
                          "juce::ignoreUnused (c); // Vibe DAW patch (T-113), see cmake/Dependencies.cmake")
# Marker for tests (tests/unit/ProcessPriorityTests.cpp, T-113 AC1): the patched tracer is the one compiled in.
string(APPEND _vibe_te_tracer "\n// Vibe DAW patch (T-113)\nextern \"C\" int vibeTracktionCrashTracerPatched() { return 1; }\n")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_CrashTracer.cpp" "${_vibe_te_tracer}")

# Local patch (T-119), same technique: an audio clip's loop repeats at its exact length. Unpatched, WaveNodeRealTime
# rounds the loop to whole samples and repeats that, so a loop whose length is not a whole number of samples (one bar
# at 128 BPM and 44.1 kHz is 82687.5) drifts away from the beat by up to half a sample per repeat: milliseconds in a
# long clip. Patched, repeat n starts at the file sample nearest to n * length: exactly where a separate copy of the
# clip would if the clip starts on a whole sample of its file, otherwise at most one sample from it, without drift.
# The patch also fixes a FLAC loop that reaches past the file end (ADR T-119-3). Clips without a loop take the
# unpatched path. The code is in cmake/patches/tracktion_ExactLoopReading.h,
# pasted into the class AudioFileCacheReader of playback/graph/tracktion_WaveNode.cpp.
file(READ "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_ExactLoopReading.h" _vibe_te_loop_code)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                                       "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_ExactLoopReading.h")
file(READ "${_vibe_te_module_dir}/playback/graph/tracktion_WaveNode.cpp" _vibe_te_wave)
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave "return reader->getReadPosition();"
                          "return exactLoop.isActive() ? exactLoop.position : reader->getReadPosition(); // Vibe DAW patch (T-119)")
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave "reader->setReadPosition (t);"
                          "if (exactLoop.isActive()) exactLoop.position = t; else reader->setReadPosition (t); // Vibe DAW patch (T-119)")
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave
                          "reader->setLoopRange (toSamples (loopRange, getSampleRate()));"
                          "exactLoop.set (loopRange, getSampleRate(), *reader); // Vibe DAW patch (T-119)")
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave "auto buffer = toAudioBuffer (destBuffer);"
                          "if (exactLoop.isActive()) return readExactLoop (destBuffer); auto buffer = toAudioBuffer (destBuffer); // Vibe DAW patch (T-119)")
# Pasted in rather than #included: an #include would carry this worktree's path and defeat ccache between worktrees.
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave "const juce::AudioChannelSet sourceChannelSet;"
                          "const juce::AudioChannelSet sourceChannelSet;\n${_vibe_te_loop_code}")
# Local patch (T-123): the resampler never uses a sample that was not read. After blocks of another size it can need more
# file samples than readResampling() reads for a block of a few samples (the end of a transport loop); it then took
# whatever the scratch buffer held after them. Now the last sample read is repeated there, and at least one is read.
# Since T-121 only clips with a warp map of Tracktion use this resampler.
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave
                          "AudioScratchBuffer fileData ((int) numChannels, numSourceFramesToRead);"
                          "const int numFramesRead = std::max (1, numSourceFramesToRead), numFramesHeld = 8; // Vibe DAW patch (T-123)
        AudioScratchBuffer fileData ((int) numChannels, numFramesRead + numFramesHeld);")
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave "auto fileDataView = toBufferView (fileData.buffer);"
                          "auto fileDataView = toBufferView (fileData.buffer).getStart ((choc::buffer::FrameCount) numFramesRead); // Vibe DAW patch (T-123)")
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave "const bool ok = sourceReader.readSamples (fileDataView);"
                          "const bool ok = sourceReader.readSamples (fileDataView);
        for (int ch = 0; ch < (int) numChannels; ++ch) // Vibe DAW patch (T-123)
            juce::FloatVectorOperations::fill (fileData.buffer.getWritePointer (ch, numFramesRead), fileData.buffer.getSample (ch, numFramesRead - 1), numFramesHeld);")
# Local patch (T-193): a WAV or AIFF file is open before a live graph plays it. Unpatched, the graph only registers the file
# with the AudioFileCache, whose thread opens it at its next poll, up to 20 ms later; the audio thread never opens files,
# so a clip lost its first blocks when its file was played for the first time. The graph is built on the message thread
# and swapped in afterwards, so the file is opened here: reading one sample with a negative timeout does that through
# Tracktion's own code (memory mapping, no decoding). A file that cannot be opened is tried again only seconds later.
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave
                          "auto audioFileCacheReader = std::make_unique<AudioFileCacheReader> (std::move (fileCacheReader), isOfflineRender ? 5s : 0ms,"
                          "if (! isOfflineRender && ! audioFile.getInfo().needsCachedProxy) // Vibe DAW patch (T-193)
    {
        float unused = 0.0f;
        fileCacheReader->getRange (1, unused, unused, unused, unused, -1);
        fileCacheReader->setReadPosition (0);
    }

    auto audioFileCacheReader = std::make_unique<AudioFileCacheReader> (std::move (fileCacheReader), isOfflineRender ? 5s : 0ms,")
# Local patch (T-121): a file whose sample rate is not that of the device or render plays from its exact place in every
# block. Unpatched, the place and the speed are rounded once per block, which is audible as noise (-28 dB for a 1 kHz sine
# of 44.1 kHz on a 48 kHz device) and makes every render depend on where its blocks begin. The new resampler is in
# cmake/patches/tracktion_ExactResampling.h, pasted behind the class it replaces. Clips with a warp map of Tracktion
# (Vibe has none, docs/decisions/T-121.md) keep the old one: their reader restarts the time stretcher at every jump, also
# one of the few samples that the new resampler reads again in each block.
# A clip's file is also placed on whole samples of the song, counted at the rate of the file, once per clip instead of
# once per block: at every device rate a joined clip then plays the same samples as its parts. That includes a clip that
# starts exactly between two samples (every odd beat at 96 BPM and 44.1 kHz), where the rounding error decided in each
# block: an audible click.
file(READ "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_ExactResampling.h" _vibe_te_resampling_code)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                                       "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_ExactResampling.h")
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave "class HighQualityResamplerReader final  : public ResamplerReader"
                          "${_vibe_te_resampling_code}
class HighQualityResamplerReader final  : public ResamplerReader")
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave
                          "if (resamplingQuality == ResamplingQuality::lagrange)"
                          "if (resamplingQuality == ResamplingQuality::lagrange && ! warpMap) // Vibe DAW patch (T-121)
        resamplerAudioReader    = std::make_unique<ExactResamplerReader> (std::move (loopReader), outputSampleRate);
    else if (resamplingQuality == ResamplingQuality::lagrange)")
vibe_replace_exactly_once(tracktion_WaveNode.cpp _vibe_te_wave
                          "(std::move (timeRangeReader), editPositionTime, offsetTime, speedRatio);"
                          "(std::move (timeRangeReader), editPositionTime,
                                                                              ExactResamplerReader::alignedOffset (offsetTime, editPositionTime.getStart(), audioFile.getInfo().sampleRate, speedRatio), // Vibe DAW patch (T-121)
                                                                              speedRatio);")
# Marker for tests (tests/unit/ClipLoopTests.cpp): the patched reader is the one compiled in.
string(APPEND _vibe_te_wave "\n// Vibe DAW patch (T-119)\nextern \"C\" int vibeTracktionExactLoopsPatched() { return 1; }\n")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_WaveNode.cpp" "${_vibe_te_wave}")

# Local patch (T-123), same technique: a failed read from the audio file cache gives silence in every channel.
# Unpatched, AudioFileCache::Reader::readSamples returns false while a file is not open yet (the first milliseconds of
# its first playback) and leaves the second channel of a mono file unwritten: it is copied from the first one only
# after a successful read. WaveNodeRealTime's resampler reads into a pooled buffer that is never cleared and plays its
# content whatever the result, so the right channel gets whatever memory held: another track's audio, or noise of any
# level (+173 dBFS with the fill pattern of the MSVC debug heap, 0xCDCDCDCD). A read of an integer file that fails
# half way (a loop) also left samples that were not converted to float. Clearing covers both; no lock, no allocation.
file(READ "${_vibe_te_module_dir}/audio_files/tracktion_AudioFileCache.cpp" _vibe_te_cache)
foreach(_vibe_te_channels IN ITEMS numSourceChans 2)
  set(_vibe_te_read "readSamples ((int**) chans, ${_vibe_te_channels}, 0, numSamples, timeoutMs)")
  vibe_replace_exactly_once(tracktion_AudioFileCache.cpp _vibe_te_cache "if (${_vibe_te_read})"
                            "if (! ${_vibe_te_read}) destBuffer.clear (startOffsetInDestBuffer, numSamples); else // Vibe DAW patch (T-123)")
endforeach()
# Two places forgot the offset into the destination buffer: the copy of a mono file's channel into the other one, and
# the silence before the file start. Both left samples unwritten when a caller passed an offset.
foreach(_vibe_te_channels IN ITEMS "0;1" "1;0")
  list(GET _vibe_te_channels 0 _vibe_te_to)
  list(GET _vibe_te_channels 1 _vibe_te_from)
  vibe_replace_exactly_once(tracktion_AudioFileCache.cpp _vibe_te_cache
                            "copy (destBuffer.getWritePointer (${_vibe_te_to}), chans[${_vibe_te_from}], numSamples);"
                            "copy (destBuffer.getWritePointer (${_vibe_te_to}, startOffsetInDestBuffer), chans[${_vibe_te_from}], numSamples); // Vibe DAW patch (T-123)")
endforeach()
vibe_replace_exactly_once(tracktion_AudioFileCache.cpp _vibe_te_cache "clear ((float*) destSamples[i], silence);"
                          "clear ((float*) destSamples[i] + startOffsetInDestBuffer, silence); // Vibe DAW patch (T-123)")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_AudioFileCache.cpp" "${_vibe_te_cache}")

# Local patch (T-123): BufferedAudioReader (FLAC and other compressed files) honours startOffsetInDestBuffer. Unpatched,
# a read that begins before the file start (a clip that does not start on an audio block boundary) wrote the audio too
# early by that offset, left as many samples at the end of the block unwritten and reported success. Loops that wrap
# inside a block have the same offset. Channels that the file does not have are cleared, as JUCE's readers do.
file(READ "${_vibe_te_module_dir}/audio_files/tracktion_BufferedAudioReader.cpp" _vibe_te_buffered)
vibe_replace_exactly_once(tracktion_BufferedAudioReader.cpp _vibe_te_buffered
                          "const auto destSize = choc::buffer::Size::create (numChannelsToRead, numSamples);"
                          "const auto destSize = choc::buffer::Size::create (numChannelsToRead, numSamples);
    const auto destOffset = static_cast<FrameCount> (startOffsetInDestBuffer); // Vibe DAW patch (T-123)

    for (int i = static_cast<int> (numChannelsToRead); i < numDestChannels; ++i)
        if (destSamples[i] != nullptr)
            juce::FloatVectorOperations::clear (reinterpret_cast<float*> (destSamples[i]) + startOffsetInDestBuffer, numSamples);
")
vibe_replace_exactly_once(tracktion_BufferedAudioReader.cpp _vibe_te_buffered "destSize.getFrameRange().size());"
                          "destSize.getFrameRange().size() + destOffset).fromFrame (destOffset); // Vibe DAW patch (T-123)")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_BufferedAudioReader.cpp" "${_vibe_te_buffered}")

# Local patch (T-125), same technique: a hook in front of every audio track's plugins in live playback graphs,
# vibe::insertLiveNoteNode (engine/src/EngineHost.cpp), where Vibe inserts the node that plays live notes
# (engine/include/vibe/audio/LiveNoteInput.h).
# Tracktion's own way to play a note on a track (AudioTrack::injectLiveMidiMessage, LiveMidiInjectingNode) takes a lock
# and can allocate on the audio thread, and a track without clips does not get that node at all. Tracktion has no
# extension point at this place of the graph.
# The hook also gets the question the track's plugin nodes ask in every block: whether mute and solo let them run. The
# mute state belongs to a node of the same graph, behind ours.
file(READ "${_vibe_te_module_dir}/playback/graph/tracktion_EditNodeBuilder.cpp" _vibe_te_builder)
# Single-line match: a checkout with CRLF line endings (Windows) patches the same way.
set(_vibe_te_builder_track_plugins "node = createPluginNodeForTrack (at, *trackMuteState, std::move (node), playHeadState, params);")
set(_vibe_te_builder_call "${_vibe_te_builder_track_plugins}")
vibe_replace_exactly_once(
  tracktion_EditNodeBuilder.cpp _vibe_te_builder "${_vibe_te_builder_call}"
  "if (! params.forRendering) node = vibe::insertLiveNoteNode (at, std::move (node), [&muteState = *trackMuteState] { return muteState.shouldTrackContentsBeProcessed(); }); // Vibe DAW patch (T-125), see cmake/Dependencies.cmake\n    ${_vibe_te_builder_call}"
)
# Local patch (T-127), same file: live playback graphs use a copy of Tracktion's PluginNode, VibePluginNode, that also
# hands the plugin's input and output to vibe::audio::SignalTap (engine/include/vibe/audio/SignalTap.h), for the live
# graphs of the device panels. Works for hosted plugins too, and for a bypassed plugin, which Tracktion does not call.
# Not nodes of our own around the plugin's node: those cost 3 to 7 % of the graph with nobody watching, this at most 1 %
# (16 tracks with 4 built-in devices, Release build).
# Not a patch of PluginNode itself: its header is compiled into three unity files. Offline renders use the original.
foreach(_vibe_te_var IN ITEMS h cpp)
  file(READ "${_vibe_te_module_dir}/playback/graph/tracktion_PluginNode.${_vibe_te_var}" _vibe_te_node_${_vibe_te_var})
  string(REPLACE "PluginNode" "VibePluginNode" _vibe_te_node_${_vibe_te_var} "${_vibe_te_node_${_vibe_te_var}}")
endforeach()
# A static function that the unity file already has from the original.
string(REPLACE "shouldUseFineGrainAutomation" "vibeShouldUseFineGrainAutomation" _vibe_te_node_cpp "${_vibe_te_node_cpp}")
vibe_replace_exactly_once(tracktion_PluginNode.h _vibe_te_node_h "bool isPrepared = false, canUseSourceBuffers = false;"
                          "bool isPrepared = false, canUseSourceBuffers = false;
    std::shared_ptr<vibe::audio::SignalTap> vibeTap; // Vibe DAW patch (T-127); nullptr: not a device of an open project")
vibe_replace_exactly_once(tracktion_PluginNode.cpp _vibe_te_node_cpp "initialisePlugin (sampleRateToUse, blockSizeToUse);"
                          "initialisePlugin (sampleRateToUse, blockSizeToUse);
    vibeTap = vibe::deviceSignalTap (*plugin); // Vibe DAW patch (T-127)")
# Before the plugin runs: it may process in the buffer of its input.
vibe_replace_exactly_once(tracktion_PluginNode.cpp _vibe_te_node_cpp "auto& outputBuffers = pc.buffers;"
                          "if (vibeTap != nullptr) vibe::audio::captureTapInput (*vibeTap, inputAudioBlock); // Vibe DAW patch (T-127)
    auto& outputBuffers = pc.buffers;")
vibe_replace_exactly_once(tracktion_PluginNode.cpp _vibe_te_node_cpp "sanitise (outputAudioView);"
                          "sanitise (outputAudioView);
    if (vibeTap != nullptr) vibe::audio::captureTapOutput (*vibeTap, outputAudioView, sampleRate); // Vibe DAW patch (T-127)")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder
                          "node = tracktion::graph::makeNode<PluginNode> (std::move (node),"
                          "node = makeVibePluginNode (params.forRendering, std::move (node), // Vibe DAW patch (T-127), see cmake/Dependencies.cmake
                                                  ")
# A device without a node (e.g. a hosted plugin that is still loading) passes its input on: a node of our own there.
set(_vibe_te_builder_call "node = createNodeForPlugin (*p, trackMuteState, std::move (node), params);")
vibe_replace_exactly_once(
  tracktion_EditNodeBuilder.cpp _vibe_te_builder "${_vibe_te_builder_call}"
  "const auto* const vibeNodeBefore = node.get(); // Vibe DAW patch (T-127)
            ${_vibe_te_builder_call}
            if (! params.forRendering && node.get() == vibeNodeBefore) node = vibe::tapUnprocessedDevice (*p, std::move (node)); // Vibe DAW patch (T-127)"
)
string(PREPEND _vibe_te_builder
       "// Vibe DAW patches (T-125, T-127), see cmake/Dependencies.cmake\n"
       "namespace vibe::audio { class SignalTap; "
       "void captureTapInput (SignalTap&, choc::buffer::ChannelArrayView<float>) noexcept; "
       "void captureTapOutput (SignalTap&, choc::buffer::ChannelArrayView<float>, double sampleRate) noexcept; }\n"
       "namespace vibe { std::unique_ptr<tracktion::graph::Node> insertLiveNoteNode (tracktion::AudioTrack&, "
       "std::unique_ptr<tracktion::graph::Node>, std::function<bool()>); "
       "std::shared_ptr<audio::SignalTap> deviceSignalTap (tracktion::Plugin&); "
       "std::unique_ptr<tracktion::graph::Node> tapUnprocessedDevice (tracktion::Plugin&, std::unique_ptr<tracktion::graph::Node>); }\n"
       "${_vibe_te_node_h}\n${_vibe_te_node_cpp}\n"
       "namespace tracktion { inline namespace engine { template <typename... Args> "
       "std::unique_ptr<tracktion::graph::Node> makeVibePluginNode (bool forRendering, Args&&... args) { "
       "if (forRendering) return tracktion::graph::makeNode<PluginNode> (std::forward<Args> (args)...); "
       "return tracktion::graph::makeNode<VibePluginNode> (std::forward<Args> (args)...); } }}\n")

# Local patch (T-132) of the same file: the graph builder asks Vibe which file a warped audio clip plays, how fast and
# with which loop (vibeWarpedPlayback() in engine/model/ClipWarp.cpp; T-132 ADRs). For every other clip the answer is
# Tracktion's own file, speed and loop, so nothing changes. Only the branch for clips without proxy and without
# Tracktion's autoTempo is patched: Vibe's audio clips use no other (ADR-040).
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder
                          "const AudioFile playFile (clip.getPlaybackFile());"
                          "const auto vibeWarp = ::vibeWarpedPlayback (clip); const AudioFile& playFile = vibeWarp.file; // Vibe DAW patch (T-132)")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "clip.getLoopRange()," "vibeWarp.loopRange,")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "clip.getSpeedRatio()," "vibeWarp.speedRatio,")
file(READ "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_WarpedPlayback.h" _vibe_te_warp_code)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                                       "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_WarpedPlayback.h")
string(PREPEND _vibe_te_builder "${_vibe_te_warp_code}\n")

# Local patch (T-136), sidechains (engine/include/vibe/audio/Sidechain.h). In the graph builder: the signal of a source is
# taken behind its devices and in front of its fader, for groups too (Tracktion: behind the fader, tracks only); the
# input of a device with a source follows the plugin's buses, not Tracktion's stored connections; renders of single tracks
# can hold tracks that are not heard.
file(READ "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_Sidechain.h" _vibe_te_sidechain_code)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                                       "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_Sidechain.h")
set(_vibe_te_builder_call "std::unique_ptr<tracktion::graph::Node> createSidechainInputNodeForPlugin (Plugin& plugin, std::unique_ptr<Node> node)")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "${_vibe_te_builder_call}"
                          "${_vibe_te_sidechain_code}[[maybe_unused]] ${_vibe_te_builder_call}")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder
                          "node = createSidechainInputNodeForPlugin (plugin, std::move (node));"
                          "node = vibeSidechainInput (plugin, std::move (node)); // Vibe DAW patch (T-136)")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "maxNumChannels);"
                          "maxNumChannels);
    node = vibe::makeSidechainOutputNode (plugin, std::move (node)); // Vibe DAW patch (T-136)")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder
                          "if (auto meterPlugin = dynamic_cast<LevelMeterPlugin*> (p))"
                          "if (vibe::isSidechainTapPoint (list, *p)) // Vibe DAW patch (T-136)
            node = vibeSidechainTap (*list.getOwnerTrack(), std::move (node));

        if (auto meterPlugin = dynamic_cast<LevelMeterPlugin*> (p))")
foreach(_vibe_te_var IN ITEMS track at)
  vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "if (isSidechainSource (${_vibe_te_var}))"
                            "// Vibe DAW patch (T-136): no send here, see vibeSidechainTap()")
  vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder
                            "node = makeNode<SendNode> (std::move (node), getSidechainBusID (${_vibe_te_var}.itemID));" "")
endforeach()
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder
                          "    ${_vibe_te_builder_track_plugins}"
                          "    ${_vibe_te_builder_track_plugins}
    node = vibeRenderedTrackTap (at, std::move (node)); // Vibe DAW patch (T-136)")
set(_vibe_te_builder_call "node = createPluginNodeForTrack (submixTrack, *trackMuteState, std::move (node), params.processState.playHeadState, params);")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "${_vibe_te_builder_call}"
                          "${_vibe_te_builder_call}
    node = vibeRenderedTrackTap (submixTrack, std::move (node)); // Vibe DAW patch (T-136)")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder
                          "auto node = std::unique_ptr<Node> (std::move (sumNode));"
                          "auto node = vibeOnlyRenderedTracks (edit, std::unique_ptr<Node> (std::move (sumNode))); // Vibe DAW patch (T-136)")
# The ends of the two functions that build a whole graph (render, live playback).
set(_vibe_te_builder_call "node = createRackNode (std::move (node), edit.getRackList(), params);")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "${_vibe_te_builder_call}"
                          "${_vibe_te_builder_call}
    vibeConnectReturns (edit, *node); // Vibe DAW patch (T-136)")
set(_vibe_te_builder_call "finalNode = makeNode<PlayHeadPositionNode> (params.processState, std::move (finalNode), audibleTimeToUpdate);")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "${_vibe_te_builder_call}"
                          "${_vibe_te_builder_call}
    vibeConnectReturns (edit, *finalNode); // Vibe DAW patch (T-136)")
string(PREPEND _vibe_te_builder
       "namespace vibe { bool isSidechainTapPoint (tracktion::PluginList&, tracktion::Plugin&); "
       "bool hasSidechainInput (tracktion::Plugin&); bool usesSidechains (tracktion::Edit&); "
       "std::unique_ptr<tracktion::graph::Node> makeMainInputNode (tracktion::Plugin&, std::unique_ptr<tracktion::graph::Node>); "
       "std::unique_ptr<tracktion::graph::Node> makeSidechainInputNode (tracktion::Plugin&, std::unique_ptr<tracktion::graph::Node>); "
       "std::unique_ptr<tracktion::graph::Node> makeSidechainOutputNode (tracktion::Plugin&, std::unique_ptr<tracktion::graph::Node>); "
       "bool isRenderedTrack (const tracktion::Track&); bool rendersOnlySomeTracks (tracktion::Edit&); }\n")

# Local patch (T-137) of the same file: a track's instrument can have layers (engine/include/vibe/audio/InstrumentLayers.h),
# tracks inside the track in Tracktion's model. They play behind the instrument, in the chain of their track; Tracktion
# would play each one on its own to the master. An instrument whose outputs are layers keeps all its output channels
# instead of the first two. Without layers the graph is the same as before.
file(READ "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_InstrumentLayers.h" _vibe_te_layer_code)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                                       "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_InstrumentLayers.h")
set(_vibe_te_builder_call "std::unique_ptr<tracktion::graph::Node> createFadeNodeForClip (AudioClipBase& clip, EditTimeRange clipTimeRangeToUse,")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "${_vibe_te_builder_call}"
                          "${_vibe_te_layer_code}${_vibe_te_builder_call}")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "if (! t->createsOutput())"
                          "if (! t->createsOutput() || dynamic_cast<AudioTrack*> (t->getParentTrack()) != nullptr) // Vibe DAW patch (T-137)")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "if (! plugin.getSidechainSourceID().isValid())"
                          "if (! plugin.getSidechainSourceID().isValid() && ! vibe::feedsInstrumentLayers (plugin)) // Vibe DAW patch (T-137)")
set(_vibe_te_builder_call "if (! params.forRendering && node.get() == vibeNodeBefore) node = vibe::tapUnprocessedDevice (*p, std::move (node)); // Vibe DAW patch (T-127)")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "${_vibe_te_builder_call}"
                          "${_vibe_te_builder_call}
            if (vibe::feedsInstrumentLayers (*p)) node = createInstrumentLayersNode (*p, std::move (node), playHeadState, params); // Vibe DAW patch (T-137)")
string(PREPEND _vibe_te_builder
       "namespace vibe { bool feedsInstrumentLayers (tracktion::Plugin&); "
       "std::vector<std::pair<tracktion::AudioTrack*, std::unique_ptr<tracktion::graph::Node>>> "
       "makeLayerInputNodes (tracktion::Plugin&, const std::shared_ptr<tracktion::graph::Node>&); "
       "std::unique_ptr<tracktion::graph::Node> makeLayerMidiBypassNode (const std::shared_ptr<tracktion::graph::Node>&); }\n")

# Local patch (T-120) of the same file: a looped MIDI clip plays from one copy of its notes (VibeLoopedMidiNode) instead of
# a sequence with every repeat written out, which costs time and memory in proportion to the number of repeats
# (ADR T-120-1). MidiNode asks about it when a clip's node changes its type, so switching a loop on or off while a note
# sounds does not start that note again.
set(_vibe_te_builder_call "// Use looped sequence in seconds time base")
vibe_replace_exactly_once(tracktion_EditNodeBuilder.cpp _vibe_te_builder "${_vibe_te_builder_call}"
                          "if (role != ClipRole::launcher && VibeRepeatedMidi::canPlay (clip)) // Vibe DAW patch (T-120), see cmake/Dependencies.cmake
        return graph::makeNode<VibeLoopedMidiNode> (VibeRepeatedMidi (clip),
                                                    juce::Range<double> (clip.getEditTimeRange().getStart().inSeconds(),
                                                                         clip.getEditTimeRange().getEnd().inSeconds()),
                                                    clip.getLiveClipLevel(), params.processState, clip.itemID,
                                                    [&trackMuteState]
                                                    {
                                                        return ! trackMuteState.shouldTrackBeAudible()
                                                                && ! trackMuteState.shouldTrackMidiBeProcessed();
                                                    });

    ${_vibe_te_builder_call}")
file(READ "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_LoopedMidiNode.h" _vibe_te_midi_code)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                                       "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_LoopedMidiNode.h")
string(PREPEND _vibe_te_builder "${_vibe_te_midi_code}\n")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_EditNodeBuilder.cpp" "${_vibe_te_builder}")
file(READ "${_vibe_te_module_dir}/playback/graph/tracktion_MidiNode.cpp" _vibe_te_midi)
# The copy is in another folder.
vibe_replace_exactly_once(tracktion_MidiNode.cpp _vibe_te_midi "#include \"tracktion_MidiNodeHelpers.h\""
                          "#include \"${_vibe_te_module_dir}/playback/graph/tracktion_MidiNodeHelpers.h\"
namespace tracktion { inline namespace engine { bool vibeHasLoopedMidiNode (tracktion::graph::NodeGraph&, size_t nodeID); }} // Vibe DAW patch (T-120)")
vibe_replace_exactly_once(tracktion_MidiNode.cpp _vibe_te_midi
                          "(*info.nodeGraphToReplace, getNodeProperties().nodeID) == nullptr;"
                          "(*info.nodeGraphToReplace, getNodeProperties().nodeID) == nullptr
                                       && ! vibeHasLoopedMidiNode (*info.nodeGraphToReplace, getNodeProperties().nodeID); // Vibe DAW patch (T-120)")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_MidiNode.cpp" "${_vibe_te_midi}")

# Local patch (T-136): mute and solo do not stop a sidechain. A muted source is still processed, and so are the tracks of
# a silent group that is a source (vibe::playsForSidechain()); neither is heard, nor are their sends. The same goes for
# the tracks that a render lists (vibe::isRenderedTrack()), which are heard through a send of their own. Clips that a
# running (MIDI) take silences stay silent for a sidechain too, so the state for clips does not ask for processing while
# muted.
# The header is compiled into two unity files, so both use the patched copy.
file(READ "${_vibe_te_module_dir}/playback/graph/tracktion_TrackMutingNode.h" _vibe_te_mute_h)
vibe_replace_exactly_once(tracktion_TrackMutingNode.h _vibe_te_mute_h "bool shouldTrackMidiBeProcessed() const;"
                          "bool shouldTrackMidiBeProcessed() const;

    /** Vibe DAW patch (T-136): true if the track is silent in the mix and plays only for the sidechain of a group around it or because a render lists it. */
    bool vibePlaysUnheard() const { return track != nullptr && ! track->shouldBePlayed() && (vibeIsRendered || (vibePlaysForSidechain && vibePlaysForSidechain())); }")
vibe_replace_exactly_once(tracktion_TrackMutingNode.h _vibe_te_mute_h
                          "juce::Array<InputDeviceInstance*> inputDevicesToMuteFor;"
                          "juce::Array<InputDeviceInstance*> inputDevicesToMuteFor;
    std::function<bool()> vibePlaysForSidechain; // Vibe DAW patch (T-136)
    bool vibeIsRendered = false;")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_TrackMutingNode.h" "${_vibe_te_mute_h}")
file(READ "${_vibe_te_module_dir}/playback/graph/tracktion_TrackMutingNode.cpp" _vibe_te_mute_cpp)
vibe_replace_exactly_once(tracktion_TrackMutingNode.cpp _vibe_te_mute_cpp
                          "callInputWhileMuted = t.processAudioNodesWhileMuted();"
                          "callInputWhileMuted = ! muteForInputsWhenRecording && (t.processAudioNodesWhileMuted() || vibe::isSidechainSource (t) || vibe::isRenderedTrack (t)); // Vibe DAW patch (T-136)
    vibeIsRendered = vibe::isRenderedTrack (t);
    vibePlaysForSidechain = vibe::playsForSidechain (t, muteForInputsWhenRecording);")
vibe_replace_exactly_once(tracktion_TrackMutingNode.cpp _vibe_te_mute_cpp
                          "wasBeingPlayedFlag = t.shouldBePlayed();"
                          "wasBeingPlayedFlag = t.shouldBePlayed() || (vibePlaysForSidechain && vibePlaysForSidechain()); // Vibe DAW patch (T-136)")
vibe_replace_exactly_once(tracktion_TrackMutingNode.cpp _vibe_te_mute_cpp "track->shouldBePlayed()"
                          "(track->shouldBePlayed() || (vibePlaysForSidechain && vibePlaysForSidechain()))")
string(PREPEND _vibe_te_mute_cpp
       "namespace vibe { bool isSidechainSource (const tracktion::Track&); bool isRenderedTrack (const tracktion::Track&); "
       "std::function<bool()> playsForSidechain (tracktion::Track&, bool); }\n")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_TrackMutingNode.cpp" "${_vibe_te_mute_cpp}")
file(READ "${_vibe_te_module_dir}/playback/graph/tracktion_AuxSendNode.cpp" _vibe_te_send_cpp)
vibe_replace_exactly_once(tracktion_AuxSendNode.cpp _vibe_te_send_cpp "auto gain = volumeFaderPositionToGain"
                          "if (trackMuteState != nullptr && trackMuteState->vibePlaysUnheard()) // Vibe DAW patch (T-136)
                        return 0.0f;

                    auto gain = volumeFaderPositionToGain")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_AuxSendNode.cpp" "${_vibe_te_send_cpp}")

# Local patch (T-211): a hosted plugin that reports its values never overwrites the command value of an
# automated parameter. Plugins report them after their state was set, on a preset change or whenever they like; Tracktion
# then takes the plugin's value, often the one automation played last, for a value set by the user, and also moves the
# curve's only point there. Patched, only the current value follows the plugin, until automation sets the next one; a
# curve with a single point has no stream that does so, so its value is set here. Only the first value, read when the
# parameter is created, still becomes the command value (a different saved one is restored after it), and any value while
# the automation is switched off. A drag in the plugin's window ends with device.setParameter, which changes the command value (T-044).
# While device.loadPreset reads the preset's values from the plugin, values that automation plays do not reach it
# (vibeHoldsPlayedValues, model::PlayedValuesHold). engine/model/DeviceParameters.cpp includes the patched copy, too.
file(READ "${_vibe_te_module_dir}/plugins/external/tracktion_ExternalAutomatableParameter.h" _vibe_te_parameter)
vibe_replace_exactly_once(tracktion_ExternalAutomatableParameter.h _vibe_te_parameter
                          "setParameter (p->getValue(), juce::sendNotification);"
                          "{
            const auto isFirst = ! std::exchange (vibeValueWasRead, true); // Vibe DAW patch (T-211)
            const auto value = p->getValue();
            if (! hasAutomationPoints())
            {
                setParameter (value, juce::sendNotification);
                return;
            }
            const auto isPlayed = ! getCurve().bypass.get();
            if (isFirst || ! isPlayed)
                currentParameterValue = value;
            setParameterValue (value, true); // true: leaves the curve alone
            if (isPlayed && ! isFirst && ! isAutomationActive())
                updateToFollowCurve (TimePosition());
        }")
vibe_replace_exactly_once(tracktion_ExternalAutomatableParameter.h _vibe_te_parameter
                          "void parameterChanged (float newValue, bool byAutomation) override
    {"
                          "std::atomic<bool> vibeHoldsPlayedValues { false }; // Vibe DAW patch (T-211)

    void parameterChanged (float newValue, bool byAutomation) override
    {
        if (byAutomation && vibeHoldsPlayedValues.load (std::memory_order_acquire)) return; // Vibe DAW patch (T-211)
")
vibe_replace_exactly_once(tracktion_ExternalAutomatableParameter.h _vibe_te_parameter "const int parameterIndex;"
                          "const int parameterIndex;\n    bool vibeValueWasRead = false; // Vibe DAW patch (T-211)")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_ExternalAutomatableParameter.h" "${_vibe_te_parameter}")

# Local patch (T-211), same fault: setting a parameter's value never moves a point of its curve. Unpatched, a value that is
# set while the transport has a playback graph moves the only point of a curve to it. So a track that was copied during
# playback got the command value as its automation: the copy's saved command values are set when its plugins are created.
# Vibe's commands change the value or the points, never both.
file(READ "${_vibe_te_module_dir}/model/automation/tracktion_AutomatableParameter.cpp" _vibe_te_automation)
string(REPLACE "\r\n" "\n" _vibe_te_automation "${_vibe_te_automation}")
vibe_replace_exactly_once(tracktion_AutomatableParameter.cpp _vibe_te_automation
                          "curve.movePoint (0, curve.getPointTime (0), value, false);"
                          "juce::ignoreUnused (curve); // Vibe DAW patch (T-211)")

# Local patch (T-216) of the same file: automation points can be removed while the audio thread plays them. Unpatched,
# AutomationCurveSource checks isActive() before it takes the lock of its stream. If the message thread removes the last
# point in between (undo, automation.removePoints), the audio thread uses a null stream and the engine crashes. Patched:
# - Without a stream the parameter keeps its value; the message thread then sets the one that counts.
# - Position and value are read under one lock. Between two locks a new stream could take over, whose value is 0 until it
#   gets a position.
# - The message thread sets the value after the removal only when the audio thread has let go of the parameter
#   (updateActiveParameters() waits for that). Before, a block in progress could put the automation's value back for good.
#   It also no longer calls the plugin while it holds the stream's lock.
# - The parameter's list of modifiers is created here, on the message thread. For a project that was opened with
#   automation, the audio thread did that: it allocated, and the message thread could create the list at the same time.
vibe_replace_exactly_once(tracktion_AutomatableParameter.cpp _vibe_te_automation
                          "std::unique_ptr<AutomationIterator> newStream;"
                          "std::unique_ptr<AutomationIterator> newStream;
        std::optional<TimePosition> vibeFollowTime; // Vibe DAW patch (T-216)
        parameter.hasActiveModifierAssignments(); // Vibe DAW patch (T-216): creates the list")
vibe_replace_exactly_once(tracktion_AutomatableParameter.cpp _vibe_te_automation
                          "parameter.updateToFollowCurve (lastTime);"
                          "vibeFollowTime = lastTime.load(); // Vibe DAW patch (T-216)")
vibe_replace_exactly_once(tracktion_AutomatableParameter.cpp _vibe_te_automation
                          "parameter.automatableEditElement.updateActiveParameters();"
                          "parameter.automatableEditElement.updateActiveParameters();

        if (vibeFollowTime) // Vibe DAW patch (T-216)
            parameter.updateToFollowCurve (*vibeFollowTime);")
vibe_replace_exactly_once(tracktion_AutomatableParameter.cpp _vibe_te_automation
                          "if (lastTime.exchange (time) != time)"
                          "if (parameterStream != nullptr && lastTime.exchange (time) != time) // Vibe DAW patch (T-216)")
vibe_replace_exactly_once(tracktion_AutomatableParameter.cpp _vibe_te_automation
                          "return parameterStream->getCurrentValue();"
                          "return parameterStream != nullptr ? parameterStream->getCurrentValue() : parameter.getCurrentBaseValue(); // Vibe DAW patch (T-216)")
vibe_replace_exactly_once(tracktion_AutomatableParameter.cpp _vibe_te_automation
                          "AutomatableParameter& parameter;
    AutomationCurve curve;"
                          "float vibeGetValueAtPosition (TimePosition time) // Vibe DAW patch (T-216)
    {
        const juce::ScopedLock sl (parameterStreamLock);
        setPosition (time);
        return getCurrentValue();
    }

    AutomatableParameter& parameter;
    AutomationCurve curve;")
vibe_replace_exactly_once(tracktion_AutomatableParameter.cpp _vibe_te_automation "curveSource->setPosition (time);"
                          "// Vibe DAW patch (T-216): position and value under one lock")
vibe_replace_exactly_once(tracktion_AutomatableParameter.cpp _vibe_te_automation
                          "return curveSource->getCurrentValue();"
                          "return curveSource->vibeGetValueAtPosition (time);")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_AutomatableParameter.cpp" "${_vibe_te_automation}")

# Local patch (T-207), same technique: the audio thread stops the play head itself when a stop waits for a busy message
# thread (vibe::shouldBrakePlayHead(), engine/include/vibe/audio/PlaybackBrake.h).
file(READ "${_vibe_te_module_dir}/playback/tracktion_EditPlaybackContext.cpp" _vibe_te_context)
string(REPLACE "\r\n" "\n" _vibe_te_context "${_vibe_te_context}")
vibe_replace_exactly_once(tracktion_EditPlaybackContext.cpp _vibe_te_context
                          "        if (playPending.exchange (false, std::memory_order_acquire))\n            playHead.play();"
                          "        if (playPending.exchange (false, std::memory_order_acquire))
            playHead.play();

        if (vibe::shouldBrakePlayHead (editPlaybackContext.edit.engine, playHead.isPlaying())) // Vibe DAW patch (T-207)
            playHead.stop();")
string(PREPEND _vibe_te_context
       "// Vibe DAW patch (T-207), see cmake/Dependencies.cmake\n"
       "namespace vibe { bool shouldBrakePlayHead (tracktion::Engine&, bool playHeadRuns) noexcept; }\n")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_EditPlaybackContext.cpp" "${_vibe_te_context}")

# Local patch (T-213), same technique: while that brake holds the play head of a recording, Tracktion's timer must not end
# the take, which would be in the middle of the command that runs; the waiting stop does it, as a step of its own.
file(READ "${_vibe_te_module_dir}/playback/tracktion_TransportControl.cpp" _vibe_te_transport)
string(REPLACE "\r\n" "\n" _vibe_te_transport "${_vibe_te_transport}")
vibe_replace_exactly_once(tracktion_TransportControl.cpp _vibe_te_transport
                          "        if (isRecording())\n        {\n            stop (false, false);\n            return;"
                          "        if (isRecording())
        {
            if (! vibe::isPlayHeadBraked (engine)) // Vibe DAW patch (T-213)
                stop (false, false);
            return;")
string(PREPEND _vibe_te_transport "namespace vibe { bool isPlayHeadBraked (tracktion::Engine&) noexcept; }\n")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_TransportControl.cpp" "${_vibe_te_transport}")

# Local patch (T-206), same technique: offline renders are complete when a plugin has latency. NodeRenderContext renders
# the latency on top of the range and drops that many samples at the start. Three faults, all only with latency:
# - the block in which the latency ends is passed on as a view with an offset, but writeAudioBlock ignored the offset: with
#   latency L and block size B the first B - (L mod B) samples of the file came from too early, mostly silence;
# - that offset was counted from the end of the block, which is wrong if the whole range ends in the same block;
# - the latency was added to the range in seconds, so rounding errors changed the length of a range that ends half way
#   between two samples (one bar at 128 BPM and 44.1 kHz) by one sample.
file(READ "${_vibe_te_module_dir}/playback/graph/tracktion_NodeRenderContext.cpp" _vibe_te_render)
string(REPLACE "\r\n" "\n" _vibe_te_render "${_vibe_te_render}")
vibe_replace_exactly_once(tracktion_NodeRenderContext.cpp _vibe_te_render
                          "juce::AudioBuffer<float> buffer (block.data.channels, numOutputChans, blockSizeSamples);"
                          "auto buffer = toAudioBuffer (block); // Vibe DAW patch (T-206), see cmake/Dependencies.cmake")
vibe_replace_exactly_once(tracktion_NodeRenderContext.cpp _vibe_te_render
                          "blockOffset = destView.getNumFrames() - blockSize;"
                          "blockOffset = numToDrop; // Vibe DAW patch (T-206)")
vibe_replace_exactly_once(tracktion_NodeRenderContext.cpp _vibe_te_render
                          "samplesToWrite = tracktion::toSamples ((r.time.getLength() + r.endAllowance), r.sampleRateForAudio);"
                          "samplesToWrite = tracktion::toSamples ((originalParams.time.getLength() + r.endAllowance), r.sampleRateForAudio) + numLatencySamplesToDrop; // Vibe DAW patch (T-206)")

# Local patch (T-213) of the same file: renders run beside playback now, so the helper threads of their graphs must not
# have the real-time priority of those that play (it would take the processor from them, and from the window).
vibe_replace_exactly_once(tracktion_NodeRenderContext.cpp _vibe_te_render
                          "    jassert (r.time.getLength() > 0.0s);\n"
                          "    jassert (r.time.getLength() > 0.0s);
    const vibe::ScopedRenderThreads vibeRenderThreads; // Vibe DAW patch (T-213)\n")
file(READ "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_RenderThreads.h" _vibe_te_render_code)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                                       "${CMAKE_CURRENT_LIST_DIR}/patches/tracktion_RenderThreads.h")
string(PREPEND _vibe_te_render "${_vibe_te_render_code}")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_NodeRenderContext.cpp" "${_vibe_te_render}")

# Local patch (T-137): whether an instrument layer plays depends on its own mute, the solo of the layers next to it and
# on whether its track plays. Tracktion's solo would silence all other tracks.
file(READ "${_vibe_te_module_dir}/model/tracks/tracktion_AudioTrack.cpp" _vibe_te_track)
vibe_replace_exactly_once(tracktion_AudioTrack.cpp _vibe_te_track "if (areAnyTracksSolo && isInputTrackSolo (*this))"
                          "if (auto* vibeTrack = dynamic_cast<AudioTrack*> (getParentTrack())) // Vibe DAW patch (T-137)
        return vibe::instrumentLayerPlays (*this) && vibeTrack->isTrackAudible (areAnyTracksSolo);

    if (areAnyTracksSolo && isInputTrackSolo (*this))")
string(PREPEND _vibe_te_track "namespace vibe { bool instrumentLayerPlays (const tracktion::AudioTrack&); }\n")
vibe_write_if_different("${_vibe_te_patched_dir}/tracktion_AudioTrack.cpp" "${_vibe_te_track}")

# Local patch (T-233), same technique: stopping a recording never deadlocks. The recording contexts of an input are guarded by
# a std::shared_mutex. getContextForID() takes it shared, but some of its callers hold it shared already, among them
# shouldTrackContentsBeMuted(), which the audio thread calls in every block. If the message thread asks for the mutex
# exclusively between the two (stopRecording()), Windows lets the second shared lock wait behind it: neither goes on, and
# the application freezes. Taking a shared_mutex twice in one thread is undefined behaviour anyway. Patched, those callers
# use findContextForID(), which takes no lock. (Tests: tests/unit/RecordingLockTests.cpp.)
foreach(_vibe_te_kind Wave Midi)
  set(_vibe_te_name tracktion_${_vibe_te_kind}InputDevice.cpp)
  file(READ "${_vibe_te_module_dir}/playback/devices/${_vibe_te_name}" _vibe_te_input)
  string(REPLACE "\r\n" "\n" _vibe_te_input "${_vibe_te_input}")
  vibe_replace_exactly_once(${_vibe_te_name} _vibe_te_input
                            "RecordingContext* getContextForID (EditItemID targetID) const
    {
        const std::shared_lock sl (contextLock);
"
                            "RecordingContext* getContextForID (EditItemID targetID) const
    {
        const std::shared_lock sl (contextLock);
        return findContextForID (targetID);
    }

    // Vibe DAW patch (T-233), see cmake/Dependencies.cmake: for callers that hold contextLock
    ${_vibe_te_kind}RecordingContext* findContextForID (EditItemID targetID) const
    {
")
  vibe_replace_exactly_once(${_vibe_te_name} _vibe_te_input "if (auto rc = getContextForID (targetID))"
                            "if (auto rc = findContextForID (targetID)) // Vibe DAW patch (T-233)")
  vibe_replace_exactly_once(${_vibe_te_name} _vibe_te_input "if (auto recContext = getContextForID (targetID))"
                            "if (auto recContext = findContextForID (targetID)) // Vibe DAW patch (T-233)")
  if(_vibe_te_kind STREQUAL "Wave")
    vibe_replace_exactly_once(${_vibe_te_name} _vibe_te_input "if (auto recContext = getContextForID (t.itemID))"
                              "if (auto recContext = findContextForID (t.itemID)) // Vibe DAW patch (T-233)")
  endif()
  vibe_write_if_different("${_vibe_te_patched_dir}/${_vibe_te_name}" "${_vibe_te_input}")
endforeach()

# Compile the patched copies: one call per unity file, one line per patched file. A patch of another file adds its line
# here; another patch of a file that is already listed only adds its replacements above, before that file is written.
vibe_use_patched_files(tracktion_engine "${_vibe_te_module_dir}" tracktion_engine_utils.cpp
                       utilities/tracktion_CrashTracer.cpp)
vibe_use_patched_files(tracktion_engine "${_vibe_te_module_dir}" tracktion_engine_playback.cpp
                       playback/graph/tracktion_WaveNode.cpp
                       playback/graph/tracktion_EditNodeBuilder.cpp
                       playback/graph/tracktion_MidiNode.cpp
                       playback/graph/tracktion_TrackMutingNode.h
                       playback/graph/tracktion_TrackMutingNode.cpp
                       playback/graph/tracktion_AuxSendNode.cpp
                       playback/graph/tracktion_NodeRenderContext.cpp
                       playback/tracktion_EditPlaybackContext.cpp
                       playback/tracktion_TransportControl.cpp
                       playback/devices/tracktion_MidiInputDevice.cpp
                       playback/devices/tracktion_WaveInputDevice.cpp)
vibe_use_patched_files(tracktion_engine "${_vibe_te_module_dir}" tracktion_engine_model_1.cpp
                       model/automation/tracktion_AutomatableParameter.cpp)
vibe_use_patched_files(tracktion_engine "${_vibe_te_module_dir}" tracktion_engine_plugins.cpp
                       plugins/external/tracktion_ExternalAutomatableParameter.h
                       playback/graph/tracktion_TrackMutingNode.h)
vibe_use_patched_files(tracktion_engine "${_vibe_te_module_dir}" tracktion_engine_model_2.cpp
                       model/tracks/tracktion_AudioTrack.cpp)
vibe_use_patched_files(tracktion_engine "${_vibe_te_module_dir}" tracktion_engine_audio_files.cpp
                       audio_files/tracktion_AudioFileCache.cpp
                       audio_files/tracktion_BufferedAudioReader.cpp)
# Local patch (T-193), same technique, module tracktion_graph: a new playback graph never costs an audio block. Unpatched,
# LockFreeMultiThreadedNodePlayer::prepareToPlay() calls createThreads() for every graph. That takes processMutex even if
# the threads are there already, and process() gives up the block if it does not get that lock at once. The lost block is
# silent, and what happens only in it never happens: a MIDI note at its start, the jump of the play head. Now the lock is
# not taken while a graph is playing: its threads exist then (clearNode() and setNumThreads() create them again).
file(TO_CMAKE_PATH "${tracktion_engine_SOURCE_DIR}/modules/tracktion_graph" _vibe_te_graph_dir)
file(READ "${_vibe_te_graph_dir}/tracktion_graph/tracktion_LockFreeMultiThreadedNodePlayer.cpp" _vibe_te_player)
string(REPLACE "\r\n" "\n" _vibe_te_player "${_vibe_te_player}")
vibe_replace_exactly_once(tracktion_LockFreeMultiThreadedNodePlayer.cpp _vibe_te_player
                          "    createThreads();\n\n    sampleRate.store ("
                          "    if (lastGraphPosted == nullptr) createThreads(); // Vibe DAW patch (T-193)\n\n    sampleRate.store (")
vibe_write_if_different("${CMAKE_BINARY_DIR}/_vibe_patched/tracktion_graph/tracktion_LockFreeMultiThreadedNodePlayer.cpp"
                        "${_vibe_te_player}")
# Local patch (T-213): the priority of a render's helper threads, see tracktion_NodeRenderContext.cpp above.
file(READ "${_vibe_te_graph_dir}/utilities/tracktion_Threads.cpp" _vibe_te_threads)
string(REPLACE "\r\n" "\n" _vibe_te_threads "${_vibe_te_threads}")
vibe_replace_exactly_once(tracktion_Threads.cpp _vibe_te_threads
                          "    return setThreadPriority (t.native_handle(), priority);"
                          "    // Vibe DAW patch (T-213): 0 is the normal policy on POSIX systems, but idle on Windows
   #ifdef _WIN32
    constexpr int renderPriority = 5; // normal; below it, any busy program would starve the render
   #else
    constexpr int renderPriority = 0;
   #endif
    return setThreadPriority (t.native_handle(), vibe::ScopedRenderThreads::isActive() ? renderPriority : priority);")
string(PREPEND _vibe_te_threads "${_vibe_te_render_code}")
vibe_write_if_different("${CMAKE_BINARY_DIR}/_vibe_patched/tracktion_graph/tracktion_Threads.cpp" "${_vibe_te_threads}")
vibe_use_patched_files(tracktion_graph "${_vibe_te_graph_dir}" tracktion_graph.cpp
                       tracktion_graph/tracktion_LockFreeMultiThreadedNodePlayer.cpp
                       utilities/tracktion_Threads.cpp)

foreach(_vibe_te_var module_dir patched_dir tracer loop_code wave cache buffered channels to from read builder context
                     builder_call builder_track_plugins node_h node_cpp graph_dir player warp_code
                     midi midi_code
                     parameter automation
                     sidechain_code mute_h mute_cpp send_cpp
                     layer_code track transport render render_code threads
                     kind name input)
  unset(_vibe_te_${_vibe_te_var})
endforeach()
unset(_vibe_te_var)

# Catch2 v3 (BSL-1.0, GPLv3-compatible) for C++ unit tests. Pinned to tag v3.9.1 = commit below.
if(VIBE_BUILD_TESTS)
  set(VIBE_CATCH2_COMMIT "644821ce28cb25d7992a4d0375b1d83214392592") # v3.9.1
  vibe_fetch_git_commit(Catch2 https://github.com/catchorg/Catch2.git ${VIBE_CATCH2_COMMIT} _vibe_catch2_dir)
  CPMAddPackage(
    NAME Catch2
    VERSION 3.9.1
    SOURCE_DIR "${_vibe_catch2_dir}"
    EXCLUDE_FROM_ALL YES
    OPTIONS "CATCH_INSTALL_DOCS OFF" "CATCH_INSTALL_EXTRAS OFF")
  list(APPEND CMAKE_MODULE_PATH "${Catch2_SOURCE_DIR}/extras")
endif()

# nlohmann/json (MIT, GPLv3-compatible) for the generated command (de)serializers (vibe_schema).
# Pinned to tag v3.12.0 = commit below. Header-only.
set(VIBE_NLOHMANN_JSON_COMMIT "55f93686c01528224f448c19128836e7df245f72") # v3.12.0
vibe_fetch_git_commit(nlohmann_json https://github.com/nlohmann/json.git ${VIBE_NLOHMANN_JSON_COMMIT}
                      _vibe_nlohmann_json_dir)
CPMAddPackage(
  NAME nlohmann_json
  VERSION 3.12.0
  SOURCE_DIR "${_vibe_nlohmann_json_dir}"
  EXCLUDE_FROM_ALL YES
  OPTIONS "JSON_BuildTests OFF" "JSON_Install OFF")

# IXWebSocket (BSD-3-Clause, GPLv3-compatible) for the engine's localhost WebSocket JSON-RPC server
# (engine/rpc). Pinned to tag v11.4.6 (commit below). Built without TLS and without zlib
# (no permessage-deflate): the server only listens on 127.0.0.1, so neither is needed and the
# build has no extra system dependencies on Windows/macOS/Linux.
set(VIBE_IXWEBSOCKET_COMMIT "2efe037c9cc96fd536774f17bdb5215161ee5087") # v11.4.6
vibe_fetch_git_commit(ixwebsocket https://github.com/machinezone/IXWebSocket.git ${VIBE_IXWEBSOCKET_COMMIT}
                      _vibe_ixwebsocket_dir)
CPMAddPackage(
  NAME ixwebsocket
  VERSION 11.4.6
  SOURCE_DIR "${_vibe_ixwebsocket_dir}"
  EXCLUDE_FROM_ALL YES
  OPTIONS "USE_TLS OFF" "USE_ZLIB OFF" "USE_WS OFF" "USE_TEST OFF" "BUILD_DEMO OFF"
          "IXWEBSOCKET_INSTALL OFF" "BUILD_SHARED_LIBS OFF")
if(TARGET ixwebsocket)
  set_target_properties(ixwebsocket PROPERTIES POSITION_INDEPENDENT_CODE ON)
  # Third-party code: its warnings (e.g. unused parameters in the zlib-less stubs) are not ours to fix.
  if(MSVC)
    target_compile_options(ixwebsocket PRIVATE /W0)
  else()
    target_compile_options(ixwebsocket PRIVATE -w)
  endif()

  # Local patch, applied to a copy in the build tree (the cached sources stay pristine): server-side
  # connections must not use IXWebSocket's "blocking send". With it, sendText() called from another
  # thread (engine/rpc's per-client sender threads) waits for socket writability itself while the
  # connection's network thread waits for readability on the same socket. On Windows ix::poll() is
  # WSAEventSelect-based, and WSAEventSelect replaces a socket's previous event selection: the sender's
  # select/deselect cancels the network thread's FD_READ selection, which then waits forever (no timeout
  # without pings) while the client's next request sits unread. Without blocking send, sendText() only
  # appends to the connection's send buffer and wakes its network thread, the only thread that polls the
  # socket; engine/rpc/WebSocketTransport.cpp bounds that buffer instead (bufferedAmount()).
  set(_vibe_ix_transport_cpp "${_vibe_ixwebsocket_dir}/ixwebsocket/IXWebSocketTransport.cpp")
  file(READ "${_vibe_ix_transport_cpp}" _vibe_ix_source)
  set(_vibe_ix_blocking "_blockingSend = true;")
  string(REPLACE "${_vibe_ix_blocking}" "" _vibe_ix_without "${_vibe_ix_source}")
  string(LENGTH "${_vibe_ix_source}" _vibe_ix_len)
  string(LENGTH "${_vibe_ix_without}" _vibe_ix_len_without)
  string(LENGTH "${_vibe_ix_blocking}" _vibe_ix_len_blocking)
  math(EXPR _vibe_ix_matches "(${_vibe_ix_len} - ${_vibe_ix_len_without}) / ${_vibe_ix_len_blocking}")
  if(NOT _vibe_ix_matches EQUAL 1)
    message(FATAL_ERROR "ixwebsocket: expected exactly one '${_vibe_ix_blocking}' in ${_vibe_ix_transport_cpp} "
                        "(found ${_vibe_ix_matches}); update the local patch in cmake/Dependencies.cmake")
  endif()
  string(REPLACE "${_vibe_ix_blocking}" "_blockingSend = false; // Vibe DAW patch, see cmake/Dependencies.cmake"
                 _vibe_ix_source "${_vibe_ix_source}")
  set(_vibe_ix_patched_dir "${CMAKE_BINARY_DIR}/_vibe_patched/ixwebsocket")
  file(WRITE "${_vibe_ix_patched_dir}/IXWebSocketTransport.cpp.tmp" "${_vibe_ix_source}")
  file(COPY_FILE "${_vibe_ix_patched_dir}/IXWebSocketTransport.cpp.tmp"
       "${_vibe_ix_patched_dir}/IXWebSocketTransport.cpp" ONLY_IF_DIFFERENT)
  get_target_property(_vibe_ix_sources ixwebsocket SOURCES)
  list(FIND _vibe_ix_sources "ixwebsocket/IXWebSocketTransport.cpp" _vibe_ix_index)
  if(_vibe_ix_index EQUAL -1)
    message(FATAL_ERROR "ixwebsocket: IXWebSocketTransport.cpp not found in the target's sources; "
                        "update the local patch in cmake/Dependencies.cmake")
  endif()
  list(REMOVE_AT _vibe_ix_sources ${_vibe_ix_index})
  list(APPEND _vibe_ix_sources "${_vibe_ix_patched_dir}/IXWebSocketTransport.cpp")
  set_property(TARGET ixwebsocket PROPERTY SOURCES ${_vibe_ix_sources})
  # The copy includes its neighbours with "IX...h".
  target_include_directories(ixwebsocket PRIVATE "${_vibe_ixwebsocket_dir}/ixwebsocket")
endif()

# Microsoft WebView2 SDK (NuGet package Microsoft.Web.WebView2; BSD-3-Clause, GPLv3-compatible) for the
# desktop app's WebView on Windows (app/, JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING: WebView2LoaderStatic.lib,
# no extra DLL to ship). Only the SDK headers and the static loader are used; the browser itself is the
# WebView2 Runtime that ships with Windows 10/11. Pinned to the version JUCE 8 documents
# (extras/Build/CMake/FindWebView2.cmake). nuget.org package versions are immutable; the package's SHA-512
# is also checked when VIBE_WEBVIEW2_SHA512 is set (the hash is printed on every download).
if(WIN32 AND VIBE_BUILD_APP)
  set(VIBE_WEBVIEW2_VERSION "1.0.1901.177")
  set(VIBE_WEBVIEW2_SHA512 "" CACHE STRING "Expected SHA-512 (hex) of the Microsoft.Web.WebView2 .nupkg (optional)")
  if(CPM_SOURCE_CACHE)
    set(_vibe_webview2_root "${CPM_SOURCE_CACHE}/webview2")
  else()
    set(_vibe_webview2_root "${CMAKE_BINARY_DIR}/_deps/webview2")
  endif()
  set(_vibe_webview2_dir "${_vibe_webview2_root}/Microsoft.Web.WebView2.${VIBE_WEBVIEW2_VERSION}")
  if(NOT EXISTS "${_vibe_webview2_dir}/build/native/include/WebView2.h")
    set(_vibe_webview2_nupkg "${_vibe_webview2_root}/microsoft.web.webview2.${VIBE_WEBVIEW2_VERSION}.nupkg")
    set(_vibe_webview2_url
        "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${VIBE_WEBVIEW2_VERSION}/microsoft.web.webview2.${VIBE_WEBVIEW2_VERSION}.nupkg")
    message(STATUS "WebView2: downloading ${_vibe_webview2_url}")
    foreach(_attempt RANGE 1 3)
      file(DOWNLOAD "${_vibe_webview2_url}" "${_vibe_webview2_nupkg}" STATUS _status TLS_VERIFY ON)
      list(GET _status 0 _code)
      if(_code EQUAL 0)
        break()
      endif()
      message(STATUS "WebView2: download attempt ${_attempt} failed (${_status})")
      execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 10)
    endforeach()
    if(NOT _code EQUAL 0)
      message(FATAL_ERROR "WebView2: could not download ${_vibe_webview2_url}")
    endif()
    file(SHA512 "${_vibe_webview2_nupkg}" _vibe_webview2_sha512)
    message(STATUS "WebView2: ${_vibe_webview2_nupkg} SHA-512 ${_vibe_webview2_sha512}")
    if(VIBE_WEBVIEW2_SHA512 AND NOT _vibe_webview2_sha512 STREQUAL VIBE_WEBVIEW2_SHA512)
      file(REMOVE "${_vibe_webview2_nupkg}")
      message(FATAL_ERROR "WebView2: SHA-512 mismatch, expected ${VIBE_WEBVIEW2_SHA512}")
    endif()
    file(REMOVE_RECURSE "${_vibe_webview2_dir}")
    file(ARCHIVE_EXTRACT INPUT "${_vibe_webview2_nupkg}" DESTINATION "${_vibe_webview2_dir}")
    file(REMOVE "${_vibe_webview2_nupkg}")
  endif()
  # License check: the SDK must still be under the BSD-3-Clause text we approved.
  file(GLOB _vibe_webview2_license "${_vibe_webview2_dir}/LICENSE*")
  if(NOT _vibe_webview2_license)
    message(FATAL_ERROR "WebView2: no LICENSE file in ${_vibe_webview2_dir}")
  endif()
  list(GET _vibe_webview2_license 0 VIBE_WEBVIEW2_LICENSE_FILE)
  file(READ "${VIBE_WEBVIEW2_LICENSE_FILE}" _vibe_webview2_license_text)
  if(NOT _vibe_webview2_license_text MATCHES "Redistribution and use in source and binary forms")
    message(FATAL_ERROR "WebView2: unexpected license text in ${VIBE_WEBVIEW2_LICENSE_FILE}")
  endif()
  # JUCE's FindWebView2.cmake looks for *Microsoft.Web.WebView2* folders here and creates juce::juce_webview2.
  set(JUCE_WEBVIEW2_PACKAGE_LOCATION "${_vibe_webview2_root}")
  list(APPEND CMAKE_MODULE_PATH "${JUCE_CMAKE_UTILS_DIR}")
  find_package(WebView2 REQUIRED)
endif()

# LAME / libmp3lame (LGPL-2.0-or-later, GPLv3-compatible; ADR-021, T-092) for MP3 export. The official 3.100
# source release tarball from SourceForge, verified against the pinned SHA-256 (the SHA-256 SourceForge publishes
# for this file). LAME has no CMake build: third_party/lame/ builds only libmp3lame (no frontend, no mpglib
# decoder) as a separate shared library that the engine links dynamically (LGPL: the user can replace it).
# Licence texts and a pointer to this exact source go into licenses/ next to the binaries; see
# docs/THIRD_PARTY.md. VIBE_LAME_VERSION, VIBE_LAME_URL and VIBE_LAME_SHA256 must always change together.
set(VIBE_LAME_VERSION "3.100")
set(VIBE_LAME_URL "https://downloads.sourceforge.net/project/lame/lame/${VIBE_LAME_VERSION}/lame-${VIBE_LAME_VERSION}.tar.gz")
set(VIBE_LAME_SHA256 "ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e")
CPMAddPackage(
  NAME lame
  VERSION ${VIBE_LAME_VERSION}
  URL "${VIBE_LAME_URL}"
  URL_HASH "SHA256=${VIBE_LAME_SHA256}"
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  DOWNLOAD_ONLY YES)
if(NOT EXISTS "${lame_SOURCE_DIR}/include/lame.h" OR NOT EXISTS "${lame_SOURCE_DIR}/COPYING")
  message(FATAL_ERROR "lame: ${lame_SOURCE_DIR} does not look like the LAME ${VIBE_LAME_VERSION} sources; "
                      "delete it and configure again.")
endif()
add_subdirectory("${PROJECT_SOURCE_DIR}/third_party/lame" "${CMAKE_BINARY_DIR}/third_party/lame")

# Rubber Band Library (GPL-2.0-or-later, used under GPLv3; T-132, docs/decisions/T-132.md) for audio warp: high quality
# time stretching off the audio thread. Pinned to tag v4.0.0 = commit below. Upstream's single-file build is compiled by
# third_party/rubberband/ into a static library. The version is also named in third_party/rubberband/RUBBERBAND-SOURCE.txt.
set(VIBE_RUBBERBAND_COMMIT "1d95888bec3ae0a17c0c4af791810d5a63f6bc35") # v4.0.0
vibe_fetch_git_commit(rubberband https://github.com/breakfastquay/rubberband.git ${VIBE_RUBBERBAND_COMMIT}
                      VIBE_RUBBERBAND_DIR)
if(NOT EXISTS "${VIBE_RUBBERBAND_DIR}/single/RubberBandSingle.cpp" OR NOT EXISTS "${VIBE_RUBBERBAND_DIR}/COPYING")
  message(FATAL_ERROR "rubberband: ${VIBE_RUBBERBAND_DIR} does not look like the Rubber Band sources; "
                      "delete it and configure again.")
endif()
add_subdirectory("${PROJECT_SOURCE_DIR}/third_party/rubberband" "${CMAKE_BINARY_DIR}/third_party/rubberband")
