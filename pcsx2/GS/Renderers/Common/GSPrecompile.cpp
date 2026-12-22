// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "GS/Renderers/Common/GSDevice.h"
#include "VMManager.h"
#include "common/Console.h"
#include "common/Timer.h"

#ifdef ENABLE_OPENGL
#include "GS/Renderers/OpenGL/GSDeviceOGL.h"
#endif
#ifdef ENABLE_VULKAN
#include "GS/Renderers/Vulkan/GSDeviceVK.h"
#endif
#ifdef _WIN32
#include "GS/Renderers/DX11/GSDevice11.h"
#include "GS/Renderers/DX12/GSDevice12.h"
#endif

namespace
{
	// These are indices into the native selector arrays, never raw driver data.
#ifdef _WIN32
	constexpr u16 NONE = 0xffff;
#endif
	struct Program
	{
		u16 vs, ps;
	};

	struct Pipeline
	{
		u16 vs, ps;
		u8 blend, depth, mask, topology;
		bool rt, ds;
		bool line_width = false;
		u8 feedback = 0;
	};

#include "GS/Renderers/Common/GSPrecompileTables.inl"

	bool Supported(const GSHWDrawConfig::VSSelector& vs, const GSDevice::FeatureSupport& features)
	{
		using Expand = GSShader::VSExpand;
		return (vs.expand == Expand::None || features.vs_expand) &&
			((vs.expand != Expand::LineAA1 && vs.expand != Expand::TriangleAA1) || features.aa1) &&
			(!vs.point_size || features.point_expand);
	}

	bool Supported(const GSHWDrawConfig::PSSelector& ps, const GSDevice::FeatureSupport& features)
	{
		return ((!ps.HasColorROV() && !ps.HasDepthROV()) || features.rov) &&
			(ps.aa1 == GSShader::PS_AA1::NONE || features.aa1) &&
			(ps.date == 0 || ps.date > 3 || features.primitive_id) &&
			(!ps.IsFeedbackLoopRT() || features.feedback_loops());
	}

	template <typename Selector>
	[[maybe_unused]] bool MakePipeline(Selector& p, const Pipeline& draw, const Selectors& data, const GSDevice::FeatureSupport& features)
	{
		if (draw.vs >= data.vs.size() || draw.ps >= data.ps.size() || draw.blend >= data.bs.size() ||
			draw.depth >= data.dss.size() || draw.mask > 15 || draw.topology >= 3)
			return false;

		p.vs = data.vs[draw.vs];
		p.ps = data.ps[draw.ps];
		p.bs = data.bs[draw.blend];
		p.dss = data.dss[draw.depth];
		p.cms = GSHWDrawConfig::ColorMaskSelector(draw.mask);
		p.topology = draw.topology;
		p.rt = draw.rt;
		p.ds = draw.ds;
		return p.bs.op <= GSDevice::OP_REV_SUBTRACT && (!p.dss.date || features.stencil_buffer) &&
			Supported(p.vs, features) && Supported(p.ps, features);
	}

	enum class Result
	{
		Ready,
		Unsupported,
		Failed
	};

	Result Prepared(bool success)
	{
		return success ? Result::Ready : Result::Failed;
	}

	const Selectors& GetSelectors()
	{
		static const Selectors data;
		return data;
	}

