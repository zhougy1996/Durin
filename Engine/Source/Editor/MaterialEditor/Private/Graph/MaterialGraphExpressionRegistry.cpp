#include "MaterialGraphExpressionRegistry.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionVector.h"
#include "DObject/Class.h"
#include "Misc/AssertionMacros.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		auto DescribeClass(DClass* Class, const DMaterialExpression& Default)
			-> FMaterialExpressionDescription
		{
			return {
				.ExpressionClass = Class, .Category = Default.GetMenuCategory(), .Name = Default.GetCreationName(),
				.Description = Default.GetCreationDescription(), .SearchKeywords = Default.GetKeywords(),
				.TextureSample = Default.GetTextureSampleInfo(), .bRequiresAsset = Default.RequiresAssetForCreation(),
				.bShowInPalette = Default.IsShownInPalette(), .bRegisterForEditorCreation = Default.IsRegisteredForEditorCreation()};
		}

		struct FExpressionDescriptions
		{
			std::vector<FMaterialExpressionDescription> Descriptions;
			std::unordered_map<const DClass*, size_t> ByClass;
		};

		auto GetExpressionDescriptions() -> const FExpressionDescriptions&
		{
			// Reflection and its class defaults must be initialized before the first call.
			static const auto Cache = [] {
				FExpressionDescriptions Result;
				for (auto* Class : GetDerivedClasses(DMaterialExpression::StaticClass()))
				{
					if (Class->HasAnyClassFlags(EClassFlags::Abstract)) continue;
					const auto* Default = Cast<DMaterialExpression>(Class->GetDefaultObject());
					if (!Default) continue;
					if (Default->GetCreationName().empty()) continue;
					const bool bInserted = Result.ByClass.emplace(Class, Result.Descriptions.size()).second;
					requiref(bInserted, "Material expression descriptions require unique reflected classes.");
					Result.Descriptions.push_back(DescribeClass(Class, *Default));
				}
				return Result;
			}();
			return Cache;
		}
	}

	auto GetMaterialExpressionDescriptions() -> const std::vector<FMaterialExpressionDescription>&
	{
		return GetExpressionDescriptions().Descriptions;
	}

	auto FindMaterialExpressionDescription(const DClass* Class) -> const FMaterialExpressionDescription*
	{
		const auto& Cache = GetExpressionDescriptions();
		const auto It = Cache.ByClass.find(Class);
		return It == Cache.ByClass.end() ? nullptr : &Cache.Descriptions[It->second];
	}

	auto GetMaterialExpressionInputFallback(const DMaterialExpression& Expression, int32 Index) -> std::vector<float>
	{
		if (Index < 0) return {};
		const auto Slot = uint32(Index);
		if (const auto& Sample = Expression.GetTextureSampleInfo())
		{
			const bool bCube = Sample->Dimension == EMaterialTextureDimension::TextureCube;
			const auto Coordinates = Sample->CoordinatesInput();
			if (Slot == Coordinates && bCube) return {1.f, 0.f, 0.f};
			if (Slot > Coordinates && Slot <= Coordinates + 3)
				return std::vector<float>(Slot == Coordinates + 1 ? 1 : bCube ? 3 : 2, 0.f);
			// The 2D coordinates use the vertex factory's default UV when unlinked.
			return {};
		}
		if (Cast<DMaterialExpressionBlendMaterialAttributes>(&Expression) && Slot == 2) return {0.f};
		if (Cast<DMaterialExpressionMakeMaterialAttributes>(&Expression)) return {};
		using Type = EMaterialProgramValueType;
		if (Cast<DMaterialExpressionCustomOutput>(&Expression)) return {};
		const auto Input = Expression.GetInputInfo(Index);
		const auto Types = (Input.AcceptedTypes | (Input.Type ? MaterialPins::Type(*Input.Type) : 0)) & MaterialPins::Numeric;
		if (!Types) return {};
		const auto Width = Cast<DMaterialExpressionComponentMask>(&Expression)
			? uint32(Expression.GetOutputValueType(0).value_or(Type::Float)) + 1 : uint32(std::countr_zero(uint32(Types))) + 1;
		float Value = 0.f;
		if ((Slot == 1 && (Cast<DMaterialExpressionMultiply>(&Expression) || Cast<DMaterialExpressionDivide>(&Expression)
			|| Cast<DMaterialExpressionSmoothStep>(&Expression)))
			|| (Slot == 2 && Cast<DMaterialExpressionClamp>(&Expression))) Value = 1.f;
		if (Cast<DMaterialExpressionLerp>(&Expression)) Value = Slot == 1 ? 1.f : Slot == 2 ? .5f : 0.f;
		return std::vector<float>(Width, Value);
	}

	auto NewRegisteredMaterialExpression(DClass* Class) -> DMaterialExpression*
	{
		const auto* Description = FindMaterialExpressionDescription(Class);
		if (!Description || !Description->bRegisterForEditorCreation) return nullptr;
		return NewObject<DMaterialExpression>(Class, GetTransientPackage(), NAME_None);
	}
}
