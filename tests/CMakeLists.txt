# Integration tests: the shell scripts under t/, if present, run through ctest;
# SKIP_RETURN_CODE 77 covers hosts without /dev/fuse.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/helpers/fsops_helper.c")
    add_executable(fsops_helper helpers/fsops_helper.c)
    set_target_properties(fsops_helper PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/helpers")
endif()

if(TARGET libiosched-unified)
    add_executable(write_error_test write_error_test.c)
    target_link_libraries(write_error_test PRIVATE ltfs ${CMAKE_DL_LIBS})
    add_test(NAME write_error COMMAND write_error_test $<TARGET_FILE:libiosched-unified>)
endif()

file(GLOB _test_scripts CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/t/*.sh")
foreach(_path ${_test_scripts})
    get_filename_component(_t "${_path}" NAME_WE)
    add_test(NAME ${_t} COMMAND sh "${_path}")
    set_tests_properties(${_t} PROPERTIES
        SKIP_RETURN_CODE 77
        ENVIRONMENT "top_srcdir=${CMAKE_SOURCE_DIR};top_builddir=${CMAKE_BINARY_DIR}")
endforeach()
