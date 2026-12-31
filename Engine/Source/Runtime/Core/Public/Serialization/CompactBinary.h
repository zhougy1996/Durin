#pragma once

#include "Misc/CoreTypes.h"
#include "Containers/ContainersFwd.h"

#include "Misc/CoreStd.h"

#include "CoreAPI.h"
#include "Serialization/SharedByteBuffer.h"

namespace Durin
{
	enum class ECbFieldType : uint8
	{
		Null = 0, Bool = 1, Int64 = 2, UInt64 = 3, Float32 = 4, Float64 = 5,
		String = 6, Binary = 7, ObjectId = 8, Array = 9, Object = 10,
	};

	enum class ECbFieldError : uint8 { None, TypeError, RangeError };

	// Structural limits for TryLoad. The caller bounds the input buffer.
	struct FCbLimits
	{
		uint32 MaximumDepth = 32;
		uint32 MaximumFields = 4096;
	};

	struct FCbObjectId
	{
		std::array<uint8, 12> Bytes{};
		auto operator==(const FCbObjectId&) const -> bool = default;
		auto operator<=>(const FCbObjectId&) const = default;
	};

	class FCbObject;
	class FCbArray;
	class FCbFieldView;
	class FCbFieldViewIterator;
	class FCbObjectView;
	class FCbArrayView;

	class FCbField
	{
	public:
		FCbField() = default;
		CORE_API static auto TryLoad(FSharedByteBuffer Bytes, FCbLimits Limits = {})
			-> std::expected<FCbField, std::string>;
		auto IsValid() const -> bool { return !Bytes.IsEmpty(); }
		auto GetType() const -> ECbFieldType { return IsValid() ? static_cast<ECbFieldType>(uint8(Bytes[0])) : ECbFieldType::Null; }
		CORE_API auto GetView() const & -> FCbFieldView;
		auto GetView() const && -> FCbFieldView = delete;
		auto GetBytes() const & -> const FSharedByteBuffer& { return Bytes; }
		auto GetBytes() && -> FSharedByteBuffer { return std::move(Bytes); }
		// Retain a validated field from the specified backing buffer.
		CORE_API static auto MakeView(FCbFieldView View, const FSharedByteBuffer& Outer) -> FCbField;
		CORE_API auto AsObject() const & -> FCbObject;
		CORE_API auto AsObject() && -> FCbObject;
		CORE_API auto AsArray() const & -> FCbArray;
		CORE_API auto AsArray() && -> FCbArray;
		CORE_API auto AsBinary() const -> FSharedByteBuffer;
	private:
		friend class FCbWriter;
		explicit FCbField(FSharedByteBuffer InBytes) : Bytes(std::move(InBytes)) {}
		FSharedByteBuffer Bytes;
	};

	class FCbObject
	{
	public:
		FCbObject() = default;
		CORE_API static auto TryLoad(FSharedByteBuffer Bytes, FCbLimits Limits = {})
			-> std::expected<FCbObject, std::string>;
		auto IsValid() const -> bool { return Field.IsValid(); }
		CORE_API auto GetView() const & -> FCbObjectView;
		auto GetView() const && -> FCbObjectView = delete;
		CORE_API auto Find(std::string_view Name) const -> FCbField;
		auto GetBytes() const & -> const FSharedByteBuffer& { return Field.GetBytes(); }
		auto GetBytes() && -> FSharedByteBuffer { return std::move(Field).GetBytes(); }
	private:
		friend class FCbWriter;
		friend class FCbField;
		explicit FCbObject(FCbField InField) : Field(std::move(InField)) {}
		FCbField Field;
	};

	class FCbArray
	{
	public:
		FCbArray() = default;
		CORE_API static auto TryLoad(FSharedByteBuffer Bytes, FCbLimits Limits = {})
			-> std::expected<FCbArray, std::string>;
		auto IsValid() const -> bool { return Field.IsValid(); }
		CORE_API auto GetView() const & -> FCbArrayView;
		auto GetView() const && -> FCbArrayView = delete;
		CORE_API auto At(uint32 Index) const -> FCbField;
		auto GetBytes() const & -> const FSharedByteBuffer& { return Field.GetBytes(); }
		auto GetBytes() && -> FSharedByteBuffer { return std::move(Field).GetBytes(); }
	private:
		friend class FCbWriter;
		friend class FCbField;
		explicit FCbArray(FCbField InField) : Field(std::move(InField)) {}
		FCbField Field;
	};

	// Views and iterators borrow validated bytes. Keep the owner alive while reading them.
	class FCbFieldView
	{
	public:
		FCbFieldView() = default;
		auto IsValid() const -> bool { return Payload.data() != nullptr; }
		CORE_API auto GetBytes() const -> FByteView;
		auto GetType() const -> ECbFieldType { return Type; }
		auto GetName() const -> std::string_view
		{
			if (!NameSize) return {};
			return {reinterpret_cast<const char*>(Payload.data() - NameSize), NameSize};
		}
		// Each As* call replaces the previous error on this view.
		auto HasError() const -> bool { return Error != ECbFieldError::None; }
		auto GetError() const -> ECbFieldError { return Error; }

