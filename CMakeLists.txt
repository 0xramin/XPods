cmake_minimum_required(VERSION 3.20)

set(XPODS_VERSION_OVERRIDE "" CACHE STRING "Override project version (X.Y.Z)")
if(XPODS_VERSION_OVERRIDE)
    set(_XPODS_PROJECT_VERSION "${XPODS_VERSION_OVERRIDE}")
else()
    set(_XPODS_PROJECT_VERSION "1.0.0")
endif()

project(xpods
    VERSION ${_XPODS_PROJECT_VERSION}
    DESCRIPTION "Native C99 AirPods app for Windows with yappologistic/CUI"
    LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
    message(FATAL_ERROR "XPods currently targets Windows x64.")
endif()

# ---- yappologistic/CUI (master branch HEAD, English-only, no platform app layer) ----
set(CUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CUI_TEXT_SHAPING OFF CACHE BOOL "" FORCE)
set(CUI_WITH_APP OFF CACHE BOOL "" FORCE)
set(CUI_DEFAULT_FONTS ON CACHE BOOL "" FORCE)
set(CUI_STB_IMAGE ON CACHE BOOL "" FORCE)
set(CUI_D3D12 OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/cui)

# ---- yyjson (MIT, tiny C JSON parser/writer) ----
add_library(yyjson STATIC third_party/yyjson/src/yyjson.c)
target_include_directories(yyjson PUBLIC third_party/yyjson/src)
if(MSVC)
    target_compile_options(yyjson PRIVATE /W3 /O2 /Gy /Gw)
endif()

# ---- xpods_native.dll (existing C++20 WinRT/WASAPI/BLE helper + static liblc3 v1.1.3) ----
file(GLOB _WIN_SDK_CPPWINRT_DIRS "C:/Program Files (x86)/Windows Kits/10/Include/*/cppwinrt")
if(NOT _WIN_SDK_CPPWINRT_DIRS)
    message(FATAL_ERROR "Could not locate Windows SDK cppwinrt include directory.")
endif()
list(SORT _WIN_SDK_CPPWINRT_DIRS ORDER DESCENDING)
list(GET _WIN_SDK_CPPWINRT_DIRS 0 XPODS_CPPWINRT_INCLUDE)
message(STATUS "Using Windows SDK C++/WinRT headers: ${XPODS_CPPWINRT_INCLUDE}")

set(LC3_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/liblc3")
set(LC3_NO_EXPORT_H "${CMAKE_CURRENT_BINARY_DIR}/generated/lc3_no_export.h")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(WRITE "${LC3_NO_EXPORT_H}"
    "#include <lc3_private.h>\n"
    "#undef LC3_EXPORT\n"
    "#define LC3_EXPORT\n")

set(LC3_SOURCES
    "${LC3_DIR}/src/attdet.c"
    "${LC3_DIR}/src/bits.c"
    "${LC3_DIR}/src/bwdet.c"
    "${LC3_DIR}/src/energy.c"
    "${LC3_DIR}/src/lc3.c"
    "${LC3_DIR}/src/ltpf.c"
    "${LC3_DIR}/src/mdct.c"
    "${LC3_DIR}/src/plc.c"
    "${LC3_DIR}/src/sns.c"
    "${LC3_DIR}/src/spec.c"
    "${LC3_DIR}/src/tables.c"
    "${LC3_DIR}/src/tns.c")

add_library(xpods_lc3 STATIC ${LC3_SOURCES})
target_include_directories(xpods_lc3 PUBLIC "${LC3_DIR}/include")
if(MSVC)
    target_compile_options(xpods_lc3 PRIVATE /W3 /wd4244 /wd4305 /fp:fast /O2 /Gy /Gw "/FI${LC3_NO_EXPORT_H}")
    set_target_properties(xpods_lc3 PROPERTIES C_STANDARD 11)
endif()

add_library(xpods_native SHARED
    native/helper/xpods_native.cpp
    native/helper/mixer.cpp
    native/helper/jitter.cpp
    native/helper/lc3.cpp
    native/helper/xpods_native.def)
target_include_directories(xpods_native PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/native/helper"
    PRIVATE
    "${XPODS_CPPWINRT_INCLUDE}"
    "${LC3_DIR}/include")
if(MSVC)
    target_compile_options(xpods_native PRIVATE
        /permissive- /W4 /O2 /EHsc /Gy /Gw /DNOMINMAX /DWINRT_NO_SOURCE_LOCATION /utf-8)
    target_link_options(xpods_native PRIVATE /OPT:REF /OPT:ICF)
endif()
target_link_libraries(xpods_native PRIVATE
    xpods_lc3
    runtimeobject
    ole32
    oleaut32
    cfgmgr32
    avrt)

# ---- Common C99 helpers ----
add_library(xpods_common STATIC
    src/common/log.c)
target_include_directories(xpods_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(MSVC)
    target_compile_options(xpods_common PRIVATE /W4 /utf-8 /Gy /Gw)
endif()
target_compile_definitions(xpods_common PUBLIC
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
    XPODS_VERSION=\"${PROJECT_VERSION}\")

# ---- Core service library (for both xpods-svc.exe and unit tests) ----
set(XPODS_SVC_SOURCES
    src/service/bt_registry.c
    src/service/session_launcher.c
    src/service/pipes.c
    src/service/updater.c
    src/service/rfcomm.c
    src/service/hfp_ag.c
    src/service/hci_proxy.c
    src/service/hci_avdtp.c
    src/service/hci_voice.c
    src/service/winusb_io.c
    src/service/usbip.c
    src/service/radio_driver.c
    src/service/radio_link.c
    src/service/mic_device.c
    src/service/engine.c)

# Only register targets whose sources exist yet (allows incremental milestone builds)
set(_EXISTING_SVC_SOURCES)
foreach(_src IN LISTS XPODS_SVC_SOURCES)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_src}")
        list(APPEND _EXISTING_SVC_SOURCES "${_src}")
    endif()
endforeach()

if(_EXISTING_SVC_SOURCES)
    add_library(xpods_svc_core STATIC ${_EXISTING_SVC_SOURCES})
    target_include_directories(xpods_svc_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    if(MSVC)
        target_compile_options(xpods_svc_core PRIVATE /W4 /utf-8 /Gy /Gw)
    endif()
    target_link_libraries(xpods_svc_core PUBLIC
        xpods_common
        xpods_native
        yyjson
        advapi32
        setupapi
        cfgmgr32
        newdev
        winusb
        ws2_32
        wtsapi32
        userenv
        winhttp
        bcrypt
        wintrust
        crypt32
        iphlpapi
        shlwapi
        version)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/service/main.c" AND TARGET xpods_svc_core)
    add_executable(xpods-svc src/service/main.c)
    if(MSVC)
        target_compile_options(xpods-svc PRIVATE /W4 /utf-8 /Gy /Gw)
        target_link_options(xpods-svc PRIVATE /OPT:REF /OPT:ICF)
    endif()
    target_link_libraries(xpods-svc PRIVATE xpods_svc_core)
endif()

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_service.c")
    add_executable(xpods_tests tests/test_service.c)
    if(MSVC)
        target_compile_options(xpods_tests PRIVATE /W4 /utf-8)
    endif()
    target_link_libraries(xpods_tests PRIVATE xpods_common xpods_native cui::cui)
    if(TARGET xpods_svc_core)
        target_link_libraries(xpods_tests PRIVATE xpods_svc_core)
    endif()
endif()

# ---- Core + Nearby C99 library (Phase 2) ----
set(XPODS_CORE_SOURCES
    src/core/models.c
    src/core/device_state.c
    src/core/aap.c
    src/core/native_win.c
    src/core/startup.c
    src/core/handsfree.c
    src/core/service_pipes.c
    src/core/service_status.c
    src/core/settings.c
    src/core/bt_link.c
    src/core/aap_session.c
    src/core/conn_mgr.c
    src/core/output_watcher.c
    src/nearby/proximity.c
    src/nearby/nearby_service.c)

add_library(xpods_core STATIC ${XPODS_CORE_SOURCES})
target_include_directories(xpods_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(MSVC)
    target_compile_options(xpods_core PRIVATE /W4 /utf-8 /Gy /Gw)
endif()
target_link_libraries(xpods_core PUBLIC
    xpods_common
    xpods_native
    yyjson
    advapi32
    bthprops
    cfgmgr32
    ole32
    avrt
    bcrypt
    crypt32
    shlwapi
    shell32)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_core.c")
    add_executable(xpods_core_tests tests/test_core.c)
    if(MSVC)
        target_compile_options(xpods_core_tests PRIVATE /W4 /utf-8)
    endif()
    target_link_libraries(xpods_core_tests PRIVATE xpods_core xpods_common xpods_native)
endif()

# ---- Audio C99 library (Phase 3) ----
set(XPODS_AUDIO_SOURCES
    src/audio/dsp/biquad.c
    src/audio/dsp/frame_fifo.c
    src/audio/dsp/fft.c
    src/audio/dsp/resampler.c
    src/audio/dsp/stft.c
    src/audio/native_audio_dlls.c
    src/audio/enhance/enhance.c
    src/audio/modes/modes.c
    src/audio/mic_catalog.c
    src/audio/voice_codec.c
    src/audio/virtual_mic.c
    src/audio/mic_pipeline.c
    src/audio/ear_pause.c
    src/audio/conv_ducker.c
    src/audio/keep_alive.c
    src/audio/mixer.c)

add_library(xpods_audio STATIC ${XPODS_AUDIO_SOURCES})
target_include_directories(xpods_audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(MSVC)
    target_compile_options(xpods_audio PRIVATE /W4 /utf-8 /Gy /Gw)
endif()
target_link_libraries(xpods_audio PUBLIC
    xpods_core
    xpods_common
    xpods_native
    ole32
    winmm
    avrt)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_audio.c")
    add_executable(xpods_audio_tests tests/test_audio.c)
    if(MSVC)
        target_compile_options(xpods_audio_tests PRIVATE /W4 /utf-8)
    endif()
    target_link_libraries(xpods_audio_tests PRIVATE xpods_audio xpods_core xpods_common xpods_native)
endif()

# ---- UI C99 library + Windows GUI app (Phase 4) ----
set(XPODS_UI_SOURCES
    src/ui/theme.c
    src/ui/art.c
    src/ui/tray_icon.c
    src/ui/sounds.c
    src/ui/hotkeys.c
    src/ui/win32_surface.c
    src/ui/widgets.c
    src/ui/pages_home.c
    src/ui/pages_sub.c
    src/ui/pages_popup_osd.c
    src/ui/tray_app.c)

add_library(xpods_ui STATIC ${XPODS_UI_SOURCES})
target_include_directories(xpods_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(MSVC)
    target_compile_options(xpods_ui PRIVATE /W4 /utf-8 /Gy /Gw)
endif()
target_link_libraries(xpods_ui PUBLIC
    cui::cui
    xpods_audio
    xpods_core
    xpods_common
    xpods_native
    dwmapi
    shcore
    uxtheme
    shell32
    gdi32
    user32
    ole32)

add_executable(xpods WIN32
    src/app/main.c
    src/app/xpods.rc)
target_compile_definitions(xpods PRIVATE
    XPODS_VER_MAJOR=${PROJECT_VERSION_MAJOR}
    XPODS_VER_MINOR=${PROJECT_VERSION_MINOR}
    XPODS_VER_PATCH=${PROJECT_VERSION_PATCH}
    XPODS_VER_STR="${PROJECT_VERSION}.0")
if(MSVC)
    target_compile_options(xpods PRIVATE /W4 /utf-8 /Gy /Gw)
    target_link_options(xpods PRIVATE /OPT:REF /OPT:ICF /MANIFEST:NO)
endif()
target_link_libraries(xpods PRIVATE xpods_ui)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ui.c")
    add_executable(xpods_ui_tests tests/test_ui.c)
    if(MSVC)
        target_compile_options(xpods_ui_tests PRIVATE /W4 /utf-8)
    endif()
    target_link_libraries(xpods_ui_tests PRIVATE xpods_ui psapi)
endif()
