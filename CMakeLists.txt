cmake_minimum_required(VERSION 3.14)
project(lwbackup VERSION 1.0.0 LANGUAGES CXX)

# Set C++17 standard
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Add compiler warnings
add_compile_options(-Wall -Wextra -Wpedantic)

# Include directories
include_directories(${CMAKE_SOURCE_DIR}/include)

# Find required packages
find_package(Threads REQUIRED)

# Find MySQL client library
find_path(MYSQL_INCLUDE_DIR mysql/mysql.h
    PATHS /usr/include /usr/local/include
)

find_library(MYSQL_LIBRARY
    NAMES mysqlclient mariadbclient perconaserverclient
    PATHS /usr/lib /usr/local/lib /usr/lib/x86_64-linux-gnu
)

if(NOT MYSQL_INCLUDE_DIR OR NOT MYSQL_LIBRARY)
    message(FATAL_ERROR "MySQL client library not found. Please install one of: libmysqlclient-dev, mariadb-client-dev, or libperconaserverclient21-dev")
endif()

include_directories(${MYSQL_INCLUDE_DIR})

# Collect source files
file(GLOB_RECURSE SOURCES
    "${CMAKE_SOURCE_DIR}/src/*.cpp"
    "${CMAKE_SOURCE_DIR}/modules/*.cpp"
)

file(GLOB_RECURSE HEADERS
    "${CMAKE_SOURCE_DIR}/include/*.h"
)

# Create executable
add_executable(lwbackup ${SOURCES} ${HEADERS})

# Link libraries
target_link_libraries(lwbackup
    PRIVATE
    Threads::Threads
    stdc++fs  # For filesystem library on older compilers
    ${MYSQL_LIBRARY}
)

# Install targets
install(TARGETS lwbackup DESTINATION bin)
install(FILES config/app.conf DESTINATION etc/lwbackup)

# Build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# Enable debugging symbols in Debug mode
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_options(-g)
endif()
