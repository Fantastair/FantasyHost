cmake_minimum_required(VERSION 3.21)
project(FantasyHost VERSION 0.1.0 LANGUAGES CXX)

if(NOT PROJECT_IS_TOP_LEVEL)
    # Qt finalizes the executable in the parent directory and needs to see its dependencies there.
    set(QT_PROMOTE_TO_GLOBAL_TARGETS ON)
endif()
find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets SerialPort Concurrent)
qt_standard_project_setup()
option(FANTASYHOST_OPENGL "Build the optional OpenGL canvas viewport" ON)
option(FANTASYHOST_BUILD_APP "Build the standalone FantasyHost application" ${PROJECT_IS_TOP_LEVEL})
if(FANTASYHOST_OPENGL)
    find_package(Qt6OpenGLWidgets 6.5 QUIET)
endif()

add_library(FantasyHostCore STATIC
    src/graph.cpp src/graph.h
    src/modules.cpp src/modules.h
    src/colorpicker.cpp src/colorpicker.h
    src/screencolorpicker.cpp src/screencolorpicker.h
    src/openmv.cpp src/openmv.h
    src/openmvsettings.cpp
    src/imageviewer.cpp src/imageviewer.h
    src/filemodule.cpp src/filemodule.h
    src/filter.cpp src/filter.h
    src/textdisplay.cpp src/textdisplay.h
    src/runner.cpp src/runner.h
    src/scope.cpp src/scope.h
    src/spectrum.cpp src/spectrum.h
    src/waveform.cpp src/waveform.h
    src/theme.cpp src/theme.h
    src/canvas.cpp src/canvas.h
    src/window.cpp src/window.h
)
add_library(FantasyHost::Host ALIAS FantasyHostCore)
target_compile_features(FantasyHostCore PUBLIC cxx_std_17)
target_compile_definitions(FantasyHostCore PRIVATE QT_NO_KEYWORDS)
target_include_directories(FantasyHostCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(FantasyHostCore PUBLIC Qt6::Widgets PRIVATE Qt6::SerialPort Qt6::Concurrent)
if(WIN32)
    target_sources(FantasyHostCore PRIVATE src/windowstitlebar.cpp src/windowstitlebar.h)
    target_link_libraries(FantasyHostCore PRIVATE comctl32 dwmapi gdi32 ole32 runtimeobject shell32 uuid)
endif()
if(FANTASYHOST_OPENGL AND TARGET Qt6::OpenGLWidgets)
    target_link_libraries(FantasyHostCore PRIVATE Qt6::OpenGLWidgets)
    target_compile_definitions(FantasyHostCore PUBLIC FANTASYHOST_OPENGL)
endif()
if(MSVC)
    target_compile_options(FantasyHostCore PUBLIC /utf-8)
endif()

if(NOT FANTASYHOST_BUILD_APP)
    return()
endif()

qt_add_executable(FantasyHost WIN32 MACOSX_BUNDLE src/main.cpp)
target_link_libraries(FantasyHost PRIVATE FantasyHost::Host)
if(WIN32)
    enable_language(RC)
    set(FANTASYHOST_MANIFEST_PATH "${CMAKE_CURRENT_SOURCE_DIR}/src/fantasyhost.manifest")
    if(MSVC)
        # The MSVC linker embeds its own application manifest.
        set(FANTASYHOST_RC_MANIFEST "")
    else()
        set(FANTASYHOST_RC_MANIFEST "1 RT_MANIFEST \"${FANTASYHOST_MANIFEST_PATH}\"")
    endif()
    configure_file(src/fantasyhost.rc.in "${CMAKE_CURRENT_BINARY_DIR}/fantasyhost.rc" @ONLY)
    target_sources(FantasyHost PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/fantasyhost.rc")
endif()

install(TARGETS FantasyHost BUNDLE DESTINATION . RUNTIME DESTINATION bin)
if(WIN32 AND Qt6_VERSION VERSION_GREATER_EQUAL 6.8)
    set(deploy_options DEPLOY_TOOL_OPTIONS
        --no-system-d3d-compiler --no-system-dxc-compiler --no-opengl-sw
        --skip-plugin-types generic,networkinformation,tls
        --include-plugins qjpeg
    )
endif()
qt_generate_deploy_app_script(
    TARGET FantasyHost
    OUTPUT_SCRIPT deploy_script
    NO_UNSUPPORTED_PLATFORM_ERROR
    NO_TRANSLATIONS
    ${deploy_options}
)
install(SCRIPT ${deploy_script})

if(WIN32)
    set(FANTASYHOST_SIGNING_CERT_SHA1 "" CACHE STRING "Thumbprint of the release code-signing certificate in the current user's certificate store")
    if(FANTASYHOST_SIGNING_CERT_SHA1)
        find_program(FANTASYHOST_SIGNTOOL NAMES signtool REQUIRED)
        set(FANTASYHOST_SIGNING_TIMESTAMP_URL "http://timestamp.digicert.com" CACHE STRING "RFC 3161 timestamp server")
        add_custom_command(TARGET FantasyHost POST_BUILD
            COMMAND "${FANTASYHOST_SIGNTOOL}" sign /sha1 "${FANTASYHOST_SIGNING_CERT_SHA1}"
                    /fd SHA256 /tr "${FANTASYHOST_SIGNING_TIMESTAMP_URL}" /td SHA256
                    "$<TARGET_FILE:FantasyHost>"
            COMMAND "${FANTASYHOST_SIGNTOOL}" verify /pa /tw "$<TARGET_FILE:FantasyHost>"
            COMMENT "Signing FantasyHost.exe"
            VERBATIM
        )
    endif()
endif()
