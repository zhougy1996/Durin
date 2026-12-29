#pragma once

#include "Widgets/MonaAttribute.h"

// Use inside a widget's FArguments. Only attributes may retain a getter.
#define MONA_ARGUMENT(Type, Name, ...) \
	Type _##Name{__VA_ARGS__}; \
	auto Name(Type Value) -> FArguments& { _##Name = std::move(Value); return *this; }

#define MONA_ATTRIBUTE(Type, Name, ...) \
	::Durin::TAttribute<Type> _##Name{Type{__VA_ARGS__}}; \
	auto Name(::Durin::TAttribute<Type> Value) -> FArguments& { _##Name = std::move(Value); return *this; } \
	auto Name##_Lambda(::Durin::TAttribute<Type>::FGetter Read) -> FArguments& \
	{ return Name(::Durin::TAttribute<Type>::CreateLambda(std::move(Read))); } \
	template<typename U, typename F> \
	auto Name##_Weak(std::weak_ptr<U> Owner, F Read) -> FArguments& \
	{ return Name(::Durin::TAttribute<Type>::CreateWeak(std::move(Owner), std::move(Read))); }

#define MONA_EVENT(Type, Name) MONA_ARGUMENT(Type, Name)
