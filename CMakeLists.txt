add_executable(interstate75_scroller scroller.cpp)

target_link_libraries(interstate75_scroller
    pico_stdlib
    pico_cyw43_arch_lwip_threadsafe_background
    hub75
    pico_graphics
)

target_include_directories(interstate75_scroller PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
)

pico_enable_stdio_usb(interstate75_scroller 1)
pico_enable_stdio_uart(interstate75_scroller 0)

pico_add_extra_outputs(interstate75_scroller)
