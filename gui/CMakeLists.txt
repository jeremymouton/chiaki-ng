
set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

if(APPLE)
	enable_language(OBJCXX)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Concurrent Svg Qml Quick Widgets)
if(Qt6_VERSION VERSION_GREATER_EQUAL "6.10.0")
	find_package(Qt6 REQUIRED COMPONENTS GuiPrivate)
endif()

find_package(Qt6 COMPONENTS WebEngineQuick)
find_package(Qt6 COMPONENTS DBus)

if(WIN32)
	add_definitions(-DWIN32_LEAN_AND_MEAN -DNOMINMAX)
endif()

set(SOURCE_FILES
	include/exception.h
	src/main.cpp
	include/discoverymanager.h
	src/discoverymanager.cpp
	include/streamsession.h
	src/streamsession.cpp
	include/sessionlog.h
	src/sessionlog.cpp
	include/settings.h
	src/settings.cpp
	include/host.h
	src/host.cpp
	res/resources.qrc
	include/controllermanager.h
	src/controllermanager.cpp
	include/psnaccountid.h
	src/psnaccountid.cpp
	include/psntoken.h
	src/psntoken.cpp
	include/jsonrequester.h
	src/jsonrequester.cpp
	src/qml/qml.qrc
	include/qmlmainwindow.h
	src/qmlmainwindow.cpp
	include/qmlbackend.h
	src/qmlbackend.cpp
	include/qmlcontroller.h
	src/qmlcontroller.cpp
	include/qmlsettings.h
	src/qmlsettings.cpp
	include/qmlsvgprovider.h
	src/qmlsvgprovider.cpp
	include/systemdinhibit.h
	src/systemdinhibit.cpp
	)
set(RESOURCE_FILES "")

if(APPLE)
	list(APPEND RESOURCE_FILES "chiaking.icns")
elseif(WIN32)
	configure_file(
		${CMAKE_CURRENT_SOURCE_DIR}/chiaking.rc.in
		${CMAKE_CURRENT_SOURCE_DIR}/chiaking.rc
		@ONLY)
	list(APPEND RESOURCE_FILES "chiaking.rc")
endif()

if(CHIAKI_ENABLE_STEAMDECK_NATIVE AND LINUX)
	list(APPEND SOURCE_FILES
		include/sdinputcontext.h
		src/sdinputcontext.cpp
	)
endif()

if(APPLE)
	list(APPEND SOURCE_FILES
		include/macMicPermission.h
		src/macMicPermission.m
		include/macWakeSleep.h
		src/macWakeSleep.cpp
		src/framegen/metalframes.mm
		src/framegen/cadence.cpp
		src/framegen/framescheduler.cpp
		src/framegen/framegen.qrc
	)
elseif(WIN32)
	list(APPEND SOURCE_FILES
		include/windowsWakeSleep.h
		src/windowsWakeSleep.cpp
		src/framegen/cadence.cpp
		src/framegen/framescheduler.cpp
		src/framegen/vulkanframes.cpp
	)
endif()

if(APPLE)
    set(TV_VIEW_SOURCE src/tv/macview.mm)
else()
    find_package(Qt6 QUIET COMPONENTS WebEngineWidgets WebChannel)
    if(TARGET Qt::WebEngineWidgets AND TARGET Qt::WebChannel)
        set(TV_VIEW_SOURCE src/tv/qtview.cpp)
    endif()
endif()
if(TV_VIEW_SOURCE)
    list(APPEND SOURCE_FILES include/tvmenu.h src/tv/tvmenu.cpp src/tv/tv.qrc ${TV_VIEW_SOURCE})
endif()

add_executable(chiaki WIN32
		${RESOURCE_FILES}
		${SOURCE_FILES}
)
target_include_directories(chiaki PRIVATE include)
if(TV_VIEW_SOURCE)
    target_compile_definitions(chiaki PRIVATE CHIAKI_HAVE_TV_MENU)
    if(NOT APPLE)
        target_link_libraries(chiaki Qt::WebEngineWidgets Qt::WebChannel)
    endif()
