#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialTypes.h"
#include "Materials/MaterialCompiledLayout.h"

#include "MaterialParameterValues.gen.h"

namespace Durin
{
	// Persists only the scalar value selected by this record's type.
	DSTRUCT()
	struct FMaterialScalarParameterValue
	{
		GENERATED_BODY()
		auto operator==(const FMaterialScalarParameterValue&) const -> bool = default;

		DPROPERTY(EditorOnly)
		FGuid ParameterId;

		DPROPERTY()
		float Value = 0.0f;

		DPROPERTY()
		FMaterialParameterInfo ParameterInfo;

		static constexpr EMaterialParameterType Type = EMaterialParameterType::Scalar;
		static auto SupportsType(EMaterialParameterType InType) -> bool { return InType == Type; }
		static auto PropertyName() -> FName { return FName("ScalarParameterValues"); }
		auto GetValue() const -> FMaterialParameterValue { return FMaterialParameterValue::MakeScalar(Value); }
		auto SetValue(const FMaterialParameterValue& InValue) -> void { Value = InValue.GetScalar(); }
	};

	// Stores the four components of a vector parameter.
	DSTRUCT()
	struct FMaterialVectorParameterValue
	{
		GENERATED_BODY()
		auto operator==(const FMaterialVectorParameterValue&) const -> bool = default;

		DPROPERTY(EditorOnly)
		FGuid ParameterId;

		DPROPERTY()
		FVector4f Value{0.0f};

		DPROPERTY()
		FMaterialParameterInfo ParameterInfo;

		static constexpr EMaterialParameterType Type = EMaterialParameterType::Vector4;
		static auto SupportsType(EMaterialParameterType InType) -> bool { return InType == Type; }
		static auto PropertyName() -> FName { return FName("VectorParameterValues"); }
		auto GetValue() const -> FMaterialParameterValue { return FMaterialParameterValue::MakeVector4(FVector4(Value)); }
		auto SetValue(const FMaterialParameterValue& InValue) -> void { Value = FVector4f(InValue.GetVector4()); }

	};

	// Persists only the texture value selected by this record's type.
	DSTRUCT()
	struct FMaterialTextureParameterValue
	{
		GENERATED_BODY()
		auto operator==(const FMaterialTextureParameterValue&) const -> bool = default;

		DPROPERTY(EditorOnly)
		FGuid ParameterId;

		DPROPERTY()
		FMaterialTextureValue Value = {};

		DPROPERTY()
		FMaterialParameterInfo ParameterInfo;

		static constexpr EMaterialParameterType Type = EMaterialParameterType::Texture;
		static auto SupportsType(EMaterialParameterType InType) -> bool { return InType == Type; }
		static auto PropertyName() -> FName { return FName("TextureParameterValues"); }
		auto GetValue() const -> FMaterialParameterValue { return FMaterialParameterValue(Value); }
		auto SetValue(const FMaterialParameterValue& InValue) -> void { Value = InValue.GetTexture(); }
	};

	// Indexed by the declarations of one admitted program. Missing textures use slot fallbacks.
	struct FMaterialUniformInputs
	{
		using FLanes = std::array<float, 4>;
		FMaterialUniformInputs() = default;
		ENGINE_API explicit FMaterialUniformInputs(std::shared_ptr<const struct FUniformExpressionSet> Program);
		ENGINE_API auto SetParameter(const FMaterialInputIndex& Input, const FMaterialParameterValue& Value) -> bool;
		auto IsCompleteFor(const FUniformExpressionSet& Expressions) const -> bool
		{
			return Program.get() == &Expressions && Missing == 0;
		}
		ENGINE_API auto FindNumeric(const FMaterialInputIndex& Input) const -> std::optional<FLanes>;
		auto GetNumeric() const -> const std::vector<FLanes>& { return Numeric; }
		auto GetTextures() const -> const std::vector<std::optional<FMaterialTextureValue>>& { return Textures; }
		auto operator==(const FMaterialUniformInputs&) const -> bool = default;
	private:
		friend class FMaterialRenderProxy;
		friend class FMaterialUpdateContext;
		friend class DMaterialInterface;
		struct FWrite
		{
			uint32 Index;
			std::variant<FLanes, FMaterialTextureValue> Value;
		};
		static auto Prepare(const FUniformExpressionSet& Expressions, const FMaterialInputIndex& Input,
			const FMaterialParameterValue& Value) -> std::optional<FWrite>;
		bool IsChanged(const FWrite& Write) const;
		void Commit(FWrite&& Write);

		std::shared_ptr<const FUniformExpressionSet> Program;
		std::vector<FLanes> Numeric;
		std::vector<std::optional<FMaterialTextureValue>> Textures;
		size_t Missing = 0;
	};

	// Dispatches reflected scratch edits to the concrete record type.
	template<typename TVisitor>
	auto VisitMaterialParameterValueType(EMaterialParameterType Type, TVisitor&& Visitor) -> bool
	{
		switch (Type)
		{
		case EMaterialParameterType::Scalar: return Visitor.template operator()<FMaterialScalarParameterValue>();
		case EMaterialParameterType::Vector4: return Visitor.template operator()<FMaterialVectorParameterValue>();
		case EMaterialParameterType::Texture: return Visitor.template operator()<FMaterialTextureParameterValue>();
		case EMaterialParameterType::Vector:
		case EMaterialParameterType::Vector2:
			// Reflected parameter records support vectors through Vector4 only.
			return false;
		}
		return false;
	}
}