		CORE_API auto AsBool(bool Default = false) -> bool;
		CORE_API auto AsInt8(int8 Default = 0) -> int8;
		CORE_API auto AsInt16(int16 Default = 0) -> int16;
		CORE_API auto AsInt32(int32 Default = 0) -> int32;
		CORE_API auto AsInt64(int64 Default = 0) -> int64;
		CORE_API auto AsUInt8(uint8 Default = 0) -> uint8;
		CORE_API auto AsUInt16(uint16 Default = 0) -> uint16;
		CORE_API auto AsUInt32(uint32 Default = 0) -> uint32;
		CORE_API auto AsUInt64(uint64 Default = 0) -> uint64;
		CORE_API auto AsFloat(float Default = 0) -> float;
		CORE_API auto AsDouble(double Default = 0) -> double;
		CORE_API auto AsString(std::string_view Default = {}) -> std::string_view;
		CORE_API auto AsBinaryView(FByteView Default = {}) -> FByteView;
		CORE_API auto AsObjectId(const FCbObjectId& Default = {}) -> FCbObjectId;
		CORE_API auto AsObjectView() -> FCbObjectView;
		CORE_API auto AsArrayView() -> FCbArrayView;
	private:
		friend class FCbField;
		friend class FCbObjectView;
		friend class FCbArrayView;
		friend class FCbFieldViewIterator;
		friend class FCbWriter;

		// The range begins at a validated header and may include later siblings.
		explicit FCbFieldView(FByteView Fields);
		auto CheckType(ECbFieldType Expected) -> bool;
		template<typename T> auto AsNumber(T Default) -> T;
		auto GetChildCount() const -> uint32;
		auto IterateChildren() const -> FCbFieldViewIterator;

		FByteView Payload;
		uint32 NameSize = 0;
		ECbFieldType Type = ECbFieldType::Null;
		ECbFieldError Error = ECbFieldError::None;
	};

	class FCbFieldViewIterator
	{
	public:
		using value_type = FCbFieldView;
		using difference_type = std::ptrdiff_t;
		using iterator_concept = std::input_iterator_tag;

		FCbFieldViewIterator() = default;
		auto operator*() const -> FCbFieldView { return Current; }
		CORE_API auto operator++() -> FCbFieldViewIterator&;
		auto operator++(int) -> void { ++*this; }
		auto operator==(std::default_sentinel_t) const -> bool { return !Current.IsValid(); }

	private:
		friend class FCbFieldView;
		explicit FCbFieldViewIterator(FByteView Fields);
		FCbFieldView Current;
		const std::byte* End = nullptr;
	};

	class FCbObjectView
	{
	public:
		FCbObjectView() = default;
		auto IsValid() const -> bool { return Field.IsValid(); }
		auto GetBytes() const -> FByteView { return Field.GetBytes(); }
		CORE_API auto Num() const -> uint32;
		CORE_API auto Find(std::string_view Name) const -> FCbFieldView;
		CORE_API auto begin() const -> FCbFieldViewIterator;
		auto end() const -> std::default_sentinel_t { return {}; }
	private:
		friend class FCbObject;
		friend class FCbFieldView;
		friend class FCbWriter;
		explicit FCbObjectView(FCbFieldView InField) : Field(InField) {}
		FCbFieldView Field;
	};

	class FCbArrayView
	{
	public:
		FCbArrayView() = default;
		auto IsValid() const -> bool { return Field.IsValid(); }
		auto GetBytes() const -> FByteView { return Field.GetBytes(); }
		CORE_API auto Num() const -> uint32;
		CORE_API auto At(uint32 Index) const -> FCbFieldView;
		CORE_API auto begin() const -> FCbFieldViewIterator;
		auto end() const -> std::default_sentinel_t { return {}; }
	private:
		friend class FCbArray;
		friend class FCbFieldView;
		friend class FCbWriter;
		explicit FCbArrayView(FCbFieldView InField) : Field(InField) {}
		FCbFieldView Field;
	};

	// Writes fields in insertion order. Producers supply unique, non-empty
	// object field names and enforce schema-specific text and numeric constraints.
	class FCbWriter
	{
	public:
		CORE_API auto AddNull(std::string_view Name = {}) -> void;
		CORE_API auto AddBool(bool Value, std::string_view Name = {}) -> void;
		CORE_API auto AddInt64(int64 Value, std::string_view Name = {}) -> void;
		CORE_API auto AddUInt64(uint64 Value, std::string_view Name = {}) -> void;
		CORE_API auto AddFloat32(float Value, std::string_view Name = {}) -> void;
		CORE_API auto AddFloat64(double Value, std::string_view Name = {}) -> void;
		CORE_API auto AddString(std::string_view Value, std::string_view Name = {}) -> void;
		CORE_API auto AddBinary(FByteView Value, std::string_view Name = {}) -> void;
		CORE_API auto AddObjectId(FCbObjectId Value, std::string_view Name = {}) -> void;
		CORE_API auto AddObject(FCbObjectView Value, std::string_view Name = {}) -> void;
		CORE_API auto AddArray(FCbArrayView Value, std::string_view Name = {}) -> void;
		CORE_API auto BeginObject(std::string_view Name = {}) -> void;
		CORE_API auto EndObject() -> void;
		CORE_API auto BeginArray(std::string_view Name = {}) -> void;
		CORE_API auto EndArray() -> void;
		// Saves transfer the encoded buffer and start a fresh root.
		CORE_API auto SaveObject() -> FCbObject;
		CORE_API auto SaveArray() -> FCbArray;
	private:
		struct FContainer
		{
			size_t Header = 0;
			uint32 Count = 0;
			bool Named = false;
		};
		auto Add(ECbFieldType Type, FByteView Payload, std::string_view Name) -> void;
		auto AddContainer(const FCbFieldView& Field, std::string_view Name) -> void;
		auto Begin(ECbFieldType Type, std::string_view Name) -> void;
		auto Finish(ECbFieldType Type) -> void;
		auto End(ECbFieldType Type) -> void;
		auto Save(ECbFieldType Type) -> FCbField;

		FByteBuffer Data;
		FContainer Current;
		std::vector<FContainer> Parents;
	};
}
