durin_add_native_test(PackageRegistryContractTests
	KIND contract
	DOMAINS asset-package asset-registry
	MODULES asset-registry core-dobject
	ENVIRONMENTS object
	SOURCES Private/PackageRegistryTests.cpp
	LIBRARIES Core CoreDObject AssetRegistry
)
