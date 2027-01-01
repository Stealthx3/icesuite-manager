# The window and what it does, as a library, so that the tests can open it too.
qt_add_library(icesuite_window STATIC
    actions.h actions.cpp
    catalogmodel.h catalogmodel.cpp
    messages.h messages.cpp
    signout.h signout.cpp
    work.h realwork.cpp
)
qt_add_qml_module(icesuite_window
    URI IceSuite.Manager
    VERSION 1.0
    NO_PLUGIN
    QML_FILES Main.qml
)
target_include_directories(icesuite_window PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(icesuite_window PUBLIC icesuite_core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2)

qt_add_executable(icesuite-manager WIN32 main.cpp)
target_link_libraries(icesuite-manager PRIVATE icesuite_window)
set_target_properties(icesuite-manager PROPERTIES OUTPUT_NAME IceSuiteManager)
