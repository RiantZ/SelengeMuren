function(add_p8_logs_bench it_name)
    add_executable(${it_name} p8_logs_bench.cpp)
    target_include_directories(${it_name} PRIVATE ${P8_API})
    # p8::zstd: the reader decodes .p8dat.zst
    target_link_libraries(${it_name} PRIVATE competitors_common p8 kit::kit p8::zstd)
    set_ide_folder(${it_name})
    install(TARGETS ${it_name} DESTINATION bin)
endfunction()

add_p8_logs_bench(competitors_p8_logs)

if(P8_ENABLE_ZSTD)
    add_p8_logs_bench(competitors_p8_zstd_logs)
    target_compile_definitions(competitors_p8_zstd_logs PRIVATE BENCH_P8_ZSTD)
endif()
