cmake_minimum_required(VERSION 3.25)
project(Vise_RPC_V2 VERSION 0.4.1 LANGUAGES C CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Vise_RPC_V2 requires Windows x64 and MSVC.")
endif()
if(CMAKE_GENERATOR_PLATFORM AND NOT CMAKE_GENERATOR_PLATFORM STREQUAL "x64")
    message(FATAL_ERROR "Configure the Visual Studio generator with -A x64.")
endif()
if(NOT DEFINED VISE_SDK AND DEFINED ENV{VISE_SDK})
    set(VISE_SDK "$ENV{VISE_SDK}" CACHE PATH "VISE SDK root")
endif()
if(NOT VISE_SDK OR NOT EXISTS "${VISE_SDK}/include/vise_game.hpp" OR
   NOT EXISTS "${VISE_SDK}/include/vise_story.hpp")
    message(FATAL_ERROR "Set VISE_SDK to the installed VISE SDK root.")
endif()
find_package(VISE 0.1 CONFIG REQUIRED
    PATHS "${VISE_SDK}/lib/cmake/VISE" NO_DEFAULT_PATH)
if(NOT TARGET vise::sdk_cpp)
    message(FATAL_ERROR "The installed VISE package lacks vise::sdk_cpp.")
endif()

add_library(Vise_RPC_V2 SHARED
    src/Vise_RPC_V2_rpc.c
    src/Vise_RPC_V2_plugin.cpp
)
target_link_libraries(Vise_RPC_V2 PRIVATE vise::sdk_cpp)
target_include_directories(Vise_RPC_V2 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_definitions(Vise_RPC_V2 PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_features(Vise_RPC_V2 PRIVATE cxx_std_20)
target_compile_options(Vise_RPC_V2 PRIVATE
    $<$<COMPILE_LANGUAGE:C>:/W3>
    $<$<COMPILE_LANGUAGE:CXX>:/W4>
    $<$<COMPILE_LANGUAGE:CXX>:/permissive->
    $<$<COMPILE_LANGUAGE:CXX>:/EHsc>
    /utf-8
)
target_link_options(Vise_RPC_V2 PRIVATE /INCREMENTAL:NO)
set_target_properties(Vise_RPC_V2 PROPERTIES
    PREFIX "" OUTPUT_NAME "Vise_RPC_V2" SUFFIX ".asi"
    C_STANDARD 11 C_STANDARD_REQUIRED YES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES
)
add_custom_target(Vise_RPC_V2_station_config
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:Vise_RPC_V2>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/Vise_RPC_V2_RadioStations.txt"
        "$<TARGET_FILE_DIR:Vise_RPC_V2>/Vise_RPC_V2_RadioStations.txt"
    VERBATIM
)
add_dependencies(Vise_RPC_V2 Vise_RPC_V2_station_config)

option(VISE_RPC_V2_BUILD_TESTS "Build offline tests" OFF)
if(VISE_RPC_V2_BUILD_TESTS)
    enable_testing()
    add_executable(Vise_RPC_V2_tests tests/Vise_RPC_V2_tests.c)
    target_include_directories(Vise_RPC_V2_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_definitions(Vise_RPC_V2_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(Vise_RPC_V2_tests PRIVATE /utf-8)
    add_test(NAME Vise_RPC_V2_tests COMMAND Vise_RPC_V2_tests)
endif()
