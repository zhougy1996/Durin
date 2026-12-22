add_durin_module(Mona)
if(WIN32)
	target_link_libraries(Mona PRIVATE dwrite d2d1 windowscodecs ole32)
endif()
