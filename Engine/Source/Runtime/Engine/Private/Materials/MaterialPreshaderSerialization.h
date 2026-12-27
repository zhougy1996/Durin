#pragma once

#include "Materials/MaterialPreshader.h"
#include "Serialization/Archive.h"

namespace Durin::MaterialCookedPrivate
{
	// FArchive accepts mutable fields. Stage one record at a time when saving a const product.
	template<class T, class F>
	auto SerializeRecord(FArchive& Ar, T& Record, F Visit) -> void
	{
		if constexpr (std::is_const_v<T>)
		{
			auto Copy = Record;
			Visit(Ar, Copy);
		}
		else Visit(Ar, Record);
	}

	auto SerializeValues(FArchive& Ar, auto&... Values) -> void
	{
		(SerializeRecord(Ar, Values, [](FArchive& Field, auto& Value) { Field << Value; }), ...);
	}

	template<class T>
	auto SerializePreshader(FArchive& Ar, T& P) -> void
	{
		if (Ar.IsSaving() && !FMaterialPreshader::Fits(P.Loads.size(), P.Constants.size(), P.Instructions.size(), P.ScratchSlots, P.OutputWidths.size()))
		{
			Ar.Fail(EArchiveFailureCode::LimitExceeded, "Oversized material preshader.");
			return;
		}
		uint16 Inputs = static_cast<uint16>(P.Loads.size()), Literals = static_cast<uint16>(P.Constants.size());
		uint16 Ops = static_cast<uint16>(P.Instructions.size());
		uint16 Outputs = static_cast<uint16>(P.OutputWidths.size());
		SerializeValues(Ar, Inputs, Literals, Ops, P.ScratchSlots, Outputs);
		if (Ar.IsError()) return;
		if (!FMaterialPreshader::Fits(Inputs, Literals, Ops, P.ScratchSlots, Outputs))
		{
			Ar.Fail(EArchiveFailureCode::LimitExceeded, "Oversized cooked material preshader.");
			return;
		}
		if constexpr (!std::is_const_v<T>)
		{
			if (Ar.IsLoading() && FMaterialPreshader::RecordBytes(Inputs, Literals, Ops, Outputs) > Ar.GetRemainingPayloadBytes())
			{
				Ar.Fail(EArchiveFailureCode::InvalidData, "Truncated cooked material preshader.");
				return;
			}
			P.Loads.resize(Inputs);
			P.Constants.resize(Literals);
			P.Instructions.resize(Ops);
			P.OutputWidths.resize(Outputs);
		}
		for (auto& Width : P.OutputWidths) SerializeValues(Ar, Width);
		for (auto& Load : P.Loads) SerializeValues(Ar, Load.InputIndex, Load.Destination, Load.FirstLane, Load.Width);
		for (auto& C : P.Constants)
		{
			SerializeValues(Ar, C.Destination, C.Width);
			for (auto& Lane : C.Value) SerializeValues(Ar, Lane);
		}
		for (auto& I : P.Instructions)
		{
			SerializeValues(Ar, I.Op, I.Width, I.Destination);
			for (auto& Source : I.Sources) SerializeValues(Ar, Source.Offset, Source.Width);
			SerializeValues(Ar, I.Arity, I.Swizzle);
		}
	}
}
