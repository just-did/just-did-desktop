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
