durin_add_native_test(RHIPipelineCreationTests
	DOMAINS renderer
	MODULES rhi
	SOURCES Private/RHIPipelineCreationTests.cpp
	INCLUDE_DIRECTORIES ${DURIN_PROJECT_SOURCE_DIR}/Runtime/RHI/Private
	LIBRARIES Core RHI
)

durin_add_native_test(RHICommandListTests
	DOMAINS renderer
	MODULES rhi
	SOURCES
		Private/RHICommandListTests.cpp
		Private/RHIPipelineCacheTests.cpp
		Private/RHIResourceUploadTests.cpp
		Private/RHICompletionTests.cpp
	LIBRARIES Core RHI
)

durin_add_native_test(RHIThreadTests
	DOMAINS renderer
	MODULES rhi
	SOURCES Private/RHIThreadTests.cpp
	INCLUDE_DIRECTORIES ${DURIN_PROJECT_SOURCE_DIR}/Runtime/RHI/Private
	LIBRARIES Core RHI
)

durin_add_native_test(RHIInitializationTests
	DOMAINS renderer
	MODULES rhi
	SOURCES Private/RHIInitializationTests.cpp
	LIBRARIES Core RHI
)

durin_add_native_test(RHIResourceTransitionValidationTests
	DOMAINS renderer
	MODULES rhi
	SOURCES Private/RHIResourceTransitionValidationTests.cpp
	LIBRARIES Core RHI
)

durin_add_native_test(RHIResourceViewValidationTests
	DOMAINS renderer
	MODULES rhi
	SOURCES Private/RHIResourceViewValidationTests.cpp
	LIBRARIES Core RHI
)

durin_add_native_test(RHITransferValidationTests
	DOMAINS renderer
	MODULES rhi
	SOURCES Private/RHITransferValidationTests.cpp
	LIBRARIES Core RHI
)
