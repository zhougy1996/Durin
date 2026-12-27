#include "Materials/MaterialPreshader.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialNumericKernels.h"

namespace Durin
{
	namespace
	{
		// A lane records the complete range that produced it. Reusing any part
		// of a temporary retires the old owner, including its untouched lanes.
		struct FSlot
		{
			std::array<uint8, 4> Owners{};

			auto Write(FPreshaderRange Range, bool Output) -> bool
			{
				for (uint32 I = Range.Lane(); I < Range.Lane() + Range.Width; ++I)
				{
					const auto Old = Owners[I];
					if (!Old) continue;
					if (Output) return false;
					std::ranges::replace(Owners, Old, uint8{0});
				}
				std::fill_n(Owners.begin() + Range.Lane(), Range.Width, Range.Mask());
				return true;
			}
		};

		auto ValidateOperands(const FPreshaderInstruction& I) -> bool
		{
			using namespace MaterialNumeric;
			if (!I.Arity || I.Arity > I.Sources.size() || !I.Width || I.Width > 4) return false;
			for (size_t A = I.Arity; A < I.Sources.size(); ++A)
				if (I.Sources[A] != FPreshaderRange{}) return false;

			const auto Width = I.Sources[0].Width;
			if (I.Op == EPreshaderOpcode::Swizzle)
			{
				if (I.Arity != 1 || I.Swizzle >> (2 * I.Width)) return false;
				for (uint32 Lane = 0; Lane < I.Width; ++Lane)
					if (((I.Swizzle >> (2 * Lane)) & 3) >= Width) return false;
				return true;
			}
			if (I.Swizzle) return false;
			if (I.Op == EPreshaderOpcode::Make)
			{
				if (I.Width < 2 || I.Arity != I.Width) return false;
				for (uint32 A = 0; A < I.Arity; ++A)
					if (I.Sources[A].Width != 1) return false;
				return true;
			}

			const auto Shape = UniformShape(I.Op);
			if (I.Width != (Shape == EShape::BinaryReduction ? 1 : Width)) return false;
			switch (Shape)
			{
			case EShape::Unary: return I.Arity == 1;
			case EShape::Blend:
				return I.Arity == 3 && I.Sources[1].Width == Width
					&& (I.Sources[2].Width == Width || I.Sources[2].Width == 1);
			case EShape::Vector3Pair:
				if (Width != 3) return false;
				[[fallthrough]];
			case EShape::Binary:
			case EShape::BinaryReduction:
				return I.Arity == 2 && I.Sources[1].Width == Width;
			default: return false;
			}
		}
	}

