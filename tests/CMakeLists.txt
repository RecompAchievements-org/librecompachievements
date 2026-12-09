add_library(rca_doctest INTERFACE)
target_include_directories(rca_doctest SYSTEM INTERFACE "${PROJECT_SOURCE_DIR}/third_party")
# Includes the real standard headers instead of doctest's forward declarations of std types,
# which newer MSVC standard libraries reject when a test prints a std::string_view.
target_compile_definitions(rca_doctest INTERFACE DOCTEST_CONFIG_USE_STD_HEADERS)

add_executable(rca_tests
    api_test.cpp
    client_test.cpp
    encoding_test.cpp
    hmac_test.cpp
    journal_test.cpp
    json_test.cpp
    main.cpp
    random_test.cpp
    session_test.cpp
    sha256_test.cpp
    signing_test.cpp
    transport_test.cpp
    version_test.cpp)
target_link_libraries(rca_tests PRIVATE rca::rca rca_core rca_doctest)
target_compile_features(rca_tests PRIVATE cxx_std_17)
rca_set_warnings(rca_tests)
# Test code uses doctest macros, which clang-tidy reports on; the library itself is still checked.
set_target_properties(rca_tests PROPERTIES CXX_CLANG_TIDY "")
add_test(NAME rca_tests COMMAND rca_tests)

# Checks the SDK's own libcurl declarations against curl's header, wherever it's installed.
if(NOT WIN32)
    find_path(RCA_CURL_INCLUDE_DIR curl/curl.h)
    if(RCA_CURL_INCLUDE_DIR)
        target_sources(rca_tests PRIVATE curl_abi_test.cpp)
        target_include_directories(rca_tests SYSTEM PRIVATE "${RCA_CURL_INCLUDE_DIR}")
    endif()
endif()

# Real HTTP through the built-in transport, against tools/mock-server (needs Python 3.8+).
find_package(Python3 3.8 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_executable(rca_transport_integration_tests transport_integration_test.cpp)
    target_link_libraries(rca_transport_integration_tests PRIVATE rca::rca rca_core rca_doctest)
    rca_set_warnings(rca_transport_integration_tests)
    set_target_properties(rca_transport_integration_tests PROPERTIES CXX_CLANG_TIDY "")
    if(MSVC)
        # The test reads the mock server's address with getenv, which MSVC flags as unsafe (C4996).
        target_compile_definitions(rca_transport_integration_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    add_test(NAME rca_transport_integration_tests
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/mock-server/mock_server.py"
                --run -- "$<TARGET_FILE:rca_transport_integration_tests>")
    if(WIN32 AND BUILD_SHARED_LIBS)
        set_tests_properties(rca_transport_integration_tests PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:rca>")
    endif()
    # The console example, run end to end against the mock server.
    if(RCA_BUILD_EXAMPLES)
        add_test(NAME rca_example_console
            COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/mock-server/mock_server.py"
                    --run -- "$<TARGET_FILE:rca_example_console>" "{url}"
                    "${CMAKE_CURRENT_BINARY_DIR}/example-data")
        if(WIN32 AND BUILD_SHARED_LIBS)
            set_tests_properties(rca_example_console PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:rca>")
        endif()
    endif()
else()
    message(STATUS "Python 3.8+ not found: skipping the integration tests")
endif()

# Builds the public header as C, so C recomps can include it, and checks it against the library.
add_executable(rca_c_header_test c_header_test.c)
target_link_libraries(rca_c_header_test PRIVATE rca::rca)
rca_set_warnings(rca_c_header_test)
add_test(NAME rca_c_header_test COMMAND rca_c_header_test)

if(WIN32 AND BUILD_SHARED_LIBS)
    set_tests_properties(rca_tests rca_c_header_test PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:rca>")
endif()
