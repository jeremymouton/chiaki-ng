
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
	include/inputlagmeter.h
	src/inputlagmeter.cpp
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
	include/wifistreamingmode.h
	src/wifistreamingmode.cpp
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
		src/framegen/framegen.qrc
	)
else()
	list(APPEND SOURCE_FILES src/framegen/vulkanframes.cpp)
	if(WIN32)
		list(APPEND SOURCE_FILES
			include/windowsWakeSleep.h
			src/windowsWakeSleep.cpp
		)
	endif()
endif()
list(APPEND SOURCE_FILES
	src/framegen/cadence.cpp
	src/framegen/framescheduler.cpp
)

# The RTX Video SDK license forbids using it under an open-source license, so builds that
# include it are for personal use and the SDK is never part of this source tree.
set(CHIAKI_RTX_VIDEO_SDK "" CACHE PATH "NVIDIA RTX Video SDK folder for a personal Windows build")
if(WIN32 AND CHIAKI_RTX_VIDEO_SDK)
	list(APPEND SOURCE_FILES src/rtxvideo/rtxvideo.cpp)
endif()
# Same licence terms for TensorRT for RTX: scripts/windows/tensorrt-sdk.ps1 lays the folder out outside the tree.
set(CHIAKI_TENSORRT_SDK "" CACHE PATH "TensorRT for RTX folder for a personal Windows build with RIFE on TensorRT")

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
target_include_directories(chiaki PRIVATE include ${CMAKE_CURRENT_BINARY_DIR})
add_custom_target(chiaki-build-info
	COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${CMAKE_SOURCE_DIR} -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/buildinfo.h
		-P ${CMAKE_SOURCE_DIR}/cmake/BuildInfo.cmake
	BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/buildinfo.h)
add_dependencies(chiaki chiaki-build-info)
if(TV_VIEW_SOURCE)
    target_compile_definitions(chiaki PRIVATE CHIAKI_HAVE_TV_MENU)
    if(NOT APPLE)
        target_link_libraries(chiaki Qt::WebEngineWidgets Qt::WebChannel)
    endif()
endif()

