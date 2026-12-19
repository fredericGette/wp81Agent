cmake_minimum_required(VERSION 3.20)

# wp81Agent: fleet agent service of the Lumia 520 phones (runs as LocalSystem).
set(APP_NAME wp81Agent)
project(${APP_NAME})

file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "src/*.cpp" "src/*.c")

add_executable(${APP_NAME} ${SOURCES})

target_compile_definitions(${APP_NAME} PRIVATE
    _WIN32_WINNT=0x0603
    # Phone partition: the service, registry, pipe security and shutdown APIs it hides are declared in src/Win32Phone.h.
    # Every one of them is exported by mincore.lib (checked with llvm-nm).
    WINAPI_FAMILY=WINAPI_FAMILY_PHONE_APP
    UNICODE
    _UNICODE
)

target_include_directories(${APP_NAME} PRIVATE
    "C:/Program Files (x86)/Windows Phone Kits/8.1/Include"
    "C:/Program Files (x86)/Windows Phone Kits/8.1/Include/abi"
    "C:/Program Files (x86)/Windows Phone Kits/8.1/Include/mincore"
    "C:/Program Files (x86)/Windows Phone Kits/8.1/Include/minwin"
    "C:/Program Files (x86)/Microsoft Visual Studio 11.0/VC/WPSDK/include"
)

target_compile_options(${APP_NAME} PRIVATE
    /clang:-fno-sized-deallocation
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

target_link_libraries(${APP_NAME} PRIVATE
    mincore.lib
    runtimeobject.lib
    ws2_32.lib
)

target_link_options(${APP_NAME} PRIVATE
    /NODEFAULTLIB:ole32.lib
    /NODEFAULTLIB:advapi32.lib
    /NODEFAULTLIB:kernel32.lib
    /NODEFAULTLIB:user32.lib
)
