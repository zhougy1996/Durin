#pragma once

#include "CoreMinimal.h"
#include "DObject/CookLifecycle.h"
#include "Serialization/BinaryEncoding.h"

namespace Durin::AssetPrivate
{
	inline auto AppendCookSchemaVersion(FObjectCookContext& Context, std::string_view Name, uint32 Version) -> void
	{
		const auto Bytes = EncodeBinaryInteger(Version);
		Context.Dependencies.push_back({ECookBuildDependencyKind::SchemaProducerVersion,
			"class/" + std::string(Name), {}, FByteBuffer(Bytes.begin(), Bytes.end())});
	}
}
