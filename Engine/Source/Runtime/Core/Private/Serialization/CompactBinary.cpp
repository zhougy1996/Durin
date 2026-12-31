#include "Serialization/CompactBinary.h"
#include "Misc/AssertionMacros.h"
#include "Serialization/BinaryEncoding.h"

namespace Durin
{
	namespace
	{
		constexpr uint64 HeaderSize = 13; // type, name bytes, payload bytes
		constexpr size_t ContainerSize = HeaderSize + sizeof(uint32);
		struct FParts { ECbFieldType Type{}; uint32 NameSize = 0; uint64 PayloadSize = 0; uint64 PayloadOffset = 0; };

		template<typename T> auto Append(FByteBuffer& Out, T Value) -> void
		{
			const auto Encoded = EncodeBinaryInteger(Value);
			Out.insert(Out.end(), Encoded.begin(), Encoded.end());
		}
		auto ReadHeader(FByteView Bytes) -> FParts
		{
			const uint32 NameSize = DecodeBinaryInteger<uint32>(Bytes.subspan<1, 4>());
			return {static_cast<ECbFieldType>(uint8(Bytes[0])), NameSize,
				DecodeBinaryInteger<uint64>(Bytes.subspan<5, 8>()), HeaderSize + NameSize};
		}
		template<typename T> auto ReadScalar(FByteView Payload) -> T
		{
			return DecodeBinaryInteger<T>(Payload.first<sizeof(T)>());
		}

		// Consume one field. The caller checks that the root or container has no trailing bytes.
		auto ValidateField(FByteView& Input, const FCbLimits& Limits, uint32 Depth,
			uint32& FieldCount) -> bool
		{
			if (Input.size() < HeaderSize || Depth > Limits.MaximumDepth || FieldCount >= Limits.MaximumFields) return false;
			++FieldCount;
			const auto P = ReadHeader(Input);
			if (P.Type > ECbFieldType::Object || P.PayloadOffset > Input.size()
				|| P.PayloadSize > Input.size() - P.PayloadOffset) return false;
			const auto Payload = Input.subspan(P.PayloadOffset, P.PayloadSize);
			Input = Input.subspan(P.PayloadOffset + P.PayloadSize);
			switch (P.Type)
			{
			case ECbFieldType::Null: return Payload.empty();
			case ECbFieldType::Bool: return Payload.size() == 1 && uint8(Payload[0]) <= 1;
			case ECbFieldType::Float32: return Payload.size() == 4;
			case ECbFieldType::Int64: case ECbFieldType::UInt64: case ECbFieldType::Float64: return Payload.size() == 8;
			case ECbFieldType::String: case ECbFieldType::Binary: return true;
			case ECbFieldType::ObjectId: return Payload.size() == 12;
			case ECbFieldType::Array: case ECbFieldType::Object:
			{
				if (Payload.size() < 4) return false;
				const auto Count = ReadScalar<uint32>(Payload);
				if (Count > Limits.MaximumFields - FieldCount) return false;
				auto Children = Payload.subspan(sizeof(uint32));
				for (uint32 I = 0; I < Count; ++I)
				{
					if (!ValidateField(Children, Limits, Depth + 1, FieldCount)) return false;
				}
				return Children.empty();
			}
			}
			return false;
		}
	}

	FCbFieldView::FCbFieldView(FByteView Fields)
	{
		if (Fields.empty()) return;
		const auto Header = ReadHeader(Fields);
		Type = Header.Type;
		NameSize = Header.NameSize;
		Payload = Fields.subspan(Header.PayloadOffset, Header.PayloadSize);
	}

	auto FCbFieldView::GetBytes() const -> FByteView
	{
		if (!IsValid()) return {};
		const size_t Prefix = HeaderSize + NameSize;
		return {Payload.data() - Prefix, Prefix + Payload.size()};
	}

	auto FCbFieldView::GetChildCount() const -> uint32
	{
		return IsValid() ? ReadScalar<uint32>(Payload) : 0;
	}

	auto FCbFieldView::IterateChildren() const -> FCbFieldViewIterator
	{
		return IsValid() ? FCbFieldViewIterator(Payload.subspan(sizeof(uint32))) : FCbFieldViewIterator{};
	}

	FCbFieldViewIterator::FCbFieldViewIterator(FByteView Fields)
		: Current(Fields), End(Fields.data() + Fields.size())
	{
	}

