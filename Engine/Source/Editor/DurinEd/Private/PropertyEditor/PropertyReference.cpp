#include "PropertyEditor/PropertyReference.h"

#include "Asset/Load.h"
#include "Asset/RegistryOperations.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/SoftObjectPtr.h"
#include "Misc/UnifiedError.h"
#include "Materials/Material.h"
#include "PostProcessSettings.h"

namespace Durin
{
	auto AcceptsObjectReference(const FProperty& Field, DObject* Value) -> bool
	{
		if (!Value || Field.GetOwnerVariant().ToDObject() != FWeightedBlendable::StaticStruct()) return true;
		const auto* Material = Cast<DMaterialInterface>(Value);
		const auto* Base = Material ? Material->GetMaterial() : nullptr;
		return Base && Base->GetDomain() == EMaterialDomain::PostProcess;
	}

	auto GetSoftObjectStateLabel(ESoftObjectViewState State) -> std::string_view
	{
		switch (State)
		{
		case ESoftObjectViewState::Null: return "Null";
		case ESoftObjectViewState::Unloaded: return "Unloaded";
		case ESoftObjectViewState::Loaded: return "Loaded";
		case ESoftObjectViewState::Redirected: return "Redirected";
		case ESoftObjectViewState::Missing: return "Missing";
		case ESoftObjectViewState::TypeMismatch: return "Type mismatch";
		default: return "Unknown";
		}
	}

	auto InspectWeakObject(FWeakObjectProperty* Property, void* Container, uint32 ArrayIndex) -> FWeakObjectViewState
	{
		if (!Property) return {.State = EWeakObjectViewState::TypeMismatch};
		FWeakObjectPtr* Reference = Property->GetWeakObjectPtr(Container, ArrayIndex);
		if (!Reference) return {.State = EWeakObjectViewState::TypeMismatch};
		return InspectWeakObject(*Reference);
	}

	auto InspectWeakObject(const FWeakObjectPtr& Reference) -> FWeakObjectViewState
	{
		DObject* Object = Reference.Get();
		if (Object) return {.State = EWeakObjectViewState::Live, .Object = Object};
		return {.State = Reference.GetKey().IsNull()
			? EWeakObjectViewState::Null : EWeakObjectViewState::Expired};
	}

	auto GetWeakObjectStateLabel(EWeakObjectViewState State) -> std::string_view
	{
		switch (State)
		{
		case EWeakObjectViewState::Null: return "Null";
		case EWeakObjectViewState::Live: return "Live";
		case EWeakObjectViewState::Expired: return "Expired";
		case EWeakObjectViewState::TypeMismatch: return "Type mismatch";
		}
		return "Unknown";
	}

	auto InspectSoftObject(
		FSoftObjectProperty* Property,
		void* Container,
		uint32 ArrayIndex
	) -> FSoftObjectViewState
	{
		FSoftObjectViewState ViewState{.PropertyName = Property ? Property->NamePrivate.ToString() : std::string{},
			.ArrayIndex = ArrayIndex, .ArrayDim = Property ? Property->GetArrayDim() : 0};
		if (!Property || !Container || ArrayIndex >= Property->GetArrayDim())
		{
			ViewState.State = ESoftObjectViewState::TypeMismatch;
			ViewState.Error = ESoftObjectViewError::Storage;
			return ViewState;
		}
		FSoftObjectPtr* Reference = Property->GetSoftObjectPtr(Container, ArrayIndex);
		if (!Reference)
		{
			ViewState.State = ESoftObjectViewState::TypeMismatch;
			ViewState.Error = ESoftObjectViewError::Accessor;
			return ViewState;
		}
		auto State = InspectSoftObject(*Reference, Property->GetExpectedClass());
		State.PropertyName = std::move(ViewState.PropertyName);
		State.ArrayIndex = ArrayIndex;
		State.ArrayDim = ViewState.ArrayDim;
		return State;
	}

