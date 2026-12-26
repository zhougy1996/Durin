#pragma once

#include "GameplayTag.h"
#include "Serialization/Archive.h"

namespace Durin::GameplayTags
{
	auto BeginValue(FArchive& Ar) -> bool;
	auto TransferName(FArchive& Ar, const FGameplayTagDictionary& Context, FGameplayTag& Tag) -> void;
}
