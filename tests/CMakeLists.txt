set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_AUTOMOC ON)

set(LMMS_TESTS
	src/core/ArrayVectorTest.cpp
	src/core/AudioBufferTest.cpp
	src/core/AutomatableModelTest.cpp
	src/core/MathTest.cpp
	src/core/ProjectVersionTest.cpp
	src/core/RelativePathsTest.cpp
	src/core/TimelineTest.cpp
	src/tracks/AutomationTrackTest.cpp
)

if(LMMS_HAVE_VOCAL_RECORDER)
	list(APPEND LMMS_TESTS VocalTakeWriterTest.cpp VocalRecorderTest.cpp VocalRecordingDialogTest.cpp
		VocalBufferTest.cpp VocalHardwareTest.cpp VocalLongTakeTest.cpp VocalPlaybackTest.cpp
		VocalMonitorTest.cpp)
endif()

foreach(LMMS_TEST_SRC IN LISTS LMMS_TESTS)
	# TODO CMake 3.20: Use cmake_path
	get_filename_component(LMMS_TEST_NAME ${LMMS_TEST_SRC} NAME_WE)

	add_executable(${LMMS_TEST_NAME} ${LMMS_TEST_SRC})
	# Windows instrument DLLs link against their host by the name lmms.exe.
	# Keep this test host separate from the application and its portable files.
	if(LMMS_TEST_NAME STREQUAL "VocalPlaybackTest")
		set_target_properties(VocalPlaybackTest PROPERTIES OUTPUT_NAME lmms
			RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/preview")
		foreach(plugin IN ITEMS tripleoscillator amplifier bassbooster reverbsc)
			if(TARGET ${plugin})
				add_dependencies(VocalPlaybackTest ${plugin})
			endif()
		endforeach()
	endif()
	# The real device probe and the large synthetic benchmark are opt-in.
	if(LMMS_TEST_NAME STREQUAL "VocalLongTakeTest")
		target_link_libraries(VocalLongTakeTest PRIVATE psapi)
	elseif(NOT LMMS_TEST_NAME STREQUAL "VocalHardwareTest")
		add_test(NAME ${LMMS_TEST_NAME} COMMAND ${LMMS_TEST_NAME})
		if(LMMS_TEST_NAME STREQUAL "VocalPlaybackTest")
			set_tests_properties(VocalPlaybackTest PROPERTIES ENVIRONMENT "LMMS_PLUGIN_DIR=${CMAKE_BINARY_DIR}/plugins")
		endif()
		if(LMMS_TEST_NAME STREQUAL "VocalRecordingDialogTest")
			add_test(NAME VocalDialogHighDpi COMMAND VocalRecordingDialogTest)
			set_tests_properties(VocalDialogHighDpi PROPERTIES ENVIRONMENT "QT_SCALE_FACTOR=1.5")
		endif()
	endif()

	# TODO CMake 3.12: Propagate usage requirements by linking to lmmsobjs
	target_include_directories(${LMMS_TEST_NAME} PRIVATE $<TARGET_PROPERTY:lmmsobjs,INCLUDE_DIRECTORIES>)

	target_static_libraries("${LMMS_TEST_NAME}" PRIVATE lmmsobjs)
	target_link_libraries(${LMMS_TEST_NAME} PRIVATE
		${QT_LIBRARIES}
		${QT_QTTEST_LIBRARY}
	)

	target_compile_features(${LMMS_TEST_NAME} PRIVATE cxx_std_20)
	target_compile_definitions(${LMMS_TEST_NAME} PRIVATE LMMS_TESTING)
endforeach()
