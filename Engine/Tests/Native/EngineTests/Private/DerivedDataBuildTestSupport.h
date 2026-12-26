#pragma once

#include "CoreMinimal.h"

#include "Asset/EditorBulkData.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DerivedDataBuildSession.h"

namespace Durin::Testing
{
	inline auto CreateFixtureBuildAction(const DerivedData::FBuildDefinition& Definition,
		DerivedData::FBuildFunctionDescriptor Descriptor, std::span<const DerivedData::FBuildInputReference> Identities)
		-> std::expected<DerivedData::FBuildAction, std::string>
	{
		class FFixtureFunction final : public DerivedData::IBuildFunction
		{
		public:
			explicit FFixtureFunction(DerivedData::FBuildFunctionDescriptor InDescriptor)
				: Descriptor(std::move(InDescriptor)) {}
			auto GetName() const -> std::string_view override { return Descriptor.Name; }
			auto GetVersion() const -> uint32 override { return Descriptor.Version; }
			auto Configure(DerivedData::FBuildConfigContext& Context) const -> void override
			{
				Context.SetConstantsSchema(Descriptor.ConstantsSchema);
				Context.SetOutput(Descriptor.OutputType, Descriptor.OutputSchema);
				Context.SetCacheBucket(Descriptor.Bucket);
			}
			auto Build(DerivedData::FBuildContext& Context) const -> void override
			{
				Context.FailExecution("Action fixture cannot execute.");
			}
		private:
			DerivedData::FBuildFunctionDescriptor Descriptor;
		};

		auto Build = DerivedData::CreateBuild();
		if (auto Registered = Build->Register(std::make_shared<FFixtureFunction>(std::move(Descriptor))); !Registered)
			return std::unexpected(std::move(Registered.error()));
		return Build->CreateAction(Definition, Identities);
	}

	// Retains canonical stored source bytes behind the same counted range-read
	// boundary as a package. This measures source requests, not physical disk I/O.
	class FBuildSourceReadProbe final : public FPackageResource
	{
	public:
		explicit FBuildSourceReadProbe(FSharedByteBuffer InBytes)
			: FPackageResource(InBytes.GetSize()), Bytes(std::move(InBytes)) {}
		std::atomic<uint64> ReadCount = 0;
	private:
		auto ReadRangeImpl(uint64 Offset, uint64 Size, const std::atomic_bool&)
			-> FPackageResourceReadResult override
		{
			++ReadCount;
			return Bytes.MakeView(Offset, Size);
		}
		FSharedByteBuffer Bytes;
	};

	// Test-only access to an authored persistent field; no mutable bulk escape
	// hatch is added to the production source interface.
	template<typename TSource>
	auto AttachBuildSourceReadProbe(TSource& Source, const FEditorBulkData& Bulk, const char* Field)
		-> std::shared_ptr<FBuildSourceReadProbe>
	{
		auto Bytes = Bulk.GetPayload().GetResult();
		if (!Bytes) return {};
		auto Probe = std::make_shared<FBuildSourceReadProbe>(*Bytes);
		auto Attached = FEditorBulkData::TryCreatePackageBacked(Bulk.GetInstanceId(), Bulk.GetPayloadId(),
			Bulk.GetPayloadSize(), {.Resource = Probe, .StoredSize = Bulk.GetPayloadSize()});
		auto* Property = TSource::StaticStruct()->FindPropertyByName(Field);
		if (!Attached || !Property) return {};
		*Property->template ContainerPtrToValuePtr<FEditorBulkData>(&Source) = std::move(*Attached);
		return Probe;
	}
}
