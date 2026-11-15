cmake_minimum_required(VERSION 4.0)

project(P8_RegressionTests)

include(FetchContent)

#see: https://github.com/google/googletest/releases/
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.17.0
)

# For Windows: Prevent overriding the parent project's compiler/linker on Windows
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# googletest is third-party; do not subject it to the project's strict
# -Wall -Wextra -pedantic -Werror (or /W4 /WX) flags inherited via the global
# CMAKE_CXX_FLAGS, or its own sources fail to compile (e.g. -Wcharacter-conversion
# on newer Clang). Mirrors the Tracy handling in dep/CMakeLists.txt.
foreach(gtest_target gtest gtest_main gmock gmock_main)
    if(TARGET ${gtest_target})
        if(MSVC)
            target_compile_options(${gtest_target} PRIVATE /w)
        else()
            target_compile_options(${gtest_target} PRIVATE -w)
        endif()
    endif()
endforeach()

add_executable(${PROJECT_NAME}
    main.cpp
    p8_attr_test.cpp
    p8_buffer_pool_test.cpp
    p8_config_test.cpp
    p8_core_test.cpp
    p8_memory_budget_test.cpp
    p8_xxh_test.cpp
    p8_log_format_test.cpp
    p8_log_fragment_test.cpp
    p8_log_content_test.cpp
    p8_log_module_test.cpp
    p8_log_perf_test.cpp
    p8_writer_registry_test.cpp
    p8_svc_serialize_test.cpp
    p8_sink_file_test.cpp
    p8_pull_test.cpp
    p8_mtk_content_test.cpp
    p8_mtk_svc_serialize_test.cpp
    p8_mtk_perf_test.cpp
    p8_acquire_fifo_test.cpp
    p8_trc_content_test.cpp
    p8_trc_perf_test.cpp
    p8_zstd_test.cpp
    p8_sink_file_zstd_test.cpp
    p8_perf_baseline_test.cpp
    p8_sink_perf_test.cpp
)

target_include_directories(${PROJECT_NAME} PRIVATE ${P8_API} ${CMAKE_SOURCE_DIR}/engine)

target_compile_definitions(p8 PRIVATE P8_TESTING)
target_compile_definitions(${PROJECT_NAME} PRIVATE P8_TESTING)

target_link_libraries(${PROJECT_NAME} gtest_main p8 kit::kit xxhash::xxhash nlohmann_json::nlohmann_json p8::zstd)

add_test(NAME P8_RegressionTests COMMAND P8_RegressionTests)

set_ide_folder(${PROJECT_NAME})

install(TARGETS ${PROJECT_NAME} DESTINATION bin)