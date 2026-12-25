cmake_minimum_required(VERSION 3.22)

option(KITCHEN_SINK_WITH_NATS_ASIO "Enable the optional native nats_asio transport" OFF)

if (KITCHEN_SINK_WITH_NATS_ASIO AND NOT EMSCRIPTEN)
    list(APPEND VCPKG_MANIFEST_FEATURES nats-asio)
endif()

# Workaround for WASM: ensure CMake recognizes the 32-bit architecture to prevent find_package rejections
# Must be set BEFORE project() call
if (DEFINED ENV{EMSDK} OR EMSCRIPTEN OR CMAKE_TOOLCHAIN_FILE MATCHES "Emscripten")
    set(CMAKE_SIZEOF_VOID_P 4 CACHE INTERNAL "Check size of void*" FORCE)
    message(STATUS "WASM build detected - forcing 32-bit architecture")
endif()

project(KitchenSinkImgui VERSION 0.1.0 LANGUAGES CXX)
include(CTest)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND
    CMAKE_CXX_COMPILER_VERSION VERSION_LESS 14)
    message(FATAL_ERROR
        "GCC 14 or newer is required by the pinned sqlpp23 C++23 headers; "
        "configure with -DCMAKE_CXX_COMPILER=g++-14 or g++-15.")
endif()

# ImGui Bundle requires some specific setup
include(FetchContent)
FetchContent_Declare(
    imgui_bundle
    GIT_REPOSITORY https://github.com/pthom/imgui_bundle.git
    GIT_TAG        b56babf35d978a4dc7b94ff496ebf814a276cc24
)

# Enable FreeType for high-quality font rendering
set(HELLOIMGUI_USE_FREETYPE ON CACHE BOOL "" FORCE)
set(HELLOIMGUI_WITH_TEST_ENGINE OFF CACHE BOOL "" FORCE)

# Workaround for WASM: plutovg Config requires Threads
if (EMSCRIPTEN)
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
endif()

# Find plutosvg and its dependencies via vcpkg
message(STATUS "Searching for plutovg...")
find_package(plutovg CONFIG REQUIRED)
message(STATUS "Found plutovg: ${plutovg_DIR}")

message(STATUS "Searching for plutosvg...")
find_package(plutosvg CONFIG REQUIRED)
message(STATUS "Found plutosvg: ${plutosvg_DIR}")

# Create aliases so that imgui_bundle can find them by their short names
if (NOT TARGET plutosvg)
    add_library(plutosvg ALIAS plutosvg::plutosvg)
endif()
if (NOT TARGET plutovg)
    add_library(plutovg ALIAS plutovg::plutovg)
endif()

# Handle plutosvg and plutovg includes (prefer targets, but add paths if needed for older FetchContent patterns)
# Note: For WASM, these should be provided by the toolchain or fetched by FetchContent
if (NOT EMSCRIPTEN)
    # Only use these if not on Emscripten, and ideally these should be dynamic
    # find_package should handle this, but if vcpkg is used, it sets the include dirs
endif()

# Disable unused/problematic imgui_bundle components
set(IMGUI_BUNDLE_WITH_IMMVISION OFF CACHE BOOL "" FORCE)
set(IMMVISION_FETCH_OPENCV OFF CACHE BOOL "" FORCE)
set(IMGUI_BUNDLE_WITH_IMGUI_TEX_INSPECT OFF CACHE BOOL "" FORCE)
# imgui_rich_md adds -fwasm-exceptions to freetype/plutovg targets, which CMake rejects
# on vcpkg's imported ones; the app renders no markdown, so it can go without
if (EMSCRIPTEN OR VCPKG_TARGET_TRIPLET MATCHES "emscripten")
    set(IMGUI_RICHMD_WASM_EXCEPTIONS OFF CACHE BOOL "" FORCE)
endif()

# Enable Backends
set(HELLOIMGUI_USE_GLFW3 ON CACHE BOOL "" FORCE)
set(HELLOIMGUI_HAS_OPENGL3 ON CACHE BOOL "" FORCE)


