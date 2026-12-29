#pragma once

#include "Serialization/StructuredArchiveFormatter.h"

namespace Durin
{
	// One root value per archive. Handles own their lexical scope and must
	// finish before the parent advances. Only the active slot can write or read.
	class FStructuredArchive
	{
	public:
		class FRecord;
		class FArray;

		explicit FStructuredArchive(FStructuredArchiveFormatter& InFormatter) : Formatter(InFormatter) {}
		FStructuredArchive(const FStructuredArchive&) = delete;
		auto operator=(const FStructuredArchive&) -> FStructuredArchive& = delete;
		auto GetArchive() const -> FArchive& { return Formatter.GetArchive(); }

		class FSlot
		{
		public:
			CORE_API ~FSlot();
			FSlot(const FSlot&) = delete;
			auto operator=(const FSlot&) -> FSlot& = delete;
			explicit operator bool() const { return Id != 0 && !Owner.GetArchive().IsError(); }

			[[nodiscard]] CORE_API auto EnterFixedArray(uint64 Count) -> FArray;
			[[nodiscard]] CORE_API auto EnterRecord() -> FRecord;
			[[nodiscard]] CORE_API auto EnterArray(uint64& Count, uint64 MaximumCount) -> FArray;
			CORE_API auto SerializeString(std::string& Value, uint64 MaximumBytes) -> void;
			CORE_API auto SerializeBytes(FByteBuffer& Value, uint64 MaximumBytes) -> void;

			// A semantic codec (for example an object reference) consumes one slot.
			template<typename Codec>
			auto SerializeWith(Codec&& Transfer) -> void
			{
				if (!CheckActive()) return;
				Transfer();
				Finish();
			}

			template<typename T>
			auto operator<<(T& Value) -> void
			{
				if (!CheckActive()) return;
				if constexpr (std::is_enum_v<T>)
				{
					using U = std::underlying_type_t<T>;
					auto Raw = Owner.GetArchive().IsSaving() ? static_cast<U>(Value) : U{};
					Owner.Formatter.Serialize(Raw);
					if (Owner.GetArchive().IsLoading() && !Owner.GetArchive().IsError()) Value = static_cast<T>(Raw);
				}
				else if constexpr (std::is_same_v<T, std::string>)
					Owner.Formatter.SerializeString(Value, std::numeric_limits<uint64>::max());
				else Owner.Formatter.Serialize(Value);
				Finish();
			}

		private:
			friend class FStructuredArchive;
			friend class FRecord;
			friend class FArray;
			enum class EPosition : uint8 { Root, Field, Element };
			FSlot(FStructuredArchive& InOwner, EPosition InPosition, bool Present);
			FSlot(FSlot&& Other) noexcept;
			CORE_API auto CheckActive() const -> bool;
			CORE_API auto Finish() -> void;

			FStructuredArchive& Owner;
			EPosition Position;
			uint64 Parent;
			uint64 Id;
		};

		class FRecord
		{
		public:
			CORE_API ~FRecord();
			auto GetArchive() const -> FArchive& { return Slot.Owner.GetArchive(); }
			[[nodiscard]] CORE_API auto EnterField(std::string_view Name) -> FSlot;
			// On load, presence comes from the formatter. An absent field has no value to consume.
			[[nodiscard]] CORE_API auto TryEnterField(std::string_view Name, bool PresentOnSave) -> FSlot;

		private:
			friend class FSlot;
			explicit FRecord(FSlot&& InSlot);
			FSlot Slot;
		};

		class FArray
		{
		public:
			CORE_API ~FArray();
			[[nodiscard]] CORE_API auto EnterElement() -> FSlot;
			template<typename Codec>
			auto TryBulk(Codec&& Transfer) -> bool
			{
				if (!Slot.CheckActive() || Next || !Transfer()) return false;
				Next = Count;
				return true;
			}

		private:
			friend class FSlot;
			FArray(FSlot&& InSlot, uint64 FixedCount);
			FArray(FSlot&& InSlot, uint64& InOutCount, uint64 MaximumCount);
			FSlot Slot;
			uint64 Count = 0;
			uint64 Next = 0;
		};

		[[nodiscard]] CORE_API auto Open() -> FSlot;

	private:
		FStructuredArchiveFormatter& Formatter;
		uint64 Serial = 0;
		uint64 Active = 0;
	};
}