endif()

add_library(placebo-libav-impl src/libav_impl.c)
target_link_libraries(placebo-libav-impl PkgConfig::LIBPLACEBO FFMPEG::avcodec FFMPEG::avutil FFMPEG::avformat)
target_link_libraries(chiaki PkgConfig::LIBPLACEBO placebo-libav-impl)
if(APPLE OR WIN32)
	target_compile_definitions(chiaki PRIVATE CHIAKI_FRAME_GENERATION)
endif()

target_link_libraries(chiaki chiaki-lib)
if(CHIAKI_ENABLE_CLI)
	add_definitions(-DCHIAKI_ENABLE_CLI)
	target_link_libraries(chiaki chiaki-cli-lib)
endif()

target_link_libraries(chiaki Qt::Core Qt::Gui Qt::GuiPrivate Qt::Concurrent Qt::Svg Qt::Qml Qt::Quick Qt::Widgets)
if (${Qt6DBus_FOUND} AND NOT WIN32)
	target_link_libraries(chiaki Qt::DBus)
if (NOT APPLE)
	target_compile_definitions(chiaki PRIVATE CHIAKI_HAVE_DBUS)
endif()
endif()
if (${Qt6WebEngineQuick_FOUND})
	target_link_libraries(chiaki Qt::WebEngineQuick)
	target_compile_definitions(chiaki PRIVATE CHIAKI_HAVE_WEBENGINE)
endif()
target_link_libraries(chiaki SDL2::SDL2)
if(CHIAKI_ENABLE_SPEEX)
  target_link_libraries(chiaki PkgConfig::SpeexDSP)
  target_compile_definitions(chiaki PRIVATE CHIAKI_GUI_ENABLE_SPEEX)
endif()
if(CHIAKI_GUI_ENABLE_SDL_GAMECONTROLLER)
	target_compile_definitions(chiaki PRIVATE CHIAKI_GUI_ENABLE_SDL_GAMECONTROLLER)
endif()
if(CHIAKI_ENABLE_SETSU)
	target_link_libraries(chiaki setsu)
	target_compile_definitions(chiaki PRIVATE CHIAKI_GUI_ENABLE_SETSU)
endif()
if(CHIAKI_ENABLE_STEAMDECK_NATIVE)
	target_link_libraries(chiaki sdeck)
	target_compile_definitions(chiaki PRIVATE QT_STATICPLUGIN CHIAKI_GUI_ENABLE_STEAMDECK_NATIVE)
endif()
if(CHIAKI_ENABLE_STEAM_SHORTCUT)
	target_link_libraries(chiaki cpp-steam-tools)
	target_compile_definitions(chiaki PRIVATE CHIAKI_GUI_ENABLE_STEAM_SHORTCUT)
endif()
if(NOT CHIAKI_ENABLE_FFMPEG_DECODER)
	message(FATAL_ERROR "Chiaki GUI requires CHIAKI_ENABLE_FFMPEG_DECODER=ON")
