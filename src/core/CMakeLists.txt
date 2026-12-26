add_library(justdid_core STATIC
    AppCore.cpp
    ConfigManager.cpp
    LogManager.cpp
    DatabaseManager.cpp
    FileManager.cpp
    DataManager.cpp
    SearchTokenizer.cpp
    SearchIndex.cpp
    SearchController.cpp
    MigrationStore.cpp
    RootManagementLock.cpp
    RootHistoryAdoption.cpp
    ReplacementTransaction.cpp
    TransferData.cpp
)

target_link_libraries(justdid_core PUBLIC
    justdid_common
    Qt6::Core
    Qt6::Sql
    yaml-cpp::yaml-cpp
)

target_include_directories(justdid_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# Pinned offline dictionary-based segmentation; no new DLL or service.
target_include_directories(justdid_core PRIVATE "${CMAKE_SOURCE_DIR}/third_party/cppjieba/include")