# sqlpp23 requires a recent compiler (C++23)
set(BUILD_SQLITE3_CONNECTOR ON CACHE BOOL "" FORCE)
FetchContent_Declare(
    sqlpp23
    GIT_REPOSITORY https://github.com/rbock/sqlpp23.git
    GIT_TAG        fe28be1da87232df16bb89f9c19dad7fb375d119
)
set(MULTI_INDEX_LRU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(MULTI_INDEX_LRU_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    multi_index_lru
    GIT_REPOSITORY https://github.com/mrayva/multi_index_lru.git
    GIT_TAG        959abd86ecfb8cb353ccc565e95653557041286e
)
FetchContent_MakeAvailable(imgui_bundle sqlpp23 multi_index_lru)

if (KITCHEN_SINK_WITH_NATS_ASIO AND NOT EMSCRIPTEN)
    set(NATS_ASIO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(NATS_ASIO_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
    set(NATS_ASIO_INSTALL ON CACHE BOOL "" FORCE)
    FetchContent_Declare(
        nats_asio
        GIT_REPOSITORY https://github.com/mrayva/nats_asio.git
        GIT_TAG 4a1a3998ceda8647d460abe1e54488e1e771090c
    )
    FetchContent_MakeAvailable(nats_asio)
endif()

# NATS Client logic
if (EMSCRIPTEN)
    set(NATS_SOURCES nats_client_wasm.cpp)
else()
    set(NATS_SOURCES nats_client_native.cpp)
    find_package(OpenSSL REQUIRED)
    find_package(cnats CONFIG REQUIRED)
    # cnats exports different target names on different platforms
    if (TARGET cnats::nats_static)
        set(CNATS_TARGET cnats::nats_static)
        message(STATUS "Using cnats::nats_static target")
    elseif (TARGET cnats::nats)
        set(CNATS_TARGET cnats::nats)
        message(STATUS "Using cnats::nats target")
    else()
        message(FATAL_ERROR "cnats package found but no usable target (tried cnats::nats_static and cnats::nats)")
    endif()
endif()

add_executable(${PROJECT_NAME} main.cpp ${NATS_SOURCES})

if (KITCHEN_SINK_WITH_NATS_ASIO AND NOT EMSCRIPTEN)
    target_sources(${PROJECT_NAME} PRIVATE database/nats_asio_flexbuffer_transport.cpp)
    target_compile_definitions(${PROJECT_NAME} PRIVATE KITCHEN_SINK_WITH_NATS_ASIO=1)
    target_link_libraries(${PROJECT_NAME} PRIVATE nats_asio::nats_asio)

    add_executable(nats_asio_flexbuffer_e2e
        tests/nats_asio_flexbuffer_e2e.cpp
        database/nats_asio_flexbuffer_transport.cpp)
    target_include_directories(nats_asio_flexbuffer_e2e PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(nats_asio_flexbuffer_e2e PRIVATE FLATBUFFERS_LOCALE_INDEPENDENT=0)
    target_link_libraries(nats_asio_flexbuffer_e2e PRIVATE
        imgui flatbuffers::flatbuffers nats_asio::nats_asio)
    add_test(NAME nats_asio_flexbuffer_e2e COMMAND nats_asio_flexbuffer_e2e)

    add_executable(nats_asio_server_restart_e2e
        tests/nats_asio_server_restart_e2e.cpp
        database/nats_asio_flexbuffer_transport.cpp)
    target_include_directories(nats_asio_server_restart_e2e PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_definitions(nats_asio_server_restart_e2e PRIVATE FLATBUFFERS_LOCALE_INDEPENDENT=0)
    target_link_libraries(nats_asio_server_restart_e2e PRIVATE
        imgui flatbuffers::flatbuffers nats_asio::nats_asio)
    add_test(
        NAME nats_asio_server_restart_e2e
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_nats_asio_server_restart.sh
                $<TARGET_FILE:nats_asio_server_restart_e2e>)
endif()

# Link against imgui_bundle.
target_link_libraries(${PROJECT_NAME} PRIVATE imgui_bundle)

# Assets handling for HelloImGui
# This will copy assets to the build directory and handle them for WASM
if (EMSCRIPTEN)
    # The standard way to get .html output in CMake + Emscripten
    set_target_properties(${PROJECT_NAME} PROPERTIES SUFFIX ".html")

    # Add essential Emscripten link options
    target_link_options(${PROJECT_NAME} PRIVATE
        "-sUSE_GLFW=3"
        "-sASSERTIONS=1"
        "-sEXPORTED_RUNTIME_METHODS=['UTF8ToString','stringToUTF8', 'lengthBytesUTF8']"
        "-sEXPORTED_FUNCTIONS=['_OnNatsMessageJS','_OnNatsStatusJS','_OnNatsErrorJS','_main', '_malloc', '_free']"
        "--preload-file" "${CMAKE_CURRENT_SOURCE_DIR}/assets@assets"
    )
endif()

# If you have an assets folder, HelloImGui can use it automatically
# if (EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
#     hello_imgui_add_assets(${PROJECT_NAME} "${CMAKE_CURRENT_SOURCE_DIR}/assets")
# endif()

# Link plutosvg and plutovg via imported targets
target_link_libraries(${PROJECT_NAME} PRIVATE plutosvg::plutosvg plutovg::plutovg freetype)



# Link against reaction
find_package(reaction CONFIG REQUIRED)
target_link_libraries(${PROJECT_NAME} PRIVATE reaction::reaction)

# parallel-hashmap (header-only, works on all platforms including WASM)
find_path(PHMAP_INCLUDE_DIR "parallel_hashmap/phmap.h" REQUIRED)
target_include_directories(${PROJECT_NAME} PRIVATE ${PHMAP_INCLUDE_DIR})

# Link against faker-cxx for realistic sample data
find_package(faker-cxx CONFIG REQUIRED)
target_link_libraries(${PROJECT_NAME} PRIVATE faker-cxx::faker-cxx)

# Link against sqlpp23 and its sqlite3 connector
# sqlpp23::sqlite3 requires sqlite3 to be found
find_package(SQLite3 REQUIRED)
find_package(flatbuffers CONFIG REQUIRED)
target_link_libraries(${PROJECT_NAME} PRIVATE sqlpp23 sqlpp23_sqlite3)
target_link_libraries(${PROJECT_NAME} PRIVATE multi_index_lru::multi_index_lru)
target_link_libraries(${PROJECT_NAME} PRIVATE flatbuffers::flatbuffers)
# The vcpkg Emscripten archive is built without ClassicLocale; use the
# portable libc conversion functions in consumers as well.
target_compile_definitions(${PROJECT_NAME} PRIVATE FLATBUFFERS_LOCALE_INDEPENDENT=0)

# Link NATS for native (cnats is found above in the NATS Client logic section)
if (NOT EMSCRIPTEN)
    target_link_libraries(${PROJECT_NAME} PRIVATE ${CNATS_TARGET})
endif()



# The bundle already includes glfw and glad, but if you need them explicitly:
# find_package(glfw3 CONFIG REQUIRED)
# target_link_libraries(${PROJECT_NAME} PRIVATE glfw)

if (BUILD_TESTING AND NOT EMSCRIPTEN)
    add_executable(smoke_nats_lifecycle tests/smoke_nats_lifecycle.cpp nats_client_native.cpp)
    target_include_directories(smoke_nats_lifecycle PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(smoke_nats_lifecycle PRIVATE ${CNATS_TARGET})
    add_test(NAME smoke_nats_lifecycle COMMAND smoke_nats_lifecycle)

    add_executable(selection_stability_test tests/selection_stability_test.cpp)
    target_include_directories(selection_stability_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_include_directories(selection_stability_test PRIVATE ${PHMAP_INCLUDE_DIR})
    target_link_libraries(selection_stability_test PRIVATE imgui reaction::reaction)
    add_test(NAME selection_stability_test COMMAND selection_stability_test)

    add_executable(async_table_refresh_error_test tests/async_table_refresh_error_test.cpp)
    target_include_directories(async_table_refresh_error_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(async_table_refresh_error_test PRIVATE imgui)
    add_test(NAME async_table_refresh_error_test COMMAND async_table_refresh_error_test)

    add_executable(flexbuffer_table_widget_test tests/flexbuffer_table_widget_test.cpp)
    target_include_directories(flexbuffer_table_widget_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(flexbuffer_table_widget_test PRIVATE imgui flatbuffers::flatbuffers)
    target_compile_definitions(flexbuffer_table_widget_test PRIVATE FLATBUFFERS_LOCALE_INDEPENDENT=0)
    add_test(NAME flexbuffer_table_widget_test COMMAND flexbuffer_table_widget_test)

    add_executable(multi_select_test tests/multi_select_test.cpp)
    add_executable(market_data_range_test tests/market_data_range_test.cpp)
    add_executable(table_refresh_race_test tests/table_refresh_race_test.cpp)
    add_executable(visible_rows_test tests/visible_rows_test.cpp)
    add_executable(sort_test tests/sort_test.cpp)
    add_executable(grid_test tests/grid_test.cpp)
    add_executable(grid_selection_test tests/grid_selection_test.cpp)
    add_executable(grid_editing_test tests/grid_editing_test.cpp)
    add_executable(grid_server_test tests/grid_server_test.cpp)
    add_executable(cell_icon_test tests/cell_icon_test.cpp)
    foreach(t multi_select_test market_data_range_test table_refresh_race_test visible_rows_test sort_test grid_test grid_selection_test grid_editing_test grid_server_test cell_icon_test)
        target_include_directories(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PHMAP_INCLUDE_DIR})
        target_compile_definitions(${t} PRIVATE FLATBUFFERS_LOCALE_INDEPENDENT=0)
        add_test(NAME ${t} COMMAND ${t})
    endforeach()
    target_link_libraries(multi_select_test PRIVATE imgui flatbuffers::flatbuffers)
    target_link_libraries(visible_rows_test PRIVATE imgui)
    target_link_libraries(sort_test PRIVATE imgui flatbuffers::flatbuffers)
    target_link_libraries(grid_test PRIVATE imgui flatbuffers::flatbuffers)
    target_link_libraries(grid_selection_test PRIVATE imgui)
    target_link_libraries(grid_editing_test PRIVATE imgui)
    target_link_libraries(grid_server_test PRIVATE imgui)
    target_link_libraries(cell_icon_test PRIVATE imgui flatbuffers::flatbuffers)
    target_link_libraries(market_data_range_test PRIVATE imgui multi_index_lru::multi_index_lru)
    target_link_libraries(table_refresh_race_test PRIVATE imgui flatbuffers::flatbuffers reaction::reaction)
    set_tests_properties(market_data_range_test PROPERTIES TIMEOUT 20)

    add_executable(foo_updates_test tests/foo_updates_test.cpp)
    target_include_directories(foo_updates_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(foo_updates_test PRIVATE SQLite::SQLite3 sqlpp23 sqlpp23_sqlite3)
    add_test(NAME foo_updates_test COMMAND foo_updates_test)

    add_executable(benchmark_async_table_paths tests/benchmark_async_table_paths.cpp)
    target_include_directories(benchmark_async_table_paths PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(benchmark_async_table_paths PRIVATE imgui SQLite::SQLite3 sqlpp23_sqlite3 multi_index_lru::multi_index_lru)
endif()

if (BUILD_TESTING AND EMSCRIPTEN)
    add_library(smoke_wasm_nats_glue OBJECT nats_client_wasm.cpp)
    add_executable(smoke_wasm_nats_runtime tests/smoke_wasm_nats_runtime.cpp nats_client_wasm.cpp)
    target_include_directories(smoke_wasm_nats_runtime PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    set_target_properties(smoke_wasm_nats_runtime PROPERTIES SUFFIX ".js")
    target_link_options(smoke_wasm_nats_runtime PRIVATE
        "-sENVIRONMENT=node"
        "-sEXIT_RUNTIME=1"
    )

    if (CMAKE_CROSSCOMPILING_EMULATOR)
        add_test(NAME smoke_wasm_nats_runtime
                 COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:smoke_wasm_nats_runtime>)
    else()
        find_program(NODE_EXECUTABLE node)
        if (NODE_EXECUTABLE)
            add_test(NAME smoke_wasm_nats_runtime
                     COMMAND ${NODE_EXECUTABLE} $<TARGET_FILE:smoke_wasm_nats_runtime>)
        endif()
    endif()

    add_custom_target(smoke_wasm_build DEPENDS smoke_wasm_nats_glue smoke_wasm_nats_runtime)
endif()
