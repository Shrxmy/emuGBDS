cmake_minimum_required(VERSION 3.20)

# The one place the version lives: shown by --version, the window title, and Help > About.
project(emuGBDS VERSION 0.6.0 LANGUAGES C CXX)
set(EMUGBDS_PRERELEASE "" CACHE STRING "beta.1 makes 0.7.0-beta.1, which only those who asked for prereleases are offered; empty: a stable release")
set(EMUGBDS_FULL_VERSION "${PROJECT_VERSION}")
if(EMUGBDS_PRERELEASE)
    string(APPEND EMUGBDS_FULL_VERSION "-${EMUGBDS_PRERELEASE}")
endif()

# Updates (docs/RELEASING.md): the public keys releases are checked with. Without one the program never updates itself.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS host/update-key.txt)
file(STRINGS host/update-key.txt EMUGBDS_UPDATE_KEYS REGEX "^[^#]")
# tools/update-test.py only: other keys, a server on this PC and a made-up version. Such a build says so everywhere.
option(EMUGBDS_UPDATE_TEST "Trust the disposable key and server of an updater test" OFF)
set(EMUGBDS_UPDATE_DEFINITIONS EMUGBDS_UPDATE_TEST_MARK="")
if(EMUGBDS_UPDATE_TEST)
    set(EMUGBDS_UPDATE_KEYS "${EMUGBDS_UPDATE_TEST_KEYS}")
    set(EMUGBDS_FULL_VERSION "${EMUGBDS_UPDATE_TEST_VERSION}")
    set(EMUGBDS_UPDATE_DEFINITIONS EMUGBDS_UPDATE_TEST_MARK=" UPDATE TEST" EMUGBDS_UPDATE_TEST_URL="${EMUGBDS_UPDATE_TEST_URL}")
    if(NOT EMUGBDS_UPDATE_TEST_URL MATCHES "^http://127\\.0\\.0\\.1:[0-9]+$")
        message(FATAL_ERROR "An updater test only talks to this PC.")
    endif()
endif()
foreach(key IN LISTS EMUGBDS_UPDATE_KEYS)
    string(LENGTH "${key}" key_length)
    if(NOT (key MATCHES "^[0-9a-f]+$" AND key_length EQUAL 128))
        message(FATAL_ERROR "host/update-key.txt: expected lines of 128 hex digits")
    endif()
endforeach()
list(LENGTH EMUGBDS_UPDATE_KEYS key_count)
list(REMOVE_DUPLICATES EMUGBDS_UPDATE_KEYS)
list(LENGTH EMUGBDS_UPDATE_KEYS distinct_keys)
if(NOT key_count EQUAL 3 OR NOT distinct_keys EQUAL 3)
    message(STATUS "Automatic updates disabled: three distinct public keys required")
    set(EMUGBDS_UPDATE_KEYS "")
endif()
list(JOIN EMUGBDS_UPDATE_KEYS " " EMUGBDS_UPDATE_KEYS)
list(APPEND EMUGBDS_UPDATE_DEFINITIONS EMUGBDS_VERSION="${EMUGBDS_FULL_VERSION}" EMUGBDS_UPDATE_KEYS="${EMUGBDS_UPDATE_KEYS}")

# Link the C runtime statically so the released exe runs without the VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(CTest)

# Whole-program optimization for Release: the CPU interpreter's hot paths (bus reads, cycle
# timing) cross source files, and inlining them across files is a large speedup.
include(CheckIPOSupported)
check_ipo_supported(RESULT EMUGBDS_IPO_SUPPORTED OUTPUT EMUGBDS_IPO_ERROR LANGUAGES CXX)
if(EMUGBDS_IPO_SUPPORTED)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()
# MSVC's default /Ob2 leaves the interpreter's small per-access helpers as calls; /Ob3 inlines them
# (Thumb code runs about 1.5x faster).
add_compile_options("$<$<AND:$<CXX_COMPILER_ID:MSVC>,$<CONFIG:Release>>:/Ob3>")
if(MSVC)
    add_compile_options(/guard:cf) # indirect calls only go to the start of a function
endif()

set(EMUGBDS_SDL2_TARGET "")
find_package(SDL2 QUIET CONFIG)
if(SDL2_FOUND)
    set(EMUGBDS_SDL2_TARGET SDL2::SDL2)
endif()

