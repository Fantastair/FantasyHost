cmake_minimum_required(VERSION 3.21)
project(FantasyHost VERSION 0.1.0 LANGUAGES CXX)

if(NOT PROJECT_IS_TOP_LEVEL)
    # Qt finalizes the executable in the parent directory and needs to see its dependencies there.
    set(QT_PROMOTE_TO_GLOBAL_TARGETS ON)
endif()
find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets SerialPort Concurrent)
find_package(Threads REQUIRED)
if(PROJECT_IS_TOP_LEVEL AND CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    get_target_property(qt_min_macos Qt6::Core QT_DARWIN_MIN_DEPLOYMENT_TARGET)
    if(qt_min_macos)
        set(CMAKE_OSX_DEPLOYMENT_TARGET "${qt_min_macos}")
    endif()
endif()
qt_standard_project_setup()
option(FANTASYHOST_OPENGL "Build the optional OpenGL canvas viewport" ON)
option(FANTASYHOST_BUILD_APP "Build the standalone FantasyHost application" ${PROJECT_IS_TOP_LEVEL})
if(FANTASYHOST_OPENGL)
    find_package(Qt6OpenGLWidgets 6.5 QUIET)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND TARGET WrapOpenGL::WrapOpenGL)
    # Older QtGui packages request AGL even for a software-only viewport.
    # The framework may exist on the host but be absent from the selected SDK.
    get_target_property(qt_gl_libs WrapOpenGL::WrapOpenGL INTERFACE_LINK_LIBRARIES)
    if(qt_gl_libs MATCHES "AGL")
        include(CheckLinkerFlag)
        check_linker_flag(CXX "SHELL:-framework AGL" FANTASYHOST_HAS_AGL)
        if(NOT FANTASYHOST_HAS_AGL)
            list(FILTER qt_gl_libs EXCLUDE REGEX "(^|/| )AGL(\\.framework(/AGL)?)?$")
            set_property(TARGET WrapOpenGL::WrapOpenGL PROPERTY INTERFACE_LINK_LIBRARIES "${qt_gl_libs}")
        endif()
    endif()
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
    src/scope.cpp src/scope.h src/sampledecoder.h
    src/spectrum.cpp src/spectrum.h
    src/waveform.cpp src/waveform.h
    src/webapi.cpp src/webapi.h
    src/webapicodec.cpp src/webapicodec.h
    src/webapisettings.cpp
    src/theme.cpp src/theme.h
    src/canvas.cpp src/canvas.h
    src/window.cpp src/window.h src/inspectorfield.h
)
add_library(FantasyHost::Host ALIAS FantasyHostCore)
target_compile_features(FantasyHostCore PUBLIC cxx_std_17)
target_compile_definitions(FantasyHostCore PRIVATE QT_NO_KEYWORDS)
target_include_directories(FantasyHostCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(FantasyHostCore SYSTEM PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cpp-httplib")
target_link_libraries(FantasyHostCore PUBLIC Qt6::Widgets PRIVATE Qt6::SerialPort Qt6::Concurrent Threads::Threads)
if(WIN32)
    target_sources(FantasyHostCore PRIVATE src/windowstitlebar.cpp src/windowstitlebar.h)
    target_link_libraries(FantasyHostCore PRIVATE comctl32 dwmapi gdi32 ole32 runtimeobject shell32 uuid ws2_32)
endif()
if(FANTASYHOST_OPENGL AND TARGET Qt6::OpenGLWidgets)
    target_link_libraries(FantasyHostCore PRIVATE Qt6::OpenGLWidgets)
    target_compile_definitions(FantasyHostCore PUBLIC FANTASYHOST_OPENGL)
endif()
if(MSVC)
    target_compile_options(FantasyHostCore PUBLIC /utf-8)
endif()

if(PROJECT_IS_TOP_LEVEL)
    option(BUILD_TESTING "Build FantasyHost regression tests" OFF)
    if(BUILD_TESTING)
        enable_testing()
        add_executable(FantasyHostTests tests/regression.cpp)
        target_link_libraries(FantasyHostTests PRIVATE FantasyHost::Host)
        add_test(NAME FantasyHostRegression COMMAND FantasyHostTests)
        add_executable(FantasyHostCanvasTests tests/canvas.cpp)
        target_link_libraries(FantasyHostCanvasTests PRIVATE FantasyHost::Host)
        add_test(NAME FantasyHostCanvas COMMAND FantasyHostCanvasTests)
        find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
        add_executable(FantasyHostWindowTests tests/window.cpp)
        target_link_libraries(FantasyHostWindowTests PRIVATE FantasyHost::Host Qt6::Test)
        add_test(NAME FantasyHostWindow COMMAND FantasyHostWindowTests)
        set(host_tests FantasyHostRegression FantasyHostCanvas FantasyHostWindow)
        set_tests_properties(${host_tests} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
        if(WIN32 AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.22)
            # CTest may run outside the shell used to configure the Qt kit.
            if(MINGW)
                get_filename_component(mingw_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
                set_property(TEST ${host_tests} APPEND PROPERTY ENVIRONMENT_MODIFICATION
                    "PATH=path_list_prepend:${mingw_bin}")
            endif()
            set_property(TEST ${host_tests} APPEND PROPERTY ENVIRONMENT_MODIFICATION
                "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        endif()
    endif()
endif()

# Keep branding on the executable so applications sharing the core can use different icons.
function(fantasyhost_set_icon target icon_base)
    get_filename_component(base "${icon_base}" ABSOLUTE)
    get_filename_component(dir "${base}" DIRECTORY)
    qt_add_resources(${target} "${target}_icon" PREFIX "/icons" BASE "${dir}" FILES "${base}.png")
    if(WIN32)
        set(rc "${CMAKE_CURRENT_BINARY_DIR}/${target}_icon.rc")
        file(CONFIGURE OUTPUT "${rc}" CONTENT "1 ICON \"${base}.ico\"\n")
        set_source_files_properties("${rc}" PROPERTIES OBJECT_DEPENDS "${base}.ico")
        target_sources(${target} PRIVATE "${rc}")
    elseif(APPLE)
        get_filename_component(name "${base}.icns" NAME)
        set_source_files_properties("${base}.icns" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
        target_sources(${target} PRIVATE "${base}.icns")
        set_target_properties(${target} PROPERTIES MACOSX_BUNDLE_ICON_FILE "${name}")
    endif()
endfunction()

if(NOT FANTASYHOST_BUILD_APP)
    return()
endif()

qt_add_executable(FantasyHost WIN32 MACOSX_BUNDLE src/main.cpp)
target_link_libraries(FantasyHost PRIVATE FantasyHost::Host)
fantasyhost_set_icon(FantasyHost icons/FantasyHost)
if(PROJECT_IS_TOP_LEVEL AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    # Prefer compact code for controls and the HTTP server. Keep rendering, DSP and codecs speed-optimized.
    set_property(SOURCE src/window.cpp src/theme.cpp src/openmvsettings.cpp src/webapisettings.cpp src/webapi.cpp
        APPEND PROPERTY COMPILE_OPTIONS "$<$<CONFIG:Release>:/Os>")
elseif(PROJECT_IS_TOP_LEVEL AND MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # Discard unused sections and strip symbols before signing the executable.
    target_compile_options(FantasyHostCore PRIVATE
        "$<$<CONFIG:Release,MinSizeRel>:-ffunction-sections;-fdata-sections>")
    target_link_options(FantasyHost PRIVATE "$<$<CONFIG:Release,MinSizeRel>:-s;LINKER:--gc-sections>")
endif()
if(APPLE)
    set_target_properties(FantasyHost PROPERTIES
        MACOSX_BUNDLE_GUI_IDENTIFIER io.github.fantastair.FantasyHost
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    )
endif()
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
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    install(FILES icons/FantasyHost.png DESTINATION share/icons/hicolor/512x512/apps)
    install(FILES icons/FantasyHost.desktop DESTINATION share/applications)
endif()
if(APPLE)
    set(license_destination "FantasyHost.app/Contents/Resources/licenses")
else()
    set(license_destination "bin/licenses")
endif()
install(FILES third_party/cpp-httplib/LICENSE DESTINATION "${license_destination}" RENAME cpp-httplib.txt)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND Qt6_VERSION VERSION_LESS 6.8 AND TARGET Qt6::macdeployqt)
    # Qt 6.5–6.7 can't forward signing options through qt_generate_deploy_app_script.
    install(CODE [[
        execute_process(COMMAND "$<TARGET_FILE:Qt6::macdeployqt>" FantasyHost.app
            -appstore-compliant -always-overwrite -codesign=-
            WORKING_DIRECTORY "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}"
            COMMAND_ERROR_IS_FATAL ANY)
    ]])
    return()
endif()
if(WIN32 AND Qt6_VERSION VERSION_GREATER_EQUAL 6.8)
    set(deploy_options DEPLOY_TOOL_OPTIONS
        --no-system-d3d-compiler --no-system-dxc-compiler --no-opengl-sw
        --skip-plugin-types generic,networkinformation,tls
        --include-plugins qjpeg
    )
    if(PROJECT_IS_TOP_LEVEL AND MSVC)
        # Ship the runtime DLLs beside the app. Leave deployment to Qt if CMake
        # cannot find the redistributable for the selected toolset.
        include(InstallRequiredSystemLibraries)
        if(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS AND NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP)
            list(PREPEND deploy_options NO_COMPILER_RUNTIME)
        endif()
    endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND Qt6_VERSION VERSION_GREATER_EQUAL 6.8)
    set(deploy_options DEPLOY_TOOL_OPTIONS -codesign=-)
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
