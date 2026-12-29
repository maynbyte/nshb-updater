cmake_minimum_required(VERSION 3.16)
project(nshb_updater LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(nshb_core STATIC
    source/core/types.cpp
    source/core/sha256.cpp
    source/core/json.cpp
    source/core/path_utils.cpp
    source/core/nro_parser.cpp
    source/core/version.cpp
    source/core/scanner.cpp
    source/core/catalog.cpp
    source/core/github_client.cpp
    source/core/eligibility.cpp
    source/core/state_store.cpp
    source/core/updater.cpp
    source/platform/posix_fs.cpp
    source/platform/curl_http.cpp
    source/platform/switch_runtime.cpp
    source/ui/app_controller.cpp
    source/ui/console_renderer.cpp
)

target_include_directories(nshb_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/source)
target_compile_options(nshb_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(nshb-updater-desktop source/main.cpp)
target_link_libraries(nshb-updater-desktop PRIVATE nshb_core)
target_compile_options(nshb-updater-desktop PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()

add_library(nshb_test_helpers STATIC tests/test_helpers.cpp)
target_include_directories(nshb_test_helpers PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/source ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(nshb_test_helpers PUBLIC nshb_core)
target_compile_definitions(nshb_test_helpers PUBLIC
    NSHB_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

function(add_nshb_test target_name source_file)
    add_executable(${target_name} ${source_file})
    target_link_libraries(${target_name} PRIVATE nshb_test_helpers)
    target_compile_options(${target_name} PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME ${target_name} COMMAND ${target_name})
endfunction()

add_nshb_test(test_m1_scanner tests/test_m1_scanner.cpp)
add_nshb_test(test_m2_catalog_version tests/test_m2_catalog_version.cpp)
add_nshb_test(test_m3_online_ui tests/test_m3_online_ui.cpp)
add_nshb_test(test_m4_download_backup tests/test_m4_download_backup.cpp)
add_nshb_test(test_m5_journal_rollback tests/test_m5_journal_rollback.cpp)
add_nshb_test(test_catalog_validator tests/test_catalog_validator.cpp)
add_nshb_test(test_backup_integrity tests/test_backup_integrity.cpp)
