durin_add_native_test(SandboxGameplayTests
	DOMAINS gameplay
	MODULES engine sandbox
	SOURCES Private/SandboxGameplayTests.cpp
	LIBRARIES Core CoreDObject ApplicationCore MonaCore Mona Engine GameplayAbilities GameplayActions GameplayTags Sandbox
)