	template <typename Draw, size_t N, typename Prepare>
	void Run(RenderAPI api, const Draw (&draws)[N], Prepare prepare)
	{
		// The driver may take longer on a single call. Finish it, then leave the
		// remaining combinations to normal draws and the next launch's disk cache.
		constexpr double budget_ms = 2000.0;
		Common::Timer timer;
		const Selectors& data = GetSelectors();
		u32 ready = 0, skipped = 0, failed = 0;
		const char* status = "complete";
		for (const Draw& draw : draws)
		{
			if (VMManager::GetState() == VMState::Stopping)
			{
				status = "cancelled";
				break;
			}
			if (timer.GetTimeMilliseconds() >= budget_ms)
			{
				status = "budget";
				break;
			}
			switch (prepare(draw, data))
			{
				case Result::Ready:
					ready++;
					break;
				case Result::Unsupported:
					skipped++;
					break;
				case Result::Failed:
					failed++;
					break;
			}
		}

		Console.WriteLnFmt("NA2.28 shader warmup: {} {} entries={} ready={} skipped={} failed={} budget_ms={} elapsed_ms={:.1f}",
			GSDevice::RenderAPIToString(api), status, N, ready, skipped, failed, budget_ms, timer.GetTimeMilliseconds());
	}
} // namespace

void GSDevice::PrecompileNA228()
{
	// Use only the device already selected for this boot, on its owning GS thread.
	if (!g_gs_device || g_gs_device->m_warmup != Warmup::Pending || GSConfig.DisableShaderCache ||
		!GSIsHardwareRenderer() || GSGetCurrentRenderer() == GSRendererType::Null)
		return;

	g_gs_device->m_warmup = Warmup::Running;
	g_gs_device->PrecompileTFX();
	g_gs_device->m_warmup = Warmup::Done;
}

#ifdef _WIN32
void GSDevice12::PrecompileTFX()
{
	Run(GetRenderAPI(), D3D12_DRAWS, [this](const Pipeline& draw, const Selectors& data) {
		PipelineSelector p;
		if (!MakePipeline(p, draw, data, m_features))
			return Result::Unsupported;
		return Prepared(GetTFXPipeline(p) != nullptr);
	});
}
#endif

#ifdef ENABLE_VULKAN
void GSDeviceVK::PrecompileTFX()
{
	Run(GetRenderAPI(), VULKAN_DRAWS, [this](const Pipeline& draw, const Selectors& data) {
		PipelineSelector p;
		if (!MakePipeline(p, draw, data, m_features) || draw.feedback > 7 || (draw.line_width && !m_features.line_expand))
			return Result::Unsupported;

		p.line_width = draw.line_width;
		p.feedback_loop_flags = draw.feedback;
		if ((p.IsRTFeedbackLoop() && !m_features.texture_barrier) ||
			(p.IsDepthFeedbackLoop() && !m_features.depth_feedback) ||
			(p.IsTestingAndSamplingDepth() && !m_features.test_and_sample_depth))
			return Result::Unsupported;
		return Prepared(GetTFXPipeline(p) != VK_NULL_HANDLE);
	});
}
#endif

#ifdef _WIN32
void GSDevice11::PrecompileTFX()
{
	Run(GetRenderAPI(), D3D11_DRAWS, [this](const Program& draw, const Selectors& data) {
		if (draw.ps == NONE && draw.vs < data.vs.size() && Supported(data.vs[draw.vs], m_features))
		{
			const GSVertexShader11* shader = GetTFXVertexShader(data.vs[draw.vs]);
			return Prepared(shader && shader->vs);
		}
		if (draw.vs == NONE && draw.ps < data.ps.size() && Supported(data.ps[draw.ps], m_features))
			return Prepared(GetTFXPixelShader(data.ps[draw.ps]) != nullptr);
		return Result::Unsupported;
	});
}
#endif

#ifdef ENABLE_OPENGL
void GSDeviceOGL::PrecompileTFX()
{
	Run(GetRenderAPI(), OPENGL_DRAWS, [this](const Program& draw, const Selectors& data) {
		if (draw.vs >= data.vs.size() || draw.ps >= data.ps.size() ||
			!Supported(data.vs[draw.vs], m_features) || !Supported(data.ps[draw.ps], m_features))
			return Result::Unsupported;
		ProgramSelector psel{};
		psel.vs = data.vs[draw.vs];
		psel.ps = data.ps[draw.ps];
		const GLProgram* program = GetTFXProgram(psel);
		return Prepared(program && program->IsValid());
	});
}
#endif
