# Runtime dependencies that are DLLs (13 §4): today only zenohc.dll, the prebuilt zenoh-c release. AVIS_LIB links it
# privately, so every executable that links AVIS_LIB needs the DLL next to it. Call this for each one (AVIS_TESTS,
# AVIS_WORKBENCH, and later AVIS_WORLD, AVIS_DRIVER_HOST, AVIS_STEPPER).
function(avis_deploy_runtime_dependencies target)
	if(NOT TARGET zenohc::lib)
		message(FATAL_ERROR "avis_deploy_runtime_dependencies(${target}): zenohc::lib isn't defined; add external/ first")
	endif()
	add_custom_command(TARGET ${target} POST_BUILD
		COMMAND "${CMAKE_COMMAND}" -E copy_if_different
			"$<TARGET_FILE:zenohc::lib>"
			"$<TARGET_FILE_DIR:${target}>"
		COMMENT "Deploying zenohc.dll next to '${target}'"
		VERBATIM)
endfunction()
