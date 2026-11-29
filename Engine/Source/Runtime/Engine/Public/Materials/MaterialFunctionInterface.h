#pragma once

#include "CoreMinimal.h"

#include "DObject/Object.h"
#include "Delegates/Delegate.h"
#include "Materials/MaterialFunctionTypes.h"

#include "MaterialFunctionInterface.gen.h"

namespace Durin
{
	class DMaterialFunctionInterface;
	DECLARE_MULTICAST_DELEGATE_OneParam(FMaterialFunctionChangedEvent, const DMaterialFunctionInterface&)
	ENGINE_API auto GetMaterialFunctionChangedEvent() -> FMaterialFunctionChangedEvent&;
	// Owning-thread semantic notification shared by all function implementations.
	ENGINE_API auto NotifyMaterialFunctionChanged(const DMaterialFunctionInterface& Function, bool bRefreshCalls = true) -> void;
	DCLASS()
	class DMaterialFunctionInterfaceEditorOnlyData : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DMaterialFunctionInterfaceEditorOnlyData(const FObjectInitializer& Initializer) : Super(Initializer) {}
		auto IsEditorOnly() const -> bool override { return true; }
	};

	// Calls consume this contract without requiring an editable graph owner.
	DCLASS(Abstract, NoClassDefaultObject)
	class DMaterialFunctionInterface : public DObject
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DMaterialFunctionInterface(const FObjectInitializer& Initializer);
		auto IsEditorOnly() const -> bool override { return true; }
		ENGINE_API auto PostInitProperties() -> void override;
#if DURIN_WITH_EDITORONLY_DATA
		virtual auto GetEditorOnlyData() -> DMaterialFunctionInterfaceEditorOnlyData* { return EditorOnlyData.Get(); }
		virtual auto GetEditorOnlyData() const -> const DMaterialFunctionInterfaceEditorOnlyData* { return EditorOnlyData.Get(); }
#endif
		static auto AppendToClassSchema(FObjectCookContext& Context) -> void
		{
			Context.Dependencies.push_back({ECookBuildDependencyKind::SchemaProducerVersion,
				"class/material-function-source", {}, {std::byte{1}}});
		}
		virtual auto GetFunctionSignature() const -> const FMaterialFunctionSignature& = 0;
		virtual auto GetFunctionDependencies() const
			-> std::vector<TObjectPtr<DMaterialFunctionInterface>> = 0;
		virtual auto GetFunctionRevision() const -> uint64 = 0;
#if DURIN_WITH_EDITORONLY_DATA
	protected:
		virtual auto GetEditorOnlyDataClass() const -> DClass* = 0;
	private:
		DPROPERTY(EditorOnly, AlwaysSerialize)
		TObjectPtr<DMaterialFunctionInterfaceEditorOnlyData> EditorOnlyData;
#endif
	};
}
