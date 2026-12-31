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
