cmake_minimum_required(VERSION 3.16)

# Component trimming lives in platformio.ini (custom_component_remove):
# EXCLUDE_COMPONENTS here never worked in the arduino+espidf hybrid —
# managed components are injected by the arduino-libs manifest after it
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32-uart-bridge)