cmake_minimum_required(VERSION 3.20)

# Use the name of the current source directory as the project/target name
get_filename_component(APP_NAME ${CMAKE_CURRENT_SOURCE_DIR} NAME)

project(${APP_NAME})

# ---------------------------------------------------------------------------
# Executable (plain C++ + WRL, no C++/CX)
# ---------------------------------------------------------------------------

# Collect all .cpp files in src/ automatically
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "src/*.cpp")

# WIN32: Windows subsystem (otherwise CMake appends /subsystem:console).
add_executable(${APP_NAME} WIN32 ${SOURCES})

target_compile_definitions(${APP_NAME} PRIVATE
    _WIN32_WINNT=0x0603
    WINAPI_FAMILY=WINAPI_FAMILY_PHONE_APP
    UNICODE
    _UNICODE
    # DirectXMath's ARM NEON path relies on MSVC-only types (__n128): use the portable path.
    _XM_NO_INTRINSICS_
    # No C++ exceptions with clang on ARM32 Windows; errors are fail-fast (see DirectXHelper.h).
    _HAS_EXCEPTIONS=0
    # Do not define _DEBUG: the debug STL needs msvcr110d.dll, which is not on the phone.
)

target_include_directories(${APP_NAME} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "C:/Program Files (x86)/Windows Phone Kits/8.1/Include"
    "C:/Program Files (x86)/Windows Phone Kits/8.1/Include/abi"
    "C:/Program Files (x86)/Windows Phone Kits/8.1/Include/mincore"
    "C:/Program Files (x86)/Windows Phone Kits/8.1/Include/minwin"
    "C:/Program Files (x86)/Microsoft Visual Studio 11.0/VC/WPSDK/include"
)

target_compile_options(${APP_NAME} PRIVATE
    /clang:-fno-sized-deallocation
    /EHs-c-
    # The Visual Studio 2012 CRT has no support for C++11 thread-safe static initialization (_Init_thread_*).
    /Zc:threadSafeInit-
    "SHELL:/external:I \"C:/Program Files (x86)/Windows Phone Kits/8.1/Include\""
    "SHELL:/external:I \"C:/Program Files (x86)/Windows Phone Kits/8.1/Include/abi\""
    "SHELL:/external:I \"C:/Program Files (x86)/Windows Phone Kits/8.1/Include/mincore\""
    "SHELL:/external:I \"C:/Program Files (x86)/Windows Phone Kits/8.1/Include/minwin\""
    "SHELL:/external:I \"C:/Program Files (x86)/Microsoft Visual Studio 11.0/VC/WPSDK/include\""
    /external:W0
)

set(CMAKE_C_STANDARD_LIBRARIES "" CACHE STRING "" FORCE)
set(CMAKE_CXX_STANDARD_LIBRARIES "" CACHE STRING "" FORCE)

target_link_directories(${APP_NAME} PRIVATE
    "C:/Program Files (x86)/Windows Phone Kits/8.1/lib/ARM"
    "C:/Program Files (x86)/Windows Phone Kits/8.1/lib/winv6.3/um/arm"
    "C:/Program Files (x86)/Microsoft Visual Studio 11.0/VC/WPSDK/lib/arm"
)

# A Windows Phone 8.1 application executable runs in an AppContainer.
# main() is used as entry point (like the C++/CX template), with the Windows subsystem.
target_link_options(${APP_NAME} PRIVATE
    /APPCONTAINER
    /ENTRY:mainCRTStartup
    # Requested by "#pragma comment(lib)" in the SDK headers; COM is provided by mincore.lib on the phone.
    /NODEFAULTLIB:ole32.lib
)

target_link_libraries(${APP_NAME} PRIVATE
    mincore.lib
    runtimeobject.lib
    d3d11.lib
    dxgi.lib
    d2d1.lib
    dwrite.lib
    windowscodecs.lib
    xaudio2.lib
    uuid.lib
)

# ---------------------------------------------------------------------------
# Package: build/<APP_NAME>_1.0.0.0_ARM.appx (unsigned, like a Visual Studio Debug package)
# ---------------------------------------------------------------------------

find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(APPX_FILE "${CMAKE_CURRENT_BINARY_DIR}/${APP_NAME}_1.0.0.0_ARM.appx")
set(APPX_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/package/AppxManifest.xml")
file(GLOB APPX_ASSETS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/package/Assets/*")

set(APPX_PAYLOAD "${APP_NAME}.exe=$<TARGET_FILE:${APP_NAME}>")
foreach(ASSET ${APPX_ASSETS})
    get_filename_component(ASSET_FILE "${ASSET}" NAME)
    list(APPEND APPX_PAYLOAD "Assets/${ASSET_FILE}=${ASSET}")
endforeach()

add_custom_command(OUTPUT "${APPX_FILE}"
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/makeappx.py"
        --manifest "${APPX_MANIFEST}" --out "${APPX_FILE}" ${APPX_PAYLOAD}
    # Validate the package with the Windows APPX API (ZIP layout, blockmap hashes, manifest schema).
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/checkappx.py" "${APPX_FILE}"
    DEPENDS ${APP_NAME} "${APPX_MANIFEST}" ${APPX_ASSETS} "${CMAKE_CURRENT_SOURCE_DIR}/tools/makeappx.py"
    COMMENT "Packaging ${APP_NAME}_1.0.0.0_ARM.appx"
    VERBATIM)
add_custom_target(appx ALL DEPENDS "${APPX_FILE}")
