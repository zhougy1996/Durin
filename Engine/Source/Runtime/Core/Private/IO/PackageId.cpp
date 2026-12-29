#include "IO/PackageId.h"

#include "Hash/XxHash.h"
#include "Misc/Name.h"
#include "Misc/StringHelper.h"

namespace Durin
{
	auto FPackageId::FromName(const FName& Name) -> FPackageId
	{
		if (Name.IsNone()) return {};
		// Leave room for the separately stored numeric suffix and terminator.
		char Bytes[FName::MaxSize + 12];
		size_t Length;
		if (!Name.TryWriteString(Bytes, Length)) return {};
		for (size_t Index = 0; Index < Length; ++Index)
			Bytes[Index] = StringUtils::ToLowerAscii(Bytes[Index]);
		return FPackageId(FXxHash64::HashBuffer(Bytes, Length).HashValue);
	}
}
