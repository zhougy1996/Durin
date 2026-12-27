#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialIR.h"
#include "Misc/StringHelper.h"

namespace Durin::MIR
{
	template<class T, class Base>
	class TOperation : public Base
	{
	public:
		TOperation(T Data, FMaterialValueSemantics Result) : Base(Result), Payload(std::move(Data)) {}
		auto GetOperation() const -> FOperationView final { return Payload; }
	private:
		T Payload;
	};

	template<class T>
	class TLeaf final : public TOperation<T, FValue>
	{
	public:
		using TOperation<T, FValue>::TOperation;
		auto GetSize() const -> size_t override { return sizeof(*this); }
	};

	template<class T, size_t Capacity>
	class TInstruction : public TOperation<T, FInstruction>
	{
	public:
		TInstruction(T Data, FMaterialValueSemantics Result, std::span<const uint32> Uses)
			: TOperation<T, FInstruction>(std::move(Data), Result), Count(static_cast<uint8>(Uses.size()))
		{
			check(Uses.size() <= Capacity);
			std::ranges::copy(Uses, Dependencies.begin());
		}
		auto GetUses() const -> std::span<const uint32> final { return std::span(Dependencies).first(Count); }
		auto GetSize() const -> size_t final { return sizeof(*this); }
	private:
		std::array<uint32, Capacity> Dependencies;
		uint8 Count;
	};

	template<class T>
	class TUnary final : public TInstruction<T, 1>
	{
	public:
		using TInstruction<T, 1>::TInstruction;
		auto Source() const -> uint32 { return this->GetUses().front(); }
	};

	class FArithmetic final : public TInstruction<FOperator, 3>
	{
	public:
		using TInstruction::TInstruction;
		auto Left() const -> uint32 { return GetUses()[0]; }
		auto Right() const -> uint32 { return GetUses()[1]; }
		auto Third() const -> uint32 { return GetUses()[2]; }
	};

	class FSample final : public TInstruction<FTextureRead, 4>
	{
	public:
		using TInstruction::TInstruction;
		auto Resource() const -> uint32 { return GetUses()[0]; }
		auto Coordinates() const -> uint32 { return GetUses()[1]; }
		auto Mip() const -> uint32 { return GetUses()[2]; }
		auto Ddx() const -> uint32 { return GetUses()[2]; }
		auto Ddy() const -> uint32 { return GetUses()[3]; }
	};

	using FCall = TInstruction<FShaderFunctionCall, MaterialProgramMaxNodeInputCount>;
	using FComposite = TInstruction<EComposite, 4>;
	using FPendingValue = std::unique_ptr<FValue>;

	// Construction is confined to the compiler. Indices are checked against the
	// preceding values before any consumer can follow an edge.
	class FModuleBuilder
	{
	public:
		static auto Attribute(FModule& Module, EMaterialProperty Property) -> FModule::FAttributeRoot&
		{
			return const_cast<FModule::FAttributeRoot&>(Module.GetAttribute(Property));
		}
		static auto CustomOutput(FModule& Module, FGuid Id) -> FModule::FAttributeRoot&
		{
			return Module.EditCustomOutput(Id);
		}
		static auto Attributes(FModule& Module) -> std::vector<FModule::FAttributeRoot>& { return Module.AttributeRoots; }
		static auto CustomOutputs(FModule& Module) -> std::vector<FModule::FAttributeRoot>& { return Module.CustomOutputRoots; }

		static auto Replace(FModule& Module, size_t Index, FPendingValue Value) -> void
		{
			check(Value);
			Module.Values.Storage.at(Index) = std::move(Value);
		}

		static auto Append(FModule& Module, FPendingValue Value) -> uint32
		{
			check(Value);
			auto& Values = Module.Values.Storage;
			const auto Index = static_cast<uint32>(Values.size());
			Values.push_back(std::move(Value));
			return Index;
		}
	};

	inline auto MakeValue(FOperationView Operation,
		EMaterialProgramValueType Type = EMaterialProgramValueType::Float,
		std::span<const uint32> Uses = {},
		EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both) -> FPendingValue
	{
		const FMaterialValueSemantics Result{Type, Stages};
		return Operation.Visit([&]<class T>(const T& Data) -> FPendingValue {
			if constexpr (std::same_as<T, FShaderFunctionCall>)
			{
				if (Uses.size() > MaterialProgramMaxNodeInputCount) return {};
				return std::make_unique<FCall>(Data, Result, Uses);
			}
			else if constexpr (std::same_as<T, FOperator>)
			{
				if (Uses.size() > 3) return {};
				return std::make_unique<FArithmetic>(Data, Result, Uses);
			}
			else if constexpr (std::same_as<T, FTextureRead> || std::same_as<T, EComposite>)
			{
				if (Uses.size() > 4) return {};
				using Instruction = std::conditional_t<std::same_as<T, FTextureRead>, FSample, FComposite>;
				return std::make_unique<Instruction>(Data, Result, Uses);
			}
			else if constexpr (std::same_as<T, FSwizzle> || std::same_as<T, FVertexInterpolator>
				|| std::same_as<T, FTransform> || std::same_as<T, FSceneTextureRead> || std::same_as<T, EExternal>)
			{
				if constexpr (std::same_as<T, EExternal>)
					if (Data != EExternal::UVChannel)
						return Uses.empty() ? std::make_unique<TLeaf<T>>(Data, Result) : FPendingValue{};
				if (Uses.size() != 1) return {};
				if constexpr (std::same_as<T, FSwizzle>)
				{
					auto Mask = Data;
					for (size_t I = Mask.Length; I < Mask.Components.size(); ++I) Mask.Components[I] = 0;
					return std::make_unique<TUnary<T>>(Mask, Result, Uses);
				}
				return std::make_unique<TUnary<T>>(Data, Result, Uses);
			}
			else
			{
				if (!Uses.empty()) return {};
				if constexpr (std::same_as<T, FConstant>)
				{
					auto V = Data;
					if (Type < EMaterialProgramValueType::Float4) V.Literal.W = 0;
					if (Type < EMaterialProgramValueType::Float3) V.Literal.Z = 0;
					if (Type < EMaterialProgramValueType::Float2) V.Literal.Y = 0;
					return std::make_unique<TLeaf<T>>(V, Result);
				}
				if constexpr (std::same_as<T, FParameter>)
					return std::make_unique<TLeaf<T>>(FParameter{Data.Op, StringUtils::FoldAscii(Data.Name)}, Result);
				return std::make_unique<TLeaf<T>>(Data, Result);
			}
		});
	}

	inline auto MakeValue(FOperationView Operation, EMaterialProgramValueType Type,
		std::initializer_list<uint32> Uses, EMaterialEvaluationStage Stages = EMaterialEvaluationStage::Both) -> FPendingValue
	{
		return MakeValue(Operation, Type, std::span<const uint32>(Uses), Stages);
	}
}
