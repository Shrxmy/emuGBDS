cmake_minimum_required(VERSION 3.20)

# The one place the version lives: shown by --version, the window title, and Help > About.
project(emuGBDS VERSION 0.9.1 LANGUAGES C CXX)
include(cmake/TrimSourcePaths.cmake)
set(EMUGBDS_PRERELEASE "" CACHE STRING "beta.1 makes 0.7.0-beta.1; empty: a stable release")
set(EMUGBDS_FULL_VERSION "${PROJECT_VERSION}")
if(EMUGBDS_PRERELEASE)
    string(APPEND EMUGBDS_FULL_VERSION "-${EMUGBDS_PRERELEASE}")
endif()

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

set(EMUGBDS_SDL3_TARGET "")
set(EMUGBDS_SDL3_STATIC OFF)
find_package(SDL3 QUIET CONFIG)
if(SDL3_FOUND)
    if(TARGET SDL3::SDL3-static)
        set(EMUGBDS_SDL3_TARGET SDL3::SDL3-static)
        set(EMUGBDS_SDL3_STATIC ON)
    else()
        set(EMUGBDS_SDL3_TARGET SDL3::SDL3)
    endif()
endif()

if(WIN32 AND NOT SDL3_FOUND) # sdl3/lib holds Windows libraries only
    set(EMUGBDS_LOCAL_SDL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/sdl3")
    set(EMUGBDS_LOCAL_SDL3_INCLUDE "${EMUGBDS_LOCAL_SDL_DIR}/include")
    set(EMUGBDS_LOCAL_SDL3_LIB "")
    if(EXISTS "${EMUGBDS_LOCAL_SDL_DIR}/lib/x64/SDL3-static.lib")
        set(EMUGBDS_LOCAL_SDL3_LIB "${EMUGBDS_LOCAL_SDL_DIR}/lib/x64/SDL3-static.lib")
        set(EMUGBDS_SDL3_STATIC ON)
    elseif(EXISTS "${EMUGBDS_LOCAL_SDL_DIR}/lib/x64/SDL3.lib")
        set(EMUGBDS_LOCAL_SDL3_LIB "${EMUGBDS_LOCAL_SDL_DIR}/lib/x64/SDL3.lib")
    elseif(EXISTS "${EMUGBDS_LOCAL_SDL_DIR}/lib/SDL3-static.lib")
        set(EMUGBDS_LOCAL_SDL3_LIB "${EMUGBDS_LOCAL_SDL_DIR}/lib/SDL3-static.lib")
        set(EMUGBDS_SDL3_STATIC ON)
    elseif(EXISTS "${EMUGBDS_LOCAL_SDL_DIR}/lib/SDL3.lib")
        set(EMUGBDS_LOCAL_SDL3_LIB "${EMUGBDS_LOCAL_SDL_DIR}/lib/SDL3.lib")
    endif()

    if(EXISTS "${EMUGBDS_LOCAL_SDL3_INCLUDE}/SDL3/SDL.h" AND EMUGBDS_LOCAL_SDL3_LIB)
        add_library(EMUGBDS_SDL3 INTERFACE IMPORTED)
        target_include_directories(EMUGBDS_SDL3 INTERFACE "${EMUGBDS_LOCAL_SDL3_INCLUDE}")
        target_link_libraries(EMUGBDS_SDL3 INTERFACE "${EMUGBDS_LOCAL_SDL3_LIB}")
        if(EMUGBDS_SDL3_STATIC)
            target_link_libraries(EMUGBDS_SDL3 INTERFACE
                winmm imm32 version setupapi cfgmgr32 oleaut32 advapi32 gdi32 user32 shell32 ole32 uuid)
        endif()
        set(SDL3_FOUND TRUE)
        set(EMUGBDS_SDL3_TARGET EMUGBDS_SDL3)
    endif()
endif()

if(WIN32 AND SDL3_FOUND AND NOT EMUGBDS_SDL3_STATIC)
    message(FATAL_ERROR "Windows builds require static SDL3. Run tools/setup-sdl3.ps1.")
endif()

if(SDL3_FOUND)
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

set(EMUGBDS_INHOUSE_GB_SOURCES
    host/src/ingb/Sm83Cpu.cpp
    host/src/ingb/Timers.cpp
    host/src/ingb/Cartridge.cpp
    host/src/ingb/Apu.cpp
    host/src/ingb/Ppu.cpp
    host/src/ingb/Core.cpp
    host/src/ingb/MemoryBus.cpp
    host/src/ingb/Serial.cpp
    host/src/ingb/Sgb.cpp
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
    host/src/core/CheatEngine.cpp
    host/src/core/RomImage.cpp
    host/src/core/SaveFile.cpp
    host/src/core/SaveVault.cpp
)

set(EMUGBDS_INHOUSE_DS_SOURCES
    host/src/inds/DsiAes.cpp
    host/src/inds/DsiCamera.cpp
    host/src/inds/DsiI2c.cpp
    host/src/inds/DsiSdMmc.cpp
    host/src/inds/DsiWifiSdio.cpp
    host/src/inds/DsiWarmboot.cpp
    host/src/inds/DsiCrypto.cpp
    host/src/inds/DsiSdCard.cpp
    host/src/inds/SlideController.cpp
    host/src/inds/DsiNand.cpp
    host/src/inds/DsiNandFs.cpp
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
    host/src/inds/WfcAccessPoint.cpp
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
    host/src/frontend/VideoFilterGl.cpp
    host/src/frontend/VideoVulkan.cpp
    host/src/frontend/VideoSoftware.cpp
    host/src/frontend/AppGameplay.cpp
    host/src/frontend/AppInput.cpp
    host/src/frontend/AppSaves.cpp
    host/src/frontend/AppSession.cpp
    host/src/frontend/AppSettings.cpp
    host/src/frontend/AppStart.cpp
    host/src/frontend/AppThreads.cpp
    host/src/frontend/AppUi.cpp
    host/src/frontend/AppVault.cpp
    host/src/frontend/AppCarts.cpp
    host/src/frontend/AppCheats.cpp
    host/src/frontend/AppDebug.cpp
    host/src/frontend/AppInfo.cpp
    host/src/frontend/FileBrowser.cpp
    host/src/frontend/TexturePack.cpp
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
    ${EMUGBDS_INHOUSE_GB_SOURCES}
    ${EMUGBDS_INHOUSE_GBA_SOURCES}
    ${EMUGBDS_INHOUSE_DS_SOURCES}
    ${EMUGBDS_CORE_COMMON_SOURCES}
    host/src/gba/GbaCartridgeHeader.cpp
    host/src/nds/NdsCartridgeHeader.cpp
    host/src/cores/InHouseDsCoreAdapter.cpp
    host/src/cores/InHouseGbCoreAdapter.cpp
    host/src/cores/InHouseGbaCoreAdapter.cpp
)
target_include_directories(emugbds_core PUBLIC host/include)
find_package(Threads REQUIRED)
target_link_libraries(emugbds_core PUBLIC Threads::Threads)
if(WIN32)
    target_compile_definitions(emugbds_core PUBLIC _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(emugbds_core PUBLIC ws2_32) # local wireless between windows
endif()

add_executable(emugbds host/src/main.cpp host/src/core/HostPerformance.cpp)
target_link_libraries(emugbds PRIVATE emugbds_core)
target_compile_definitions(emugbds PRIVATE EMUGBDS_VERSION="${EMUGBDS_FULL_VERSION}")
# Profile-guided optimization for release builds: tools/build-release.ps1 sets these.
set(EMUGBDS_PGO "" CACHE STRING "gen = instrument, use = optimize with the profile, empty = off")
set(EMUGBDS_PGD "" CACHE FILEPATH "The profile database for EMUGBDS_PGO")
if(MSVC AND EMUGBDS_PGO STREQUAL "gen")
    target_link_options(emugbds PRIVATE /LTCG "/GENPROFILE:PGD=${EMUGBDS_PGD}")
elseif(MSVC AND EMUGBDS_PGO STREQUAL "use")
    target_link_options(emugbds PRIVATE /LTCG "/USEPROFILE:PGD=${EMUGBDS_PGD}")
endif()
if(WIN32)
    configure_file(host/src/app.rc.in app.rc @ONLY)
    target_sources(emugbds PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app.rc")
endif()
if(MSVC)
    # Besides the linker's defaults (ASLR, DEP): return addresses are checked on CPUs that can, and the DLLs the program
    # is linked to come from its own folder or System32, never from the current one.
    target_link_options(emugbds PRIVATE /guard:cf /CETCOMPAT /DEPENDENTLOADFLAG:0xA00)
    include(CheckLinkerFlag)
    check_linker_flag(CXX "/PDBALTPATH:emugbds.pdb" EMUGBDS_HAS_PDBALTPATH)
    if(EMUGBDS_HAS_PDBALTPATH)
        target_link_options(emugbds PRIVATE "$<$<CONFIG:Release>:/PDBALTPATH:emugbds.pdb>")
    endif()
endif()
find_path(EMUGBDS_VULKAN_INCLUDE vulkan/vulkan.h HINTS "$ENV{VULKAN_SDK}/Include")
if(NOT EMUGBDS_VULKAN_INCLUDE)
    find_package(Vulkan QUIET)
    if(Vulkan_FOUND)
        set(EMUGBDS_VULKAN_INCLUDE ${Vulkan_INCLUDE_DIRS})
    endif()
endif()

if(SDL3_FOUND)
    # Dear ImGui (vendored, MIT) draws the menus and panels inside the SDL window.
    set(EMUGBDS_IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/host/third_party/imgui")
    add_library(emugbds_imgui STATIC
        ${EMUGBDS_IMGUI_DIR}/imgui.cpp
        ${EMUGBDS_IMGUI_DIR}/imgui_draw.cpp
        ${EMUGBDS_IMGUI_DIR}/imgui_tables.cpp
        ${EMUGBDS_IMGUI_DIR}/imgui_widgets.cpp
        ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
        ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
        ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp
    )
    target_include_directories(emugbds_imgui PUBLIC "${EMUGBDS_IMGUI_DIR}" "${EMUGBDS_IMGUI_DIR}/backends")
    target_link_libraries(emugbds_imgui PUBLIC ${EMUGBDS_SDL3_TARGET})
    if(EMUGBDS_LOCAL_SDL3_INCLUDE)
        target_include_directories(emugbds_imgui BEFORE PUBLIC "${EMUGBDS_LOCAL_SDL3_INCLUDE}")
    endif()
    if(EMUGBDS_VULKAN_INCLUDE)
        target_sources(emugbds_imgui PRIVATE ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_vulkan.cpp)
        target_include_directories(emugbds_imgui PUBLIC ${EMUGBDS_VULKAN_INCLUDE})
        target_compile_definitions(emugbds_imgui PUBLIC EMUGBDS_HAS_VULKAN=1 IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
    endif()

    target_sources(emugbds PRIVATE ${EMUGBDS_WINDOW_SOURCES})
    target_compile_definitions(emugbds PRIVATE EMUGBDS_HAS_SDL2=1)
    target_link_libraries(emugbds PRIVATE emugbds_imgui ${EMUGBDS_SDL3_TARGET})
    if(MSVC)
        # GUI subsystem so double-clicking opens only the emulator window; CLI runs attach to their parent console.
        target_link_options(emugbds PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:wmainCRTStartup)
    endif()
    if(WIN32)
        target_link_libraries(emugbds PRIVATE dwmapi opengl32 ole32 shell32)
    else()
        find_package(OpenGL REQUIRED)
        target_link_libraries(emugbds PRIVATE OpenGL::GL)
    endif()
    if(WIN32 AND EMUGBDS_SDL3_STATIC)
        # Remove obsolete runtime copies left by a previous dynamic SDL build.
        add_custom_command(TARGET emugbds POST_BUILD COMMAND ${CMAKE_COMMAND} -E rm -f
            "$<TARGET_FILE_DIR:emugbds>/SDL2.dll" "$<TARGET_FILE_DIR:emugbds>/SDL3.dll")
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
        tests/DsiTests.cpp
        tests/DsTests.cpp
        tests/DsVideoTests.cpp
        tests/FrontendTests.cpp
        tests/GbTests.cpp
        tests/GbCpuTests.cpp
        tests/GbaCpuTests.cpp
        tests/GbaTests.cpp
        tests/GbaVideoTests.cpp
        tests/RuntimeTests.cpp
        host/src/core/HostPerformance.cpp
    )
    target_link_libraries(emugbds_tests PRIVATE emugbds_core)
    add_executable(emugbds_dsi_smoke tests/DsiSmoke.cpp)
    target_link_libraries(emugbds_dsi_smoke PRIVATE emugbds_core)

    add_executable(emugbds_gb_smoke tests/GbSmoke.cpp)
    target_link_libraries(emugbds_gb_smoke PRIVATE emugbds_core)
    foreach(suite arm gb gb-cpu gba-cpu gba gba-video ds dsi ds-video ds-devices runtime frontend)
        add_test(NAME unit_${suite} COMMAND emugbds_tests ${suite})
    endforeach()

    if(SDL3_FOUND)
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
            ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
            ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
            ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp
        )
        target_include_directories(emugbds_ui_tests BEFORE PRIVATE "${EMUGBDS_LOCAL_SDL3_INCLUDE}")
        target_include_directories(emugbds_ui_tests PRIVATE host/src/frontend
            "${EMUGBDS_IMGUI_DIR}" "${EMUGBDS_IMGUI_DIR}/backends")
        target_compile_definitions(emugbds_ui_tests PRIVATE IMGUI_ENABLE_TEST_ENGINE EMUGBDS_UI_TESTS
            EMUGBDS_VERSION="${EMUGBDS_FULL_VERSION}")
        target_link_libraries(emugbds_ui_tests PRIVATE emugbds_core ${EMUGBDS_SDL3_TARGET})
        if(EMUGBDS_VULKAN_INCLUDE)
            target_sources(emugbds_ui_tests PRIVATE ${EMUGBDS_IMGUI_DIR}/backends/imgui_impl_vulkan.cpp)
            target_include_directories(emugbds_ui_tests PRIVATE ${EMUGBDS_VULKAN_INCLUDE})
            target_compile_definitions(emugbds_ui_tests PRIVATE EMUGBDS_HAS_VULKAN=1 IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
        endif()
        if(WIN32)
            target_sources(emugbds_ui_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app.rc") # the start page shows the icon
            target_link_libraries(emugbds_ui_tests PRIVATE dwmapi opengl32 ole32 shell32)
        else()
            target_link_libraries(emugbds_ui_tests PRIVATE OpenGL::GL)
        endif()
    endif()

    set(EMUGBDS_TEST_FIXTURE_DIR "${CMAKE_CURRENT_BINARY_DIR}/test-fixtures")
    add_test(NAME cli_fixture_setup COMMAND emugbds_tests --emit-fixtures "${EMUGBDS_TEST_FIXTURE_DIR}")
    set_tests_properties(cli_fixture_setup PROPERTIES FIXTURES_SETUP EMUGBDS_CLI_FIXTURES)

    if(SDL3_FOUND)
        add_test(NAME ui_workflows COMMAND emugbds_ui_tests "${EMUGBDS_TEST_FIXTURE_DIR}")
        set_tests_properties(ui_workflows PROPERTIES
            FIXTURES_REQUIRED EMUGBDS_CLI_FIXTURES
            SKIP_RETURN_CODE 77) # no OpenGL 3 on this machine
    endif()

    find_package(Python3 COMPONENTS Interpreter)

    # Minutes to an hour, on real windows: not for every ctest run. With this on, `ctest -L long` runs only them.
    option(EMUGBDS_LONG_TESTS "Also add the endurance tests" OFF)
    if(EMUGBDS_LONG_TESTS AND WIN32 AND SDL3_FOUND)
        add_test(NAME long_switching COMMAND emugbds_ui_tests --switch 1000
            "${EMUGBDS_TEST_FIXTURE_DIR}/ui.gba" "${EMUGBDS_TEST_FIXTURE_DIR}/ui.nds")
        set_tests_properties(long_switching PROPERTIES
            FIXTURES_REQUIRED EMUGBDS_CLI_FIXTURES
            SKIP_RETURN_CODE 77 TIMEOUT 1800 LABELS long)
        if(Python3_FOUND)
            add_test(NAME long_endurance COMMAND Python3::Interpreter
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/endurance-test.py" --exe $<TARGET_FILE:emugbds> --minutes 45)
            set_tests_properties(long_endurance PROPERTIES TIMEOUT 3600 LABELS long RUN_SERIAL ON)
        endif()
    endif()

    # What a release zip may contain (docs/RELEASING.md), on made-up packages.
    find_program(EMUGBDS_PWSH pwsh)
    if(WIN32 AND EMUGBDS_PWSH)
        add_test(NAME tool_package COMMAND "${EMUGBDS_PWSH}" -NoProfile -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/PackageTest.ps1")
    endif()

    add_test(NAME cli_version COMMAND emugbds --version)
    set_tests_properties(cli_version PROPERTIES PASS_REGULAR_EXPRESSION "^emuGBDS ${EMUGBDS_FULL_VERSION}")

    add_test(NAME cli_gb_smoke
        COMMAND emugbds --mode gb --gb "${EMUGBDS_TEST_FIXTURE_DIR}/test.gb" --frames 3)
    set_tests_properties(cli_gb_smoke PROPERTIES
        FIXTURES_REQUIRED EMUGBDS_CLI_FIXTURES
        PASS_REGULAR_EXPRESSION "Completed 3 frame\\(s\\) in mode GB\\.")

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
        set(EMUGBDS_PRIVACY_EXE "")
        if(WIN32)
            set(EMUGBDS_PRIVACY_EXE --exe $<TARGET_FILE:emugbds>) # the script reads Windows programs only
        endif()
        add_test(NAME privacy_check COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/privacy-check.py" ${EMUGBDS_PRIVACY_EXE})
    endif()

    add_test(
        NAME cli_ds_slot2_transition
        COMMAND emugbds --mode ds --slot2 "${EMUGBDS_TEST_FIXTURE_DIR}/test.gba" --boot-mode ds-firmware --trace-transition --frames 3)
    set_tests_properties(cli_ds_slot2_transition PROPERTIES
        FIXTURES_REQUIRED EMUGBDS_CLI_FIXTURES
        PASS_REGULAR_EXPRESSION "Completed 3 frame\\(s\\) in mode GBA\\.")
endif()

# Local ZIP only. For a release use tools/build-release.ps1 and docs/RELEASING.md.
install(TARGETS emugbds RUNTIME DESTINATION .)
install(FILES LICENSE THIRD_PARTY_NOTICES.md DESTINATION .)
install(FILES host/third_party/imgui/LICENSE.txt DESTINATION licenses RENAME imgui-LICENSE.txt)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/sdl3/LICENSE.txt")
    install(FILES sdl3/LICENSE.txt DESTINATION licenses RENAME SDL3-LICENSE.txt)
endif()
if(WIN32)
    set(EMUGBDS_PACKAGE_OS "windows")
elseif(APPLE)
    set(EMUGBDS_PACKAGE_OS "macos")
elseif(UNIX)
    set(EMUGBDS_PACKAGE_OS "linux")
else()
    string(TOLOWER "${CMAKE_SYSTEM_NAME}" EMUGBDS_PACKAGE_OS)
endif()
string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" EMUGBDS_PACKAGE_ARCH)
if(EMUGBDS_PACKAGE_ARCH MATCHES "^(x86_64|amd64)$")
    set(EMUGBDS_PACKAGE_ARCH "x64")
elseif(EMUGBDS_PACKAGE_ARCH MATCHES "^(aarch64|arm64)$")
    set(EMUGBDS_PACKAGE_ARCH "arm64")
endif()
set(CPACK_PACKAGE_FILE_NAME "emuGBDS-${EMUGBDS_FULL_VERSION}-${EMUGBDS_PACKAGE_OS}-${EMUGBDS_PACKAGE_ARCH}")
set(CPACK_GENERATOR ZIP)
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY ON)
include(CPack)
