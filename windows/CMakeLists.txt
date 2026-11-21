#===============================================================================
# MPC Virtual Display for Windows: the tray app (MpcVirtualDisplay.exe).
#
#   cmake -S windows -B windows/build/app -A x64 -DREMOTE_SCREEN_SDK_DIR=<unzipped SDK>
#   cmake --build windows/build/app --config Release
#
# The driver is a WDK project (driver/MpcVirtualDisplay.vcxproj); build.ps1
# builds both and packages them.
#===============================================================================

cmake_minimum_required ( VERSION 3.20 )
project ( MpcVirtualDisplay VERSION 0.1.0 LANGUAGES CXX RC )

if ( NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 )
    message ( FATAL_ERROR "MPC Virtual Display for Windows builds for 64-bit Windows only." )
endif ()

set ( REMOTE_SCREEN_SDK_DIR "" CACHE PATH "An unzipped Remote Screen SDK release" )
set ( SDK_LIB "${REMOTE_SCREEN_SDK_DIR}/lib/windows-x64" )
if ( NOT EXISTS "${REMOTE_SCREEN_SDK_DIR}/include/inmusic/remote_screen.h" )
    message ( FATAL_ERROR "Set REMOTE_SCREEN_SDK_DIR to an unzipped Remote Screen SDK release." )
endif ()
if ( NOT EXISTS "${SDK_LIB}/inmusic_remote_screen.lib" )
    message ( FATAL_ERROR "${REMOTE_SCREEN_SDK_DIR} has no Windows libraries (lib/windows-x64). "
                          "A '-macos-only' SDK cannot build the Windows app." )
endif ()

# Four-part file version for the .exe (the fourth part is the CI build number).
set ( MPCVD_BUILD_NUMBER "0" CACHE STRING "Build number, the fourth part of the file version" )

add_library ( inmusic_remote_screen SHARED IMPORTED )
set_target_properties ( inmusic_remote_screen PROPERTIES
                        IMPORTED_IMPLIB "${SDK_LIB}/inmusic_remote_screen.lib"
                        IMPORTED_LOCATION "${SDK_LIB}/inmusic_remote_screen.dll"
                        INTERFACE_INCLUDE_DIRECTORIES "${REMOTE_SCREEN_SDK_DIR}/include" )

add_executable ( MpcVirtualDisplay WIN32
                 app/main.cpp
                 app/ScreenLink.cpp
                 app/Capture.cpp
                 app/DisplayDriver.cpp
                 app/TouchInjector.cpp
                 app/MpcVirtualDisplay.rc
                 app/MpcVirtualDisplay.manifest )

target_compile_features ( MpcVirtualDisplay PRIVATE cxx_std_17 )
target_compile_definitions ( MpcVirtualDisplay PRIVATE
                             UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
                             _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000006 ) # Windows 10 1809
set_source_files_properties ( app/MpcVirtualDisplay.rc PROPERTIES COMPILE_DEFINITIONS
    "MPCVD_VERSION_RC=${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH},${MPCVD_BUILD_NUMBER};MPCVD_VERSION_STR=\"${PROJECT_VERSION}.${MPCVD_BUILD_NUMBER}\"" )

if ( MSVC )
    target_compile_options ( MpcVirtualDisplay PRIVATE /W4 /permissive- /utf-8 )
    # Static CRT: no Visual C++ redistributable needed (the SDK DLL is static too).
    set_target_properties ( MpcVirtualDisplay PROPERTIES
                            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>" )
endif ()

target_link_libraries ( MpcVirtualDisplay PRIVATE
                        inmusic_remote_screen
                        d3d11 dxgi setupapi cfgmgr32 newdev shell32 user32 gdi32 )

# The SDK DLLs go next to the exe.
add_custom_command ( TARGET MpcVirtualDisplay POST_BUILD
                     COMMAND ${CMAKE_COMMAND} -E copy_if_different
                             "${SDK_LIB}/inmusic_remote_screen.dll"
                             "${SDK_LIB}/libusb-1.0.dll"
                             "$<TARGET_FILE_DIR:MpcVirtualDisplay>" )
