cmake_minimum_required(VERSION 3.24)

foreach(var BUILD_DIR OUTPUT_DIR PLATFORM)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "Pass -D${var}=... to package.cmake")
  endif()
endforeach()
get_filename_component(BUILD_DIR "${BUILD_DIR}" ABSOLUTE)
get_filename_component(OUTPUT_DIR "${OUTPUT_DIR}" ABSOLUTE)

if(PLATFORM STREQUAL "windows-x86_64")
  set(executable basicboard.exe)
  set(extension zip)
  set(tar_options cf)
  set(archive_format --format=zip)
elseif(PLATFORM MATCHES "^(linux-x86_64|macos-arm64|macos-x86_64)$")
  set(executable basicboard)
  set(extension tar.gz)
  set(tar_options czf)
else()
  message(FATAL_ERROR "Unsupported release platform: ${PLATFORM}")
endif()

set(stage "${BUILD_DIR}/release-stage")
set(install_root "${stage}/${PLATFORM}")
file(REMOVE_RECURSE "${install_root}")
execute_process(
  COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}" --config Release --prefix "${install_root}"
  COMMAND_ERROR_IS_FATAL ANY)

set(binary "${install_root}/bin/${executable}")
execute_process(COMMAND "${binary}" --version
  OUTPUT_VARIABLE version_line OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT version_line MATCHES "^Basic Board ([0-9]+\\.[0-9]+\\.[0-9]+)$")
  message(FATAL_ERROR "Unexpected application version: ${version_line}")
endif()
set(stem "basicboard-v${CMAKE_MATCH_1}-${PLATFORM}")

if(DEFINED VCPKG_SHARE_DIR)
  set(license_dir "${install_root}/share/doc/basicboard/third-party")
  foreach(port curl openssl sqlite3 zlib)
    set(license "${VCPKG_SHARE_DIR}/${port}/copyright")
    if(EXISTS "${license}")
      file(MAKE_DIRECTORY "${license_dir}")
      file(COPY_FILE "${license}" "${license_dir}/${port}.txt")
    elseif(NOT port STREQUAL "zlib")
      message(FATAL_ERROR "Missing ${port} license in ${VCPKG_SHARE_DIR}")
    endif()
  endforeach()
endif()

if(PLATFORM MATCHES "^macos-")
  execute_process(COMMAND otool -L "${binary}"
    OUTPUT_VARIABLE dependencies COMMAND_ERROR_IS_FATAL ANY)
  string(REGEX MATCHALL "\n[ \t]+[^ \t\n]+" libraries "${dependencies}")
  foreach(library IN LISTS libraries)
    string(STRIP "${library}" library)
    if(NOT library MATCHES "^(/usr/lib/|/System/Library/)")
      message(FATAL_ERROR "Non-system macOS library in release package: ${library}")
    endif()
  endforeach()
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
file(REMOVE_RECURSE "${stage}/${stem}")
file(RENAME "${install_root}" "${stage}/${stem}")
execute_process(
  COMMAND "${CMAKE_COMMAND}" -E tar ${tar_options} "${OUTPUT_DIR}/${stem}.${extension}"
    ${archive_format} "${stem}"
  WORKING_DIRECTORY "${stage}"
  COMMAND_ERROR_IS_FATAL ANY)
message(STATUS "Packaged ${OUTPUT_DIR}/${stem}.${extension}")
