#include "DObject/PropertyValueIterator.h"

#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"

namespace Durin
{
	FPropertyValueIterator::FPropertyValueIterator(const DStructBase* Type, const void* Container,
		FPropertyValueIteratorOptions InOptions) : Options(InOptions)
	{
		FFrame Frame;
		AddStruct(Frame, Type, Container);
		if (Status == EContainerOpResult::Success && !Frame.Entries.empty()) Stack.push_back(std::move(Frame));
		SeekMatch();
	}

	FPropertyValueIterator::FPropertyValueIterator(const FProperty* Property, const void* Container,
		FPropertyValueIteratorOptions InOptions) : Options(InOptions)
	{
		FFrame Frame;
		AddProperty(Frame, Property, Container);
		if (Status == EContainerOpResult::Success && !Frame.Entries.empty()) Stack.push_back(std::move(Frame));
		SeekMatch();
	}

	auto FPropertyValueIterator::AddProperty(FFrame& Frame, const FProperty* Property, const void* Container,
		EPropertyValuePathKind PathKind, uint64 ContainerIndex) -> void
	{
		if (!Property || !Container)
		{
			Status = EContainerOpResult::InvalidInput;
			return;
		}
		if (!Options.bIncludeDeprecated && Property->IsDeprecated()) return;
		for (uint32 Index = 0; Index < Property->GetArrayDim(); ++Index)
			Frame.Entries.push_back({Property, Container, Index, PathKind, ContainerIndex});
	}

	auto FPropertyValueIterator::AddStruct(FFrame& Frame, const DStructBase* Type, const void* Container) -> void
	{
		if (!Type || !Container)
		{
			Status = EContainerOpResult::InvalidInput;
			return;
		}
		Type->ForEachProperty([&](const FProperty* Property) {
			AddProperty(Frame, Property, Container);
		}, Options.Scope);
	}

	auto FPropertyValueIterator::Key() const -> const FProperty*
	{
		return *this ? Stack.back().Entries[Stack.back().Index].Property : nullptr;
	}

	auto FPropertyValueIterator::Value() const -> const void*
	{
		if (!*this) return nullptr;
		const auto& Entry = Stack.back().Entries[Stack.back().Index];
		return Entry.Property->GetValuePtr(Entry.Container, Entry.ArrayIndex);
	}

	auto FPropertyValueIterator::GetStaticArrayIndex() const -> uint32
	{
		return *this ? Stack.back().Entries[Stack.back().Index].ArrayIndex : 0;
	}

	auto FPropertyValueIterator::GetPropertyChain() const -> std::vector<const FProperty*>
	{
		std::vector<const FProperty*> Chain;
		GetPropertyChain(Chain);
		return Chain;
	}

	auto FPropertyValueIterator::GetPropertyChain(std::vector<const FProperty*>& OutChain) const -> void
	{
		OutChain.clear();
		if (*this)
			for (const auto& Frame : Stack) OutChain.push_back(Frame.Entries[Frame.Index].Property);
	}

	auto FPropertyValueIterator::GetPropertyPath(std::vector<FPropertyValuePathEntry>& OutPath) const -> void
	{
		OutPath.clear();
		if (*this)
			for (const auto& Frame : Stack)
			{
				const auto& Entry = Frame.Entries[Frame.Index];
				OutPath.push_back({Entry.Property, Entry.ArrayIndex, Entry.PathKind, Entry.ContainerIndex});
			}
	}

	auto FPropertyValueIterator::GetPropertyPathDebugString() const -> std::string
	{
		std::string Path;
		if (!*this) return Path;
		for (const auto& Frame : Stack)
		{
			const auto& Entry = Frame.Entries[Frame.Index];
			switch (Entry.PathKind)
			{
			case EPropertyValuePathKind::Member:
				if (!Path.empty()) Path += '.';
				Path += Entry.Property->NamePrivate.ToString();
				break;
			case EPropertyValuePathKind::ArrayElement: Path += std::format("[{}]", Entry.ContainerIndex); break;
			case EPropertyValuePathKind::MapKey: Path += std::format("{{{}}}.Key", Entry.ContainerIndex); break;
			case EPropertyValuePathKind::MapValue: Path += std::format("{{{}}}.Value", Entry.ContainerIndex); break;
			}
			if (Entry.Property->GetArrayDim() > 1) Path += std::format("[{}]", Entry.ArrayIndex);
		}
		return Path;
	}

