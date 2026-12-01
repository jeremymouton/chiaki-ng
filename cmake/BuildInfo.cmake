# Writes the build number (commits in history and the commit) to OUTPUT on every build, touching the
# file only when it changes. A source copy without .git, like the Steam Deck build's archive, passes
# it in the CHIAKI_BUILD environment variable.
if(DEFINED ENV{CHIAKI_BUILD})
	set(build "$ENV{CHIAKI_BUILD}")
else()
	execute_process(COMMAND git rev-list --count HEAD WORKING_DIRECTORY "${SOURCE_DIR}"
		OUTPUT_VARIABLE count OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE count_result)
	execute_process(COMMAND git rev-parse --short=8 HEAD WORKING_DIRECTORY "${SOURCE_DIR}"
		OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE commit_result)
	if(count_result EQUAL 0 AND commit_result EQUAL 0)
		set(build "${count} (${commit})")
	else()
		set(build "unknown")
	endif()
endif()

set(content "#define CHIAKI_BUILD \"${build}\"\n")
set(old "")
if(EXISTS "${OUTPUT}")
	file(READ "${OUTPUT}" old)
endif()
if(NOT old STREQUAL content)
	file(WRITE "${OUTPUT}" "${content}")
endif()
