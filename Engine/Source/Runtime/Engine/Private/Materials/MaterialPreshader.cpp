#include "Materials/MaterialPreshader.h"
#include "Materials/MaterialParameterValues.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialNumericOperations.h"
#include "MaterialParameterValidation.h"
#include <memory_resource>

namespace Durin
{
	auto FUniformExpressionSet::RunPreshader(const FMaterialInstanceParameterSet* Inputs, std::span<std::byte> Outputs) const -> bool
	{
		using namespace MaterialNumeric;
		const auto& P = Preshader;
		const auto Count = Layout.OutputSlotCount();
		if (!FMaterialPreshader::Fits(P.Loads.size(), P.Constants.size(), P.Instructions.size(), P.ScratchSlots, Count)
			|| P.OutputWidths.size() != Count || P.Loads.size() != NumericParameters.size()
			|| (Inputs && Outputs.size() != Count * sizeof(FLanes))) return false;

		// Each occupied lane identifies the complete range that produced it.
		// Replacing part of a scratch value invalidates the entire old range.
		struct FSlot
		{
			std::array<uint8, 4> Owners{};
			uint8 Read = 0;
		};
		// Keep small evaluations local. Both bounded arrays expire together.
		alignas(FLanes) std::byte Local[512];
		std::pmr::monotonic_buffer_resource Arena(Local, sizeof(Local));
		std::pmr::vector<FSlot> Slots(Count + P.ScratchSlots, &Arena);
		std::pmr::vector<FLanes> Scratch(Inputs ? P.ScratchSlots : 0, &Arena);
		const auto Address = [&](FPreshaderRange Range) -> std::byte* {
			if (Range.Slot() < Count) return Outputs.data() + Range.Offset * sizeof(float);
			return reinterpret_cast<std::byte*>(Scratch[Range.Slot() - Count].data() + Range.Lane());
		};
		const auto Write = [&](uint16 Offset, uint8 Width, const float* Value) {
			const FPreshaderRange Range{Offset, Width};
			if (!Range.IsValid() || Range.Slot() >= Slots.size()) return false;
			auto& Slot = Slots[Range.Slot()];
			const auto Mask = Range.Mask();
			for (uint32 I = Range.Lane(); I < Range.Lane() + Width; ++I)
			{
				const auto Old = Slot.Owners[I];
				if (!Old) continue;
				if (Range.Slot() < Count || !(Slot.Read & Old)) return false;
				for (auto& Owner : Slot.Owners)
					if (Owner == Old) Owner = 0;
				Slot.Read &= ~Old;
			}
			std::fill_n(Slot.Owners.begin() + Range.Lane(), Width, Mask);
			if (Inputs) std::memcpy(Address(Range), Value, Width * sizeof(float));
			return true;
		};

		std::array<bool, MaterialMaxParameterDefinitionCount> Loaded{};
		for (const auto& Load : P.Loads)
		{
			const auto Index = Load.InputIndex;
			if (Index >= NumericParameters.size() || std::exchange(Loaded[Index], true)) return false;
			const auto Width = MaterialNumericSize(NumericParameters[Index].Type) / sizeof(float);
			FLanes Value{};
			if (Inputs)
			{
				const auto& Entry = Inputs->GetInputs()[Index];
				if (Entry.Input.IsTexture() || Entry.Input.Index != Index || !Matches(Entry.Input, Entry.Value)
					|| Private::PackMaterialUniform(Entry.Value, Value) != Width) return false;
			}
			if (!Load.Width || Load.FirstLane + Load.Width > Width) return false;
			if (!Write(Load.Destination, Load.Width, Value.data() + Load.FirstLane)) return false;
		}
		for (const auto& C : P.Constants)
		{
			FLanes Value{};
			if (!C.Width || C.Width > 4) return false;
			for (uint32 Lane = 0; Lane < C.Width; ++Lane)
			{
				if (!std::isfinite(C.Value[Lane])) return false;
				Value[Lane] = C.Value[Lane];
			}
			for (uint32 Lane = C.Width; Lane < 4; ++Lane)
				if (C.Value[Lane] != 0.f) return false;
			if (!Write(C.Destination, C.Width, Value.data())) return false;
		}

		for (const auto& I : P.Instructions)
		{
			if (!I.Arity || I.Arity > 4 || !I.Width || I.Width > 4) return false;
			std::array<FLanes, 4> Args{};
			for (uint32 A = 0; A < 4; ++A)
			{
				const auto Source = I.Sources[A];
				if (A >= I.Arity)
				{
					if (Source != FPreshaderRange{}) return false;
					continue;
				}
				if (!Source.IsValid() || Source.Slot() >= Slots.size()) return false;
				auto& Slot = Slots[Source.Slot()];
				const auto Owner = Slot.Owners[Source.Lane()];
				if ((Owner & Source.Mask()) != Source.Mask()) return false;
				Slot.Read |= Owner;
				if (Inputs) std::memcpy(Args[A].data(), Address(Source), Source.Width * sizeof(float));
			}
			const auto W = I.Sources[0].Width;
			FLanes Result{};
			if (I.Op == EPreshaderOpcode::Swizzle)
			{
				if (I.Arity != 1 || I.Swizzle >> (2 * I.Width)) return false;
				for (uint32 Lane = 0; Lane < I.Width; ++Lane)
				{
					const auto Source = (I.Swizzle >> (2 * Lane)) & 3;
					if (Source >= W) return false;
					Result[Lane] = Args[0][Source];
				}
			}
			else if (I.Op == EPreshaderOpcode::Make)
			{
				if (I.Swizzle || I.Width < 2 || I.Arity != I.Width) return false;
				for (uint32 Lane = 0; Lane < I.Width; ++Lane)
				{
					if (I.Sources[Lane].Width != 1) return false;
					Result[Lane] = Args[Lane][0];
				}
			}
			else
			{
				const auto Op = Arithmetic(I.Op);
				if (!Op || I.Swizzle) return false;
				const auto Operation = Describe(*Op);
				const auto Shape = Operation.Shape;
				if (I.Arity != (Shape == EShape::Unary ? 1 : Shape == EShape::Blend ? 3 : 2)
					|| I.Width != (Shape == EShape::BinaryReduction ? 1 : W)
					|| (Shape == EShape::Vector3Pair && W != 3)) return false;
				for (uint32 A = 1; A < I.Arity; ++A)
				{
					const auto Width = I.Sources[A].Width;
					if (A == 2 && Width == 1) Args[A].fill(Args[A][0]);
					else if (Width != W) return false;
				}
				if (Inputs)
				{
					const auto Value = MaterialNumeric::Evaluate(*Op, W, Args[0], Args[1], Args[2]);
					if (!Value) return false;
					Result = *Value;
				}
			}
			if (!Write(I.Destination, I.Width, Result.data())) return false;
		}
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			const auto Width = P.OutputWidths[Index];
			if (!Width || Width > 4) return false;
			for (uint32 Lane = 0; Lane < 4; ++Lane)
				if (bool(Slots[Index].Owners[Lane]) != (Lane < Width)) return false;
		}
		for (size_t Index = Count; Index < Slots.size(); ++Index)
			if (!Slots[Index].Read) return false;
		return true;
	}
}
