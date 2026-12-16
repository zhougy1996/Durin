#include "RHIPipelineLayout.h"

namespace Durin
{
	template<typename Stages>
	static auto MergePipelineLayout(const Stages& ReflectionData,
		FPipelineLayoutDesc& OutPipelineLayout) -> std::expected<void, std::string>
	{
		OutPipelineLayout = {};

		struct FSlot
		{
			const FShaderResourceBinding& Resource;
			EShaderStageFlags StagesMask;
		};
		// Set/slot order is also the canonical descriptor order. Borrow immutable metadata
		// during validation instead of copying names and uniform member tables.
		std::map<std::pair<uint32, uint32>, FSlot> Slots;
		std::vector<FPushConstantRange> MergedPushConstants;
		for (const FShaderReflectionData& StageReflection : ReflectionData)
		{
			for (const auto& Binding : StageReflection.ResourceBindings)
			{
				const auto Key = std::pair{Binding.SetIndex, Binding.BindingIndex};
				const auto [It, Inserted] = Slots.try_emplace(Key, FSlot{Binding, Binding.StageFlags});
				if (Inserted) continue;

				const auto& Existing = It->second.Resource;
				if (Existing.Type != Binding.Type)
					return std::unexpected(std::format(
						"Conflicting shader binding types at set {}, binding {} (expected {}, actual {})",
						Binding.SetIndex, Binding.BindingIndex, uint32(Existing.Type), uint32(Binding.Type)));
				if (Existing.ArraySize != Binding.ArraySize)
					return std::unexpected(std::format(
						"Conflicting shader binding array sizes at set {}, binding {} (expected {}, actual {})",
						Binding.SetIndex, Binding.BindingIndex, Existing.ArraySize, Binding.ArraySize));
				if ((Existing.ResourceShape != EShaderResourceShape::Unknown && Binding.ResourceShape != EShaderResourceShape::Unknown
						&& Existing.ResourceShape != Binding.ResourceShape)
					|| (Existing.ConstantBufferSize && Binding.ConstantBufferSize
						&& (Existing.ConstantBufferSize != Binding.ConstantBufferSize || Existing.ConstantMembers != Binding.ConstantMembers)))
					return std::unexpected("Conflicting resource shape or constant layout at a shared shader allocation");
				It->second.StagesMask |= Binding.StageFlags;
			}

			for (const FPushConstantRange& PushConstantRange : StageReflection.PushConstantRanges)
			{
				bool bMergedRange = false;
				for (FPushConstantRange& ExistingRange : MergedPushConstants)
				{
					const uint32 ExistingBegin = ExistingRange.Offset;
					const uint32 ExistingEnd = ExistingRange.Offset + ExistingRange.Size;
					const uint32 NewBegin = PushConstantRange.Offset;
					const uint32 NewEnd = PushConstantRange.Offset + PushConstantRange.Size;

					if (ExistingRange.Offset == PushConstantRange.Offset && ExistingRange.Size == PushConstantRange.Size)
					{
						ExistingRange.StageFlags |= PushConstantRange.StageFlags;
						bMergedRange = true;
						break;
					}

					if (NewBegin < ExistingEnd && ExistingBegin < NewEnd)
					{
						return std::unexpected(std::format(
							"Conflicting push constant ranges: existing [{}..{}), new [{}..{})",
							ExistingBegin, ExistingEnd, NewBegin, NewEnd));
					}
				}

				if (!bMergedRange)
				{
					MergedPushConstants.push_back(PushConstantRange);
				}
			}
		}

		if (!Slots.empty()) OutPipelineLayout.BindingLayouts.resize(size_t(Slots.rbegin()->first.first) + 1);
		for (const auto& [Key, Slot] : Slots)
		{
			OutPipelineLayout.BindingLayouts[Key.first].BindingLayouts.emplace_back(
				Slot.StagesMask, Key.second, Slot.Resource.Type, Slot.Resource.ArraySize);
		}

		std::ranges::sort(MergedPushConstants, [](const FPushConstantRange& A, const FPushConstantRange& B) {
			if (A.Offset != B.Offset)
			{
				return A.Offset < B.Offset;
			}
			return A.Size < B.Size;
		});
		OutPipelineLayout.PushConstantRanges = std::move(MergedPushConstants);
		return {};
	}

	auto BuildPipelineLayoutFromReflection(std::span<const FShaderReflectionData> Stages,
		FPipelineLayoutDesc& Out) -> std::expected<void, std::string>
	{
		return MergePipelineLayout(Stages, Out);
	}

	FRHIShaderBindingLayout::FRHIShaderBindingLayout(std::shared_ptr<const FShaderReflectionData> Reflection,
		std::span<const FShaderParameterBinding> Bindings, std::span<const FShaderParameterBinding> ElementBindings)
		: Effective(std::move(Reflection))
	{
		std::shared_ptr<FShaderReflectionData> Adjusted;
		for (const auto Fields : {Bindings, ElementBindings})
		{
			if (Fields.empty()) continue;
			for (size_t Index = 0; Index < Effective->ResourceBindings.size(); ++Index)
			{
				const auto& Resource = Effective->ResourceBindings[Index];
				const auto It = std::ranges::find_if(Fields, [&](const auto& Binding) {
					return Binding.SetIndex == Resource.SetIndex && Binding.BindingIndex == Resource.BindingIndex;
				});
				if (It == Fields.end() || It->Type == Resource.Type) continue;
				if (!Adjusted) Adjusted = std::make_shared<FShaderReflectionData>(*Effective);
				Adjusted->ResourceBindings[Index].Type = It->Type;
			}
		}
		if (Adjusted) Effective = std::move(Adjusted);
	}

	auto FRHIShaderBindingLayout::GetGraphicsPipelineLayout(const FRHIShaderBindingLayout& Vertex) const
		-> std::expected<std::shared_ptr<const FPipelineLayoutDesc>, std::string>
	{
		std::lock_guard Lock(Mutex);
		for (const auto& Entry : Entries)
			if (Entry.Vertex.lock() == Vertex.Effective) return Entry.Layout;

		std::erase_if(Entries, [](const auto& Entry) { return Entry.Vertex.expired(); });
		const std::array Stages{std::cref(*Vertex.Effective), std::cref(*Effective)};
		auto Layout = std::make_shared<FPipelineLayoutDesc>();
		if (auto Result = MergePipelineLayout(Stages, *Layout); !Result)
			return std::unexpected(std::move(Result.error()));
		Entries.push_back({Vertex.Effective, Layout});
		return Layout;
	}
}
