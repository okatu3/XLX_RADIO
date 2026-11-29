# XLX radio: an ESP32-S3 "radio" that stays linked to a D-STAR reflector module (default XLX080 B) and plays
# what it hears on an I2S D/A (MAX98357A, PCM5102A, ...). Receive only. Two editions: SIMPLE and SCAN (README).
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(xlx_radio)
