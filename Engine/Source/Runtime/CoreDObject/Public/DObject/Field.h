#pragma once

#include "CoreMinimal.h"

#include "CoreDObjectAPI.h"
#include "ObjectMacros.h"

namespace Durin
{
	class DObject;
	class DClass;
	class FField;
	namespace DurinCodeGen { enum class EPropertyGenFlags : uint8; }

	// The class chain is the sole runtime identity. Kind is its compact dispatch tag.
	class FFieldClass
	{
	public:
		constexpr FFieldClass(const char* InName, const FFieldClass* InSuper, DurinCodeGen::EPropertyGenFlags InKind = {})
			: Name(InName), Super(InSuper), Kind(InKind) {}

		auto GetName() const -> const char* { return Name; }
		auto GetKind() const -> DurinCodeGen::EPropertyGenFlags { return Kind; }
		auto IsChildOf(const FFieldClass* Base) const -> bool
		{
			for (auto* Type = this; Type; Type = Type->Super)
				if (Type == Base) return true;
			return false;
		}

	private:
		const char* Name;
		const FFieldClass* Super;
		DurinCodeGen::EPropertyGenFlags Kind;
	};

	// Stores either an FField owner or a tagged DObject owner in one pointer-sized value.
	class FFieldVariant
	{
		union FFieldObjectUnion
		{
			FField* Field;
			DObject* Object;
		} Container{};

		static constexpr uintptr_t DObjectMask = 0x1;

	public:

		FFieldVariant()
		{
			Container.Field = nullptr;
		}

		explicit FFieldVariant(const FField* InField)
		{
			Container.Field = const_cast<FField*>(InField);
		}

		explicit FFieldVariant(DObject* InObject)
		{
			Container.Object = reinterpret_cast<DObject*>(reinterpret_cast<uintptr_t>(InObject) | DObjectMask);
			// TODO: mark as reachable
		}

		explicit FFieldVariant(decltype(nullptr))
			: FFieldVariant()
		{
		}

		inline auto IsDObject() const -> bool
		{
			return (reinterpret_cast<uintptr_t>(Container.Object) & DObjectMask) != 0;
		}

		/** For internal use only, return as a FField pointer without checking if it is actually a FField */
		inline auto ToFieldUnSafe() const -> FField*
		{
			return Container.Field;
		}

		/**  For internal use only, return as a DObject pointer without checking if it is actually a DObject */
		inline auto ToDObjectUnSafe() const -> DObject*
		{
			return reinterpret_cast<DObject*>(reinterpret_cast<uintptr_t>(Container.Object) & ~DObjectMask);
		}

		inline auto IsValid() const -> bool
		{
			return Container.Field != nullptr;
		}

		auto ToDObject() const -> DObject*
		{
			if (IsDObject())
			{
				return ToDObjectUnSafe();
			}
			return nullptr;
		}

		auto ToField() const -> FField*
		{
			if (!IsDObject())
			{
				return Container.Field;
			}
			return nullptr;
		}

		COREDOBJECT_API auto IsA(const DClass* InClass) const -> bool;
	};

	// Provides identity, ownership, chaining, and metadata for reflected non-object fields.
	class FField
	{
	public:
		DURIN_NONCOPYABLE(FField)

		static COREDOBJECT_API auto StaticClass() -> const FFieldClass*;
		auto GetClass() const -> const FFieldClass* { return ClassPrivate; }
		auto IsA(const FFieldClass* Type) const -> bool { return ClassPrivate->IsChildOf(Type); }
		template<typename T> auto IsA() const -> bool { return IsA(T::StaticClass()); }

	private:
		const FFieldClass* const ClassPrivate;
		FFieldVariant Owner;
		FField* Next;
	public:
		auto GetOwnerVariant() const -> FFieldVariant { return Owner; }
		auto GetNext() const -> FField* { return Next; }
		COREDOBJECT_API auto CheckMutable() const -> void;
		COREDOBJECT_API auto SetOwner(FFieldVariant InOwner) -> void;
		COREDOBJECT_API auto SetNext(FField* InNext) -> void;

		FName NamePrivate;

		EObjectFlags FlagsPrivate;

	protected:
		COREDOBJECT_API FField(FFieldVariant InOwner, FName InName, EObjectFlags InFlags, const FFieldClass* InClass);

	public:
		virtual COREDOBJECT_API ~FField();

		COREDOBJECT_API auto SetMetaData(const FName& InKey, const std::string& InValue) -> void;

		COREDOBJECT_API auto GetMetaData(const FName& InKey) const -> const std::string&;

	private:
		std::unordered_map<FName, std::string>* MetaDataMap;
	};

	template<typename T>
	auto CastField(FField* Field) -> T*
	{
		return Field && Field->IsA<T>() ? static_cast<T*>(Field) : nullptr;
	}

	template<typename T>
	auto CastField(const FField* Field) -> const T*
	{
		return Field && Field->IsA<T>() ? static_cast<const T*>(Field) : nullptr;
	}
}
