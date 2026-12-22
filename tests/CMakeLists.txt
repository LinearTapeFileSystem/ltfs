if(TARGET libtape-sg)
    add_executable(sg_reset_test sg_reset_test.c)
    target_include_directories(sg_reset_test PRIVATE "${CMAKE_SOURCE_DIR}/src/tape_drivers")
    target_link_libraries(sg_reset_test PRIVATE ltfs ${CMAKE_DL_LIBS})
    set_target_properties(sg_reset_test PROPERTIES ENABLE_EXPORTS ON) # the plugin calls the ioctl() of the test
    add_test(NAME sg_reset COMMAND sg_reset_test $<TARGET_FILE:libtape-sg>)
endif()

# Integration tests: the shell scripts under t/, if present, run through ctest;
# SKIP_RETURN_CODE 77 covers hosts without /dev/fuse.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/helpers/fsops_helper.c")
    add_executable(fsops_helper helpers/fsops_helper.c)
    set_target_properties(fsops_helper PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests/helpers")
endif()

file(GLOB _test_scripts CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/t/*.sh")
foreach(_path ${_test_scripts})
    get_filename_component(_t "${_path}" NAME_WE)
    add_test(NAME ${_t} COMMAND sh "${_path}")
    set_tests_properties(${_t} PROPERTIES
        SKIP_RETURN_CODE 77
        ENVIRONMENT "top_srcdir=${CMAKE_SOURCE_DIR};top_builddir=${CMAKE_BINARY_DIR}")
endforeach()
