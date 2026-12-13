cmake_minimum_required(VERSION 3.16)
project(MultiClientMailSystem VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)
if(APPLE AND NOT OPENSSL_ROOT_DIR)
  foreach(dir /opt/homebrew/opt/openssl@3 /usr/local/opt/openssl@3 /opt/homebrew/opt/openssl /usr/local/opt/openssl)
    if(EXISTS ${dir}/include/openssl/ssl.h)
      set(OPENSSL_ROOT_DIR ${dir})
      break()
    endif()
  endforeach()
endif()
find_package(OpenSSL 3)
if(NOT OPENSSL_FOUND)
  message(FATAL_ERROR "OpenSSL 3 or newer was not found. Install it with "
                      "'brew install openssl@3' (macOS) or 'sudo apt install libssl-dev' (Ubuntu/Debian), "
                      "or pass -DOPENSSL_ROOT_DIR=/path/to/openssl.")
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_library(mailcore STATIC
  src/common/strings.cpp
  src/common/base64.cpp
  src/common/message.cpp
  src/common/net.cpp
  src/common/logger.cpp
  src/common/config.cpp
  src/common/spam_filter.cpp
  src/common/sha256.cpp
  src/common/tls.cpp
  src/storage/mailbox_storage.cpp
  src/storage/mailbox_manager.cpp
  src/protocols/smtp_handler.cpp
  src/protocols/pop3_handler.cpp
  src/protocols/imap_handler.cpp
  src/server/client_session.cpp
  src/server/mail_server.cpp
  src/clients/smtp_client.cpp
  src/clients/pop3_client.cpp
  src/clients/imap_client.cpp
  src/clients/display.cpp
)
target_include_directories(mailcore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mailcore PUBLIC Threads::Threads OpenSSL::SSL OpenSSL::Crypto)

add_executable(mail_server src/server/main.cpp)
target_link_libraries(mail_server PRIVATE mailcore)

add_executable(smtp_client src/clients/smtp_main.cpp)
target_link_libraries(smtp_client PRIVATE mailcore)

add_executable(pop3_client src/clients/pop3_main.cpp)
target_link_libraries(pop3_client PRIVATE mailcore)

add_executable(imap_client src/clients/imap_main.cpp)
target_link_libraries(imap_client PRIVATE mailcore)

add_executable(wire_tap tools/wire_tap.cpp)
target_link_libraries(wire_tap PRIVATE mailcore)

add_executable(mail_benchmark benchmarks/mail_benchmark.cpp)
target_link_libraries(mail_benchmark PRIVATE mailcore)

add_executable(spam_eval benchmarks/spam_eval.cpp)
target_link_libraries(spam_eval PRIVATE mailcore)

enable_testing()

add_executable(unit_tests tests/unit/unit_tests.cpp)
target_include_directories(unit_tests PRIVATE tests)
target_link_libraries(unit_tests PRIVATE mailcore)

add_executable(integration_tests tests/integration/integration_tests.cpp)
target_include_directories(integration_tests PRIVATE tests)
target_link_libraries(integration_tests PRIVATE mailcore)

add_executable(docker_integration_test tests/integration/docker_integration_test.cpp)
target_link_libraries(docker_integration_test PRIVATE mailcore)

add_test(NAME unit_tests COMMAND unit_tests)
add_test(NAME integration_tests COMMAND integration_tests)
add_test(NAME spam_evaluation
         COMMAND spam_eval
                 --config ${CMAKE_CURRENT_SOURCE_DIR}/config/server.conf
                 --dataset ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/spam/evaluation.txt)
set_tests_properties(integration_tests PROPERTIES TIMEOUT 300)
