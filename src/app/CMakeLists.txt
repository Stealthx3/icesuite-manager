qt_add_executable(icesuite-manager WIN32 MACOSX_BUNDLE
    main.cpp
    catalogmodel.h catalogmodel.cpp
)
qt_add_qml_module(icesuite-manager
    URI IceSuite.Manager
    VERSION 1.0
    QML_FILES Main.qml
)
target_link_libraries(icesuite-manager PRIVATE icesuite_core Qt6::Qml Qt6::Quick Qt6::QuickControls2)
set_target_properties(icesuite-manager PROPERTIES OUTPUT_NAME IceSuiteManager)
