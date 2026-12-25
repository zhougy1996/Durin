#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class DObject;
	class DClass;
	class FProperty;
	DURINED_API auto AcceptsObjectReference(const FProperty& Field, DObject* Value) -> bool;
	class FSoftObjectPtr;
	class FWeakObjectPtr;
	class FSoftObjectProperty;
	class FWeakObjectProperty;

	enum class ESoftObjectViewState : uint8
	{
		Null,
		Unloaded,
		Loaded,
		Redirected,
		Missing,
		TypeMismatch,
	};

	enum class ESoftObjectViewError : uint8 { None, Storage, Accessor, Asset };

	// Describes a soft reference without loading its target.
	struct FSoftObjectViewState
	{
		ESoftObjectViewState State = ESoftObjectViewState::Null;
		FSoftObjectPath Path;
		FSoftObjectPath ResolvedPath;
		DObject* LoadedObject = nullptr;
		ESoftObjectViewError Error = ESoftObjectViewError::None;
		std::string PropertyName;
		uint32 ArrayIndex = 0;
		int32 ArrayDim = 0;
		std::string AssetDiagnostic;
		auto CanLoad() const -> bool
		{
			return State == ESoftObjectViewState::Unloaded || (State == ESoftObjectViewState::Redirected && !LoadedObject);
		}
	};

	enum class EWeakObjectViewState : uint8 { Null, Live, Expired, TypeMismatch };

	struct FWeakObjectViewState
	{
		EWeakObjectViewState State = EWeakObjectViewState::Null;
		DObject* Object = nullptr;
	};

	DURINED_API auto InspectSoftObject(const FSoftObjectPtr& Reference, const DClass* ExpectedClass) -> FSoftObjectViewState;
	DURINED_API auto InspectWeakObject(const FWeakObjectPtr& Reference) -> FWeakObjectViewState;
	DURINED_API auto InspectSoftObject(
		FSoftObjectProperty* Property, void* Container, uint32 ArrayIndex = 0
	) -> FSoftObjectViewState;
	enum class EPropertySoftLoadError : uint8 { None, Storage, Accessor, Asset, MissingObject };
	struct FPropertySoftLoadResult
	{
		EPropertySoftLoadError Error = EPropertySoftLoadError::None;
		std::string PropertyName;
		uint32 ArrayIndex = 0;
		int32 ArrayDim = 0;
		FSoftObjectPath Path;
		std::string AssetDiagnostic;
		explicit operator bool() const { return Error == EPropertySoftLoadError::None; }
	};
	DURINED_API auto FormatPropertySoftLoadResult(const FPropertySoftLoadResult& Result) -> std::string;
	DURINED_API auto LoadSoftObjectPath(const FSoftObjectPath& Path, const DClass* ExpectedClass,
		DObject*& OutObject) -> FPropertySoftLoadResult;
	DURINED_API auto LoadSoftObjectProperty(
		FSoftObjectProperty* Property,
		void* Container,
		uint32 ArrayIndex,
		DObject*& OutObject
	) -> FPropertySoftLoadResult;
	DURINED_API auto GetSoftObjectStateLabel(ESoftObjectViewState State) -> std::string_view;
	DURINED_API auto InspectWeakObject(
		FWeakObjectProperty* Property, void* Container, uint32 ArrayIndex = 0
	) -> FWeakObjectViewState;
	DURINED_API auto GetWeakObjectStateLabel(EWeakObjectViewState State) -> std::string_view;
}
