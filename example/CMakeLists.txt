if(NOT VEZEL_JUCE)
    return()
endif()

juce_add_gui_app(VezelExample PRODUCT_NAME "Vezel Example" BUNDLE_ID "com.vezel.example")

target_sources(VezelExample PRIVATE Main.cpp)
target_compile_features(VezelExample PRIVATE cxx_std_20)
target_compile_definitions(VezelExample PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0)
target_link_libraries(VezelExample
    PRIVATE
        vezel_juce
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)
