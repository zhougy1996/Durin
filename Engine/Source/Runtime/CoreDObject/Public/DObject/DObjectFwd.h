#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class FObjectInitializer;
	class FWeakObjectPtr;
	class FSoftObjectPath;
	class FSoftObjectPtr;

	class DObject;
	class DPackage;
	class DType;
	class DStructBase;
	class DStruct;
	class DClass;
	class DEnum;

	template<typename T, typename ReferencerNameProvider = void>
	class TStrongObjectPtr;
	template<typename T>
	class TWeakObjectPtr;
	template<typename T>
	class TSoftObjectPtr;
}
