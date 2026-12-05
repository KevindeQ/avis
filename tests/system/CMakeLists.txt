# The system tests (docs/design/13-build-and-quality.md §6, docs/tasks/21-stepper-and-milestone-1.md): CTest scripts
# that start the World, a Driver Host and the stepper as processes on loopback, with ports picked per test. They're
# Python, run in tools/data-trace's uv project so that avis-hashdiff is importable; without uv they aren't added.
# Each test works in its own directory under <build>/system_tests/ and leaves it there, with every process's
# configuration, output, log and hash file. Exit code 77 skips a test the machine can't run (no DXR 1.1, no world).
#
#   ctest -L system                 every system test
#   ctest -R system_determinism     the determinism tests

find_program(AVIS_UV_EXECUTABLE uv)
if(NOT AVIS_UV_EXECUTABLE)
	message(STATUS "uv not found: the system tests (tests/system/) aren't added")
	return()
endif()

set(AVIS_SYSTEM_TEST_PROJECT "${AVIS_SRC_DIR}/tools/data-trace")
set(AVIS_SYSTEM_TEST_WORK "${CMAKE_BINARY_DIR}/system_tests")

# World asset roots for the KITTI-360 determinism test: the machine's (data/world.yaml's default) unless set
set(AVIS_SYSTEM_TEST_WORLDS_ROOT "D:/Data/avis/worlds" CACHE PATH
	"The world asset root the KITTI-360 system tests look for their world in")

function(avis_add_system_test name script)
	add_test(
		NAME ${name}
		COMMAND "${AVIS_UV_EXECUTABLE}" run --quiet --project "${AVIS_SYSTEM_TEST_PROJECT}"
			python "${CMAKE_CURRENT_SOURCE_DIR}/${script}"
			--bin "${CMAKE_BINARY_DIR}/bin"
			--work "${AVIS_SYSTEM_TEST_WORK}/${name}"
			${ARGN})
	set_tests_properties(${name}
		PROPERTIES
			SKIP_RETURN_CODE 77
			RUN_SERIAL TRUE # the GPU, and the processes' CPU, are the test's
			TIMEOUT 1800)
endfunction()

# The variant (the host started first, a slow observe) needs driver_host.yaml's testing section
set(AVIS_SYSTEM_DETERMINISM_VARIANT "")
if(AVIS_BUILD_TEST_MODELS)
	set(AVIS_SYSTEM_DETERMINISM_VARIANT --variant)
endif()

# 21.3: the lane follower on the synthetic world, 600 steps, the runs compared per process; 21.5: one with shared memory
avis_add_system_test(system_determinism_synthetic determinism.py
	--scenario "${CMAKE_CURRENT_SOURCE_DIR}/runs/synthetic_lane_follower.avis.yaml"
	--worlds-root "${AVIS_SRC_DIR}/tests/data/worlds"
	--shared-memory
	${AVIS_SYSTEM_DETERMINISM_VARIANT})
set_tests_properties(system_determinism_synthetic PROPERTIES LABELS "system;gpu")

# 21.3, local only: the example run's host on the first KITTI-360 world over its whole drive (the example run's own
# window is in frames, which the World doesn't read yet); skipped without the world. Disabled in Debug builds: a Debug
# World takes tens of seconds per tile, the Release run about a minute.
avis_add_system_test(system_determinism_kitti360 determinism.py
	--scenario "${CMAKE_CURRENT_SOURCE_DIR}/runs/kitti360_lane_follower.avis.yaml"
	--worlds-root "${AVIS_SYSTEM_TEST_WORLDS_ROOT}"
	--world-id kitti360_2013_05_28_drive_0000)
set_tests_properties(system_determinism_kitti360 PROPERTIES LABELS "system;gpu;local")
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
	set_tests_properties(system_determinism_kitti360 PROPERTIES DISABLED TRUE)
endif()

# 21.5: the performance baseline, with shared memory on and off: it measures (each run's performance.txt), it never
# fails on a number. The KITTI-360 one is the recorded baseline: local, and disabled in Debug builds like its
# determinism test.
avis_add_system_test(system_performance_synthetic performance.py
	--scenario "${CMAKE_CURRENT_SOURCE_DIR}/runs/synthetic_lane_follower.avis.yaml"
	--worlds-root "${AVIS_SRC_DIR}/tests/data/worlds")
set_tests_properties(system_performance_synthetic PROPERTIES LABELS "system;gpu;performance")
avis_add_system_test(system_performance_kitti360 performance.py
	--scenario "${CMAKE_CURRENT_SOURCE_DIR}/runs/kitti360_lane_follower.avis.yaml"
	--worlds-root "${AVIS_SYSTEM_TEST_WORLDS_ROOT}"
	--world-id kitti360_2013_05_28_drive_0000)
set_tests_properties(system_performance_kitti360 PROPERTIES LABELS "system;gpu;local;performance")
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
	set_tests_properties(system_performance_kitti360 PROPERTIES DISABLED TRUE)
endif()

# 21.4: faults, debug mode and lost processes, which need the Driver Host's test models (and its testing section)
if(AVIS_BUILD_TEST_MODELS)
	set(AVIS_SYSTEM_SYNTHETIC_HOST
		--world-setup "${CMAKE_CURRENT_SOURCE_DIR}/runs/worlds/synthetic.yaml"
		--contact-mesh "${AVIS_SRC_DIR}/data/vehicles/compact_car_contact.glb"
		--worlds-root "${AVIS_SRC_DIR}/tests/data/worlds")

	# Each fault test model through the stepper, against one World and one host
	avis_add_system_test(system_model_faults model_faults.py ${AVIS_SYSTEM_SYNTHETIC_HOST})
	set_tests_properties(system_model_faults PROPERTIES LABELS "system;gpu")

	# A host frozen as by a breakpoint, with and without --debug
	avis_add_system_test(system_debug_mode debug_mode.py ${AVIS_SYSTEM_SYNTHETIC_HOST})
	set_tests_properties(system_debug_mode PROPERTIES LABELS "system;gpu")

	# The World or the host killed in the middle of the determinism tests' run
	foreach(lost IN ITEMS world host)
		avis_add_system_test(system_${lost}_lost lost_process.py
			--lost ${lost}
			--scenario "${CMAKE_CURRENT_SOURCE_DIR}/runs/synthetic_lane_follower.avis.yaml"
			--worlds-root "${AVIS_SRC_DIR}/tests/data/worlds")
		set_tests_properties(system_${lost}_lost PROPERTIES LABELS "system;gpu")
	endforeach()
endif()

foreach(executable IN ITEMS AVIS_WORLD AVIS_DRIVER_HOST AVIS_STEPPER)
	if(NOT TARGET ${executable})
		message(FATAL_ERROR "The system tests need ${executable}: configure with AVIS_INCLUDE_APPS=ON")
	endif()
endforeach()
