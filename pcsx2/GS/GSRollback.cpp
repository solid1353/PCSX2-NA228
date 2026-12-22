// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "GS/Renderers/Common/GSRenderer.h"
#include "RollbackState.h"

#include "common/Console.h"

#include <algorithm>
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

void GSState::StartVramTracking(bool audit)
{
	m_vram_tracking = true;
	m_vram_audit = audit;
	m_vram_known = 0;
	m_vram_bases = {};
	m_vram_capture_stats = {};
	m_vram_stats = {};
	std::memset(m_vram_dirty_slots, 0xff, sizeof(m_vram_dirty_slots));
	std::memset(m_vram_solid_valid, 0, sizeof(m_vram_solid_valid));
}

void GSState::StopVramTracking()
{
	m_vram_tracking = false;
	m_vram_audit = false;
	m_vram_known = 0;
	m_vram_bases = {};
	std::memset(m_vram_solid_valid, 0, sizeof(m_vram_solid_valid));
}

void GSState::InvalidateVram()
{
	if (!m_vram_tracking)
		return;
	m_vram_stats.unknown++;
	m_vram_known = 0;
	std::memset(m_vram_dirty_slots, 0xff, sizeof(m_vram_dirty_slots));
	std::memset(m_vram_solid_valid, 0, sizeof(m_vram_solid_valid));
}

void GSState::MarkVramPage(u32 page)
{
	if (!m_vram_tracking)
		return;
	const u32 p = page & (GS_MAX_PAGES - 1u);
	m_vram_dirty_slots[p] = 0xff;
	m_vram_solid_valid[p] = 0;
}

bool GSState::TrySkipSolidVramPage(u32 page, u32 mask, u32 value) const
{
	if (!m_vram_tracking)
		return false;
	const u32 p = page & (GS_MAX_PAGES - 1u);
	return m_vram_solid_valid[p] && (m_vram_solid_value[p] & ~mask) == (value & ~mask);
}

void GSState::MarkVramPageSolid(u32 page, u32 mask, u32 value)
{
	if (!m_vram_tracking)
		return;
	const u32 p = page & (GS_MAX_PAGES - 1u);
	m_vram_dirty_slots[p] = 0xff;
	if (mask == 0)
	{
		m_vram_solid_valid[p] = 1;
		m_vram_solid_value[p] = value;
	}
	else if (m_vram_solid_valid[p])
	{
		m_vram_solid_value[p] = (m_vram_solid_value[p] & mask) | (value & ~mask);
	}
}

void GSState::MarkVramPages(const GSOffset& off, const GSVector4i& r)
{
	if (!m_vram_tracking || r.rempty())
		return;
	if (r.left < 0 || r.top < 0)
	{
		InvalidateVram();
		return;
	}
	off.loopPages(r, [this](u32 page) {
		m_vram_dirty_slots[page] = 0xff;
		m_vram_solid_valid[page] = 0;
	});
}

void GSState::MarkVramBlit(const GIFRegBITBLTBUF& blit, const GSVector4i& r)
{
	if (!m_vram_tracking || r.rempty())
		return;
	MarkVramPages(m_mem.GetOffset(blit.DBP, blit.DBW, blit.DPSM), r);
}

bool GSState::VramVerified() const
{
	return m_vram_stats.missed == 0 && m_vram_capture_stats.missed == 0;
}

void GSState::ReportVramMetrics() const
{
	Console.WriteLnFmt("Netplay GS VRAM tracker: restores={} audited={} pages={} audited_pages={} marked={} changed={} missed={} unknown={} fallback={}",
		m_vram_stats.restores, m_vram_stats.audited, m_vram_stats.pages, m_vram_stats.audited_pages,
		m_vram_stats.marked, m_vram_stats.changed, m_vram_stats.missed, m_vram_stats.unknown, m_vram_stats.fallback);
	Console.WriteLnFmt("Netplay GS VRAM capture: captures={} seeded={} incremental={} fallback={} pages={} copied={} skipped={} audited={} missed={}",
		m_vram_capture_stats.captures, m_vram_capture_stats.seeded, m_vram_capture_stats.incremental, m_vram_capture_stats.fallback,
		m_vram_capture_stats.pages, m_vram_capture_stats.copied, m_vram_capture_stats.skipped,
		m_vram_capture_stats.audited, m_vram_capture_stats.missed);
}

