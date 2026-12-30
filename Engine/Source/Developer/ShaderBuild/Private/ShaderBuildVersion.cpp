#include "ShaderBuildVersion.h"
#include "Hash/XxHash.h"
#include "Serialization/MemoryArchive.h"

namespace Durin::ShaderBuildPrivate
{
	auto BuildVersion(std::string_view CompilerEnvironment) -> uint64
	{
		FByteBuffer WriterStorage;
		FMemoryWriter Writer(WriterStorage);
		Writer.WriteString("Durin.ShaderBuild.Compile");
		Writer.WriteInteger<uint32>(CompileAlgorithmRevision);
		Writer.WriteInteger<uint32>(ReflectionAlgorithmRevision);
#if defined(__APPLE__)
		Writer.WriteInteger<uint32>(MetalTranslationAlgorithmRevision);
#endif
		Writer.WriteString(CompilerEnvironment);
		const uint64 Hash = FXxHash64::HashBuffer(WriterStorage).HashValue;
		return Hash ? Hash : uint64{1};
	}
}
