#include "VulkanPipeline.h"

#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "VulkanDevice.h"
#include "VulkanDynamicRHI.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		constexpr uint32 PipelineCacheMagic = 0x43505544; // DUPC
		constexpr uint32 PipelineCacheSchema = 1;
		constexpr size_t PipelineCachePrefixBytes = 5 * sizeof(uint32) + VK_UUID_SIZE;
		// Bound the single file before allocating on either path. This disk budget
		// is independent of the graphics LRU and the driver's runtime allocation.
		constexpr size_t PipelineCacheMaximumBytes = 300 * 1024 * 1024;
		constexpr size_t PipelineCacheHeaderBytes = 4 * sizeof(uint32) + VK_UUID_SIZE;

		auto PipelineCachePath() -> std::filesystem::path
		{
			return std::filesystem::path(FPaths::LaunchSavedDir()) / "Vulkan" / "PipelineCache-v1.bin";
		}

		auto ReadU32(const FByteView Bytes, const size_t Offset) -> uint32
		{
			uint32 Value = 0;
			if (Offset + sizeof(Value) <= Bytes.size()) std::memcpy(&Value, Bytes.data() + Offset, sizeof(Value));
			return Value;
		}
	}

	auto FVulkanPipelineManager::InitializeDriverPipelineCache() -> void
	{
		FByteBuffer FileBytes;
		FByteView InitialData;
		FRHIPipelineCacheStatistics Stats;
		const auto& Properties = Device.GetGpuProperties();
		const std::filesystem::path Path = PipelineCachePath();
		if (IFileManager::Get().FileExists(Path))
		{
			auto Loaded = FFileHelper::LoadFileToArray(Path, {.MaximumBytes = PipelineCacheMaximumBytes});
			if (Loaded) FileBytes = std::move(*Loaded);
			bool bCompatible = Loaded && FileBytes.size() >= PipelineCachePrefixBytes
				&& ReadU32(FileBytes, 0) == PipelineCacheMagic
				&& ReadU32(FileBytes, 4) == PipelineCacheSchema
				&& ReadU32(FileBytes, 8) == Properties.vendorID
				&& ReadU32(FileBytes, 12) == Properties.deviceID;
			const uint32 PayloadSize = ReadU32(FileBytes, 16);
			bCompatible = bCompatible && PayloadSize == FileBytes.size() - PipelineCachePrefixBytes
				&& std::memcmp(FileBytes.data() + 20, Properties.pipelineCacheUUID.data(), VK_UUID_SIZE) == 0;
			if (bCompatible)
			{
				InitialData = FByteView(FileBytes).subspan(PipelineCachePrefixBytes);
				bCompatible = InitialData.size() >= PipelineCacheHeaderBytes
					&& ReadU32(InitialData, 0) == PipelineCacheHeaderBytes
					&& ReadU32(InitialData, 4) == VK_PIPELINE_CACHE_HEADER_VERSION_ONE
					&& ReadU32(InitialData, 8) == Properties.vendorID
					&& ReadU32(InitialData, 12) == Properties.deviceID
					&& std::memcmp(InitialData.data() + 16, Properties.pipelineCacheUUID.data(), VK_UUID_SIZE) == 0;
			}
			if (!bCompatible)
			{
				++Stats.PersistentRejects;
				InitialData = {};
				DURIN_WARN("Ignoring incompatible Vulkan pipeline cache '{}'.", Path.generic_string());
			}
		}

		vk::PipelineCacheCreateInfo CreateInfo;
		CreateInfo.setInitialDataSize(InitialData.size()).setPInitialData(InitialData.data());
		try
		{
			DriverPipelineCache = Device.GetHandle().createPipelineCache(CreateInfo);
			Device.GetRHI().GetDebugUtils().NameObject(
				DriverPipelineCache, "Durin.DriverPipelineCache");
			if (!InitialData.empty())
			{
				LoadedPipelineCacheHash = FXxHash128::HashBuffer(InitialData);
				++Stats.PersistentLoads;
				Stats.PersistentBytes = InitialData.size();
			}
		}
		catch (const vk::SystemError& Error)
		{
			TerminateVulkanFailure(static_cast<vk::Result>(Error.code().value()), "Vulkan native allocation");
			++Stats.PersistentRejects;
			DURIN_WARN("Vulkan rejected persisted pipeline cache '{}': {}. Using an empty cache.", Path.generic_string(), Error.what());
			DriverPipelineCache = Device.GetHandle().createPipelineCache({});
			Device.GetRHI().GetDebugUtils().NameObject(
				DriverPipelineCache, "Durin.DriverPipelineCache");
		}
		auto StatsAccess = Device.AccessPipelineCacheStatistics();
		StatsAccess.Get().PersistentLoads += Stats.PersistentLoads;
		StatsAccess.Get().PersistentRejects += Stats.PersistentRejects;
		StatsAccess.Get().PersistentBytes = Stats.PersistentBytes;
	}

	auto FVulkanPipelineManager::SaveDriverPipelineCache() -> void
	{
		try
		{
			if (!DriverPipelineCache) return;
			// Creation has stopped. Query the size before allocating and ask Vulkan
			// to write directly behind the wrapper, without a second payload copy.
			const auto Handle = Device.GetHandle();
			size_t Size = 0;
			auto Result = Handle.getPipelineCacheData(DriverPipelineCache, &Size, nullptr);
			if (Result != vk::Result::eSuccess || Size < PipelineCacheHeaderBytes
				|| Size > PipelineCacheMaximumBytes - PipelineCachePrefixBytes)
			{
				++Device.AccessPipelineCacheStatistics().Get().PersistentRejects;
				DURIN_WARN("Cannot persist Vulkan cache (result={}, payload={}, file limit={}).",
					static_cast<int32>(Result), Size, PipelineCacheMaximumBytes);
				return;
			}
			FByteBuffer Bytes(PipelineCachePrefixBytes + Size);
			auto Written = Size;
			auto* Payload = Bytes.data() + PipelineCachePrefixBytes;
			Result = Handle.getPipelineCacheData(DriverPipelineCache, &Written, Payload);
			if (Result != vk::Result::eSuccess || Written != Size)
			{
				++Device.AccessPipelineCacheStatistics().Get().PersistentRejects;
				DURIN_WARN("Incomplete Vulkan cache snapshot (result={}, expected={}, written={}).",
					static_cast<int32>(Result), Size, Written);
				return;
			}
			const auto Path = PipelineCachePath();
			if (LoadedPipelineCacheHash && *LoadedPipelineCacheHash == FXxHash128::HashBuffer(Payload, Size)
				&& IFileManager::Get().FileSize(Path) == static_cast<int64>(Bytes.size())) return;

			const auto WriteU32 = [&Bytes](size_t Offset, uint32 Value) { std::memcpy(Bytes.data() + Offset, &Value, sizeof(Value)); };
			const auto& Properties = Device.GetGpuProperties();
			WriteU32(0, PipelineCacheMagic);
			WriteU32(4, PipelineCacheSchema);
			WriteU32(8, Properties.vendorID);
			WriteU32(12, Properties.deviceID);
			WriteU32(16, static_cast<uint32>(Size));
			std::memcpy(Bytes.data() + 20, Properties.pipelineCacheUUID.data(), VK_UUID_SIZE);
			if (auto Error = FFileHelper::SaveArrayToFileAtomically(Bytes, Path); !Error)
			{
				++Device.AccessPipelineCacheStatistics().Get().PersistentRejects;
				DURIN_WARN("Could not save Vulkan pipeline cache: {}", Error.error().GetMessage());
				return;
			}
			auto Access = Device.AccessPipelineCacheStatistics();
			++Access.Get().PersistentSaves;
			Access.Get().PersistentBytes = Size;
		}
		catch (const std::exception& Error)
		{
			++Device.AccessPipelineCacheStatistics().Get().PersistentRejects;
			DURIN_WARN("Could not query Vulkan pipeline cache for persistence: {}", Error.what());
		}
	}
}