add_library(placebo-libav-impl src/libav_impl.c)
target_link_libraries(placebo-libav-impl PkgConfig::LIBPLACEBO FFMPEG::avcodec FFMPEG::avutil FFMPEG::avformat)
target_link_libraries(chiaki PkgConfig::LIBPLACEBO placebo-libav-impl)
# On macOS RIFE only builds into the frame generation benchmark; the app keeps its Metal engine.
option(CHIAKI_ENABLE_RIFE "Build Windows Local Motion with ncnn Vulkan frame interpolation" OFF)
if((WIN32 OR APPLE) AND CHIAKI_ENABLE_RIFE)
    find_package(ncnn CONFIG REQUIRED)
    if(NOT NCNN_VULKAN)
        message(FATAL_ERROR "RIFE requires an ncnn build with Vulkan support")
    endif()

    set(rife_vendor "${PROJECT_SOURCE_DIR}/third-party/rife-ncnn-vulkan")
    foreach(shader rife_v4_timestep warp warp_pack4)
        set(source "${rife_vendor}/${shader}.comp")
        set(header "${CMAKE_CURRENT_BINARY_DIR}/${shader}.comp.hex.h")
        add_custom_command(OUTPUT "${header}"
            COMMAND ${CMAKE_COMMAND} "-DSHADER_SRC=${source}" "-DSHADER_COMP_HEADER=${header}"
                -P "${rife_vendor}/generate_shader_comp_header.cmake"
            DEPENDS "${source}" "${rife_vendor}/generate_shader_comp_header.cmake"
            VERBATIM)
        list(APPEND rife_shader_headers "${header}")
    endforeach()
    add_library(chiaki-rife STATIC src/framegen/rifeframes.cpp "${rife_vendor}/warp.cpp" ${rife_shader_headers})
    target_include_directories(chiaki-rife PRIVATE "${rife_vendor}" "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(chiaki-rife PRIVATE ncnn Qt::Core FFMPEG::avutil)
    target_compile_definitions(chiaki-rife INTERFACE CHIAKI_RIFE)
    if(WIN32 AND CHIAKI_TENSORRT_SDK)
        target_sources(chiaki-rife PRIVATE src/framegen/rifetensorrt.cpp)
        target_include_directories(chiaki-rife PRIVATE "${CHIAKI_TENSORRT_SDK}/include")
        target_compile_definitions(chiaki-rife PRIVATE CHIAKI_RIFE_TENSORRT)
        target_link_libraries(chiaki-rife PRIVATE "${CHIAKI_TENSORRT_SDK}/lib/tensorrt_rtx_1_7.lib"
            "${CHIAKI_TENSORRT_SDK}/lib/tensorrt_onnxparser_rtx_1_7.lib" "${CHIAKI_TENSORRT_SDK}/lib/cudart.lib" delayimp)
        target_link_options(chiaki-rife INTERFACE /DELAYLOAD:tensorrt_rtx_1_7.dll /DELAYLOAD:tensorrt_onnxparser_rtx_1_7.dll
            /DELAYLOAD:cudart64_12.dll)
    endif()
endif()
if(WIN32 AND CHIAKI_ENABLE_RIFE)
    target_link_libraries(chiaki chiaki-rife)

    set(rife_licenses "${rife_vendor}/LICENSE" "${rife_vendor}/NCNN-LICENSE.txt")
    add_custom_command(TARGET chiaki POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${rife_vendor}/models" "$<TARGET_FILE_DIR:chiaki>/rife"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${rife_licenses} "$<TARGET_FILE_DIR:chiaki>/rife"
        VERBATIM)
    install(DIRECTORY "${rife_vendor}/models/" DESTINATION bin/rife)
    install(FILES ${rife_licenses} DESTINATION bin/rife)
    if(CHIAKI_TENSORRT_SDK)
        file(GLOB tensorrt_dlls "${CHIAKI_TENSORRT_SDK}/bin/*.dll")
        foreach(model rife-v4.15 rife-v4.3)
            add_custom_command(TARGET chiaki POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CHIAKI_TENSORRT_SDK}/models/${model}/rife.onnx"
                    "$<TARGET_FILE_DIR:chiaki>/rife/${model}/rife.onnx"
                VERBATIM)
        endforeach()
        add_custom_command(TARGET chiaki POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${tensorrt_dlls} "$<TARGET_FILE_DIR:chiaki>"
            VERBATIM)
    endif()
    get_target_property(ncnn_type ncnn TYPE)
    if(ncnn_type STREQUAL "SHARED_LIBRARY")
        add_custom_command(TARGET chiaki POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:ncnn>" "$<TARGET_FILE_DIR:chiaki>"
            VERBATIM)
        install(FILES "$<TARGET_FILE:ncnn>" DESTINATION bin)
    endif()
endif()
if(WIN32 AND CHIAKI_RTX_VIDEO_SDK)
	target_include_directories(chiaki PRIVATE ${CHIAKI_RTX_VIDEO_SDK}/include)
	target_link_libraries(chiaki ${CHIAKI_RTX_VIDEO_SDK}/lib/Windows/x64/nvsdk_ngx_d.lib advapi32 user32)
	target_compile_definitions(chiaki PRIVATE CHIAKI_RTX_VIDEO)
	add_custom_command(TARGET chiaki POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different
			"${CHIAKI_RTX_VIDEO_SDK}/bin/Windows/x64/rel/nvngx_vsr.dll" "$<TARGET_FILE_DIR:chiaki>"
		VERBATIM)
endif()

target_link_libraries(chiaki chiaki-lib)
if(WIN32)
	target_link_libraries(chiaki wlanapi)
endif()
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
	target_link_libraries(chiaki "-framework CoreGraphics" "-framework Metal" "-framework Vision" "-framework CoreVideo" "-framework WebKit" "-framework AppKit" "-framework AVFoundation" "-framework IOKit")
endif()