void GSState::TransferRollbackState(RollbackState& state, u32 slot_index, u32 frame)
{
	FinishRasterWork();
	state.Part("gs_priv", m_regs, sizeof(*m_regs));
	state.Part("gs_paths", m_path, sizeof(m_path));

	state.Begin("gs_vram");
	const u8 bit = static_cast<u8>(1u << (slot_index & 7u));
	if (!state.Restoring())
	{
		if (state.Digest())
		{
			state.Add(m_mem.m_vm8, GSLocalMemory::m_vmsize);
		}
		else if (u8* saved = state.Take(GSLocalMemory::m_vmsize))
		{
			const u8* const previous = m_vram_bases[slot_index & 7u];
			u32 copied = 0;
			if (m_vram_tracking && (m_vram_known & bit) && saved == previous)
			{
				m_vram_capture_stats.incremental++;
				for (u32 p = 0; p < GS_MAX_PAGES;)
				{
					if (!(m_vram_dirty_slots[p] & bit))
					{
						p++;
						continue;
					}
					const u32 first = p++;
					while (p < GS_MAX_PAGES && (m_vram_dirty_slots[p] & bit))
						p++;
					const u32 offset = first * GS_PAGE_SIZE;
					std::memcpy(saved + offset, m_mem.m_vm8 + offset, (p - first) * GS_PAGE_SIZE);
					copied += p - first;
				}
			}
			else
			{
				if (m_vram_tracking && !previous)
					m_vram_capture_stats.seeded++;
				else
					m_vram_capture_stats.fallback++;
				std::memcpy(saved, m_mem.m_vm8, GSLocalMemory::m_vmsize);
				copied = GS_MAX_PAGES;
			}

			m_vram_bases[slot_index & 7u] = saved;
			if (m_vram_tracking)
			{
				for (u32 p = 0; p < GS_MAX_PAGES; p++)
					m_vram_dirty_slots[p] &= ~bit;
				m_vram_known |= bit;
			}
			m_vram_capture_stats.captures++;
			m_vram_capture_stats.pages += GS_MAX_PAGES;
			m_vram_capture_stats.copied += copied;
			m_vram_capture_stats.skipped += GS_MAX_PAGES - copied;

			if (m_vram_audit)
			{
				m_vram_capture_stats.audited++;
				if (std::memcmp(saved, m_mem.m_vm8, GSLocalMemory::m_vmsize) != 0)
				{
					m_vram_capture_stats.missed++;
					m_vram_known &= static_cast<u8>(~bit);
					const auto mismatch = std::mismatch(saved, saved + GSLocalMemory::m_vmsize, m_mem.m_vm8);
					const u32 offset = static_cast<u32>(mismatch.first - saved);
					Console.ErrorFmt("Netplay GS VRAM capture: difference frame={} slot={} page={} offset=0x{:08x}",
						frame, slot_index, offset / GS_PAGE_SIZE, offset);
					ReportVramMetrics();
				}
			}
		}
	}
	else if (const u8* saved = state.Take(GSLocalMemory::m_vmsize))
	{
		// A 64x32 PSMCT32 upload covers exactly one page, regardless of the formats of
		// textures currently using that memory. Leave all unrelated GPU targets alone.
		GIFRegBITBLTBUF blit = {};
		blit.DBW = 1;
		blit.DPSM = PSMCT32;
		const bool known = m_vram_tracking && (m_vram_known & bit);
		m_vram_stats.restores++;
		m_vram_stats.fallback += !known;
		m_vram_stats.audited += m_vram_audit;
		m_vram_stats.pages += GS_MAX_PAGES;
		for (u32 page = 0; page < GS_MAX_PAGES; page++)
		{
			const bool marked = known && (m_vram_dirty_slots[page] & bit);
			const u32 offset = page * GS_PAGE_SIZE;
			u8* live = m_mem.m_vm8 + offset;
			if (known && !marked)
			{
				if (m_vram_audit)
				{
					m_vram_stats.audited_pages++;
					if (std::memcmp(live, saved + offset, GS_PAGE_SIZE) != 0)
					{
						m_vram_stats.missed++;
						if (m_vram_stats.missed == 1)
							Console.ErrorFmt("Netplay GS VRAM tracker: unmarked difference frame={} page={} offset=0x{:08x}",
								frame, page, offset);
					}
				}
				continue;
			}
			m_vram_stats.marked += marked;
			if (std::memcmp(live, saved + offset, GS_PAGE_SIZE) != 0)
			{
				m_vram_stats.changed++;
				blit.DBP = page * GS_BLOCKS_PER_PAGE;
				InvalidateVideoMem(blit, GSVector4i(0, 0, 64, 32));
				std::memcpy(live, saved + offset, GS_PAGE_SIZE);
				m_vram_dirty_slots[page] = 0xff;
				m_vram_solid_valid[page] = 0;
			}
			m_vram_dirty_slots[page] &= ~bit;
		}
		if (m_vram_tracking)
			m_vram_known |= bit;
		if (m_vram_stats.missed)
			ReportVramMetrics();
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
