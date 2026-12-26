durin_add_native_test(GameplayActionsTests
	DOMAINS gameplay
	MODULES gameplay-actions
	SOURCES Private/GameplayActionsTests.cpp
	LIBRARIES Core CoreDObject Engine GameplayActions GameplayTags
)

# A game linking only the runtime engine must not inherit opt-in gameplay policy.
durin_assert_target_dependency_closure(Engine EXCLUDES GameplayActions GameplayTags)
durin_assert_target_dependency_closure(GameplayActions INCLUDES Engine GameplayTags)
