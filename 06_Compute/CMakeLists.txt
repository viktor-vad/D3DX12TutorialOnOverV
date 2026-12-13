
get_filename_component(TARGET_NAME ${CMAKE_CURRENT_SOURCE_DIR} NAME)

add_executable(${TARGET_NAME} main.cpp WindowMessageHook.cpp Application.h Application.cpp)
source_group("${TARGET_NAME}\\Sources" FILES main.cpp WindowMessageHook.cpp Application.cpp)
source_group("${TARGET_NAME}\\Headers" FILES Application.h)
set_property(TARGET ${TARGET_NAME} PROPERTY CXX_STANDARD 20)
target_link_libraries(${TARGET_NAME} PRIVATE SDL3::SDL3)
target_link_libraries(${TARGET_NAME} PRIVATE dxguid dxgi Microsoft::DirectX12-Layers Microsoft::DirectX12-Core Microsoft::DirectX-Headers Microsoft::DirectX-Guids Microsoft::DirectX12-Agility)
target_link_libraries(${TARGET_NAME} PRIVATE Microsoft::WinPixEventRuntime)
target_link_libraries(${TARGET_NAME} PRIVATE WIL::WIL)

find_package(Stb REQUIRED)
target_include_directories(${TARGET_NAME}  PRIVATE ${Stb_INCLUDE_DIR})

  find_package(imgui CONFIG REQUIRED)
  target_link_libraries(${TARGET_NAME} PRIVATE imgui::imgui)

target_compile_definitions(${TARGET_NAME} PRIVATE NOMINMAX WIN32_MEAN_AND_LEAN)

compile_shader_file(
    TARGET ${TARGET_NAME} 
    FILE ${CMAKE_CURRENT_SOURCE_DIR}/shaders/compute_texture.slang
    STAGE vertex
    ENTRY VSMain)

compile_shader_file(
    TARGET ${TARGET_NAME} 
    FILE ${CMAKE_CURRENT_SOURCE_DIR}/shaders/compute_texture.slang
    STAGE pixel
    ENTRY PSMain)

compile_shader_file(
    TARGET ${TARGET_NAME} 
    FILE ${CMAKE_CURRENT_SOURCE_DIR}/shaders/compute.slang
    STAGE compute
    ENTRY CSMain)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Assets")
    add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/Assets"
        "$<TARGET_FILE_DIR:${TARGET_NAME}>/Assets"
    )
endif()


if(TARGET Microsoft::DirectX12-Agility)
        add_custom_command(TARGET ${TARGET_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${TARGET_NAME}>/D3D12"
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_PROPERTY:Microsoft::DirectX12-Core,IMPORTED_LOCATION_RELEASE> $<TARGET_FILE_DIR:${TARGET_NAME}>/D3D12
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_PROPERTY:Microsoft::DirectX12-Layers,IMPORTED_LOCATION_DEBUG> $<TARGET_FILE_DIR:${TARGET_NAME}>/D3D12
           COMMAND_EXPAND_LISTS
        )
endif() 