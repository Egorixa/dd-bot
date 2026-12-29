cmake_minimum_required(VERSION 3.24)
project(ddbot LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(DDBOT_SANITIZE "Build with address and undefined behaviour sanitizers" OFF)

find_package(CURL REQUIRED)
find_package(SQLite3 REQUIRED)
# New versions of CMake have renamed the target.
if(TARGET SQLite3::SQLite3)
  set(sqlite_target SQLite3::SQLite3)
else()
  set(sqlite_target SQLite::SQLite3)
endif()

# System package if there is one (Ubuntu: nlohmann-json3-dev), pinned download otherwise.
find_package(nlohmann_json 3.11 QUIET)
if(NOT nlohmann_json_FOUND)
  include(FetchContent)
  FetchContent_Declare(json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d)
  FetchContent_MakeAvailable(json)
endif()

add_library(ddbot_core STATIC 
  src/backup.cpp src/bot.cpp src/bot_app.cpp src/config.cpp src/format.cpp src/msk_time.cpp src/store.cpp
  src/telegram.cpp)
target_include_directories(ddbot_core PUBLIC src)
target_link_libraries(ddbot_core PUBLIC CURL::libcurl ${sqlite_target} nlohmann_json::nlohmann_json)
target_compile_options(ddbot_core PUBLIC -Wall -Wextra -Wpedantic -Wshadow)
if(DDBOT_SANITIZE)
  target_compile_options(ddbot_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(ddbot_core PUBLIC -fsanitize=address,undefined)
endif()

add_executable(ddbot src/main.cpp)
target_link_libraries(ddbot PRIVATE ddbot_core)

enable_testing()
add_executable(unit_tests tests/unit_tests.cpp tests/backup_tests.cpp tests/bot_tests.cpp)
target_link_libraries(unit_tests PRIVATE ddbot_core)
add_test(NAME unit COMMAND unit_tests)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME integration
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/integration_test.py $<TARGET_FILE:ddbot>)
set_tests_properties(integration PROPERTIES TIMEOUT 60)
