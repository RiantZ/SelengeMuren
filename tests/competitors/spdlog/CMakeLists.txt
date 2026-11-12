include(FetchContent)

# gabime/spdlog v1.17.0, the compiled library with its bundled fmt, used as is
FetchContent_Declare(
    spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG        v1.17.0
    SYSTEM
)
FetchContent_MakeAvailable(spdlog)

# third-party code: no -Wall -Werror from the project
if(MSVC)
    target_compile_options(spdlog PRIVATE /w)
else()
    target_compile_options(spdlog PRIVATE -w)
endif()

add_executable(competitors_spdlog_logs spdlog_logs_bench.cpp)
target_link_libraries(competitors_spdlog_logs PRIVATE competitors_common spdlog::spdlog)

set_ide_folder(competitors_spdlog_logs)
install(TARGETS competitors_spdlog_logs DESTINATION bin)
