cmake_minimum_required(VERSION 3.21...3.31)

project(qore-nats-module)

set(VERSION_MAJOR 1)
set(VERSION_MINOR 2)
set(VERSION_PATCH 2)

set(PROJECT_VERSION "${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}")

if (${CMAKE_VERSION} VERSION_GREATER_EQUAL "3.12.0")
    cmake_policy(SET CMP0074 NEW)

    if (${CMAKE_VERSION} VERSION_GREATER_EQUAL "3.18.0")
        cmake_policy(SET CMP0053 NEW)
    endif()
endif()

cmake_policy(SET CMP0042 NEW)

if (UNIX AND NOT APPLE)
    set(LINUX TRUE)
endif()

list(APPEND QORE_DOXYGEN_MODULES DataProvider ConnectionProvider)
find_package(Qore 3.0 REQUIRED)

# Find nats.c library: an installed one is used if it was built with the module's fixes (see
# cmake/NatsSourcePatches.cmake, cmake/PatchNatsSources.cmake), which define the symbols checked below; otherwise, or
# if NATS_USE_BUNDLED is set, the pinned release is fetched and built with them.  NATS_USE_UNPATCHED_SYSTEM_LIBRARY
# uses an installed library without them, which keeps the races that they fix: closing a connection whose
# microservice endpoint the client closed when it was subscribed never returns, and a small leak at exit.
option(NATS_USE_BUNDLED "build the pinned nats.c release with the module's fixes, also if nats.c is installed" OFF)
option(NATS_USE_UNPATCHED_SYSTEM_LIBRARY
    "use an installed nats.c without the module's fixes (a close of a connection can hang)" OFF)
# whether nats.c verifies the host name of each server that it connects to with TLS (built with
# NATS_BUILD_TLS_FORCE_HOST_VERIFY, its default): the bundled build always does; for an installed library it cannot be
# told, so it is assumed not to, unless this option is set; the module then verifies one expected host name for all
# servers (see the "TLS URLs" section of the TLS guide)
option(NATS_SYSTEM_LIBRARY_VERIFIES_HOSTS
    "the installed nats.c was built with NATS_BUILD_TLS_FORCE_HOST_VERIFY (host name verification of every server)"
    OFF)
set(QORE_NATS_FORCED_HOST_VERIFY ${NATS_SYSTEM_LIBRARY_VERIFIES_HOSTS})
set(NATS_PATCH_SYMBOLS qore_nats_micro_endpoint_subscribed_hook qore_nats_gc_thread_exit_hook)
if(NOT NATS_USE_BUNDLED)
    find_path(NATS_INCLUDE_DIR nats/nats.h)
    find_library(NATS_LIBRARY NAMES nats)
    if(NATS_INCLUDE_DIR AND NATS_LIBRARY)
        # the symbols that the module's fixes define, in the library's symbol table (the dynamic one of a shared
        # library)
        set(nats_symbols "")
        if(NOT CMAKE_NM)
            message(STATUS "no nm tool was found (CMAKE_NM), so the installed nats.c (${NATS_LIBRARY}) cannot be "
                "checked for the module's fixes")
        else()
            execute_process(COMMAND "${CMAKE_NM}" -g "${NATS_LIBRARY}" OUTPUT_VARIABLE nats_symbols
                ERROR_QUIET)
            if(NOT APPLE AND NATS_LIBRARY MATCHES "\\.so(\\.|$)")
                execute_process(COMMAND "${CMAKE_NM}" -D "${NATS_LIBRARY}" OUTPUT_VARIABLE nats_dynamic_symbols
                    ERROR_QUIET)
                string(APPEND nats_symbols "${nats_dynamic_symbols}")
            endif()
        endif()
        set(nats_patched TRUE)
        foreach(symbol IN LISTS NATS_PATCH_SYMBOLS)
            string(FIND "${nats_symbols}" "${symbol}" pos)
            if(pos EQUAL -1)
                set(nats_patched FALSE)
            endif()
        endforeach()
        if(nats_patched)
            message(STATUS "the installed nats.c has the module's fixes: ${NATS_LIBRARY}")
        elseif(NATS_USE_UNPATCHED_SYSTEM_LIBRARY)
            message(WARNING "the installed nats.c (${NATS_LIBRARY}) does not have the module's fixes "
                "(cmake/NatsSourcePatches.cmake); it is used as NATS_USE_UNPATCHED_SYSTEM_LIBRARY is set: closing a "
                "connection whose microservice endpoint the client closed at the moment it was subscribed never "
                "returns, and objects released while the library is closed at exit are lost")
        else()
            message(STATUS "the installed nats.c (${NATS_LIBRARY}) does not have the module's fixes; the bundled "
                "nats.c is built instead (set NATS_USE_UNPATCHED_SYSTEM_LIBRARY to use the installed one, with the "
                "races that the fixes remove)")
            set(NATS_USE_BUNDLED ON)
        endif()
    endif()
