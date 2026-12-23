cmake_minimum_required(VERSION 3.22)
project(Transicao VERSION 1.0.0)
set(CMAKE_CXX_STANDARD 17)
include(FetchContent)
FetchContent_Declare(JUCE GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4)
FetchContent_MakeAvailable(JUCE)
juce_add_plugin(Transicao PRODUCT_NAME "Transicao" FORMATS VST3 Standalone
  PLUGIN_MANUFACTURER_CODE Tran PLUGIN_CODE Trs1 IS_SYNTH TRUE
  NEEDS_MIDI_INPUT TRUE EDITOR_WANTS_KEYBOARD_FOCUS TRUE)
target_sources(Transicao PRIVATE Source/Plugin.cpp)
target_compile_definitions(Transicao PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(Transicao PRIVATE juce::juce_audio_utils PUBLIC juce::juce_recommended_config_flags)
