#include "StaticMesh/IMeshBuilderModule.h"
#include "StaticMesh/StaticMeshBuilder.h"
#include "StaticMesh/StaticMeshBuildVersion.h"
#include "Hash/XxHash.h"
#include "Serialization/MemoryArchive.h"
#include <glm/detail/setup.hpp>

namespace Durin
{
	class FMeshBuilderModule final : public IMeshBuilderModule
	{
		// Resident until normal editor shutdown; dynamic reloading is unsupported.

		auto GetBuildVersion() const -> uint64 override
		{
			static const uint64 Version = [] {
				FByteBuffer WriterStorage;
				FMemoryWriter Writer(WriterStorage);
				Writer.WriteString("Durin.MeshBuilder.StaticMesh");
				Writer.WriteInteger<uint32>(StaticMeshBuilderVersion);
				Writer.WriteInteger<uint32>(GLM_VERSION_MAJOR);
				Writer.WriteInteger<uint32>(GLM_VERSION_MINOR);
				Writer.WriteInteger<uint32>(GLM_VERSION_PATCH);
				return FXxHash64::HashBuffer(WriterStorage).HashValue;
			}();
			return Version;
		}

		auto BuildMesh(FStaticMeshRenderData& OutRenderData,
			const FStaticMeshBuildParameters& Parameters) -> std::expected<void, std::string> override
		{
			return FStaticMeshBuilder::Build(OutRenderData, Parameters);
		}
	};

	IMPLEMENT_MODULE(FMeshBuilderModule, MeshBuilder)
}
