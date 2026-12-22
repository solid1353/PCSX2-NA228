// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "GS/Renderers/Common/GSRenderer.h"
#include "RollbackPerfBench.h"
#include "RollbackState.h"

#include <cstring>

void DigestGraphics(StateDigest& digest)
{
	RollbackState state(digest);
	g_gs_renderer->TransferRollbackState(state);
}

void GSClut::TransferRollbackState(RollbackState& state)
{
	state.Begin("gs_clut");
	state.AddValue(m_CBP);
	state.Add(m_clut, CLUT_ALLOC_SIZE);
	state.AddValue(m_write.TEX0);
	state.AddValue(m_write.TEXCLUT);
	state.AddValue(m_write.dirty);
	state.AddValue(m_write.next_tex0);
	state.AddValue(m_read.TEX0);
	state.AddValue(m_read.TEXA);
	state.AddValue(m_read.dirty);
	state.AddValue(m_read.adirty);
	state.AddValue(m_read.amin);
	state.AddValue(m_read.amax);
	if (state.Restoring())
	{
		// The expanded local palette is back. Any GPU copy belongs to the discarded draws.
		m_current_gpu_clut = nullptr;
		m_last_gpu_clut = nullptr;
		m_gpu_clut_dirty = true;
	}
}

void GSState::TransferRollbackState(RollbackState& state)
{
	FinishRasterWork();
	state.Part("gs_priv", m_regs, sizeof(*m_regs));
	state.Part("gs_paths", m_path, sizeof(m_path));

	state.Begin("gs_vram");
	if (!state.Restoring())
	{
		const auto t0 = Common::Timer::GetCurrentValue();
		state.Add(m_mem.m_vm8, GSLocalMemory::m_vmsize);
		const auto phase = RollbackPerfBench::gs_phase;
		if (phase == RollbackPerfBench::Phase::RerunCap)
			RollbackPerfBench::Get().trial.gs_rerun_cap_vram.fetch_add(Common::Timer::GetCurrentValue() - t0, std::memory_order_relaxed);
		else if (phase == RollbackPerfBench::Phase::NormalCap)
			RollbackPerfBench::Get().trial.norm_cap_gs_vram.fetch_add(Common::Timer::GetCurrentValue() - t0, std::memory_order_relaxed);
	}
	else if (const u8* saved = state.Take(GSLocalMemory::m_vmsize))
	{
		const auto t0 = Common::Timer::GetCurrentValue();
		u32 changed_pages = 0;
		// A 64x32 PSMCT32 upload covers exactly one page, regardless of the formats of
		// textures currently using that memory. Leave all unrelated GPU targets alone.
		GIFRegBITBLTBUF blit = {};
		blit.DBW = 1;
		blit.DPSM = PSMCT32;
		for (u32 page = 0; page < GS_MAX_PAGES; page++)
		{
			const u32 offset = page * GS_PAGE_SIZE;
			u8* live = m_mem.m_vm8 + offset;
			if (std::memcmp(live, saved + offset, GS_PAGE_SIZE) == 0)
				continue;
			changed_pages++;
			blit.DBP = page * GS_BLOCKS_PER_PAGE;
			InvalidateVideoMem(blit, GSVector4i(0, 0, 64, 32));
			std::memcpy(live, saved + offset, GS_PAGE_SIZE);
		}
		if (RollbackPerfBench::gs_phase == RollbackPerfBench::Phase::Restore)
		{
			auto& bench = RollbackPerfBench::Get();
			bench.trial.gs_restore_vram.fetch_add(Common::Timer::GetCurrentValue() - t0, std::memory_order_relaxed);
			bench.trial.res_gs_vram_changed.fetch_add(changed_pages, std::memory_order_relaxed);
		}
	}
	m_mem.m_clut.TransferRollbackState(state);

	state.Begin("gs_transfer");
	state.AddValue(m_tr.x);
	state.AddValue(m_tr.y);
	state.AddValue(m_tr.w);
	state.AddValue(m_tr.h);
	state.AddValue(m_tr.start);
	state.AddValue(m_tr.end);
	state.AddValue(m_tr.total);
	state.AddValue(m_tr.rect);
	state.AddValue(m_tr.m_blit);
	state.AddValue(m_tr.m_pos);
	state.AddValue(m_tr.m_reg);
	state.AddValue(m_tr.write);
	// A partial upload owns [start,end). Reads consume the prefetched image starting at end.
	if (m_tr.write && m_tr.end > m_tr.start)
		state.Add(m_tr.buff + m_tr.start, m_tr.end - m_tr.start);
	else if (!m_tr.write && m_tr.total > m_tr.end)
		state.Add(m_tr.buff + m_tr.end, m_tr.total - m_tr.end);

	state.Begin("gs_drawing");
	const auto environment = [this, &state](GSDrawingEnvironment& env) {
		// Offsets hold renderer-owned swizzle and pixel table pointers. Derive them from
		// the restored context, including whether the pixel lookup has been initialized.
		state.Add(&env, offsetof(GSDrawingEnvironment, TRXREG) + sizeof(env.TRXREG));
		for (GSDrawingContext& ctx : env.CTXT)
		{
			state.Add(&ctx, offsetof(GSDrawingContext, offset));
			bool initialized = ctx.offset.fzb4 != nullptr;
			state.AddValue(initialized);
			if (state.Restoring())
			{
				ctx.offset.fb = m_mem.GetOffset(ctx.FRAME.Block(), ctx.FRAME.FBW, ctx.FRAME.PSM);
				ctx.offset.zb = m_mem.GetOffset(ctx.ZBUF.Block(), ctx.FRAME.FBW, ctx.ZBUF.PSM);
				ctx.offset.fzb4 = initialized ? m_mem.GetPixelOffset4(ctx.FRAME, ctx.ZBUF) : nullptr;
			}
		}
	};
	environment(m_env);
	environment(m_prev_env);
	state.AddValue(m_v);
	state.AddValue(m_q);
	state.AddValue(m_scanmask_used);
	state.AddValue(m_texflush_flag);
	state.AddValue(m_isPackedUV_HackFlag);
	state.AddValue(m_dirty_gs_regs);
	state.AddValue(m_backed_up_ctx);
	state.AddValue(m_recent_buffer_switch);
	state.AddValue(m_current_buffer_idx);
	state.AddValue(m_used_buffers_idx);
	// VSync deliberately leaves pending draws whose targets aren't being displayed.
	// Keep the indices, vertices and in-progress strip/fan, including an incomplete first primitive.
	for (int i = 0; i < m_used_buffers_idx; ++i)
	{
		GSDrawBufferEnv& draw = m_env_buffers[i];
		environment(draw.m_env);
		state.AddValue(draw.m_backed_up_ctx);
		state.AddValue(draw.m_dirty_regs);
		state.AddValue(draw.draw_rect);
		state.AddValue(draw.related_draw);
		GSVertexBuff& vertices = m_vertex_buffers[i];
		GSIndexBuff& indices = m_index_buffers[i];
		state.AddValue(vertices.head);
		state.AddValue(vertices.tail);
		state.AddValue(vertices.next);
		state.AddValue(vertices.xy_tail);
		state.AddValue(vertices.xy);
		state.AddValue(vertices.xyhead);
		state.AddValue(indices.tail);
		state.Add(vertices.buff, vertices.tail * sizeof(GSVertex));
		state.Add(indices.buff, indices.tail * sizeof(u16));
	}
	state.AddValue(temp_draw_rect);

	// Transfer history tells the hardware renderer which uploads precede a buffered draw.
	state.AddValue(s_n);
	state.AddValue(s_last_transfer_draw_n);
	state.AddValue(s_transfer_n);
	state.AddValue(m_last_draw_n);
	state.AddValue(m_last_transfer_n);
	// SetRects uses the previous framebuffer and offsets while choosing the next
	// display rectangles. Buffered draws can consult those rectangles before VSync.
	state.AddValue(PCRTCDisplays.videomode);
	state.AddValue(PCRTCDisplays.interlaced);
	state.AddValue(PCRTCDisplays.FFMD);
	state.AddValue(PCRTCDisplays.PCRTCSameSrc);
	state.AddValue(PCRTCDisplays.toggling_field);
	for (auto& display : PCRTCDisplays.PCRTCDisplays)
	{
		state.AddValue(display.enabled);
		state.AddValue(display.FBP);
		state.AddValue(display.FBW);
		state.AddValue(display.PSM);
		state.AddValue(display.DBY);
		state.AddValue(display.DBX);
		state.AddValue(display.prevFramebufferReg);
		state.AddValue(display.prevDisplayOffset);
		state.AddValue(display.displayOffset);
		state.AddValue(display.displayRect);
		state.AddValue(display.magnification);
		state.AddValue(display.prevFramebufferOffsets);
		state.AddValue(display.framebufferOffsets);
		state.AddValue(display.framebufferRect);
	}
	size_t count = m_draw_transfers.size();
	state.AddValue(count);
	if (state.Restoring())
		m_draw_transfers.resize(count);
	for (GSUploadQueue& transfer : m_draw_transfers)
	{
		state.AddValue(transfer.blit);
		state.AddValue(transfer.draw);
		state.AddValue(transfer.rect);
		state.AddValue(transfer.transfer_type);
	}

	if (state.Restoring())
	{
		m_vertex = &m_vertex_buffers[m_current_buffer_idx];
		m_index = &m_index_buffers[m_current_buffer_idx];
		m_draw_env = &m_env;
		PRIM = &m_env.PRIM;
		UpdateContext();
		UpdateVertexKick();
	}
}
