add_library(justdid_service STATIC
    ReportService.cpp
    SyncService.cpp
    HttpServer.cpp
    HttpRequestParser.cpp
    HttpConnection.cpp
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
    MINIZIP::minizip
)

target_link_libraries(justdid_service PRIVATE justdid_llhttp)

target_include_directories(justdid_service PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

if(WIN32)
    target_link_libraries(justdid_service PRIVATE crypt32 ncrypt)
    target_compile_options(justdid_service PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
endif()