	auto FCbFieldViewIterator::operator++() -> FCbFieldViewIterator&
	{
		const auto Next = Current.Payload.data() + Current.Payload.size();
		Current = FCbFieldView(FByteView(Next, End));
		return *this;
	}

	auto FCbField::TryLoad(FSharedByteBuffer Bytes, FCbLimits Limits) -> std::expected<FCbField, std::string>
	{
		uint32 Count = 0;
		auto Input = Bytes.GetBytes();
		if (!ValidateField(Input, Limits, 0, Count) || !Input.empty())
			return std::unexpected("Compact Binary field is malformed or exceeds read limits.");
		return FCbField(std::move(Bytes));
	}
	auto FCbObject::TryLoad(FSharedByteBuffer Bytes, FCbLimits Limits) -> std::expected<FCbObject, std::string>
	{
		auto Field = FCbField::TryLoad(std::move(Bytes), Limits);
		if (!Field || Field->GetType() != ECbFieldType::Object) return std::unexpected("Compact Binary value is not an object.");
		return FCbObject(std::move(*Field));
	}
	auto FCbArray::TryLoad(FSharedByteBuffer Bytes, FCbLimits Limits) -> std::expected<FCbArray, std::string>
	{
		auto Field = FCbField::TryLoad(std::move(Bytes), Limits);
		if (!Field || Field->GetType() != ECbFieldType::Array) return std::unexpected("Compact Binary value is not an array.");
		return FCbArray(std::move(*Field));
	}
	auto FCbField::GetView() const & -> FCbFieldView { return FCbFieldView(Bytes.GetBytes()); }
	auto FCbObject::GetView() const & -> FCbObjectView { return FCbObjectView(Field.GetView()); }
	auto FCbArray::GetView() const & -> FCbArrayView { return FCbArrayView(Field.GetView()); }

	auto FCbField::MakeView(FCbFieldView View, const FSharedByteBuffer& Outer) -> FCbField
	{
		if (!View.IsValid()) return {};
		const auto Range = View.GetBytes();
		// MakeView bounds the subrange, including views from an unrelated owner.
		const auto Offset = reinterpret_cast<uintptr_t>(Range.data()) - reinterpret_cast<uintptr_t>(Outer.data());
		return FCbField(Outer.MakeView(Offset, Range.size()));
	}
	auto FCbObject::Find(std::string_view Name) const -> FCbField { return FCbField::MakeView(GetView().Find(Name), GetBytes()); }
	auto FCbArray::At(uint32 Index) const -> FCbField { return FCbField::MakeView(GetView().At(Index), GetBytes()); }
	auto FCbField::AsObject() const & -> FCbObject { return FCbField(*this).AsObject(); }
	auto FCbField::AsObject() && -> FCbObject
	{
		return GetType() == ECbFieldType::Object ? FCbObject(std::move(*this)) : FCbObject{};
	}
	auto FCbField::AsArray() const & -> FCbArray { return FCbField(*this).AsArray(); }
	auto FCbField::AsArray() && -> FCbArray
	{
		return GetType() == ECbFieldType::Array ? FCbArray(std::move(*this)) : FCbArray{};
	}
	auto FCbField::AsBinary() const -> FSharedByteBuffer
	{
		auto Field = GetView();
		const auto Payload = Field.AsBinaryView();
		if (Field.HasError()) return {};
		return Bytes.MakeView(Bytes.size() - Payload.size(), Payload.size());
	}

	auto FCbFieldView::CheckType(ECbFieldType Expected) -> bool
	{
		Error = Type == Expected ? ECbFieldError::None : ECbFieldError::TypeError;
		return !HasError();
	}

	auto FCbFieldView::AsBool(bool Default) -> bool
	{
		return CheckType(ECbFieldType::Bool) ? Payload.front() != std::byte{} : Default;
	}

