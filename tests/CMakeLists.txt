file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/test-results)

function(icesuite_test name)
    qt_add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE icesuite_core Qt6::Test)
    target_compile_definitions(${name} PRIVATE FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    # results go to a file: on the Windows runner the tests' stdout stays empty
    add_test(NAME ${name} COMMAND ${name} -o ${CMAKE_BINARY_DIR}/test-results/${name}.txt,txt)
endfunction()

icesuite_test(tst_version)
icesuite_test(tst_feed)
icesuite_test(tst_feedclient)
icesuite_test(tst_downloader)
icesuite_test(tst_pe)
icesuite_test(tst_verifier)
icesuite_test(tst_inventory)
if(WIN32)
    icesuite_test(tst_runner)
    # for the lab visit only (docs/LAB-VISIT.md); CI packs it, the product never holds it
    qt_add_executable(lab-probe lab_probe.cpp)
    set_target_properties(lab-probe PROPERTIES WIN32_EXECUTABLE FALSE)
    target_link_libraries(lab-probe PRIVATE icesuite_core)
endif()