# set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fanalyzer")
set_target_properties(chiaki PROPERTIES
		MACOSX_BUNDLE TRUE
		MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/MacOSXBundleInfo.plist.in"
		MACOSX_BUNDLE_BUNDLE_NAME ChiakiVibe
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

    add_executable(chiaki-audio-backlog-test tests/audiobacklog.cpp)
    target_compile_features(chiaki-audio-backlog-test PRIVATE cxx_std_17)
    target_include_directories(chiaki-audio-backlog-test PRIVATE include)
    add_test(NAME audio-backlog COMMAND chiaki-audio-backlog-test)

    add_executable(chiaki-overlay-test tests/quickoverlay.cpp)
    target_include_directories(chiaki-overlay-test PRIVATE src)
    target_link_libraries(chiaki-overlay-test PRIVATE Qt::Quick)
    add_test(NAME quick-overlay COMMAND chiaki-overlay-test)
    set_tests_properties(quick-overlay PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    if(APPLE)
        add_executable(chiaki-frame-generation-test tests/framegeneration.cpp
            src/framegen/metalframes.mm src/framegen/framegen.qrc)
        target_include_directories(chiaki-frame-generation-test PRIVATE include src/framegen)
        target_link_libraries(chiaki-frame-generation-test PRIVATE Qt::Gui FFMPEG::avutil
            "-framework AppKit" "-framework CoreGraphics" "-framework Metal" "-framework Vision" "-framework CoreVideo")
        add_test(NAME frame-generation COMMAND chiaki-frame-generation-test)
        set_tests_properties(frame-generation PROPERTIES SKIP_RETURN_CODE 77)
        set(FRAME_ENGINE_SOURCES src/framegen/metalframes.mm src/framegen/framegen.qrc)
        set(FRAME_ENGINE_LIBRARIES "-framework AppKit" "-framework CoreGraphics" "-framework Metal" "-framework Vision" "-framework CoreVideo")
    else()
        set(FRAME_ENGINE_SOURCES src/framegen/vulkanframes.cpp)
        set(FRAME_ENGINE_LIBRARIES PkgConfig::LIBPLACEBO placebo-libav-impl)
    endif()
    add_executable(chiaki-frame-generation-vulkan-test tests/framegeneration.cpp tests/vulkancadence.cpp
        src/framegen/vulkanframes.cpp src/framegen/cadence.cpp)
    target_include_directories(chiaki-frame-generation-vulkan-test PRIVATE include src/framegen)
    target_compile_definitions(chiaki-frame-generation-vulkan-test PRIVATE FRAME_ENGINE_VULKAN)
    target_link_libraries(chiaki-frame-generation-vulkan-test PRIVATE Qt::Gui FFMPEG::avutil PkgConfig::LIBPLACEBO placebo-libav-impl)
    add_test(NAME frame-generation-vulkan COMMAND chiaki-frame-generation-vulkan-test)
    set_tests_properties(frame-generation-vulkan PROPERTIES SKIP_RETURN_CODE 77)
    add_executable(chiaki-frame-generation-bench tests/framegenbench.cpp src/framegen/vulkanframes.cpp
        src/framegen/cadence.cpp)
    target_include_directories(chiaki-frame-generation-bench PRIVATE include src/framegen)
    target_link_libraries(chiaki-frame-generation-bench PRIVATE Qt::Gui FFMPEG::avutil PkgConfig::LIBPLACEBO placebo-libav-impl)
    if(TARGET chiaki-rife)
        target_link_libraries(chiaki-frame-generation-bench PRIVATE chiaki-rife)
    endif()
    add_executable(chiaki-frame-cadence-test tests/framecadence.cpp src/framegen/cadence.cpp
        src/framegen/framescheduler.cpp ${FRAME_ENGINE_SOURCES})
    target_include_directories(chiaki-frame-cadence-test PRIVATE include src/framegen)
    target_link_libraries(chiaki-frame-cadence-test PRIVATE chiaki-lib Qt::Gui FFMPEG::avutil ${FRAME_ENGINE_LIBRARIES})
    add_test(NAME frame-cadence COMMAND chiaki-frame-cadence-test)
    set_tests_properties(frame-cadence PROPERTIES SKIP_RETURN_CODE 77)
endif()
