if(DEFINED IDF_TARGET)
    file(GLOB_RECURSE srcs "src/*.c")
    idf_component_register(SRCS "${srcs}" INCLUDE_DIRS "include")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE USE_ESP32 USE_ESP_IDF)
else()
    # Host simulator does not build the device voice frontend.
    idf_component_register(SRCS "" INCLUDE_DIRS "include")
endif()