if(NOT SDL2_FOUND)
    set(EMUGBDS_LOCAL_SDL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/sdl")
    set(EMUGBDS_LOCAL_SDL2_INCLUDE "${EMUGBDS_LOCAL_SDL_DIR}/include")
    set(EMUGBDS_LOCAL_SDL2_LIB "")
    if(EXISTS "${EMUGBDS_LOCAL_SDL_DIR}/lib/x64/SDL2.lib")
        set(EMUGBDS_LOCAL_SDL2_LIB "${EMUGBDS_LOCAL_SDL_DIR}/lib/x64/SDL2.lib")
    elseif(EXISTS "${EMUGBDS_LOCAL_SDL_DIR}/lib/SDL2.lib")
        set(EMUGBDS_LOCAL_SDL2_LIB "${EMUGBDS_LOCAL_SDL_DIR}/lib/SDL2.lib")
    endif()

    if(EXISTS "${EMUGBDS_LOCAL_SDL2_INCLUDE}/SDL.h" AND EMUGBDS_LOCAL_SDL2_LIB)
        add_library(EMUGBDS_SDL2 INTERFACE IMPORTED)
        target_include_directories(EMUGBDS_SDL2 INTERFACE "${EMUGBDS_LOCAL_SDL2_INCLUDE}")
        target_link_libraries(EMUGBDS_SDL2 INTERFACE "${EMUGBDS_LOCAL_SDL2_LIB}")
        set(SDL2_FOUND TRUE)
        set(EMUGBDS_SDL2_TARGET EMUGBDS_SDL2)
    endif()
endif()

if(SDL2_FOUND)
    set(EMUGBDS_HAS_SDL2_DEFAULT ON)
else()
    set(EMUGBDS_HAS_SDL2_DEFAULT OFF)
endif()

# Keep core implementation units in one place so the application and tests
# cannot silently drift apart: the shared ARM CPU, the GBA core, and the DS core.
set(EMUGBDS_ARM_CPU_SOURCES
    host/src/arm/ArmCpu.cpp
    host/src/arm/ArmExecute.cpp
    host/src/arm/ThumbExecute.cpp
)

set(EMUGBDS_INHOUSE_GBA_SOURCES
    host/src/ingba/Core.cpp
    host/src/ingba/MemoryBus.cpp
    host/src/ingba/Serial.cpp
    host/src/ingba/SoundDriver.cpp
    host/src/ingba/Dma.cpp
    host/src/ingba/VideoMemory.cpp
    host/src/ingba/Swi.cpp
    host/src/ingba/Video.cpp
    host/src/ingba/Apu.cpp
    host/src/ingba/Backup.cpp
    host/src/ingba/CartRtc.cpp
    host/src/core/SettableClock.cpp
)

# Shared by both cores.
set(EMUGBDS_CORE_COMMON_SOURCES
    host/src/core/RomImage.cpp
    host/src/core/SaveFile.cpp
    host/src/core/SaveVault.cpp
)

set(EMUGBDS_INHOUSE_DS_SOURCES
    host/src/inds/Core.cpp
    host/src/inds/DefaultFirmware.cpp
    host/src/inds/HleBios.cpp
    host/src/inds/MemoryBus.cpp
    host/src/inds/Cp15.cpp
    host/src/inds/Io.cpp
    host/src/inds/GameCard.cpp
    host/src/inds/Gpu3d.cpp
    host/src/inds/Gpu3dRender.cpp
    host/src/inds/Key1.cpp
    host/src/inds/Backup.cpp
    host/src/inds/Wifi.cpp
    host/src/inds/UdpWifiLink.cpp
    host/src/inds/Sound.cpp
    host/src/inds/Spi.cpp
    host/src/inds/MathUnit.cpp
    host/src/inds/Rtc.cpp
    host/src/inds/VideoMemory.cpp
    host/src/inds/Engine2d.cpp
    host/src/inds/Ipc.cpp
    host/src/inds/Timers.cpp
)

# The window (needs SDL2 and OpenGL).
set(EMUGBDS_WINDOW_SOURCES
    host/src/frontend/App.cpp
    host/src/frontend/AppGameplay.cpp
    host/src/frontend/AppInput.cpp
    host/src/frontend/AppSaves.cpp
    host/src/frontend/AppSession.cpp
    host/src/frontend/AppSettings.cpp
    host/src/frontend/AppStart.cpp
    host/src/frontend/AppUpdate.cpp
    host/src/frontend/AppThreads.cpp
    host/src/frontend/AppUi.cpp
    host/src/frontend/AppVault.cpp
    host/src/frontend/AppCarts.cpp
    host/src/frontend/AppDebug.cpp
    host/src/frontend/AppInfo.cpp
    host/src/frontend/FileBrowser.cpp
    host/src/frontend/Theme.cpp
    host/src/frontend/WindowsShell.cpp
)

# The interactive app's settings file and session wrapper (no SDL needed).
set(EMUGBDS_FRONTEND_SOURCES
    host/src/frontend/InputScript.cpp
    host/src/frontend/LogFile.cpp
    host/src/frontend/SaveSlots.cpp
    host/src/frontend/Session.cpp
    host/src/frontend/Settings.cpp
)

# Everything below the window, compiled once for the app and both test programs.
add_library(emugbds_core OBJECT
    host/src/runtime/RuntimeKernel.cpp
    host/src/boot/BootPolicy.cpp
    ${EMUGBDS_FRONTEND_SOURCES}
    ${EMUGBDS_ARM_CPU_SOURCES}
    ${EMUGBDS_INHOUSE_GBA_SOURCES}
    ${EMUGBDS_INHOUSE_DS_SOURCES}
    ${EMUGBDS_CORE_COMMON_SOURCES}
    host/src/gba/GbaCartridgeHeader.cpp
    host/src/nds/NdsCartridgeHeader.cpp
    host/src/update/Download.cpp
    host/src/update/Install.cpp
    host/src/update/Manifest.cpp
    host/src/cores/InHouseDsCoreAdapter.cpp
    host/src/cores/InHouseGbaCoreAdapter.cpp
)
target_include_directories(emugbds_core PUBLIC host/include)
if(WIN32)
    target_compile_definitions(emugbds_core PUBLIC _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(emugbds_core PUBLIC ws2_32) # local wireless between windows
    target_link_libraries(emugbds_core PUBLIC bcrypt winhttp) # updates
endif()

add_executable(emugbds host/src/main.cpp host/src/core/HostPerformance.cpp)
target_link_libraries(emugbds PRIVATE emugbds_core)
target_compile_definitions(emugbds PRIVATE ${EMUGBDS_UPDATE_DEFINITIONS})
# Profile-guided optimization for release builds: tools/build-release.ps1 sets these.
set(EMUGBDS_PGO "" CACHE STRING "gen = instrument, use = optimize with the profile, empty = off")
set(EMUGBDS_PGD "" CACHE FILEPATH "The profile database for EMUGBDS_PGO")
if(MSVC AND EMUGBDS_PGO STREQUAL "gen")
    target_link_options(emugbds PRIVATE /LTCG "/GENPROFILE:PGD=${EMUGBDS_PGD}")
elseif(MSVC AND EMUGBDS_PGO STREQUAL "use")
    target_link_options(emugbds PRIVATE /LTCG "/USEPROFILE:PGD=${EMUGBDS_PGD}")
endif()
if(WIN32)
    target_sources(emugbds PRIVATE host/src/app.rc) # application icon
endif()
if(MSVC)
    # Besides the linker's defaults (ASLR, DEP): return addresses are checked on CPUs that can, and the DLLs the program
    # is linked to come from its own folder or System32, never from the current one.
    target_link_options(emugbds PRIVATE /guard:cf /CETCOMPAT /DEPENDENTLOADFLAG:0xA00)
endif()
if(SDL2_FOUND)
    # Dear ImGui (vendored, MIT) draws the menus and panels inside the SDL window.
    set(EMUGBDS_IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/host/third_party/imgui")
    add_library(emugbds_imgui STATIC
        ${EMUGBDS_IMGUI_DIR}/imgui.cpp
        ${EMUGBDS_IMGUI_DIR}/imgui_draw.cpp
        ${EMUGBDS_IMGUI_DIR}/imgui_tables.cpp
        ${EMUGBDS_IMGUI_DIR}/imgui_widgets.cpp
        ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
        ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
    )
    target_include_directories(emugbds_imgui PUBLIC "${EMUGBDS_IMGUI_DIR}" "${EMUGBDS_IMGUI_DIR}/backends")
    target_link_libraries(emugbds_imgui PUBLIC ${EMUGBDS_SDL2_TARGET})

    target_sources(emugbds PRIVATE ${EMUGBDS_WINDOW_SOURCES})
    target_compile_definitions(emugbds PRIVATE EMUGBDS_HAS_SDL2=1)
    target_link_libraries(emugbds PRIVATE emugbds_imgui ${EMUGBDS_SDL2_TARGET})
    if(WIN32)
        target_link_libraries(emugbds PRIVATE dwmapi opengl32 ole32 shell32)
    endif()
    if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sdl/SDL2.dll")
        add_custom_command(TARGET emugbds POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/sdl/SDL2.dll"
                "$<TARGET_FILE_DIR:emugbds>/SDL2.dll")
    endif()
else()
    target_compile_definitions(emugbds PRIVATE EMUGBDS_HAS_SDL2=0)
endif()

if(BUILD_TESTING)
    # One suite per subsystem; tests/TestMain.cpp names them. They run side by side with ctest -j.
    add_executable(emugbds_tests
        tests/TestMain.cpp
        tests/ArmTests.cpp
        tests/DsDevicesTests.cpp
        tests/DsTests.cpp
        tests/DsVideoTests.cpp
        tests/FrontendTests.cpp
        tests/GbaCpuTests.cpp
        tests/GbaTests.cpp
        tests/GbaVideoTests.cpp
        tests/RuntimeTests.cpp
        tests/UpdateTests.cpp
        host/src/core/HostPerformance.cpp
    )
    target_link_libraries(emugbds_tests PRIVATE emugbds_core)
    foreach(suite arm gba-cpu gba gba-video ds ds-video ds-devices runtime frontend update)
        add_test(NAME unit_${suite} COMMAND emugbds_tests ${suite})
    endforeach()

    if(SDL2_FOUND)
        # Clicks through the real App in a hidden window. ImGui is compiled again with its test hooks,
        # which report where each labelled widget is.
        add_executable(emugbds_ui_tests
            tests/UiTest.cpp
            host/src/core/HostPerformance.cpp
            ${EMUGBDS_WINDOW_SOURCES}
            ${EMUGBDS_IMGUI_DIR}/imgui.cpp
            ${EMUGBDS_IMGUI_DIR}/imgui_draw.cpp
            ${EMUGBDS_IMGUI_DIR}/imgui_tables.cpp
            ${EMUGBDS_IMGUI_DIR}/imgui_widgets.cpp
            ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
            ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
        )
        target_include_directories(emugbds_ui_tests PRIVATE host/src/frontend
            "${EMUGBDS_IMGUI_DIR}" "${EMUGBDS_IMGUI_DIR}/backends")
        target_compile_definitions(emugbds_ui_tests PRIVATE IMGUI_ENABLE_TEST_ENGINE EMUGBDS_UI_TESTS
            ${EMUGBDS_UPDATE_DEFINITIONS})
        target_link_libraries(emugbds_ui_tests PRIVATE emugbds_core ${EMUGBDS_SDL2_TARGET})
        if(WIN32)
            target_sources(emugbds_ui_tests PRIVATE host/src/app.rc) # the start page shows the icon
            target_link_libraries(emugbds_ui_tests PRIVATE dwmapi opengl32 ole32 shell32)
        endif()
        if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sdl/SDL2.dll")
            add_custom_command(TARGET emugbds_ui_tests POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_CURRENT_SOURCE_DIR}/sdl/SDL2.dll"
                    "$<TARGET_FILE_DIR:emugbds_ui_tests>/SDL2.dll")
        endif()
    endif()

    set(EMUGBDS_TEST_FIXTURE_DIR "${CMAKE_CURRENT_BINARY_DIR}/test-fixtures")
    add_test(NAME cli_fixture_setup COMMAND emugbds_tests --emit-fixtures "${EMUGBDS_TEST_FIXTURE_DIR}")
    set_tests_properties(cli_fixture_setup PROPERTIES FIXTURES_SETUP EMUGBDS_CLI_FIXTURES)

    if(SDL2_FOUND)
        add_test(NAME ui_workflows COMMAND emugbds_ui_tests "${EMUGBDS_TEST_FIXTURE_DIR}")
        set_tests_properties(ui_workflows PROPERTIES
            FIXTURES_REQUIRED EMUGBDS_CLI_FIXTURES
            SKIP_RETURN_CODE 77) # no OpenGL 3 on this machine
    endif()

    find_package(Python3 COMPONENTS Interpreter)

    # Minutes to an hour, on real windows: not for every ctest run. With this on, `ctest -L long` runs only them.
    option(EMUGBDS_LONG_TESTS "Also add the endurance tests" OFF)
    if(EMUGBDS_LONG_TESTS AND WIN32 AND SDL2_FOUND)
        add_test(NAME long_switching COMMAND emugbds_ui_tests --switch 1000
            "${EMUGBDS_TEST_FIXTURE_DIR}/ui.gba" "${EMUGBDS_TEST_FIXTURE_DIR}/ui.nds")
        set_tests_properties(long_switching PROPERTIES
            FIXTURES_REQUIRED EMUGBDS_CLI_FIXTURES
            SKIP_RETURN_CODE 77 TIMEOUT 1800 LABELS long)
        if(Python3_FOUND)
            add_test(NAME long_endurance COMMAND Python3::Interpreter
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/endurance-test.py" --exe $<TARGET_FILE:emugbds> --minutes 45)
            set_tests_properties(long_endurance PROPERTIES TIMEOUT 3600 LABELS long RUN_SERIAL ON)
            add_test(NAME long_update COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tools/update-test.py")
            set_tests_properties(long_update PROPERTIES TIMEOUT 1200 LABELS long RUN_SERIAL ON)
        endif()
    endif()

    # Signing a release with keys made for the test (docs/RELEASING.md).
    find_program(EMUGBDS_PWSH pwsh)
    if(WIN32 AND EMUGBDS_PWSH)
        add_test(NAME tool_signing COMMAND "${EMUGBDS_PWSH}" -NoProfile -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/SigningTest.ps1")
    endif()

    add_test(NAME cli_version COMMAND emugbds --version)
    set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "^emuGBDS ${EMUGBDS_FULL_VERSION}")

    add_test(
        NAME cli_gba_smoke
        COMMAND emugbds --mode gba --gba "${EMUGBDS_TEST_FIXTURE_DIR}/test.gba" --frames 3)
    set_tests_properties(cli_gba_smoke PROPERTIES
        FIXTURES_REQUIRED EMUGBDS_CLI_FIXTURES
        PASS_REGULAR_EXPRESSION "Completed 3 frame\\(s\\) in mode GBA\\.")

    add_test(
        NAME cli_load_state_missing
        COMMAND emugbds "${EMUGBDS_TEST_FIXTURE_DIR}/test.gba" --load-state "${EMUGBDS_TEST_FIXTURE_DIR}/no-such.state" --frames 1)
    set_tests_properties(cli_load_state_missing PROPERTIES
        FIXTURES_REQUIRED EMUGBDS_CLI_FIXTURES
        PASS_REGULAR_EXPRESSION "Could not load the state")

    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/test-script.txt" "2+2 a\n4 save cli-script\n5 shot cli-script\n")
    add_test(
        NAME cli_script
        COMMAND emugbds "${EMUGBDS_TEST_FIXTURE_DIR}/test.gba" --no-bios-gba
            --script "${CMAKE_CURRENT_BINARY_DIR}/test-script.txt" --script-out "${EMUGBDS_TEST_FIXTURE_DIR}")
    set_tests_properties(cli_script PROPERTIES
        FIXTURES_REQUIRED EMUGBDS_CLI_FIXTURES
        PASS_REGULAR_EXPRESSION "Completed 5 frame\\(s\\) in mode GBA\\.")

    if(Python3_FOUND)
        add_test(NAME compatibility_records COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/compatibility.py" --check)
        # Which files use the network, and what the program is linked to (PRIVACY.md).
        add_test(NAME privacy_check COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/privacy-check.py" $<$<PLATFORM_ID:Windows>:--exe> $<$<PLATFORM_ID:Windows>:$<TARGET_FILE:emugbds>>)
    endif()

    add_test(
        NAME cli_ds_slot2_transition
        COMMAND emugbds --mode ds --slot2 "${EMUGBDS_TEST_FIXTURE_DIR}/test.gba" --boot-mode ds-firmware --trace-transition --frames 3)
    set_tests_properties(cli_ds_slot2_transition PROPERTIES
        FIXTURES_REQUIRED EMUGBDS_CLI_FIXTURES
        PASS_REGULAR_EXPRESSION "Completed 3 frame\\(s\\) in mode GBA\\.")
endif()

# Local unsigned ZIP only. For a release use tools/build-release.ps1 and docs/RELEASING.md.
install(TARGETS emugbds RUNTIME DESTINATION .)
install(FILES README.md PRIVACY.md LICENSE THIRD_PARTY_NOTICES.md CHANGELOG.md DESTINATION .)
install(FILES host/third_party/imgui/LICENSE.txt DESTINATION licenses RENAME imgui-LICENSE.txt)
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sdl/SDL2.dll")
    install(FILES sdl/SDL2.dll DESTINATION .)
    install(FILES sdl/LICENSE.txt DESTINATION licenses RENAME SDL2-LICENSE.txt)
endif()
set(CPACK_PACKAGE_FILE_NAME "emuGBDS-${EMUGBDS_FULL_VERSION}-windows-x64")
set(CPACK_GENERATOR ZIP)
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
include(CPack)
