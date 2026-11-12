include(FetchContent)
find_package(Git REQUIRED)

# Tencent/BqLog Release_2.7.3; SOURCE_SUBDIR src: only the library, without its tools and language wrappers.
# The patch only adds the bench's null mode: file appenders count their output instead of writing it.
set(BUILD_LIB_TYPE   "static_lib" CACHE STRING "" FORCE)
set(APPLE_LIB_FORMAT "a"          CACHE STRING "" FORCE)
set(BQ_WERROR        OFF          CACHE BOOL   "" FORCE)
FetchContent_Declare(
    bqlog
    GIT_REPOSITORY https://github.com/Tencent/BqLog.git
    GIT_TAG        Release_2.7.3
    PATCH_COMMAND  ${GIT_EXECUTABLE} apply --whitespace=nowarn ${CMAKE_CURRENT_SOURCE_DIR}/bqlog_bench_null.patch
    UPDATE_DISCONNECTED ON
    SOURCE_SUBDIR  src
    SYSTEM
)
FetchContent_MakeAvailable(bqlog)

# third-party code: no -Wall -Werror from the project
if(MSVC)
    target_compile_options(BqLog PRIVATE /w)
else()
    target_compile_options(BqLog PRIVATE -w)
endif()

add_executable(competitors_bqlog_logs bqlog_logs_bench.cpp)
target_link_libraries(competitors_bqlog_logs PRIVATE competitors_common BqLog)

set_ide_folder(competitors_bqlog_logs)
install(TARGETS competitors_bqlog_logs DESTINATION bin)
