add_library(justdid_service STATIC
    ReportService.cpp
    SyncService.cpp
    HttpServer.cpp
    SnapshotArchive.cpp
    LocalBackup.cpp
    MigrationPackage.cpp
    MigrationHttpServer.cpp
    MigrationSession.cpp
)

target_link_libraries(justdid_service PUBLIC
    justdid_core
    Qt6::Core
    Qt6::Gui
    Qt6::Network
    Qt6::HttpServer
    MINIZIP::minizip
)

target_include_directories(justdid_service PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

if(WIN32)
    target_link_libraries(justdid_service PRIVATE crypt32 ncrypt)
endif()
