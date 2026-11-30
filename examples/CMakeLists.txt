add_executable(rca_example_console console/main.c)
target_link_libraries(rca_example_console PRIVATE rca::rca)
rca_set_warnings(rca_example_console)
