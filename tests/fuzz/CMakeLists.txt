# libFuzzer targets for the SDK's input readers. Built with the `fuzz` preset (Clang on Linux);
# CTest runs each over its seed corpus, and CI also fuzzes each for a fixed time.
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "RCA_BUILD_FUZZERS needs LLVM Clang with libFuzzer, as on Linux (Apple Clang has none)")
endif()

foreach(target json journal)
    add_executable(rca_fuzz_${target} ${target}_fuzz.cpp)
    target_link_libraries(rca_fuzz_${target} PRIVATE rca_core)
    target_compile_features(rca_fuzz_${target} PRIVATE cxx_std_17)
    target_link_options(rca_fuzz_${target} PRIVATE -fsanitize=fuzzer)
    rca_set_warnings(rca_fuzz_${target})
    add_test(NAME rca_fuzz_${target}_corpus
        COMMAND rca_fuzz_${target} -runs=0 "${CMAKE_CURRENT_SOURCE_DIR}/corpus/${target}")
endforeach()
