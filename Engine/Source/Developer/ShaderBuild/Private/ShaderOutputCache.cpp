#include "ShaderOutputCache.h"
#include "ShaderCore.h"

namespace Durin
{
	auto FShaderOutputCache::Find(FXxHash128 Key, uint64 MaximumOutputBytes) -> std::optional<FShaderCompilerOutput>
	{
		std::lock_guard Lock(Mutex);
		const auto Found = Entries.find(Key);
		if (Found == Entries.end()) return {};
		Recency.splice(Recency.begin(), Recency, Found->second.Recency);
		if (!Found->second.Product.CheckLimits({.MaximumTotalBytes = MaximumOutputBytes}))
			return FShaderCompilerOutput::Failure("Shader output exceeds its retained byte limit.");
		return Found->second.Output;
	}
	auto FShaderOutputCache::Count() const -> size_t
	{ std::lock_guard Lock(Mutex); return Entries.size(); }

	auto FShaderOutputCache::Store(FXxHash128 Key, const FShaderCompilerOutput& Output, const DerivedData::FBuildOutput& Product) -> void
	{
		uint64 Bytes = sizeof(FEntry) + 2 * sizeof(Key) + Output.CompiledShaders.capacity() * sizeof(FShaderCode);
		Bytes += Output.Errors.capacity() * sizeof(FShaderCompilerError);
		for (const auto& Error : Output.Errors) Bytes += Error.ErrorVirtualFilePath.capacity() + Error.ErrorLineString.capacity()
			+ Error.StrippedErrorMessage.capacity() + Error.HighlightedLine.capacity() + Error.HighlightedLineMarker.capacity();
		for (const auto& Meta : Product.GetMetadata()) Bytes += sizeof(Meta) + Meta.Object.GetBytes().GetSize();
		for (const auto& Value : Product.GetValues()) Bytes += sizeof(Value) + Value.Value.GetRawSize();
		for (const auto& Observation : Product.GetObservations()) Bytes += sizeof(Observation) + Observation.Object.GetBytes().GetSize();
		for (const auto& Message : Product.GetMessages()) Bytes += sizeof(Message) + Message.Text.capacity();
		for (const auto& Log : Product.GetLogs()) Bytes += sizeof(Log) + Log.Category.capacity() + Log.Text.capacity();
		for (const auto& Shader : Output.CompiledShaders)
		{
			Bytes += Shader.Reflection.ResourceBindings.capacity() * sizeof(FShaderResourceBinding)
				+ Shader.Reflection.PushConstantRanges.capacity() * sizeof(FPushConstantRange)
				+ Shader.PlatformData.GetRetainedCapacityBytes()
				+ Shader.SourceEntryPoint.capacity() + Shader.BinaryEntryPoint.capacity() + Shader.DebugName.capacity();
			for (const auto& Binding : Shader.Reflection.ResourceBindings) {
				Bytes += Binding.Name.capacity() + Binding.ConstantMembers.capacity() * sizeof(FShaderConstantMember);
				for (const auto& M : Binding.ConstantMembers) Bytes += M.Name.capacity();
			}
		}
		if (Bytes > 256ull * 1024 * 1024) return;
		std::lock_guard Lock(Mutex);
		if (auto FoundIt = Entries.find(Key); FoundIt != Entries.end())
		{
			BytesRetained -= FoundIt->second.Bytes;
			BytesRetained += Bytes;
			FoundIt->second.Bytes = Bytes;
			FoundIt->second.Output = Output; FoundIt->second.Product = Product;
			Recency.splice(Recency.begin(), Recency, FoundIt->second.Recency);
		}
		else
		{
			Recency.push_front(Key);
			Entries.emplace(Recency.front(), FEntry{Output, Product, Recency.begin(), Bytes});
			BytesRetained += Bytes;
		}
		while (Entries.size() > 128 || BytesRetained > 256ull * 1024 * 1024)
		{
			BytesRetained -= Entries.at(Recency.back()).Bytes;
			Entries.erase(Recency.back());
			Recency.pop_back();
		}
	}

}