	auto FPropertyValueIterator::LoadNextArrayElement(FFrame& Frame) -> bool
	{
		Frame.Entries.clear();
		Frame.Index = 0;
		while (Frame.NextElement < Frame.ElementCount)
		{
			const uint64 Index = Frame.NextElement++;
			const FConstScriptArrayHelper Array(*Frame.Array, Frame.Array->GetValuePtr(Frame.ArrayContainer, Frame.ArrayStaticIndex));
			const void* Element = Array.GetElement(Index);
			if (!Element) { Status = EContainerOpResult::OutOfRange; return false; }
			AddProperty(Frame, Frame.Array->GetInner(), Element, EPropertyValuePathKind::ArrayElement, Index);
			if (Status != EContainerOpResult::Success) return false;
			if (!Frame.Entries.empty()) return true;
		}
		return false;
	}

	auto FPropertyValueIterator::Descend(FFrame& Frame, const FEntry& Entry) -> void
	{
		if (const auto* Struct = CastField<FStructProperty>(Entry.Property))
		{
			AddStruct(Frame, Struct->GetStruct(), Value());
		}
		else if (const auto* Array = CastField<FArrayProperty>(Entry.Property))
		{
			if (!Array->GetInner()) { Status = EContainerOpResult::InvalidInput; return; }
			Frame.Array = Array;
			Frame.ArrayContainer = Entry.Container;
			Frame.ArrayStaticIndex = Entry.ArrayIndex;
			Frame.ElementCount = FConstScriptArrayHelper(*Array, Array->GetValuePtr(Entry.Container, Entry.ArrayIndex)).Num();
			LoadNextArrayElement(Frame);
		}
		else if (const auto* Map = CastField<FMapProperty>(Entry.Property))
		{
			if (!Map->GetKeyProp() || !Map->GetValueProp()) { Status = EContainerOpResult::InvalidInput; return; }
			const FConstScriptMapHelper View(*Map, Map->GetValuePtr(Entry.Container, Entry.ArrayIndex));
			struct FContext { FPropertyValueIterator& Iterator; FFrame& Frame; const FMapProperty* Map; uint64 Index = 0; } Context{*this, Frame, Map};
			const auto Result = View.Visit([](void* Raw, const void* Key, const void* Value) {
				auto& C = *static_cast<FContext*>(Raw);
				C.Iterator.AddProperty(C.Frame, C.Map->GetKeyProp(), Key, EPropertyValuePathKind::MapKey, C.Index);
				C.Iterator.AddProperty(C.Frame, C.Map->GetValueProp(), Value, EPropertyValuePathKind::MapValue, C.Index++);
				return C.Iterator.Status == EContainerOpResult::Success;
			}, &Context);
			if (Status == EContainerOpResult::Success) Status = Result;
		}
	}

	auto FPropertyValueIterator::Advance() -> void
	{
		if (!*this) return;
		const bool bDescend = Options.bRecursive && !bSkipRecursionOnce;
		bSkipRecursionOnce = false;
		if (bDescend)
		{
			FFrame Children;
			Descend(Children, Stack.back().Entries[Stack.back().Index]);
			if (Status != EContainerOpResult::Success) { Stack.clear(); return; }
			if (!Children.Entries.empty()) { Stack.push_back(std::move(Children)); return; }
		}
		while (!Stack.empty())
		{
			if (++Stack.back().Index < Stack.back().Entries.size()) break;
			if (Stack.back().Array && LoadNextArrayElement(Stack.back())) break;
			if (Status != EContainerOpResult::Success) { Stack.clear(); return; }
			Stack.pop_back();
		}
	}

	auto FPropertyValueIterator::SeekMatch() -> void
	{
		while (*this && Options.Kind && Key()->GetKind() != *Options.Kind) Advance();
	}

	auto FPropertyValueIterator::operator++() -> FPropertyValueIterator&
	{
		Advance();
		SeekMatch();
		return *this;
	}
}
