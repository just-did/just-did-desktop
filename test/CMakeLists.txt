add_executable(justdid_access_tests test_access.cpp)
target_link_libraries(justdid_access_tests PRIVATE justdid_ui)
target_include_directories(justdid_access_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME justdid_access_tests COMMAND justdid_access_tests)

# Explicit, non-shipping executable for acceptance on a machine with personal diaries.
# It uses its own data/policy paths; no test override exists in JustDid.exe.
if(WIN32)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_executable(JustDidAccessPreview EXCLUDE_FROM_ALL WIN32 ../src/main.cpp ../src/app.rc ../src/resources.qrc)
    target_compile_definitions(JustDidAccessPreview PRIVATE JUSTDID_ISOLATED_ACCESS_TEST)
    target_link_libraries(JustDidAccessPreview PRIVATE justdid_ui Qt6::Test)
    target_include_directories(JustDidAccessPreview PRIVATE ${CMAKE_SOURCE_DIR}/src)
    set_target_properties(JustDidAccessPreview PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/access-preview")
    add_custom_command(TARGET JustDidAccessPreview POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/src/ui/qml" "$<TARGET_FILE_DIR:JustDidAccessPreview>/qml")
    justdid_copy_search_dictionary(JustDidAccessPreview)
endif()

add_executable(justdid_core_tests
    test_core.cpp
)

target_link_libraries(justdid_core_tests PRIVATE
    justdid_core
    Qt6::Core
)

target_include_directories(justdid_core_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src
)

add_test(NAME justdid_core_tests COMMAND justdid_core_tests)

add_executable(justdid_migration_tests test_migration.cpp)
target_link_libraries(justdid_migration_tests PRIVATE justdid_service)
target_include_directories(justdid_migration_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME justdid_migration_tests COMMAND justdid_migration_tests)

add_executable(justdid_record_list_model_tests
    test_record_list_model.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/models/RecordListModel.cpp
)
target_link_libraries(justdid_record_list_model_tests PRIVATE justdid_common Qt6::Core)
target_include_directories(justdid_record_list_model_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME justdid_record_list_model_tests COMMAND justdid_record_list_model_tests)

add_executable(justdid_replacement_tests test_replacement_transaction.cpp)
target_link_libraries(justdid_replacement_tests PRIVATE justdid_core Qt6::Core)
target_include_directories(justdid_replacement_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME justdid_replacement_tests COMMAND justdid_replacement_tests)

add_executable(justdid_legacy_root_tests test_legacy_root.cpp)
target_link_libraries(justdid_legacy_root_tests PRIVATE justdid_core Qt6::Core)
target_include_directories(justdid_legacy_root_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME justdid_legacy_root_tests COMMAND justdid_legacy_root_tests)

add_executable(justdid_state_history_tests test_state_history.cpp)
target_link_libraries(justdid_state_history_tests PRIVATE justdid_core Qt6::Core)
target_include_directories(justdid_state_history_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME justdid_state_history_tests COMMAND justdid_state_history_tests)
add_executable(justdid_http_transport_tests test_http_transport.cpp)
target_link_libraries(justdid_http_transport_tests PRIVATE justdid_service Qt6::Network)
target_include_directories(justdid_http_transport_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME justdid_http_transport_tests COMMAND justdid_http_transport_tests)
set_tests_properties(justdid_http_transport_tests PROPERTIES TIMEOUT 90)
add_executable(JustDidHttpFixture EXCLUDE_FROM_ALL http_fixture_main.cpp)
target_link_libraries(JustDidHttpFixture PRIVATE justdid_service Qt6::Core)
target_include_directories(JustDidHttpFixture PRIVATE ${CMAKE_SOURCE_DIR}/src)

add_executable(justdid_root_history_adoption_tests test_root_history_adoption.cpp)
target_link_libraries(justdid_root_history_adoption_tests PRIVATE justdid_core Qt6::Core)
target_include_directories(justdid_root_history_adoption_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME justdid_root_history_adoption_tests COMMAND justdid_root_history_adoption_tests)

# CTest executables use the same runtime dictionary layout as the app.
foreach(name IN ITEMS tokenizer index integration)
    add_executable(justdid_search_${name}_tests test_search_${name}.cpp)
    target_link_libraries(justdid_search_${name}_tests PRIVATE justdid_service Qt6::Core Qt6::Sql)
    target_include_directories(justdid_search_${name}_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
    add_test(NAME justdid_search_${name}_tests COMMAND justdid_search_${name}_tests)
endforeach()
# Single copy target prevents simultaneous writes by parallel test builds.
add_custom_target(justdid_test_search_dictionary ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:justdid_core_tests>/search-dictionary"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/third_party/cppjieba/dict/jieba.dict.utf8"
        "${CMAKE_SOURCE_DIR}/third_party/cppjieba/dict/hmm_model.utf8"
        "$<TARGET_FILE_DIR:justdid_core_tests>/search-dictionary"
    VERBATIM
)
foreach(name IN ITEMS tokenizer index integration)
    add_dependencies(justdid_search_${name}_tests justdid_test_search_dictionary)
endforeach()

# Optional repeatable synthetic performance measurement, never reads a real root.
add_executable(JustDidSearchBenchmark EXCLUDE_FROM_ALL search_benchmark.cpp)
target_link_libraries(JustDidSearchBenchmark PRIVATE justdid_core Qt6::Core Qt6::Sql)
target_include_directories(JustDidSearchBenchmark PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_dependencies(JustDidSearchBenchmark justdid_test_search_dictionary)

add_executable(justdid_search_summary_formatter_tests test_search_summary_formatter.cpp)
target_link_libraries(justdid_search_summary_formatter_tests PRIVATE justdid_ui Qt6::Gui)
target_include_directories(justdid_search_summary_formatter_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
add_test(NAME justdid_search_summary_formatter_tests COMMAND justdid_search_summary_formatter_tests)
set_tests_properties(justdid_search_summary_formatter_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
