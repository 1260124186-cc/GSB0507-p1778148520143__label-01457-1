cmake_minimum_required(VERSION 3.14)
project(ssh_http_proxy C)

set(CMAKE_C_STANDARD 11)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBSSH REQUIRED libssh)
pkg_check_modules(LIBEVENT REQUIRED libevent)
pkg_check_modules(LIBCURL REQUIRED libcurl)

add_executable(ssh_http_proxy
  src/main.c
  src/ssh_tunnel.c
  src/proxy_server.c
  src/logger.c
)

target_include_directories(ssh_http_proxy PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${LIBSSH_INCLUDE_DIRS}
  ${LIBEVENT_INCLUDE_DIRS}
  ${LIBCURL_INCLUDE_DIRS}
)

find_package(Threads REQUIRED)

target_link_libraries(ssh_http_proxy
  ${LIBSSH_LIBRARIES}
  ${LIBEVENT_LIBRARIES}
  ${LIBCURL_LIBRARIES}
  Threads::Threads
)

target_compile_options(ssh_http_proxy PRIVATE ${LIBSSH_CFLAGS_OTHER} ${LIBEVENT_CFLAGS_OTHER} ${LIBCURL_CFLAGS_OTHER})
