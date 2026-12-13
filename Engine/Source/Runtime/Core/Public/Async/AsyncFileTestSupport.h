#pragma once

#include "Async/AsyncFileHandle.h"

namespace Durin::Testing
{
	// Keep requests pending at this handle's file lock until Submit returns.
	CORE_API auto WithLockedAsyncFile(std::unique_ptr<IFileHandle> File,
		const std::function<void(IAsyncReadFileHandle&)>& Submit) -> void;
}
