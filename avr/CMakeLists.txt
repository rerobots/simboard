cmake_minimum_required(VERSION 3.5)
project(simboard-avr C)

option(BUILD_REPL "Build repl-simavr (requires libwebsockets)" ON)

# To use simavr
include_directories("/usr/local/include")
link_directories("/usr/local/lib")

add_executable(arduino-simavr
    arduino.c
)
target_compile_options(arduino-simavr PUBLIC
    -Wall
)
target_link_libraries(arduino-simavr
    simavr
)

if (BUILD_REPL)
    find_package(libwebsockets CONFIG REQUIRED)

    add_executable(repl-simavr
        repl.c
    )
    target_compile_options(repl-simavr PUBLIC
        -Wall
    )
    target_link_libraries(repl-simavr
        simavr
    )

    # To use libwebsockets
    if (websockets_shared)
        target_link_libraries(repl-simavr
            websockets_shared
            ${LIBWEBSOCKETS_DEP_LIBS}
        )
        add_dependencies(repl-simavr websockets_shared)
    else()
        target_link_libraries(repl-simavr
            websockets
            ${LIBWEBSOCKETS_DEP_LIBS}
        )
    endif()
endif()