	auto InspectSoftObject(const FSoftObjectPtr& Reference, const DClass* ExpectedClass) -> FSoftObjectViewState
	{
		FSoftObjectViewState ViewState;
		if (Reference.IsNull()) return ViewState;
		ViewState.Path = Reference.ToSoftObjectPath();

		const auto Resolution = ResolveAssetObjectPathForOperation(
			ViewState.Path, {.ExpectedClass = ExpectedClass});
		ViewState.LoadedObject = Reference.Get(ExpectedClass);
		if (!Resolution)
		{
			if (Resolution.State == EAssetPathResolveState::NotFound && ViewState.LoadedObject)
			{
				ViewState.State = ESoftObjectViewState::Loaded;
				ViewState.ResolvedPath = ViewState.Path;
				return ViewState;
			}
			const bool bTypeMismatch = Resolution.State == EAssetPathResolveState::RedirectTypeMismatch
				|| Resolution.State == EAssetPathResolveState::UnknownTargetClass;
			ViewState.State = bTypeMismatch ? ESoftObjectViewState::TypeMismatch : ESoftObjectViewState::Missing;
			ViewState.Error = ESoftObjectViewError::Asset;
			ViewState.AssetDiagnostic = std::format("Soft object path '{}' could not be resolved (state {}).",
					ViewState.Path.ToString(), static_cast<uint32>(Resolution.State));
			return ViewState;
		}
		ViewState.ResolvedPath = Resolution.FinalPath;
		if (!Resolution.RedirectChain.empty())
		{
			ViewState.State = ESoftObjectViewState::Redirected;
			return ViewState;
		}
		if (ViewState.LoadedObject)
		{
			ViewState.State = ESoftObjectViewState::Loaded;
			return ViewState;
		}

		ViewState.State = ESoftObjectViewState::Unloaded;
		return ViewState;
	}

	auto FormatPropertySoftLoadResult(const FPropertySoftLoadResult& Result) -> std::string
	{
		switch (Result.Error)
		{
		case EPropertySoftLoadError::None: return {};
		case EPropertySoftLoadError::Storage: return "Soft object property metadata or storage is unavailable.";
		case EPropertySoftLoadError::Accessor: return "Soft object property has no typed value accessor.";
		case EPropertySoftLoadError::Asset: return !Result.AssetDiagnostic.empty() ? Result.AssetDiagnostic : "Soft object asset loading failed.";
		case EPropertySoftLoadError::MissingObject: return "Soft object loading returned no object.";
		}
		return {};
	}

	auto LoadSoftObjectProperty(FSoftObjectProperty* Property, void* Container, uint32 ArrayIndex,
		DObject*& OutObject) -> FPropertySoftLoadResult
	{
		OutObject = nullptr;
		FPropertySoftLoadResult Result{.PropertyName = Property ? Property->NamePrivate.ToString() : std::string{},
			.ArrayIndex = ArrayIndex, .ArrayDim = Property ? Property->GetArrayDim() : 0};
		if (!Property || !Container || ArrayIndex >= Property->GetArrayDim())
		{
			Result.Error = EPropertySoftLoadError::Storage;
			return Result;
		}
		FSoftObjectPtr* Reference = Property->GetSoftObjectPtr(Container, ArrayIndex);
		if (!Reference)
		{
			Result.Error = EPropertySoftLoadError::Accessor;
			return Result;
		}
		auto Loaded = LoadSoftObjectPath(Reference->ToSoftObjectPath(), Property->GetExpectedClass(), OutObject);
		Loaded.PropertyName = std::move(Result.PropertyName);
		Loaded.ArrayIndex = ArrayIndex;
		Loaded.ArrayDim = Result.ArrayDim;
		return Loaded;
	}

	auto LoadSoftObjectPath(const FSoftObjectPath& Path, const DClass* ExpectedClass,
		DObject*& OutObject) -> FPropertySoftLoadResult
	{
		std::optional<Durin::UnifiedError::FError> LoadedError;
		FPropertySoftLoadResult Result{.Path = Path};
		OutObject = LoadObject(Result.Path, ExpectedClass, nullptr, &LoadedError);
		if (!OutObject)
		{
			Result.Error = LoadedError ? EPropertySoftLoadError::Asset : EPropertySoftLoadError::MissingObject;
			if (LoadedError) Result.AssetDiagnostic = LoadedError->ToString();
		}
		return Result;
	}
}
