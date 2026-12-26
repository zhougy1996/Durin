# DurinDevTool and the documented native-test layout use the Engine-wide test bin.
set(DURIN_PROJECT_TEST_OUTPUT_ROOT
	"${CMAKE_SOURCE_DIR}/Engine/Binaries/${DURIN_ARCH}/${DURIN_PROJECT_OUTPUT_CONFIG}/Tests/${DURIN_PROJECT_RUNTIME_VARIANT}")

durin_add_native_test(SandboxGameplayTests
	DOMAINS gameplay
	MODULES engine sandbox
	SOURCES Private/SandboxGameplayTests.cpp
	LIBRARIES Core CoreDObject ApplicationCore MonaCore Mona Engine GameplayAbilities GameplayActions GameplayTags Sandbox
)
