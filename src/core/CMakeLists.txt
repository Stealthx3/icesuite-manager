# The core: feed client, downloader, verifier, installer runner, inventory (P1 adds the last four).
qt_add_library(icesuite_core STATIC
    channel.h channel.cpp
    feed.h feed.cpp
    version.h version.cpp
    feedclient.h feedclient.cpp
    downloader.h downloader.cpp
    pe.h pe.cpp
    verifier.h verifier.cpp
    inventory.h inventory.cpp
)
target_include_directories(icesuite_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(icesuite_core PUBLIC Qt6::Core Qt6::Network)
target_compile_definitions(icesuite_core PUBLIC ICESUITE_MANAGER_VERSION="${PROJECT_VERSION}")
if(WIN32)
    target_sources(icesuite_core PRIVATE system.h system.cpp record.h record.cpp signedlist.h signedlist.cpp watch.h watch.cpp
        runner.h runner.cpp removal.h removal.cpp)
    target_link_libraries(icesuite_core PUBLIC wintrust crypt32 bcrypt advapi32 userenv version shell32 ole32)
endif()
