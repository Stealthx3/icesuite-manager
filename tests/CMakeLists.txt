function(icesuite_test name)
    qt_add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE icesuite_core Qt6::Test)
    # console programs: qt_add_executable makes GUI-subsystem executables on Windows, which print nothing
    set_target_properties(${name} PROPERTIES WIN32_EXECUTABLE FALSE)
    target_compile_definitions(${name} PRIVATE FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    add_test(NAME ${name} COMMAND ${name})
endfunction()

icesuite_test(tst_version)
icesuite_test(tst_feed)
icesuite_test(tst_feedclient)
icesuite_test(tst_downloader)
icesuite_test(tst_verifier)