endif()
if(NATS_USE_BUNDLED OR NOT NATS_INCLUDE_DIR OR NOT NATS_LIBRARY)
    # the release that the bundled build uses; cmake/NatsSourcePatches.cmake supports it
    set(QORE_NATS_BUNDLED_VERSION 3.12.0)
    message(STATUS "using the bundled nats.c: fetching v${QORE_NATS_BUNDLED_VERSION} from GitHub")
    include(FetchContent)
    set(NATS_BUILD_STREAMING OFF CACHE BOOL "" FORCE)
    set(NATS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    # the bundled build verifies the host name of every server that it connects to with TLS
    set(NATS_BUILD_TLS_FORCE_HOST_VERIFY ON CACHE BOOL "" FORCE)
    set(QORE_NATS_FORCED_HOST_VERIFY ON)
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    # Build static only to avoid target name conflict with our "nats" module
    set(NATS_BUILD_LIB_SHARED OFF CACHE BOOL "" FORCE)
    set(NATS_BUILD_LIB_STATIC ON CACHE BOOL "" FORCE)
    # Static lib must be built with -fPIC since it's linked into our shared module
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    FetchContent_Declare(
        nats_c
        GIT_REPOSITORY https://github.com/nats-io/nats.c.git
        GIT_TAG        v${QORE_NATS_BUNDLED_VERSION}
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(nats_c)
    include(cmake/PrepareNatsSources.cmake)
    qore_prepare_nats_sources("${nats_c_SOURCE_DIR}" ${QORE_NATS_BUNDLED_VERSION})

    # v3.12.0 already guards the microservice error counter against NULL errors.
    # nats.c source puts headers in src/nats.h, but installed layout is nats/nats.h.
    # Create a symlink so #include <nats/nats.h> works from the source tree.
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/nats_include")
    file(CREATE_LINK "${nats_c_SOURCE_DIR}/src" "${CMAKE_CURRENT_BINARY_DIR}/nats_include/nats" SYMBOLIC)
    set(NATS_INCLUDE_DIR "${CMAKE_CURRENT_BINARY_DIR}/nats_include")
    set(NATS_LIBRARY nats_static)
else()
    message(STATUS "Found nats.c: ${NATS_LIBRARY}")
    message(STATUS "nats.c include dir: ${NATS_INCLUDE_DIR}")
endif()

# Check for C++17
include(CheckCXXCompilerFlag)
CHECK_CXX_COMPILER_FLAG("-std=c++17" COMPILER_SUPPORTS_CXX17)
if(COMPILER_SUPPORTS_CXX17)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++17")
else()
    message(FATAL_ERROR "The compiler ${CMAKE_CXX_COMPILER} has no C++17 support. Please use a different C++ compiler.")
endif()

set(QPP_SRC
    src/QC_NatsConnection.qpp
    src/QC_NatsMsg.qpp
    src/QC_NatsSubscription.qpp
    src/QC_JetStreamContext.qpp
    src/QC_NatsKeyValueWatcher.qpp
    src/QC_NatsKeyValueStore.qpp
    src/QC_NatsMicroService.qpp
    src/QC_NatsMicroGroup.qpp
)

set(CPP_SRC
    src/nats-module.cpp
    src/NatsHelper.cpp
    src/QoreNatsConnection.cpp
    src/QoreNatsSubscription.cpp
    src/QoreNatsJetStream.cpp
    src/QoreNatsKVStore.cpp
    src/QoreNatsKVWatcher.cpp
    src/QoreNatsMicroService.cpp
    src/QoreNatsMicroGroup.cpp
)

qore_wrap_qpp_value(QPP_SOURCES METALIST QPP_META_SRC ${QPP_SRC})

foreach (it ${QPP_SOURCES})
    GET_FILENAME_COMPONENT(_outfile ${it} NAME_WE)
    set(QPP_DOX ${QPP_DOX} ${CMAKE_CURRENT_BINARY_DIR}/${_outfile}.dox.h)
endforeach()

set(module_name "nats")

set(QMOD
    qlib/NatsUtil
    qlib/NatsDataProvider
    qlib/NatsJetStreamDataProvider
)

set(QORE_DOX_TMPL_SRC
    docs/mainpage.dox.tmpl
    docs/guide-natsarch.dox.tmpl
    docs/guide-natsauth.dox.tmpl
    docs/guide-natsbuilding.dox.tmpl
    docs/guide-natsconstants.dox.tmpl
    docs/guide-natscorequickstart.dox.tmpl
    docs/guide-natsdp.dox.tmpl
    docs/guide-natshashdecls.dox.tmpl
    docs/guide-natsjetdp.dox.tmpl
    docs/guide-natsjetstream.dox.tmpl
    docs/guide-natskv.dox.tmpl
    docs/guide-natsrelnotes.dox.tmpl
    docs/guide-natsreqs.dox.tmpl
    docs/guide-natstls.dox.tmpl
)

add_library(${module_name} MODULE ${CPP_SRC} ${QPP_SOURCES})
# the version that the module reports is the project version
target_compile_definitions(${module_name} PRIVATE QORE_NATS_MODULE_VERSION="${PROJECT_VERSION}")
if(QORE_NATS_FORCED_HOST_VERIFY)
    target_compile_definitions(${module_name} PRIVATE QORE_NATS_FORCED_HOST_VERIFY=1)
else()
    target_compile_definitions(${module_name} PRIVATE QORE_NATS_FORCED_HOST_VERIFY=0)
endif()
message(STATUS "nats.c verifies the host name of every TLS server: ${QORE_NATS_FORCED_HOST_VERIFY}")

include_directories(${CMAKE_SOURCE_DIR}/src)
include_directories(${CMAKE_CURRENT_BINARY_DIR})
include_directories(${NATS_INCLUDE_DIR})
target_include_directories(${module_name} PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}>)

add_custom_target(QORE_INC_FILES DEPENDS ${QORE_INC_SRC})
add_dependencies(${module_name} QORE_INC_FILES)

target_link_libraries(${module_name} ${NATS_LIBRARY} ${QORE_LIBRARY})

set(MODULE_DOX_INPUT ${CMAKE_CURRENT_BINARY_DIR}/mainpage.dox ${QPP_DOX})

if (DEFINED ENV{DOXYGEN_EXECUTABLE})
    set(DOXYGEN_EXECUTABLE $ENV{DOXYGEN_EXECUTABLE})
endif()

list(APPEND MODULE_DOX_INPUT
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natsarch.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natsauth.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natsbuilding.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natsconstants.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natscorequickstart.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natsdp.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natshashdecls.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natsjetdp.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natsjetstream.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natskv.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natsrelnotes.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natsreqs.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-natstls.dox
)
set(QORE_DOXYGEN_IMAGES
    "${CMAKE_SOURCE_DIR}/qlib/NatsDataProvider/nats-logo.svg"
)
qore_external_binary_module(${module_name} ${PROJECT_VERSION})

qore_dist(${PROJECT_VERSION})

qore_user_modules("${QMOD}")
qore_external_user_module("qlib/NatsUtil" "")
qore_external_user_module("qlib/NatsDataProvider" "NatsUtil")
qore_external_user_module("qlib/NatsJetStreamDataProvider" "NatsUtil")

# Reconcile the installed i18n catalog root against the fragments these modules
# currently own.  Installing catalogs is otherwise additive: a fragment installed by
# an earlier generation of these sources survives every later install, is still
# discovered, and makes catalog composition fail as soon as the current generation
# describes the same app differently.
#
# This must come after every call above that installs catalogs, both because those
# calls record the fragment set and because install() rules run in declaration order,
# which is what publishes the manifest after the fragments it describes.  Removals are
# scoped to this project, so fragments Qore and other products install into the same
# shared catalog root are untouched.  Guarded because the helper arrived in Qore 2.3.
if (COMMAND qore_finalize_catalog_install)
    qore_finalize_catalog_install()
endif()

# install qpp metadata files
if (COMMAND qore_install_qpp_metadata)
    qore_install_qpp_metadata(${module_name} ${QPP_META_SRC})
else()
    install(FILES ${QPP_META_SRC}
            DESTINATION ${CMAKE_INSTALL_DATADIR}/qore/metadata)
endif()

qore_config_info()

if (DOXYGEN_FOUND)
    qore_wrap_dox(QORE_DOX_SRC ${QORE_DOX_TMPL_SRC})
    add_custom_target(QORE_MOD_DOX_FILES DEPENDS ${QORE_DOX_SRC})
    add_custom_target(NATS_CHECK_DOX_INPUTS
        COMMAND ${CMAKE_COMMAND}
            "-DDOX_INPUTS=${MODULE_DOX_INPUT}"
            -P "${CMAKE_SOURCE_DIR}/cmake/CheckDoxInputs.cmake"
        COMMENT "Verifying Doxygen input files"
        VERBATIM
    )
    add_dependencies(NATS_CHECK_DOX_INPUTS ${module_name} QORE_MOD_DOX_FILES)
    add_dependencies(docs-module QORE_MOD_DOX_FILES NATS_CHECK_DOX_INPUTS)

    qore_binary_module_two_phase_docs(${module_name} "NatsDataProvider;NatsJetStreamDataProvider;NatsUtil")
    if (TARGET docs-module-final)
        add_dependencies(docs-module-final NATS_CHECK_DOX_INPUTS)
    endif()
endif()