endif()
if(APPLE)
	set_source_files_properties(src/tv/macview.mm src/framegen/metalframes.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	target_link_libraries(chiaki "-framework CoreGraphics" "-framework Metal" "-framework WebKit" "-framework AppKit" "-framework AVFoundation" "-framework IOKit")
endif()

# set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fanalyzer")
set_target_properties(chiaki PROPERTIES
		MACOSX_BUNDLE TRUE
		MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/MacOSXBundleInfo.plist.in"
		MACOSX_BUNDLE_BUNDLE_NAME chiaki-ng
		MACOSX_BUNDLE_BUNDLE_VERSION ${CHIAKI_VERSION}
		MACOSX_BUNDLE_COPYRIGHT "thestr4ng3r (AGPLv3)"
		MACOSX_BUNDLE_GUI_IDENTIFIER "org.streetpea.chiaking"
		MACOSX_BUNDLE_ICON_FILE chiaking.icns
		RESOURCE "${RESOURCE_FILES}")

install(TARGETS chiaki
		RUNTIME DESTINATION bin
		BUNDLE DESTINATION bin)
install(FILES chiaking.desktop DESTINATION share/applications)
install(FILES chiaking.png DESTINATION share/icons/hicolor/512x512/apps)
install(FILES io.github.streetpea.Chiaki4deck.appdata.xml DESTINATION share/metainfo)

if(CHIAKI_ENABLE_TESTS)
    enable_testing()
    add_executable(chiaki-picture-trial-test tests/picturetrial.cpp
        include/settings.h src/settings.cpp src/host.cpp)
    target_include_directories(chiaki-picture-trial-test PRIVATE include)
    target_link_libraries(chiaki-picture-trial-test PRIVATE chiaki-lib Qt::Gui SDL2::SDL2)
    add_test(NAME picture-trial COMMAND chiaki-picture-trial-test)

    if(APPLE)
        add_executable(chiaki-frame-generation-test tests/framegeneration.cpp
            src/framegen/metalframes.mm src/framegen/framegen.qrc)
        target_include_directories(chiaki-frame-generation-test PRIVATE include src/framegen)
        target_link_libraries(chiaki-frame-generation-test PRIVATE Qt::Gui FFMPEG::avutil
            "-framework AppKit" "-framework CoreGraphics" "-framework Metal")
        add_test(NAME frame-generation COMMAND chiaki-frame-generation-test)
        set_tests_properties(frame-generation PROPERTIES SKIP_RETURN_CODE 77)
        set(FRAME_ENGINE_SOURCES src/framegen/metalframes.mm src/framegen/framegen.qrc)
        set(FRAME_ENGINE_LIBRARIES "-framework AppKit" "-framework CoreGraphics" "-framework Metal")
    else()
        set(FRAME_ENGINE_SOURCES src/framegen/vulkanframes.cpp)
        set(FRAME_ENGINE_LIBRARIES PkgConfig::LIBPLACEBO)
    endif()
    if(APPLE OR WIN32)
        add_executable(chiaki-frame-generation-vulkan-test tests/framegeneration.cpp src/framegen/vulkanframes.cpp)
        target_include_directories(chiaki-frame-generation-vulkan-test PRIVATE include src/framegen)
        target_compile_definitions(chiaki-frame-generation-vulkan-test PRIVATE FRAME_ENGINE_VULKAN)
        target_link_libraries(chiaki-frame-generation-vulkan-test PRIVATE Qt::Gui FFMPEG::avutil PkgConfig::LIBPLACEBO)
        add_test(NAME frame-generation-vulkan COMMAND chiaki-frame-generation-vulkan-test)
        set_tests_properties(frame-generation-vulkan PROPERTIES SKIP_RETURN_CODE 77)
        add_executable(chiaki-frame-generation-bench tests/framegenbench.cpp src/framegen/vulkanframes.cpp)
        target_include_directories(chiaki-frame-generation-bench PRIVATE include src/framegen)
        target_link_libraries(chiaki-frame-generation-bench PRIVATE Qt::Gui FFMPEG::avutil PkgConfig::LIBPLACEBO)
        add_executable(chiaki-frame-cadence-test tests/framecadence.cpp src/framegen/cadence.cpp
            src/framegen/framescheduler.cpp ${FRAME_ENGINE_SOURCES})
        target_include_directories(chiaki-frame-cadence-test PRIVATE include src/framegen)
        target_link_libraries(chiaki-frame-cadence-test PRIVATE chiaki-lib Qt::Gui FFMPEG::avutil ${FRAME_ENGINE_LIBRARIES})
        add_test(NAME frame-cadence COMMAND chiaki-frame-cadence-test)
        set_tests_properties(frame-cadence PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
