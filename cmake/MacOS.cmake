target_include_directories(SevenZipEngine PUBLIC src ${7Z_C_DIR} ${7Z_CPP_DIR})
target_compile_definitions(SevenZipEngine PRIVATE Z7_PPMD_SUPPORT Z7_ZSTD_DISABLE)
target_include_directories(ArchiveUi PUBLIC ${7Z_CPP_DIR})
target_sources(ArchiveUi PRIVATE src/macos/PasswordStore.mm)
set_source_files_properties(src/macos/PasswordStore.mm src/macos/FinderServices.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
target_link_libraries(ArchiveUi PUBLIC "-framework Foundation" "-framework Security" "-framework CoreFoundation")
qt_add_executable(7ZipContextApp MACOSX_BUNDLE src/DesktopApp.cpp src/macos/FinderServices.mm)
embed_update_notes(7ZipContextApp)
target_link_libraries(7ZipContextApp PRIVATE ArchiveUi SevenZipEngine "-framework AppKit")
set_target_properties(7ZipContextApp PROPERTIES
    OUTPUT_NAME "NestZip"
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/src/macos/Info.plist.in"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.nowaterisenough.7zipcontext"
    MACOSX_BUNDLE_BUNDLE_VERSION "${APP_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${APP_VERSION}")

if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    foreach(test ArchiveTests DesktopLifecycleTests ArchiveUiTests InputDiscoveryTests PasswordTests NestedArchiveTests MediaOrganizationTests UpdateTests)
        add_executable(${test} tests/${test}.cpp)
        set_target_properties(${test} PROPERTIES AUTOMOC ON)
        target_link_libraries(${test} PRIVATE ArchiveUi SevenZipEngine Qt6::Test)
        add_test(NAME ${test} COMMAND ${test})
        set_tests_properties(${test} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180)
    endforeach()
endif()

add_executable(NestZipUpdate src/macos/ApplyUpdate.mm)
target_compile_options(NestZipUpdate PRIVATE -fobjc-arc)
target_link_libraries(NestZipUpdate PRIVATE "-framework Foundation")

find_program(MACDEPLOYQT macdeployqt HINTS "${Qt6_DIR}/../../../bin" REQUIRED)
add_custom_target(mac-package
    COMMAND /bin/bash "${CMAKE_SOURCE_DIR}/scripts/ci/Build-MacPackage.sh"
            "$<TARGET_BUNDLE_DIR:7ZipContextApp>" "${MACDEPLOYQT}" "${CMAKE_BINARY_DIR}/dist"
            "$<TARGET_FILE:NestZipUpdate>"
    DEPENDS 7ZipContextApp NestZipUpdate
    VERBATIM)
