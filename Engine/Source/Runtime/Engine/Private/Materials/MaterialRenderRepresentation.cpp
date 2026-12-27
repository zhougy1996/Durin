#include "Materials/MaterialRenderTypes.h"
#include "RHITextureReference.h"
#include "RenderResource.h"
#include "Texture/Texture.h"
#include "Threading/RunnableThread.h"
#include "Materials/MaterialParameterValues.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	struct FMaterialRenderRepresentation::FStorage
	{
		std::shared_ptr<const FMaterialRenderLayout> Layout;
		FByteBuffer UniformPayload;
	};

	static auto BindTexture(FMaterialRenderTexture& Binding, const FMaterialParameterValue& Value) -> bool
	{
		const auto& Texture = Value.GetTexture();
		if (!IsValidMaterialSampling(Texture.SamplerSource, Texture.TextureFallback)
			|| Texture.Dimension > EMaterialTextureDimension::TextureCube
			|| (Texture.Dimension == EMaterialTextureDimension::TextureCube && Texture.TextureFallback == EMaterialTextureFallback::FlatRGNormal)) return false;
		Binding = {Texture.TextureReference, {}, Texture.Dimension, Texture.TextureFallback};
		if (const auto* Asset = Texture.Texture.Get())
		{
			CheckRenderingThread();
			if (const auto* Resource = Asset->GetResource())
			{
				Binding.Reference = Asset->GetTextureReferenceRHI();
				if (Texture.SamplerSource == ESamplerSourceMode::FromTextureAsset)
					Binding.Sampler = Resource->GetSamplerStateRHI();
			}
		}
		// An external reference has no asset sampler. Its implicit source is shared wrap.
		if (Binding.Reference && !Binding.Sampler)
			Binding.Sampler = FTextureResource::GetOrCreateSamplerState(Texture.SamplerSource == ESamplerSourceMode::SharedClamp
				? FRHISamplerDesc::LinearClamp() : FRHISamplerDesc::LinearRepeat());
		return true;
	}

	FMaterialRenderRepresentation::FMaterialRenderRepresentation()
	{
		static const auto Empty = std::make_shared<const FStorage>(FStorage{
			std::make_shared<const FMaterialRenderLayout>(MakeErrorMaterialRenderLayout()),
			FByteBuffer(MaterialUniformHeaderBytes, std::byte{0})});
		Storage = Empty;
	}

	auto FUniformExpressionSet::Evaluate(std::shared_ptr<const FUniformExpressionSet> Expressions,
		const FMaterialInstanceParameterSet& Parameters, FMaterialRenderRepresentation& Out) -> bool
	{
		Out = {};
		if (!Expressions) return false;
		const auto& Layout = Expressions->Layout;
		const auto Inputs = Parameters.GetInputs();
		const auto NumericCount = Expressions->NumericParameters.size();
		if (Layout.UniformPayloadSize < MaterialUniformHeaderBytes || Layout.UniformPayloadSize > MaterialRenderMaxUniformPayloadBytes
			|| Layout.UniformPayloadSize % 16 || Layout.Resources.size() > MaterialRenderMaxResourceCount
			|| Inputs.size() < NumericCount || Inputs.size() > Expressions->InputCount()) return false;
		auto Data = std::make_shared<FMaterialRenderRepresentation::FStorage>();
		Data->Layout = std::shared_ptr<const FMaterialRenderLayout>(Expressions, &Layout);
		Data->UniformPayload.resize(Layout.UniformPayloadSize);
		if (!Expressions->RunPreshader(&Parameters, std::span(Data->UniformPayload).subspan(MaterialUniformHeaderBytes))
			|| !Out.BindResources(*Expressions, Parameters)) return false;
		Out.Storage = std::move(Data);
		return true;
	}

	auto FMaterialRenderRepresentation::BindResources(const FUniformExpressionSet& Expressions,
		const FMaterialInstanceParameterSet& Parameters) -> bool
	{
		const auto Inputs = Parameters.GetInputs();
		const auto NumericCount = Expressions.NumericParameters.size();
		if (Inputs.size() < NumericCount || Inputs.size() > Expressions.InputCount()) return false;
		const auto& Slots = Expressions.Layout.Resources;
		if (Slots.empty()) return Inputs.size() == NumericCount;
		auto Bindings = std::make_shared<std::vector<FMaterialRenderTexture>>(Slots.size());
		for (size_t I = 0; I < Slots.size(); ++I) (*Bindings)[I].Dimension = Slots[I];
		for (const auto& Entry : Inputs.subspan(NumericCount))
		{
			if (!Entry.Input.IsTexture() || !Expressions.Matches(Entry.Input, Entry.Value)) return false;
			const auto Resource = Expressions.TextureParameters[Entry.Input.Index].ResourceIndex;
			if (!BindTexture((*Bindings)[Resource], Entry.Value)) return false;
		}
		Resources = std::move(Bindings);
		return true;
	}

	auto FMaterialRenderRepresentation::GetLayout() const
		-> const FMaterialRenderLayout&
	{
		return *Storage->Layout;
	}

	auto FMaterialRenderRepresentation::GetUniformPayload() const
		-> FByteView
	{
		return Storage->UniformPayload;
	}

	auto FMaterialRenderRepresentation::GetResources() const
		-> std::span<const FMaterialRenderTexture>
	{
		if (!Resources) return {};
		return *Resources;
	}

	auto FMaterialRenderRepresentation::operator==(const FMaterialRenderRepresentation& Other) const -> bool
	{
		return (Storage == Other.Storage || (GetLayout().Identity == Other.GetLayout().Identity
			&& Storage->UniformPayload == Other.Storage->UniformPayload))
			&& (Resources == Other.Resources || std::ranges::equal(GetResources(), Other.GetResources()));
	}
}