	template<typename T>
	auto FCbFieldView::AsNumber(T Default) -> T
	{
		Error = ECbFieldError::None;
		auto FromInteger = [&](auto Value) -> T
		{
			if constexpr (std::is_integral_v<T>)
			{
				if (std::in_range<T>(Value)) return static_cast<T>(Value);
			}
			else
			{
				// Compact Binary admits integer magnitudes strictly below 2^precision.
				constexpr int64 Limit = int64{1} << std::numeric_limits<T>::digits;
				if (std::cmp_greater(Value, -Limit) && std::cmp_less(Value, Limit)) return static_cast<T>(Value);
			}
			Error = ECbFieldError::RangeError;
			return Default;
		};
		if (Type == ECbFieldType::Int64) return FromInteger(ReadScalar<int64>(Payload));
		if (Type == ECbFieldType::UInt64) return FromInteger(ReadScalar<uint64>(Payload));
		if constexpr (std::is_floating_point_v<T>)
		{
			if (Type == ECbFieldType::Float32) return std::bit_cast<float>(ReadScalar<uint32>(Payload));
			if (Type == ECbFieldType::Float64)
			{
				if constexpr (std::is_same_v<T, double>) return std::bit_cast<double>(ReadScalar<uint64>(Payload));
				else
				{
					Error = ECbFieldError::RangeError;
					return Default;
				}
			}
		}
		Error = ECbFieldError::TypeError;
		return Default;
	}

	auto FCbFieldView::AsInt8(int8 Default) -> int8 { return AsNumber(Default); }
	auto FCbFieldView::AsInt16(int16 Default) -> int16 { return AsNumber(Default); }
	auto FCbFieldView::AsInt32(int32 Default) -> int32 { return AsNumber(Default); }
	auto FCbFieldView::AsInt64(int64 Default) -> int64 { return AsNumber(Default); }
	auto FCbFieldView::AsUInt8(uint8 Default) -> uint8 { return AsNumber(Default); }
	auto FCbFieldView::AsUInt16(uint16 Default) -> uint16 { return AsNumber(Default); }
	auto FCbFieldView::AsUInt32(uint32 Default) -> uint32 { return AsNumber(Default); }
	auto FCbFieldView::AsUInt64(uint64 Default) -> uint64 { return AsNumber(Default); }
	auto FCbFieldView::AsFloat(float Default) -> float { return AsNumber(Default); }
	auto FCbFieldView::AsDouble(double Default) -> double { return AsNumber(Default); }

	auto FCbFieldView::AsString(std::string_view Default) -> std::string_view
	{
		return CheckType(ECbFieldType::String) ? std::string_view(reinterpret_cast<const char*>(Payload.data()), Payload.size()) : Default;
	}
	auto FCbFieldView::AsBinaryView(FByteView Default) -> FByteView
	{
		return CheckType(ECbFieldType::Binary) ? Payload : Default;
	}
	auto FCbFieldView::AsObjectId(const FCbObjectId& Default) -> FCbObjectId
	{
		if (!CheckType(ECbFieldType::ObjectId)) return Default;
		FCbObjectId Id;
		std::memcpy(Id.Bytes.data(), Payload.data(), Id.Bytes.size());
		return Id;
	}
	auto FCbFieldView::AsObjectView() -> FCbObjectView { return CheckType(ECbFieldType::Object) ? FCbObjectView(*this) : FCbObjectView{}; }
	auto FCbFieldView::AsArrayView() -> FCbArrayView { return CheckType(ECbFieldType::Array) ? FCbArrayView(*this) : FCbArrayView{}; }
	auto FCbObjectView::begin() const -> FCbFieldViewIterator { return Field.IterateChildren(); }
	auto FCbArrayView::begin() const -> FCbFieldViewIterator { return Field.IterateChildren(); }
	auto FCbObjectView::Num() const -> uint32 { return Field.GetChildCount(); }
	auto FCbArrayView::Num() const -> uint32 { return Field.GetChildCount(); }
	auto FCbObjectView::Find(std::string_view Name) const -> FCbFieldView
	{
		for (const auto Item : *this)
			if (Item.GetName() == Name) return Item;
		return {};
	}
	auto FCbArrayView::At(uint32 Index) const -> FCbFieldView
	{
		if (Index >= Num()) return {};
		auto It = begin();
		for (; Index; --Index) ++It;
		return *It;
	}

