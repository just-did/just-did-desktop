add_library(justdid_ui STATIC
    security/AppAccessController.cpp
    security/WindowsHello.cpp
    viewmodels/CalendarViewModel.cpp
    viewmodels/TimelineViewModel.cpp
    viewmodels/FloatingInputViewModel.cpp
    viewmodels/StorageViewModel.cpp
    viewmodels/StorageCleanupViewModel.cpp
    viewmodels/ConnectionViewModel.cpp
    viewmodels/ToastViewModel.cpp
    models/CalendarModel.cpp
    models/RecordListModel.cpp
    QRCodeProvider.cpp
    SearchSummaryFormatter.cpp
    qrcodegen.cpp
)

target_link_libraries(justdid_ui PUBLIC
    justdid_service
    Qt6::Core
    Qt6::Quick
    Qt6::Gui
)

if(WIN32)
    target_link_libraries(justdid_ui PRIVATE bcrypt wtsapi32 advapi32 runtimeobject windowsapp)
    target_compile_options(justdid_ui PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/utf-8>)
endif()

target_include_directories(justdid_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