	auto FUniformExpressionData::ValidatePreshader() const -> bool
	{
		const auto& P = Preshader;
		const auto Count = Layout.OutputSlotCount();
		if (!FMaterialPreshader::Fits(P.Loads.size(), P.Constants.size(), P.Instructions.size(), P.ScratchSlots, Count)
			|| P.OutputWidths.size() != Count || P.Loads.size() != NumericParameters.size()) return false;

		std::vector<FSlot> Slots(Count + P.ScratchSlots);
		const auto Write = [&](FPreshaderRange Range) {
			return Range.IsValid() && Range.Slot() < Slots.size() && Slots[Range.Slot()].Write(Range, Range.Slot() < Count);
		};
		std::array<bool, MaterialMaxParameterDefinitionCount> Loaded{};
		for (const auto& Load : P.Loads)
		{
			const auto Index = Load.InputIndex;
			if (Index >= NumericParameters.size() || std::exchange(Loaded[Index], true)) return false;
			const auto Width = MaterialNumericSize(NumericParameters[Index].Type) / sizeof(float);
			if (Load.FirstLane + Load.Width > Width || !Write({Load.Destination, Load.Width})) return false;
		}
		for (const auto& C : P.Constants)
		{
			if (!Write({C.Destination, C.Width})) return false;
			for (size_t Lane = 0; Lane < C.Value.size(); ++Lane)
				if (Lane < C.Width ? !std::isfinite(C.Value[Lane]) : C.Value[Lane] != 0.f) return false;
		}
		for (const auto& I : P.Instructions)
		{
			if (!ValidateOperands(I)) return false;
			// All operands are gathered before the result replaces any source.
			for (uint32 A = 0; A < I.Arity; ++A)
			{
				const auto Source = I.Sources[A];
				if (!Source.IsValid() || Source.Slot() >= Slots.size()) return false;
				const auto Owner = Slots[Source.Slot()].Owners[Source.Lane()];
				if ((Owner & Source.Mask()) != Source.Mask()) return false;
			}
			if (!Write({I.Destination, I.Width})) return false;
		}
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			const auto Width = P.OutputWidths[Index];
			if (!Width || Width > 4) return false;
			for (uint32 Lane = 0; Lane < 4; ++Lane)
				if (bool(Slots[Index].Owners[Lane]) != (Lane < Width)) return false;
		}
		return true;
	}

	auto FUniformExpressionSet::RunPreshader(std::span<const std::array<float, 4>> Inputs, std::span<std::byte> Outputs,
		std::span<MaterialNumeric::FLanes> Scratch) const -> bool
	{
		using namespace MaterialNumeric;
		const auto& P = Preshader;
		const auto Count = Layout.OutputSlotCount();
		if (Outputs.size() != Count * sizeof(FLanes) || Scratch.size() < P.ScratchSlots
			|| Inputs.size() != NumericParameters.size()) return false;

		// Admission proves each range stays in one slot and every read is initialized.
		const auto Address = [&](FPreshaderRange Range) -> std::byte* {
			check(Range.IsValid() && Range.Slot() < Count + P.ScratchSlots);
			if (Range.Slot() < Count) return Outputs.data() + Range.Offset * sizeof(float);
			return reinterpret_cast<std::byte*>(Scratch[Range.Slot() - Count].data() + Range.Lane());
		};
		const auto Write = [&](FPreshaderRange Range, const float* Value) {
			std::memcpy(Address(Range), Value, Range.Width * sizeof(float));
		};

		for (const auto& Load : P.Loads)
			Write({Load.Destination, Load.Width}, Inputs[Load.InputIndex].data() + Load.FirstLane);
		for (const auto& C : P.Constants)
			Write({C.Destination, C.Width}, C.Value.data());
		for (const auto& I : P.Instructions)
		{
			std::array<FLanes, 4> Args{};
			for (uint32 A = 0; A < I.Arity; ++A)
			{
				const auto Source = I.Sources[A];
				std::memcpy(Args[A].data(), Address(Source), Source.Width * sizeof(float));
			}
			const auto& X = Args[0];
			const auto& Y = Args[1];
			const auto& Z = Args[2];
			FLanes Result{};
			const auto Map = [&](auto LaneValue) {
				for (uint32 L = 0; L < I.Width; ++L) Result[L] = LaneValue(L);
			};
			using enum EPreshaderOpcode;
			switch (I.Op)
			{
			case Make: Map([&](uint32 L) { return Args[L][0]; }); break;
			case Swizzle: Map([&](uint32 L) { return X[(I.Swizzle >> (2 * L)) & 3]; }); break;
			case Add: Map([&](uint32 L) { return X[L] + Y[L]; }); break;
			case Subtract: Map([&](uint32 L) { return X[L] - Y[L]; }); break;
			case Multiply: Map([&](uint32 L) { return X[L] * Y[L]; }); break;
			case Minimum: Map([&](uint32 L) { return std::min(X[L], Y[L]); }); break;
			case Maximum: Map([&](uint32 L) { return std::max(X[L], Y[L]); }); break;
			case Negate: Map([&](uint32 L) { return -X[L]; }); break;
			case OneMinus: Map([&](uint32 L) { return 1.f - X[L]; }); break;
			case Absolute: Map([&](uint32 L) { return std::abs(X[L]); }); break;
			case Saturate: Map([&](uint32 L) { return std::clamp(X[L], 0.f, 1.f); }); break;
			case Lerp:
				Map([&](uint32 L) { return X[L] + Z[I.Sources[2].Width == 1 ? 0 : L] * (Y[L] - X[L]); });
				break;
			case Dot: Result[0] = DotProduct(I.Sources[0].Width, X, Y); break;
			case Cross: Result = CrossProduct(X, Y); break;
			}
			if (!IsFinite(Result)) return false;
			Write({I.Destination, I.Width}, Result.data());
		}
		return true;
	}
}