	auto FCbWriter::Add(ECbFieldType Type, FByteView Payload, std::string_view Name) -> void
	{
		require(Current.Count < UINT32_MAX && Name.size() <= UINT32_MAX);
		const bool Named = !Name.empty();
		check(!Current.Count || Current.Named == Named);
		if (Data.empty())
		{
			Data.reserve(ContainerSize + HeaderSize + Name.size() + Payload.size());
			Data.resize(ContainerSize);
		}
		Current.Named = Named;
		++Current.Count;
		Data.push_back(std::byte(Type));
		Append(Data, uint32(Name.size()));
		Append(Data, uint64(Payload.size()));
		const auto NameBytes = std::as_bytes(std::span(Name));
		Data.insert(Data.end(), NameBytes.begin(), NameBytes.end());
		Data.insert(Data.end(), Payload.begin(), Payload.end());
	}
	auto FCbWriter::AddNull(std::string_view N) -> void { Add(ECbFieldType::Null, {}, N); }
	auto FCbWriter::AddBool(bool V, std::string_view N) -> void { const uint8 X = V; Add(ECbFieldType::Bool, std::as_bytes(std::span(&X, 1)), N); }
	auto FCbWriter::AddInt64(int64 V, std::string_view N) -> void { const auto X = EncodeBinaryInteger(V); Add(ECbFieldType::Int64, X, N); }
	auto FCbWriter::AddUInt64(uint64 V, std::string_view N) -> void { const auto X = EncodeBinaryInteger(V); Add(ECbFieldType::UInt64, X, N); }
	auto FCbWriter::AddFloat32(float V, std::string_view N) -> void { const auto X = EncodeBinaryInteger(std::bit_cast<uint32>(V)); Add(ECbFieldType::Float32, X, N); }
	auto FCbWriter::AddFloat64(double V, std::string_view N) -> void { const auto X = EncodeBinaryInteger(std::bit_cast<uint64>(V)); Add(ECbFieldType::Float64, X, N); }
	auto FCbWriter::AddString(std::string_view Value, std::string_view Name) -> void
	{
		Add(ECbFieldType::String, std::as_bytes(std::span(Value)), Name);
	}
	auto FCbWriter::AddBinary(FByteView Value, std::string_view Name) -> void { Add(ECbFieldType::Binary, Value, Name); }
	auto FCbWriter::AddObjectId(FCbObjectId V, std::string_view N) -> void { Add(ECbFieldType::ObjectId, std::as_bytes(std::span(V.Bytes)), N); }

	auto FCbWriter::AddContainer(const FCbFieldView& Field, std::string_view Name) -> void
	{
		require(Field.IsValid());
		Add(Field.Type, Field.Payload, Name);
	}

	auto FCbWriter::AddObject(FCbObjectView Value, std::string_view Name) -> void { AddContainer(Value.Field, Name); }
	auto FCbWriter::AddArray(FCbArrayView Value, std::string_view Name) -> void { AddContainer(Value.Field, Name); }

	auto FCbWriter::Begin(ECbFieldType Type, std::string_view Name) -> void
	{
		const size_t Header = Data.empty() ? ContainerSize : Data.size();
		Add(Type, EncodeBinaryInteger(uint32(0)), Name);
		Parents.push_back(Current);
		Current = {.Header = Header};
	}

	auto FCbWriter::Finish(ECbFieldType Type) -> void
	{
		check(!Current.Count || Current.Named == (Type == ECbFieldType::Object));
		auto Field = FMutableByteView(Data).subspan(Current.Header);
		const auto Offset = ReadHeader(Field).PayloadOffset;
		Field[0] = std::byte(Type);
		std::ranges::copy(EncodeBinaryInteger(uint64(Field.size() - Offset)), Field.begin() + 5);
		std::ranges::copy(EncodeBinaryInteger(Current.Count), Field.begin() + Offset);
	}

	auto FCbWriter::End(ECbFieldType Type) -> void
	{
		require(!Parents.empty());
		check(Data[Current.Header] == std::byte(Type));
		Finish(Type);
		Current = Parents.back();
		Parents.pop_back();
	}

	auto FCbWriter::BeginObject(std::string_view Name) -> void { Begin(ECbFieldType::Object, Name); }
	auto FCbWriter::EndObject() -> void { End(ECbFieldType::Object); }
	auto FCbWriter::BeginArray(std::string_view Name) -> void { Begin(ECbFieldType::Array, Name); }
	auto FCbWriter::EndArray() -> void { End(ECbFieldType::Array); }

	auto FCbWriter::Save(ECbFieldType Type) -> FCbField
	{
		require(Parents.empty());
		if (Data.empty()) Data.resize(ContainerSize);
		Finish(Type);
		Current = {};
		return FCbField(FSharedByteBuffer::Take(std::move(Data)));
	}

	auto FCbWriter::SaveObject() -> FCbObject { return FCbObject(Save(ECbFieldType::Object)); }
	auto FCbWriter::SaveArray() -> FCbArray { return FCbArray(Save(ECbFieldType::Array)); }
}
