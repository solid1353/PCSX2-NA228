// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

// NA2.28 boot and match draws, in priority order for the loading budget.
// Assign native fields so the catalogue is independent of bitfield packing.
// Each renderer references the same deduplicated selectors by zero-based index.
// clang-format off
struct Selectors
{
	std::array<GSHWDrawConfig::VSSelector, 12> vs{};
	std::array<GSHWDrawConfig::PSSelector, 244> ps{};
	std::array<GSHWDrawConfig::BlendState, 11> bs{};
	std::array<GSHWDrawConfig::DepthStencilSelector, 5> dss{};

	Selectors()
	{
		vs[0].fst = 1; vs[0].tme = 1; vs[0].expand = GSShader::VSExpand::Sprite;
		vs[1].tme = 1; vs[1].iip = 1;
		vs[2].tme = 1;
		vs[3].iip = 1;
		vs[4].expand = GSShader::VSExpand::Sprite;
		vs[6].fst = 1; vs[6].expand = GSShader::VSExpand::Sprite;
		vs[7].fst = 1; vs[7].tme = 1;
		vs[8].fst = 1;
		vs[9].fst = 1; vs[9].tme = 1; vs[9].iip = 1;
		vs[10].tme = 1; vs[10].expand = GSShader::VSExpand::Sprite;
		vs[11].iip = 1; vs[11].expand = GSShader::VSExpand::Line;

		ps[0].fst = 1; ps[0].tfx = 1; ps[0].rta_correction = 1; ps[0].no_color1 = 1;
		ps[1].fst = 1; ps[1].tfx = 1; ps[1].rta_correction = 1; ps[1].rta_source_correction = 1; ps[1].no_color1 = 1;
		ps[2].fog = 1; ps[2].iip = 1; ps[2].tcc = 1; ps[2].blend_b = 2; ps[2].blend_d = 2; ps[2].rta_correction = 1; ps[2].blend_mix = 1; ps[2].zfloor = 1; ps[2].automatic_lod = 1;
		ps[3].fog = 1; ps[3].iip = 1; ps[3].tcc = 1; ps[3].rta_correction = 1; ps[3].no_color1 = 1; ps[3].zfloor = 1; ps[3].automatic_lod = 1;
		ps[4].fog = 1; ps[4].tcc = 1; ps[4].rta_correction = 1; ps[4].no_color1 = 1; ps[4].zfloor = 1; ps[4].automatic_lod = 1;
		ps[5].tfx = 1; ps[5].tcc = 1; ps[5].blend_b = 2; ps[5].blend_d = 2; ps[5].rta_correction = 1; ps[5].blend_mix = 1; ps[5].zfloor = 1; ps[5].automatic_lod = 1;
		ps[6].aem_fmt = 1; ps[6].aem = 1; ps[6].fst = 1; ps[6].tcc = 1; ps[6].ltf = 1; ps[6].rta_correction = 1; ps[6].rta_source_correction = 1;
		ps[7].fog = 1; ps[7].iip = 1; ps[7].atst = GSShader::PS_ATST::GEQUAL; ps[7].tcc = 1; ps[7].blend_b = 2; ps[7].blend_d = 2; ps[7].rta_correction = 1; ps[7].blend_mix = 1; ps[7].zfloor = 1; ps[7].automatic_lod = 1;
		ps[8].iip = 1; ps[8].tcc = 1; ps[8].blend_b = 2; ps[8].blend_d = 2; ps[8].rta_correction = 1; ps[8].blend_mix = 1; ps[8].automatic_lod = 1;
		ps[9].fog = 1; ps[9].iip = 1; ps[9].atst = GSShader::PS_ATST::GEQUAL; ps[9].tcc = 1; ps[9].rta_correction = 1; ps[9].blend_mix = 1; ps[9].no_color = 1; ps[9].no_color1 = 1; ps[9].zfloor = 1; ps[9].automatic_lod = 1;
		ps[10].tfx = 1; ps[10].tcc = 1; ps[10].blend_b = 2; ps[10].blend_c = 2; ps[10].blend_d = 2; ps[10].rta_correction = 1; ps[10].no_color1 = 1; ps[10].automatic_lod = 1;
		ps[11].fog = 1; ps[11].iip = 1; ps[11].atst = GSShader::PS_ATST::LEQUAL; ps[11].tcc = 1; ps[11].blend_b = 2; ps[11].blend_d = 2; ps[11].rta_correction = 1; ps[11].blend_mix = 1; ps[11].zfloor = 1; ps[11].automatic_lod = 1;
		ps[12].tcc = 1; ps[12].blend_b = 2; ps[12].blend_c = 2; ps[12].blend_d = 2; ps[12].rta_correction = 1; ps[12].no_color1 = 1; ps[12].automatic_lod = 1;
		ps[13].iip = 1; ps[13].tfx = 4; ps[13].rta_correction = 1; ps[13].no_color1 = 1; ps[13].zfloor = 1;
		ps[14].tfx = 1; ps[14].tcc = 1; ps[14].blend_b = 2; ps[14].blend_d = 2; ps[14].blend_mix = 1; ps[14].automatic_lod = 1;
		ps[15].aem = 1; ps[15].fst = 1; ps[15].blend_b = 2; ps[15].blend_c = 2; ps[15].blend_d = 2; ps[15].rta_correction = 1; ps[15].rta_source_correction = 1; ps[15].no_color1 = 1;
		ps[16].tcc = 1; ps[16].blend_b = 2; ps[16].blend_d = 2; ps[16].rta_correction = 1; ps[16].round_inv = 1; ps[16].no_color1 = 1; ps[16].zfloor = 1; ps[16].automatic_lod = 1;
		ps[17].iip = 1; ps[17].tcc = 1; ps[17].blend_b = 2; ps[17].blend_c = 2; ps[17].blend_d = 2; ps[17].rta_correction = 1; ps[17].no_color1 = 1; ps[17].automatic_lod = 1;
		ps[18].aem = 1; ps[18].fst = 1; ps[18].blend_b = 2; ps[18].blend_d = 2; ps[18].rta_correction = 1; ps[18].rta_source_correction = 1; ps[18].blend_mix = 1;
		ps[19].iip = 1; ps[19].tcc = 1; ps[19].blend_b = 2; ps[19].blend_d = 2; ps[19].blend_mix = 1; ps[19].automatic_lod = 1;
		ps[20].aem_fmt = 1; ps[20].dst_fmt = 1; ps[20].depth_fmt = 1; ps[20].fst = 1; ps[20].tfx = 1; ps[20].tcc = 1; ps[20].no_color1 = 1;
		ps[21].tcc = 1; ps[21].blend_b = 2; ps[21].blend_d = 2; ps[21].blend_mix = 1; ps[21].automatic_lod = 1;
		ps[22].tfx = 4; ps[22].blend_b = 2; ps[22].blend_c = 2; ps[22].blend_d = 2; ps[22].rta_correction = 1; ps[22].round_inv = 1; ps[22].no_color1 = 1;
		ps[23].tfx = 4; ps[23].blend_b = 2; ps[23].blend_c = 2; ps[23].blend_d = 2; ps[23].rta_correction = 1; ps[23].round_inv = 1; ps[23].no_color1 = 1; ps[23].zfloor = 1;
		ps[24].tfx = 4; ps[24].blend_b = 2; ps[24].blend_c = 2; ps[24].blend_d = 2; ps[24].rta_correction = 1; ps[24].no_color1 = 1; ps[24].zfloor = 1;
		ps[25].tcc = 1; ps[25].blend_b = 2; ps[25].blend_d = 2; ps[25].rta_correction = 1; ps[25].round_inv = 1; ps[25].no_color1 = 1; ps[25].automatic_lod = 1;
		ps[26].aem = 1; ps[26].fst = 1; ps[26].tfx = 1; ps[26].rta_correction = 1; ps[26].rta_source_correction = 1; ps[26].no_color1 = 1;
		ps[27].atst = GSShader::PS_ATST::GEQUAL; ps[27].tfx = 1; ps[27].tcc = 1; ps[27].blend_mix = 1; ps[27].no_color = 1; ps[27].no_color1 = 1; ps[27].automatic_lod = 1;
		ps[28].iip = 1; ps[28].atst = GSShader::PS_ATST::GEQUAL; ps[28].tcc = 1; ps[28].blend_mix = 1; ps[28].no_color = 1; ps[28].no_color1 = 1; ps[28].automatic_lod = 1;
		ps[29].atst = GSShader::PS_ATST::GEQUAL; ps[29].tfx = 1; ps[29].tcc = 1; ps[29].rta_correction = 1; ps[29].blend_mix = 1; ps[29].no_color = 1; ps[29].no_color1 = 1; ps[29].zfloor = 1; ps[29].automatic_lod = 1;
		ps[30].atst = GSShader::PS_ATST::GEQUAL; ps[30].tcc = 1; ps[30].blend_mix = 1; ps[30].no_color = 1; ps[30].no_color1 = 1; ps[30].automatic_lod = 1;
		ps[31].fog = 1; ps[31].iip = 1; ps[31].tcc = 1; ps[31].blend_b = 2; ps[31].blend_c = 2; ps[31].blend_d = 2; ps[31].rta_correction = 1; ps[31].no_color1 = 1; ps[31].automatic_lod = 1;
		ps[32].tfx = 4; ps[32].rta_correction = 1; ps[32].no_color1 = 1; ps[32].zfloor = 1;
		ps[33].fog = 1; ps[33].tcc = 1; ps[33].blend_b = 2; ps[33].blend_c = 2; ps[33].blend_d = 2; ps[33].rta_correction = 1; ps[33].no_color1 = 1; ps[33].automatic_lod = 1;
		ps[34].fog = 1; ps[34].tfx = 1; ps[34].tcc = 1; ps[34].blend_b = 2; ps[34].blend_d = 2; ps[34].rta_correction = 1; ps[34].blend_mix = 1; ps[34].automatic_lod = 1;
		ps[35].fst = 1; ps[35].tfx = 1; ps[35].tcc = 1; ps[35].blend_b = 2; ps[35].blend_d = 2; ps[35].rta_correction = 1; ps[35].blend_mix = 1; ps[35].automatic_lod = 1;
		ps[36].tfx = 4; ps[36].rta_correction = 1; ps[36].no_color1 = 1;
		ps[37].fog = 1; ps[37].atst = GSShader::PS_ATST::GEQUAL; ps[37].tfx = 1; ps[37].tcc = 1; ps[37].blend_b = 2; ps[37].blend_d = 2; ps[37].rta_correction = 1; ps[37].blend_mix = 1; ps[37].zfloor = 1; ps[37].automatic_lod = 1;
		ps[38].fst = 1; ps[38].tfx = 1; ps[38].tcc = 1; ps[38].blend_b = 2; ps[38].blend_d = 2; ps[38].rta_correction = 1; ps[38].blend_mix = 1;
		ps[39].fog = 1; ps[39].atst = GSShader::PS_ATST::GEQUAL; ps[39].tcc = 1; ps[39].blend_b = 2; ps[39].blend_d = 2; ps[39].rta_correction = 1; ps[39].blend_mix = 1; ps[39].zfloor = 1; ps[39].automatic_lod = 1;
		ps[40].fog = 1; ps[40].atst = GSShader::PS_ATST::LEQUAL; ps[40].tcc = 1; ps[40].blend_b = 2; ps[40].blend_d = 2; ps[40].rta_correction = 1; ps[40].blend_mix = 1; ps[40].zfloor = 1; ps[40].automatic_lod = 1;
		ps[41].fog = 1; ps[41].atst = GSShader::PS_ATST::LEQUAL; ps[41].tfx = 1; ps[41].tcc = 1; ps[41].blend_b = 2; ps[41].blend_d = 2; ps[41].rta_correction = 1; ps[41].blend_mix = 1; ps[41].zfloor = 1; ps[41].automatic_lod = 1;
		ps[42].tfx = 1; ps[42].tcc = 1; ps[42].blend_b = 2; ps[42].blend_d = 2; ps[42].rta_correction = 1; ps[42].blend_mix = 1; ps[42].automatic_lod = 1;
		ps[43].fog = 1; ps[43].atst = GSShader::PS_ATST::GEQUAL; ps[43].tfx = 1; ps[43].tcc = 1; ps[43].rta_correction = 1; ps[43].blend_mix = 1; ps[43].no_color = 1; ps[43].no_color1 = 1; ps[43].automatic_lod = 1;
		ps[44].fst = 1; ps[44].tcc = 1; ps[44].blend_b = 2; ps[44].blend_d = 2; ps[44].rta_correction = 1; ps[44].blend_mix = 1; ps[44].automatic_lod = 1;
		ps[45].fst = 1; ps[45].tcc = 1; ps[45].rta_correction = 1; ps[45].automatic_lod = 1;
		ps[46].iip = 1; ps[46].fst = 1; ps[46].tcc = 1; ps[46].blend_b = 2; ps[46].blend_d = 2; ps[46].rta_correction = 1; ps[46].blend_mix = 1; ps[46].automatic_lod = 1;
		ps[47].atst = GSShader::PS_ATST::GEQUAL; ps[47].tfx = 1; ps[47].tcc = 1; ps[47].rta_correction = 1; ps[47].blend_mix = 1; ps[47].no_color = 1; ps[47].no_color1 = 1; ps[47].automatic_lod = 1;
		ps[48].aem = 1; ps[48].fst = 1; ps[48].blend_b = 2; ps[48].blend_c = 2; ps[48].blend_d = 2; ps[48].rta_source_correction = 1; ps[48].no_color1 = 1;
		ps[49].fog = 1; ps[49].tcc = 1; ps[49].blend_b = 2; ps[49].blend_d = 2; ps[49].no_color1 = 1; ps[49].automatic_lod = 1;
		ps[50].tfx = 1; ps[50].tcc = 1; ps[50].blend_b = 2; ps[50].blend_c = 2; ps[50].blend_d = 2; ps[50].no_color1 = 1; ps[50].automatic_lod = 1;
		ps[51].tcc = 1; ps[51].blend_b = 2; ps[51].blend_d = 2; ps[51].no_color1 = 1; ps[51].automatic_lod = 1;
		ps[52].fog = 1; ps[52].tfx = 1; ps[52].tcc = 1; ps[52].no_color1 = 1; ps[52].zfloor = 1; ps[52].automatic_lod = 1;
		ps[53].fst = 1; ps[53].tcc = 1; ps[53].blend_b = 2; ps[53].blend_d = 2; ps[53].no_color1 = 1; ps[53].automatic_lod = 1;
		ps[54].iip = 1; ps[54].tcc = 1; ps[54].blend_b = 2; ps[54].blend_c = 2; ps[54].blend_d = 2; ps[54].no_color1 = 1; ps[54].automatic_lod = 1;
		ps[55].tcc = 1; ps[55].blend_b = 2; ps[55].blend_c = 2; ps[55].blend_d = 2; ps[55].no_color1 = 1; ps[55].automatic_lod = 1;
		ps[56].tfx = 4; ps[56].no_color1 = 1; ps[56].zfloor = 1;
		ps[57].fst = 1; ps[57].tfx = 1; ps[57].tcc = 1; ps[57].blend_b = 2; ps[57].blend_d = 2; ps[57].blend_mix = 1; ps[57].automatic_lod = 1;
		ps[58].fog = 1; ps[58].tcc = 1; ps[58].blend_c = 2; ps[58].no_color1 = 1; ps[58].zfloor = 1; ps[58].automatic_lod = 1;
		ps[59].tfx = 4; ps[59].no_color1 = 1;
		ps[60].fst = 1; ps[60].tfx = 1; ps[60].tcc = 1; ps[60].blend_b = 2; ps[60].blend_d = 2; ps[60].blend_mix = 1;
		ps[61].fst = 1; ps[61].tcc = 1; ps[61].blend_b = 2; ps[61].blend_d = 2; ps[61].blend_mix = 1;
		ps[62].iip = 1; ps[62].tcc = 1; ps[62].blend_b = 2; ps[62].blend_d = 2; ps[62].no_color1 = 1; ps[62].automatic_lod = 1;
		ps[63].fst = 1; ps[63].tfx = 1; ps[63].tcc = 1; ps[63].blend_b = 2; ps[63].blend_d = 2; ps[63].no_color1 = 1;
		ps[64].fst = 1; ps[64].tcc = 1; ps[64].blend_b = 2; ps[64].blend_d = 2; ps[64].blend_mix = 1; ps[64].automatic_lod = 1;
		ps[65].aem = 1; ps[65].fst = 1; ps[65].tfx = 1; ps[65].rta_correction = 1; ps[65].no_color1 = 1;
		ps[66].tcc = 1; ps[66].blend_b = 2; ps[66].blend_d = 2; ps[66].round_inv = 1; ps[66].no_color1 = 1; ps[66].automatic_lod = 1;
		ps[67].tcc = 1; ps[67].blend_b = 2; ps[67].blend_c = 2; ps[67].blend_d = 2; ps[67].round_inv = 1; ps[67].no_color1 = 1; ps[67].automatic_lod = 1;
		ps[68].aem = 1; ps[68].fog = 1; ps[68].iip = 1; ps[68].atst = GSShader::PS_ATST::GEQUAL; ps[68].tcc = 1; ps[68].blend_b = 2; ps[68].blend_d = 2; ps[68].blend_mix = 1; ps[68].zfloor = 1; ps[68].automatic_lod = 1;
		ps[69].aem = 1; ps[69].fst = 1; ps[69].tfx = 1; ps[69].rta_source_correction = 1; ps[69].no_color1 = 1;
		ps[70].aem = 1; ps[70].fog = 1; ps[70].iip = 1; ps[70].atst = GSShader::PS_ATST::LEQUAL; ps[70].tcc = 1; ps[70].blend_b = 2; ps[70].blend_d = 2; ps[70].blend_mix = 1; ps[70].zfloor = 1; ps[70].automatic_lod = 1;
		ps[71].aem = 1; ps[71].fst = 1; ps[71].blend_b = 2; ps[71].blend_c = 2; ps[71].blend_d = 2; ps[71].rta_source_correction = 1; ps[71].blend_mix = 1; ps[71].no_color1 = 1; ps[71].automatic_lod = 1;
		ps[72].fog = 1; ps[72].iip = 1; ps[72].tcc = 1; ps[72].blend_b = 2; ps[72].blend_d = 2; ps[72].blend_mix = 1; ps[72].automatic_lod = 1;
		ps[73].fog = 1; ps[73].tcc = 1; ps[73].blend_b = 2; ps[73].blend_d = 2; ps[73].blend_mix = 1; ps[73].automatic_lod = 1;
		ps[74].fog = 1; ps[74].tfx = 1; ps[74].tcc = 1; ps[74].blend_b = 2; ps[74].blend_d = 2; ps[74].blend_mix = 1; ps[74].automatic_lod = 1;
		ps[75].fog = 1; ps[75].atst = GSShader::PS_ATST::LEQUAL; ps[75].tfx = 1; ps[75].tcc = 1; ps[75].blend_b = 2; ps[75].blend_d = 2; ps[75].blend_mix = 1; ps[75].zfloor = 1; ps[75].automatic_lod = 1;
		ps[76].fog = 1; ps[76].atst = GSShader::PS_ATST::GEQUAL; ps[76].tfx = 1; ps[76].tcc = 1; ps[76].blend_b = 2; ps[76].blend_d = 2; ps[76].blend_mix = 1; ps[76].zfloor = 1; ps[76].automatic_lod = 1;
		ps[77].fog = 1; ps[77].atst = GSShader::PS_ATST::GEQUAL; ps[77].tcc = 1; ps[77].blend_mix = 1; ps[77].no_color = 1; ps[77].no_color1 = 1; ps[77].automatic_lod = 1;
		ps[78].fog = 1; ps[78].atst = GSShader::PS_ATST::GEQUAL; ps[78].tfx = 1; ps[78].tcc = 1; ps[78].blend_mix = 1; ps[78].no_color = 1; ps[78].no_color1 = 1; ps[78].automatic_lod = 1;
		ps[79].fog = 1; ps[79].iip = 1; ps[79].atst = GSShader::PS_ATST::GEQUAL; ps[79].tcc = 1; ps[79].blend_mix = 1; ps[79].no_color = 1; ps[79].no_color1 = 1; ps[79].automatic_lod = 1;
		ps[80].fog = 1; ps[80].tfx = 1; ps[80].tcc = 1; ps[80].rta_correction = 1; ps[80].no_color1 = 1; ps[80].automatic_lod = 1;
		ps[81].fst = 1; ps[81].tcc = 1; ps[81].rta_correction = 1;
		ps[82].fog = 1; ps[82].iip = 1; ps[82].tcc = 1; ps[82].blend_b = 2; ps[82].blend_d = 2; ps[82].rta_correction = 1; ps[82].blend_mix = 1; ps[82].automatic_lod = 1;
		ps[83].tcc = 1; ps[83].blend_b = 2; ps[83].blend_d = 2; ps[83].rta_correction = 1; ps[83].no_color1 = 1; ps[83].automatic_lod = 1;
		ps[84].tfx = 1; ps[84].tcc = 1; ps[84].rta_correction = 1; ps[84].no_color1 = 1; ps[84].zfloor = 1; ps[84].automatic_lod = 1;
		ps[85].fog = 1; ps[85].tfx = 1; ps[85].tcc = 1; ps[85].rta_correction = 1; ps[85].no_color1 = 1; ps[85].zfloor = 1; ps[85].automatic_lod = 1;
		ps[86].fog = 1; ps[86].iip = 1; ps[86].atst = GSShader::PS_ATST::GEQUAL; ps[86].tcc = 1; ps[86].rta_correction = 1; ps[86].blend_mix = 1; ps[86].no_color = 1; ps[86].no_color1 = 1; ps[86].automatic_lod = 1;
		ps[87].fog = 1; ps[87].tfx = 1; ps[87].tcc = 1; ps[87].blend_b = 2; ps[87].blend_c = 2; ps[87].blend_d = 2; ps[87].rta_correction = 1; ps[87].no_color1 = 1; ps[87].automatic_lod = 1;
		ps[88].iip = 1; ps[88].tfx = 4; ps[88].blend_b = 2; ps[88].blend_d = 2; ps[88].rta_correction = 1; ps[88].no_color1 = 1;
		ps[89].aem = 1; ps[89].fst = 1; ps[89].blend_b = 2; ps[89].blend_c = 2; ps[89].blend_d = 2; ps[89].rta_correction = 1; ps[89].rta_source_correction = 1; ps[89].blend_mix = 1; ps[89].no_color1 = 1;
		ps[90].tcc = 1; ps[90].blend_b = 2; ps[90].blend_d = 2; ps[90].rta_correction = 1; ps[90].blend_mix = 1; ps[90].automatic_lod = 1;
		ps[91].atst = GSShader::PS_ATST::GEQUAL; ps[91].tcc = 1; ps[91].blend_b = 2; ps[91].blend_d = 2; ps[91].rta_correction = 1; ps[91].blend_mix = 1; ps[91].zfloor = 1; ps[91].automatic_lod = 1;
		ps[92].atst = GSShader::PS_ATST::LEQUAL; ps[92].tcc = 1; ps[92].blend_b = 2; ps[92].blend_d = 2; ps[92].rta_correction = 1; ps[92].blend_mix = 1; ps[92].zfloor = 1; ps[92].automatic_lod = 1;
		ps[93].atst = GSShader::PS_ATST::GEQUAL; ps[93].tfx = 1; ps[93].tcc = 1; ps[93].blend_b = 2; ps[93].blend_d = 2; ps[93].rta_correction = 1; ps[93].blend_mix = 1; ps[93].zfloor = 1; ps[93].automatic_lod = 1;
		ps[94].atst = GSShader::PS_ATST::LEQUAL; ps[94].tfx = 1; ps[94].tcc = 1; ps[94].blend_b = 2; ps[94].blend_d = 2; ps[94].rta_correction = 1; ps[94].blend_mix = 1; ps[94].zfloor = 1; ps[94].automatic_lod = 1;
		ps[95].atst = GSShader::PS_ATST::GEQUAL; ps[95].tcc = 1; ps[95].rta_correction = 1; ps[95].blend_mix = 1; ps[95].no_color = 1; ps[95].no_color1 = 1; ps[95].automatic_lod = 1;
		ps[96].iip = 1; ps[96].tcc = 1; ps[96].blend_b = 2; ps[96].blend_d = 2; ps[96].rta_correction = 1; ps[96].round_inv = 1; ps[96].no_color1 = 1; ps[96].automatic_lod = 1;
		ps[97].aem = 1; ps[97].fst = 1; ps[97].blend_b = 2; ps[97].blend_c = 2; ps[97].blend_d = 2; ps[97].rta_correction = 1; ps[97].rta_source_correction = 1; ps[97].blend_mix = 1; ps[97].no_color1 = 1; ps[97].automatic_lod = 1;
		ps[98].iip = 1; ps[98].tcc = 1; ps[98].blend_b = 2; ps[98].blend_d = 2; ps[98].rta_correction = 1; ps[98].no_color1 = 1; ps[98].automatic_lod = 1;
		ps[99].tcc = 1; ps[99].blend_c = 1; ps[99].rta_correction = 1; ps[99].round_inv = 1; ps[99].no_color1 = 1;
		ps[100].atst = GSShader::PS_ATST::GEQUAL; ps[100].tcc = 1; ps[100].blend_b = 2; ps[100].blend_d = 2; ps[100].blend_mix = 1; ps[100].zfloor = 1; ps[100].automatic_lod = 1;
		ps[101].atst = GSShader::PS_ATST::LEQUAL; ps[101].tcc = 1; ps[101].blend_b = 2; ps[101].blend_d = 2; ps[101].blend_mix = 1; ps[101].zfloor = 1; ps[101].automatic_lod = 1;
		ps[102].tcc = 1; ps[102].blend_b = 2; ps[102].blend_d = 2; ps[102].blend_mix = 1; ps[102].zfloor = 1; ps[102].automatic_lod = 1;
		ps[103].atst = GSShader::PS_ATST::GEQUAL; ps[103].tcc = 1; ps[103].blend_mix = 1; ps[103].no_color = 1; ps[103].no_color1 = 1; ps[103].zfloor = 1; ps[103].automatic_lod = 1;
		ps[104].aem_fmt = 1; ps[104].aem = 1; ps[104].atst = GSShader::PS_ATST::GEQUAL; ps[104].fst = 1; ps[104].tfx = 1; ps[104].tcc = 1; ps[104].rta_correction = 1; ps[104].rta_source_correction = 1; ps[104].no_color1 = 1; ps[104].tex_is_fb = 1;
		ps[105].fog = 1; ps[105].tcc = 1; ps[105].blend_b = 2; ps[105].blend_c = 2; ps[105].blend_d = 2; ps[105].rta_correction = 1; ps[105].blend_mix = 1; ps[105].no_color1 = 1; ps[105].zfloor = 1; ps[105].automatic_lod = 1;
		ps[106].aem = 1; ps[106].fst = 1; ps[106].tcc = 1; ps[106].rta_correction = 1; ps[106].rta_source_correction = 1;
		ps[107].fog = 1; ps[107].tcc = 1; ps[107].blend_b = 2; ps[107].blend_c = 2; ps[107].blend_d = 2; ps[107].blend_mix = 1; ps[107].no_color1 = 1; ps[107].zfloor = 1; ps[107].automatic_lod = 1;
		ps[108].aem_fmt = 1; ps[108].dst_fmt = 1; ps[108].depth_fmt = 1; ps[108].aem = 1; ps[108].fst = 1; ps[108].tfx = 1; ps[108].tcc = 1; ps[108].no_color1 = 1;
		ps[109].tfx = 1; ps[109].tcc = 1; ps[109].blend_b = 2; ps[109].blend_d = 2; ps[109].blend_mix = 1; ps[109].zfloor = 1; ps[109].automatic_lod = 1;
		ps[110].atst = GSShader::PS_ATST::GEQUAL; ps[110].tfx = 1; ps[110].tcc = 1; ps[110].blend_mix = 1; ps[110].no_color = 1; ps[110].no_color1 = 1; ps[110].zfloor = 1; ps[110].automatic_lod = 1;
		ps[111].iip = 1; ps[111].atst = GSShader::PS_ATST::GEQUAL; ps[111].tcc = 1; ps[111].blend_b = 2; ps[111].blend_d = 2; ps[111].rta_correction = 1; ps[111].blend_mix = 1; ps[111].zfloor = 1; ps[111].automatic_lod = 1;
		ps[112].iip = 1; ps[112].atst = GSShader::PS_ATST::LEQUAL; ps[112].tcc = 1; ps[112].blend_b = 2; ps[112].blend_d = 2; ps[112].rta_correction = 1; ps[112].blend_mix = 1; ps[112].zfloor = 1; ps[112].automatic_lod = 1;
		ps[113].iip = 1; ps[113].tcc = 1; ps[113].blend_b = 2; ps[113].blend_d = 2; ps[113].round_inv = 1; ps[113].no_color1 = 1; ps[113].automatic_lod = 1;
		ps[114].aem = 1; ps[114].iip = 1; ps[114].atst = GSShader::PS_ATST::GEQUAL; ps[114].tcc = 1; ps[114].blend_b = 2; ps[114].blend_d = 2; ps[114].rta_correction = 1; ps[114].rta_source_correction = 1; ps[114].blend_mix = 1; ps[114].zfloor = 1; ps[114].automatic_lod = 1;
		ps[115].aem = 1; ps[115].iip = 1; ps[115].atst = GSShader::PS_ATST::LEQUAL; ps[115].tcc = 1; ps[115].blend_b = 2; ps[115].blend_d = 2; ps[115].rta_correction = 1; ps[115].rta_source_correction = 1; ps[115].blend_mix = 1; ps[115].zfloor = 1; ps[115].automatic_lod = 1;
		ps[116].atst = GSShader::PS_ATST::LEQUAL; ps[116].tfx = 1; ps[116].tcc = 1; ps[116].blend_b = 2; ps[116].blend_d = 2; ps[116].blend_mix = 1; ps[116].zfloor = 1; ps[116].automatic_lod = 1;
		ps[117].atst = GSShader::PS_ATST::GEQUAL; ps[117].tfx = 1; ps[117].tcc = 1; ps[117].blend_b = 2; ps[117].blend_d = 2; ps[117].blend_mix = 1; ps[117].zfloor = 1; ps[117].automatic_lod = 1;
		ps[118].tcc = 1; ps[118].rta_correction = 1; ps[118].no_color1 = 1; ps[118].zfloor = 1; ps[118].automatic_lod = 1;
		ps[119].tcc = 1; ps[119].rta_correction = 1; ps[119].no_color1 = 1;
		ps[120].tfx = 1; ps[120].tcc = 1; ps[120].rta_correction = 1; ps[120].no_color1 = 1; ps[120].automatic_lod = 1;
		ps[121].fst = 1; ps[121].tcc = 1; ps[121].blend_b = 2; ps[121].blend_d = 2; ps[121].rta_correction = 1; ps[121].blend_mix = 1;
		ps[122].fog = 1; ps[122].tcc = 1; ps[122].blend_b = 2; ps[122].blend_d = 2; ps[122].rta_correction = 1; ps[122].blend_mix = 1; ps[122].automatic_lod = 1;
		ps[123].fog = 1; ps[123].atst = GSShader::PS_ATST::GEQUAL; ps[123].tcc = 1; ps[123].rta_correction = 1; ps[123].blend_mix = 1; ps[123].no_color = 1; ps[123].no_color1 = 1; ps[123].automatic_lod = 1;
		ps[124].tcc = 1; ps[124].blend_b = 2; ps[124].blend_d = 2; ps[124].rta_correction = 1; ps[124].blend_mix = 1; ps[124].zfloor = 1; ps[124].automatic_lod = 1;
		ps[125].atst = GSShader::PS_ATST::GEQUAL; ps[125].tcc = 1; ps[125].rta_correction = 1; ps[125].blend_mix = 1; ps[125].no_color = 1; ps[125].no_color1 = 1; ps[125].zfloor = 1; ps[125].automatic_lod = 1;
		ps[126].fog = 1; ps[126].tcc = 1; ps[126].blend_b = 2; ps[126].blend_d = 2; ps[126].rta_correction = 1; ps[126].blend_mix = 1; ps[126].zfloor = 1; ps[126].automatic_lod = 1;
		ps[127].fog = 1; ps[127].atst = GSShader::PS_ATST::GEQUAL; ps[127].tcc = 1; ps[127].rta_correction = 1; ps[127].blend_mix = 1; ps[127].no_color = 1; ps[127].no_color1 = 1; ps[127].zfloor = 1; ps[127].automatic_lod = 1;
		ps[128].iip = 1; ps[128].tcc = 1; ps[128].blend_b = 2; ps[128].blend_d = 2; ps[128].rta_correction = 1; ps[128].blend_mix = 1; ps[128].zfloor = 1; ps[128].automatic_lod = 1;
		ps[129].iip = 1; ps[129].atst = GSShader::PS_ATST::GEQUAL; ps[129].tcc = 1; ps[129].rta_correction = 1; ps[129].blend_mix = 1; ps[129].no_color = 1; ps[129].no_color1 = 1; ps[129].zfloor = 1; ps[129].automatic_lod = 1;
		ps[130].fog = 1; ps[130].tfx = 1; ps[130].tcc = 1; ps[130].blend_b = 2; ps[130].blend_d = 2; ps[130].rta_correction = 1; ps[130].blend_mix = 1; ps[130].zfloor = 1; ps[130].automatic_lod = 1;
		ps[131].fog = 1; ps[131].atst = GSShader::PS_ATST::GEQUAL; ps[131].tfx = 1; ps[131].tcc = 1; ps[131].rta_correction = 1; ps[131].blend_mix = 1; ps[131].no_color = 1; ps[131].no_color1 = 1; ps[131].zfloor = 1; ps[131].automatic_lod = 1;
		ps[132].fog = 1; ps[132].tcc = 1; ps[132].no_color1 = 1; ps[132].zfloor = 1; ps[132].automatic_lod = 1;
		ps[133].aem = 1; ps[133].iip = 1; ps[133].tcc = 1; ps[133].blend_b = 2; ps[133].blend_d = 2; ps[133].rta_correction = 1; ps[133].rta_source_correction = 1; ps[133].blend_mix = 1; ps[133].automatic_lod = 1;
		ps[134].tfx = 4; ps[134].no_color = 1; ps[134].no_color1 = 1;
		ps[135].iip = 1; ps[135].tcc = 1; ps[135].blend_b = 2; ps[135].blend_c = 2; ps[135].blend_d = 2; ps[135].rta_correction = 1; ps[135].round_inv = 1; ps[135].no_color1 = 1; ps[135].automatic_lod = 1;
		ps[136].tcc = 1; ps[136].blend_b = 2; ps[136].blend_c = 2; ps[136].blend_d = 2; ps[136].rta_correction = 1; ps[136].round_inv = 1; ps[136].no_color1 = 1; ps[136].automatic_lod = 1;
		ps[137].fog = 1; ps[137].tfx = 1; ps[137].tcc = 1; ps[137].blend_b = 2; ps[137].blend_c = 2; ps[137].blend_d = 2; ps[137].rta_correction = 1; ps[137].round_inv = 1; ps[137].no_color1 = 1; ps[137].automatic_lod = 1;
		ps[138].aem = 1; ps[138].fst = 1; ps[138].blend_b = 2; ps[138].blend_d = 2; ps[138].rta_correction = 1; ps[138].rta_source_correction = 1; ps[138].blend_mix = 1; ps[138].automatic_lod = 1;
		ps[139].fog = 1; ps[139].tfx = 1; ps[139].tcc = 1; ps[139].blend_b = 1; ps[139].blend_d = 1; ps[139].no_color1 = 1; ps[139].automatic_lod = 1;
		ps[140].tcc = 1; ps[140].blend_b = 2; ps[140].blend_c = 2; ps[140].blend_d = 2; ps[140].rta_correction = 1; ps[140].blend_mix = 1; ps[140].no_color1 = 1; ps[140].zfloor = 1; ps[140].automatic_lod = 1;
		ps[141].fst = 1; ps[141].tfx = 1; ps[141].tcc = 1; ps[141].blend_b = 2; ps[141].blend_d = 2; ps[141].rta_correction = 1; ps[141].no_color1 = 1;
		ps[142].fog = 1; ps[142].iip = 1; ps[142].tcc = 1; ps[142].blend_b = 2; ps[142].blend_c = 2; ps[142].blend_d = 2; ps[142].rta_correction = 1; ps[142].blend_mix = 1; ps[142].no_color1 = 1; ps[142].zfloor = 1; ps[142].automatic_lod = 1;
		ps[143].fog = 1; ps[143].tfx = 1; ps[143].tcc = 1; ps[143].blend_b = 2; ps[143].blend_d = 2; ps[143].rta_correction = 1; ps[143].no_color1 = 1; ps[143].automatic_lod = 1;
		ps[144].fog = 1; ps[144].tcc = 1; ps[144].blend_b = 1; ps[144].blend_d = 1; ps[144].no_color1 = 1; ps[144].automatic_lod = 1;
		ps[145].tcc = 1; ps[145].blend_b = 2; ps[145].blend_c = 2; ps[145].blend_d = 2; ps[145].rta_correction = 1; ps[145].blend_mix = 1; ps[145].no_color1 = 1; ps[145].automatic_lod = 1;
		ps[146].fog = 1; ps[146].iip = 1; ps[146].tcc = 1; ps[146].blend_b = 2; ps[146].blend_d = 2; ps[146].rta_correction = 1; ps[146].no_color1 = 1; ps[146].automatic_lod = 1;
		ps[147].iip = 1; ps[147].tcc = 1; ps[147].rta_correction = 1; ps[147].no_color1 = 1; ps[147].zfloor = 1; ps[147].automatic_lod = 1;
		ps[148].fog = 1; ps[148].tcc = 1; ps[148].blend_b = 2; ps[148].blend_d = 2; ps[148].rta_correction = 1; ps[148].no_color1 = 1; ps[148].automatic_lod = 1;
		ps[149].fog = 1; ps[149].tcc = 1; ps[149].blend_b = 2; ps[149].blend_c = 2; ps[149].blend_d = 2; ps[149].rta_correction = 1; ps[149].blend_mix = 1; ps[149].no_color1 = 1; ps[149].automatic_lod = 1;
		ps[150].tfx = 4; ps[150].blend_b = 2; ps[150].blend_c = 2; ps[150].blend_d = 2; ps[150].rta_correction = 1; ps[150].blend_mix = 1; ps[150].no_color1 = 1;
		ps[151].fog = 1; ps[151].tcc = 1; ps[151].rta_correction = 1; ps[151].no_color1 = 1; ps[151].automatic_lod = 1;
		ps[152].fst = 1; ps[152].tcc = 1; ps[152].rta_correction = 1; ps[152].no_color1 = 1;
		ps[153].dst_fmt = 1; ps[153].fst = 1; ps[153].tfx = 1; ps[153].tcc = 1; ps[153].no_color1 = 1;
		ps[154].fst = 1; ps[154].tcc = 1; ps[154].rta_correction = 1; ps[154].no_color1 = 1; ps[154].automatic_lod = 1;
		ps[155].tfx = 4; ps[155].rta_correction = 1; ps[155].zfloor = 1;
		ps[156].tfx = 4; ps[156].blend_b = 2; ps[156].blend_d = 2; ps[156].rta_correction = 1; ps[156].blend_mix = 1;
		ps[157].tfx = 1; ps[157].tcc = 1; ps[157].blend_b = 2; ps[157].blend_d = 2; ps[157].rta_correction = 1; ps[157].no_color1 = 1; ps[157].automatic_lod = 1;
		ps[158].iip = 1; ps[158].tcc = 1; ps[158].blend_b = 2; ps[158].blend_c = 2; ps[158].blend_d = 2; ps[158].round_inv = 1; ps[158].no_color1 = 1; ps[158].automatic_lod = 1;
		ps[159].tfx = 4; ps[159].blend_b = 2; ps[159].blend_d = 2; ps[159].blend_mix = 1;
		ps[160].fst = 1; ps[160].tcc = 1; ps[160].no_color1 = 1; ps[160].automatic_lod = 1;
		ps[161].tcc = 1; ps[161].rta_correction = 1; ps[161].no_color1 = 1; ps[161].automatic_lod = 1;
		ps[162].tfx = 4; ps[162].blend_b = 1; ps[162].blend_c = 2; ps[162].blend_d = 1; ps[162].no_color1 = 1;
		ps[163].fst = 1; ps[163].tcc = 1; ps[163].blend_b = 2; ps[163].blend_d = 2; ps[163].rta_correction = 1; ps[163].no_color1 = 1; ps[163].automatic_lod = 1;
		ps[164].tfx = 1; ps[164].tcc = 1; ps[164].blend_b = 2; ps[164].blend_c = 2; ps[164].blend_d = 2; ps[164].rta_correction = 1; ps[164].round_inv = 1; ps[164].no_color1 = 1; ps[164].automatic_lod = 1;
		ps[165].tfx = 4; ps[165].blend_b = 2; ps[165].blend_c = 2; ps[165].blend_d = 2; ps[165].rta_correction = 1; ps[165].no_color1 = 1;
		ps[166].tfx = 4; ps[166].blend_c = 2; ps[166].rta_correction = 1; ps[166].no_color1 = 1; ps[166].zfloor = 1;
		ps[167].tfx = 4; ps[167].blend_d = 2; ps[167].no_color1 = 1;
		ps[168].tfx = 4; ps[168].blend_c = 2; ps[168].rta_correction = 1; ps[168].no_color1 = 1;
		ps[169].fog = 1; ps[169].tfx = 4; ps[169].blend_b = 2; ps[169].blend_c = 2; ps[169].blend_d = 2; ps[169].rta_correction = 1; ps[169].round_inv = 1; ps[169].no_color1 = 1;
		ps[170].fog = 1; ps[170].iip = 1; ps[170].tcc = 1; ps[170].blend_b = 2; ps[170].blend_c = 2; ps[170].blend_d = 2; ps[170].rta_correction = 1; ps[170].blend_mix = 1; ps[170].no_color1 = 1; ps[170].automatic_lod = 1;
		ps[171].fog = 1; ps[171].iip = 1; ps[171].tcc = 1; ps[171].rta_correction = 1; ps[171].no_color1 = 1; ps[171].automatic_lod = 1;
		ps[172].aem = 1; ps[172].iip = 1; ps[172].atst = GSShader::PS_ATST::GEQUAL; ps[172].tcc = 1; ps[172].rta_correction = 1; ps[172].rta_source_correction = 1; ps[172].blend_mix = 1; ps[172].no_color = 1; ps[172].no_color1 = 1; ps[172].automatic_lod = 1;
		ps[173].fog = 1; ps[173].iip = 1; ps[173].tcc = 1; ps[173].blend_b = 2; ps[173].blend_c = 2; ps[173].blend_d = 2; ps[173].blend_mix = 1; ps[173].no_color1 = 1; ps[173].zfloor = 1; ps[173].automatic_lod = 1;
		ps[174].aem = 1; ps[174].fst = 1; ps[174].tcc = 1; ps[174].blend_b = 2; ps[174].blend_c = 2; ps[174].blend_d = 1; ps[174].rta_correction = 1; ps[174].rta_source_correction = 1; ps[174].no_color1 = 1; ps[174].tex_is_fb = 1;
		ps[175].fog = 1; ps[175].iip = 1; ps[175].tcc = 1; ps[175].blend_b = 2; ps[175].blend_d = 2; ps[175].rta_correction = 1; ps[175].round_inv = 1; ps[175].no_color1 = 1; ps[175].automatic_lod = 1;
		ps[176].iip = 1; ps[176].tcc = 1; ps[176].blend_b = 2; ps[176].blend_c = 2; ps[176].blend_d = 2; ps[176].rta_correction = 1; ps[176].blend_mix = 1; ps[176].no_color1 = 1; ps[176].zfloor = 1; ps[176].automatic_lod = 1;
		ps[177].tfx = 4; ps[177].blend_b = 2; ps[177].blend_c = 2; ps[177].blend_d = 2; ps[177].round_inv = 1; ps[177].no_color1 = 1;
		ps[178].tfx = 1; ps[178].tcc = 1; ps[178].blend_b = 2; ps[178].blend_c = 2; ps[178].blend_d = 2; ps[178].round_inv = 1; ps[178].no_color1 = 1; ps[178].automatic_lod = 1;
		ps[179].tfx = 4; ps[179].blend_b = 2; ps[179].blend_c = 2; ps[179].blend_d = 2; ps[179].no_color1 = 1;
		ps[180].iip = 1; ps[180].tfx = 4; ps[180].blend_b = 2; ps[180].blend_d = 2; ps[180].rta_correction = 1; ps[180].blend_mix = 1; ps[180].zfloor = 1;
		ps[181].iip = 1; ps[181].tfx = 4; ps[181].blend_b = 2; ps[181].blend_d = 2; ps[181].blend_mix = 1; ps[181].zfloor = 1;
		ps[182].aem = 1; ps[182].fst = 1; ps[182].tfx = 1; ps[182].no_color1 = 1;
		ps[183].fog = 1; ps[183].tcc = 1; ps[183].blend_b = 2; ps[183].blend_c = 2; ps[183].blend_d = 2; ps[183].rta_correction = 1; ps[183].round_inv = 1; ps[183].no_color1 = 1; ps[183].automatic_lod = 1;
		ps[184].iip = 1; ps[184].tfx = 4; ps[184].blend_b = 2; ps[184].blend_d = 2; ps[184].rta_correction = 1; ps[184].round_inv = 1; ps[184].no_color1 = 1;
		ps[185].fog = 1; ps[185].iip = 1; ps[185].tcc = 1; ps[185].blend_b = 2; ps[185].blend_c = 2; ps[185].blend_d = 2; ps[185].rta_correction = 1; ps[185].round_inv = 1; ps[185].no_color1 = 1; ps[185].automatic_lod = 1;
		ps[186].fog = 1; ps[186].iip = 1; ps[186].tcc = 1; ps[186].no_color1 = 1; ps[186].zfloor = 1; ps[186].automatic_lod = 1;
		ps[187].aem = 1; ps[187].fst = 1; ps[187].tcc = 1; ps[187].rta_source_correction = 1;
		ps[188].fog = 1; ps[188].iip = 1; ps[188].atst = GSShader::PS_ATST::GEQUAL; ps[188].tcc = 1; ps[188].blend_b = 2; ps[188].blend_d = 2; ps[188].blend_mix = 1; ps[188].zfloor = 1; ps[188].automatic_lod = 1;
		ps[189].fog = 1; ps[189].iip = 1; ps[189].atst = GSShader::PS_ATST::LEQUAL; ps[189].tcc = 1; ps[189].blend_b = 2; ps[189].blend_d = 2; ps[189].blend_mix = 1; ps[189].zfloor = 1; ps[189].automatic_lod = 1;
		ps[190].tcc = 1; ps[190].blend_b = 2; ps[190].blend_d = 2; ps[190].round_inv = 1; ps[190].no_color1 = 1; ps[190].zfloor = 1; ps[190].automatic_lod = 1;
		ps[191].aem = 1; ps[191].fog = 1; ps[191].atst = GSShader::PS_ATST::GEQUAL; ps[191].tcc = 1; ps[191].blend_b = 2; ps[191].blend_d = 2; ps[191].blend_mix = 1; ps[191].zfloor = 1; ps[191].automatic_lod = 1;
		ps[192].aem = 1; ps[192].fog = 1; ps[192].atst = GSShader::PS_ATST::LEQUAL; ps[192].tcc = 1; ps[192].blend_b = 2; ps[192].blend_d = 2; ps[192].blend_mix = 1; ps[192].zfloor = 1; ps[192].automatic_lod = 1;
		ps[193].tcc = 1; ps[193].blend_b = 2; ps[193].blend_c = 2; ps[193].blend_d = 2; ps[193].blend_mix = 1; ps[193].no_color1 = 1; ps[193].zfloor = 1; ps[193].automatic_lod = 1;
		ps[194].fog = 1; ps[194].atst = GSShader::PS_ATST::GEQUAL; ps[194].tcc = 1; ps[194].blend_b = 2; ps[194].blend_d = 2; ps[194].blend_mix = 1; ps[194].zfloor = 1; ps[194].automatic_lod = 1;
		ps[195].fog = 1; ps[195].atst = GSShader::PS_ATST::LEQUAL; ps[195].tcc = 1; ps[195].blend_b = 2; ps[195].blend_d = 2; ps[195].blend_mix = 1; ps[195].zfloor = 1; ps[195].automatic_lod = 1;
		ps[196].fst = 1; ps[196].tfx = 1; ps[196].tcc = 1; ps[196].rta_correction = 1; ps[196].no_color1 = 1; ps[196].automatic_lod = 1;
		ps[197].fog = 1; ps[197].tfx = 1; ps[197].tcc = 1; ps[197].blend_b = 2; ps[197].blend_d = 2; ps[197].blend_mix = 1; ps[197].zfloor = 1; ps[197].automatic_lod = 1;
		ps[198].fog = 1; ps[198].tfx = 1; ps[198].tcc = 1; ps[198].no_color1 = 1; ps[198].automatic_lod = 1;
		ps[199].fog = 1; ps[199].atst = GSShader::PS_ATST::GEQUAL; ps[199].tfx = 1; ps[199].tcc = 1; ps[199].blend_mix = 1; ps[199].no_color = 1; ps[199].no_color1 = 1; ps[199].zfloor = 1; ps[199].automatic_lod = 1;
		ps[200].aem = 1; ps[200].fog = 1; ps[200].iip = 1; ps[200].atst = GSShader::PS_ATST::GEQUAL; ps[200].tcc = 1; ps[200].blend_b = 2; ps[200].blend_d = 2; ps[200].rta_correction = 1; ps[200].rta_source_correction = 1; ps[200].blend_mix = 1; ps[200].zfloor = 1; ps[200].automatic_lod = 1;
		ps[201].aem = 1; ps[201].fog = 1; ps[201].iip = 1; ps[201].atst = GSShader::PS_ATST::LEQUAL; ps[201].tcc = 1; ps[201].blend_b = 2; ps[201].blend_d = 2; ps[201].rta_correction = 1; ps[201].rta_source_correction = 1; ps[201].blend_mix = 1; ps[201].zfloor = 1; ps[201].automatic_lod = 1;
		ps[202].aem = 1; ps[202].fog = 1; ps[202].atst = GSShader::PS_ATST::LEQUAL; ps[202].tfx = 1; ps[202].tcc = 1; ps[202].blend_b = 2; ps[202].blend_d = 2; ps[202].blend_mix = 1; ps[202].zfloor = 1; ps[202].automatic_lod = 1;
		ps[203].aem = 1; ps[203].fog = 1; ps[203].atst = GSShader::PS_ATST::GEQUAL; ps[203].tfx = 1; ps[203].tcc = 1; ps[203].blend_b = 2; ps[203].blend_d = 2; ps[203].blend_mix = 1; ps[203].zfloor = 1; ps[203].automatic_lod = 1;
		ps[204].aem = 1; ps[204].fog = 1; ps[204].iip = 1; ps[204].atst = GSShader::PS_ATST::GEQUAL; ps[204].tcc = 1; ps[204].blend_b = 2; ps[204].blend_d = 2; ps[204].rta_correction = 1; ps[204].blend_mix = 1; ps[204].zfloor = 1; ps[204].automatic_lod = 1;
		ps[205].aem = 1; ps[205].fog = 1; ps[205].iip = 1; ps[205].atst = GSShader::PS_ATST::LEQUAL; ps[205].tcc = 1; ps[205].blend_b = 2; ps[205].blend_d = 2; ps[205].rta_correction = 1; ps[205].blend_mix = 1; ps[205].zfloor = 1; ps[205].automatic_lod = 1;
		ps[206].aem = 1; ps[206].iip = 1; ps[206].atst = GSShader::PS_ATST::GEQUAL; ps[206].tcc = 1; ps[206].blend_b = 2; ps[206].blend_d = 2; ps[206].blend_mix = 1; ps[206].zfloor = 1; ps[206].automatic_lod = 1;
		ps[207].aem = 1; ps[207].iip = 1; ps[207].atst = GSShader::PS_ATST::LEQUAL; ps[207].tcc = 1; ps[207].blend_b = 2; ps[207].blend_d = 2; ps[207].blend_mix = 1; ps[207].zfloor = 1; ps[207].automatic_lod = 1;
		ps[208].iip = 1; ps[208].atst = GSShader::PS_ATST::GEQUAL; ps[208].tcc = 1; ps[208].blend_b = 2; ps[208].blend_d = 2; ps[208].blend_mix = 1; ps[208].zfloor = 1; ps[208].automatic_lod = 1;
		ps[209].iip = 1; ps[209].atst = GSShader::PS_ATST::LEQUAL; ps[209].tcc = 1; ps[209].blend_b = 2; ps[209].blend_d = 2; ps[209].blend_mix = 1; ps[209].zfloor = 1; ps[209].automatic_lod = 1;
		ps[210].aem = 1; ps[210].atst = GSShader::PS_ATST::GEQUAL; ps[210].tcc = 1; ps[210].blend_b = 2; ps[210].blend_d = 2; ps[210].rta_correction = 1; ps[210].blend_mix = 1; ps[210].zfloor = 1; ps[210].automatic_lod = 1;
		ps[211].aem = 1; ps[211].atst = GSShader::PS_ATST::LEQUAL; ps[211].tcc = 1; ps[211].blend_b = 2; ps[211].blend_d = 2; ps[211].rta_correction = 1; ps[211].blend_mix = 1; ps[211].zfloor = 1; ps[211].automatic_lod = 1;
		ps[212].aem = 1; ps[212].atst = GSShader::PS_ATST::GEQUAL; ps[212].tfx = 1; ps[212].tcc = 1; ps[212].blend_b = 2; ps[212].blend_d = 2; ps[212].blend_mix = 1; ps[212].zfloor = 1; ps[212].automatic_lod = 1;
		ps[213].aem = 1; ps[213].atst = GSShader::PS_ATST::LEQUAL; ps[213].tfx = 1; ps[213].tcc = 1; ps[213].blend_b = 2; ps[213].blend_d = 2; ps[213].blend_mix = 1; ps[213].zfloor = 1; ps[213].automatic_lod = 1;
		ps[214].aem = 1; ps[214].iip = 1; ps[214].atst = GSShader::PS_ATST::GEQUAL; ps[214].tcc = 1; ps[214].blend_b = 2; ps[214].blend_d = 2; ps[214].rta_correction = 1; ps[214].blend_mix = 1; ps[214].zfloor = 1; ps[214].automatic_lod = 1;
		ps[215].aem = 1; ps[215].iip = 1; ps[215].atst = GSShader::PS_ATST::LEQUAL; ps[215].tcc = 1; ps[215].blend_b = 2; ps[215].blend_d = 2; ps[215].rta_correction = 1; ps[215].blend_mix = 1; ps[215].zfloor = 1; ps[215].automatic_lod = 1;
		ps[216].aem = 1; ps[216].atst = GSShader::PS_ATST::GEQUAL; ps[216].tcc = 1; ps[216].blend_b = 2; ps[216].blend_d = 2; ps[216].blend_mix = 1; ps[216].zfloor = 1; ps[216].automatic_lod = 1;
		ps[217].aem = 1; ps[217].atst = GSShader::PS_ATST::LEQUAL; ps[217].tcc = 1; ps[217].blend_b = 2; ps[217].blend_d = 2; ps[217].blend_mix = 1; ps[217].zfloor = 1; ps[217].automatic_lod = 1;
		ps[218].aem = 1; ps[218].tfx = 1; ps[218].tcc = 1; ps[218].blend_b = 1; ps[218].blend_d = 1; ps[218].no_color1 = 1; ps[218].zfloor = 1; ps[218].automatic_lod = 1;
		ps[219].aem = 1; ps[219].atst = GSShader::PS_ATST::GEQUAL; ps[219].tfx = 1; ps[219].tcc = 1; ps[219].no_color = 1; ps[219].no_color1 = 1; ps[219].zfloor = 1; ps[219].automatic_lod = 1;
		ps[220].fog = 1; ps[220].iip = 1; ps[220].tcc = 1; ps[220].blend_b = 2; ps[220].blend_d = 2; ps[220].no_color1 = 1; ps[220].automatic_lod = 1;
		ps[221].tfx = 4; ps[221].blend_c = 2; ps[221].no_color1 = 1; ps[221].zfloor = 1;
		ps[222].fog = 1; ps[222].tfx = 1; ps[222].tcc = 1; ps[222].blend_b = 2; ps[222].blend_d = 2; ps[222].no_color1 = 1; ps[222].automatic_lod = 1;
		ps[223].aem = 1; ps[223].iip = 1; ps[223].tcc = 1; ps[223].blend_b = 2; ps[223].blend_d = 2; ps[223].rta_source_correction = 1; ps[223].blend_mix = 1; ps[223].automatic_lod = 1;
		ps[224].aem = 1; ps[224].tcc = 1; ps[224].blend_b = 2; ps[224].blend_c = 2; ps[224].blend_d = 2; ps[224].rta_correction = 1; ps[224].rta_source_correction = 1; ps[224].blend_mix = 1; ps[224].no_color1 = 1; ps[224].zfloor = 1; ps[224].automatic_lod = 1;
		ps[225].aem = 1; ps[225].fog = 1; ps[225].iip = 1; ps[225].tcc = 1; ps[225].blend_b = 2; ps[225].blend_d = 2; ps[225].rta_correction = 1; ps[225].rta_source_correction = 1; ps[225].blend_mix = 1; ps[225].automatic_lod = 1;
		ps[226].iip = 1; ps[226].tfx = 4; ps[226].blend_b = 2; ps[226].blend_c = 2; ps[226].blend_d = 2; ps[226].rta_correction = 1; ps[226].blend_mix = 1; ps[226].no_color1 = 1; ps[226].zfloor = 1;
		ps[227].fog = 1; ps[227].tcc = 1; ps[227].blend_b = 2; ps[227].blend_c = 2; ps[227].blend_d = 2; ps[227].no_color1 = 1; ps[227].automatic_lod = 1;
		ps[228].fog = 1; ps[228].tfx = 1; ps[228].tcc = 1; ps[228].blend_b = 2; ps[228].blend_c = 2; ps[228].blend_d = 2; ps[228].no_color1 = 1; ps[228].automatic_lod = 1;
		ps[229].fst = 1; ps[229].tcc = 1; ps[229].blend_b = 2; ps[229].blend_d = 2; ps[229].rta_correction = 1; ps[229].no_color1 = 1;
		ps[230].tfx = 1; ps[230].tcc = 1; ps[230].blend_c = 1; ps[230].rta_correction = 1; ps[230].no_color1 = 1;
		ps[231].fst = 1; ps[231].tcc = 1; ps[231].automatic_lod = 1;
		ps[232].tfx = 4; ps[232].blend_b = 2; ps[232].blend_c = 2; ps[232].blend_d = 2; ps[232].blend_mix = 1; ps[232].no_color1 = 1;
		ps[233].aem_fmt = 1; ps[233].dst_fmt = 1; ps[233].depth_fmt = 1; ps[233].aem = 1; ps[233].fst = 1; ps[233].tfx = 1; ps[233].tcc = 1; ps[233].rta_correction = 1; ps[233].no_color1 = 1;
		ps[234].fst = 1; ps[234].tcc = 1; ps[234].blend_b = 1; ps[234].blend_d = 1; ps[234].no_color1 = 1;
		ps[235].aem = 1; ps[235].tfx = 1; ps[235].tcc = 1; ps[235].rta_correction = 1; ps[235].rta_source_correction = 1; ps[235].no_color1 = 1; ps[235].zfloor = 1; ps[235].automatic_lod = 1;
		ps[236].aem = 1; ps[236].fst = 1; ps[236].blend_b = 2; ps[236].blend_d = 2; ps[236].rta_source_correction = 1; ps[236].blend_mix = 1; ps[236].automatic_lod = 1;
		ps[237].iip = 1; ps[237].tcc = 1; ps[237].rta_correction = 1; ps[237].no_color1 = 1; ps[237].automatic_lod = 1;
		ps[238].iip = 1; ps[238].tfx = 4; ps[238].blend_b = 2; ps[238].blend_d = 2; ps[238].rta_correction = 1; ps[238].blend_mix = 1;
		ps[239].iip = 1; ps[239].tfx = 4; ps[239].rta_correction = 1;
		ps[240].tfx = 4; ps[240].rta_correction = 1;
		ps[241].tcc = 1; ps[241].blend_c = 1; ps[241].rta_correction = 1; ps[241].no_color1 = 1;
		ps[242].tfx = 4; ps[242].blend_c = 2; ps[242].blend_hw = 5;
		ps[243].tfx = 4; ps[243].blend_c = 2; ps[243].blend_hw = 1; ps[243].no_color1 = 1;

		bs[1].enable = 1; bs[1].src_factor = GSDevice::CONST_ONE; bs[1].dst_factor = GSDevice::INV_SRC1_COLOR; bs[1].src_factor_alpha = GSDevice::CONST_ONE; bs[1].dst_factor_alpha = GSDevice::CONST_ZERO;
		bs[2].enable = 1; bs[2].src_factor = GSDevice::CONST_ZERO; bs[2].dst_factor = GSDevice::INV_SRC1_COLOR; bs[2].src_factor_alpha = GSDevice::CONST_ONE; bs[2].dst_factor_alpha = GSDevice::CONST_ZERO;
		bs[3].enable = 1; bs[3].src_factor = GSDevice::CONST_ONE; bs[3].dst_factor = GSDevice::CONST_ONE; bs[3].src_factor_alpha = GSDevice::CONST_ONE; bs[3].dst_factor_alpha = GSDevice::CONST_ZERO;
		bs[4].enable = 1; bs[4].src_factor = GSDevice::CONST_ONE; bs[4].dst_factor = GSDevice::CONST_ONE; bs[4].op = GSDevice::OP_REV_SUBTRACT; bs[4].src_factor_alpha = GSDevice::CONST_ONE; bs[4].dst_factor_alpha = GSDevice::CONST_ZERO;
		bs[5].enable = 1; bs[5].src_factor = GSDevice::CONST_COLOR; bs[5].dst_factor = GSDevice::INV_CONST_COLOR; bs[5].src_factor_alpha = GSDevice::CONST_ONE; bs[5].dst_factor_alpha = GSDevice::CONST_ZERO; bs[5].constant_enable = 1;
		bs[6].enable = 1; bs[6].src_factor = GSDevice::CONST_ONE; bs[6].dst_factor = GSDevice::INV_CONST_COLOR; bs[6].src_factor_alpha = GSDevice::CONST_ONE; bs[6].dst_factor_alpha = GSDevice::CONST_ZERO; bs[6].constant_enable = 1;
		bs[7].enable = 1; bs[7].src_factor = GSDevice::DST_ALPHA; bs[7].dst_factor = GSDevice::CONST_ONE; bs[7].op = GSDevice::OP_REV_SUBTRACT; bs[7].src_factor_alpha = GSDevice::CONST_ONE; bs[7].dst_factor_alpha = GSDevice::CONST_ZERO;
		bs[8].enable = 1; bs[8].src_factor = GSDevice::CONST_ONE; bs[8].dst_factor = GSDevice::CONST_ONE; bs[8].op = GSDevice::OP_SUBTRACT; bs[8].src_factor_alpha = GSDevice::CONST_ONE; bs[8].dst_factor_alpha = GSDevice::CONST_ZERO;
		bs[9].enable = 1; bs[9].src_factor = GSDevice::CONST_ZERO; bs[9].dst_factor = GSDevice::INV_CONST_COLOR; bs[9].src_factor_alpha = GSDevice::CONST_ONE; bs[9].dst_factor_alpha = GSDevice::CONST_ZERO; bs[9].constant_enable = 1;
		bs[10].enable = 1; bs[10].src_factor = GSDevice::DST_ALPHA; bs[10].dst_factor = GSDevice::CONST_ONE; bs[10].src_factor_alpha = GSDevice::CONST_ONE; bs[10].dst_factor_alpha = GSDevice::CONST_ZERO;

		dss[0].ztst = 1;
		dss[1].ztst = 2;
		dss[2].ztst = 2; dss[2].zwe = 1;
		dss[3].ztst = 3;
		dss[4].ztst = 1; dss[4].zwe = 1;
	}
};

#ifdef _WIN32
// VS, PS, blend, depth, mask, topology, RT, DS
static constexpr Pipeline D3D12_DRAWS[] = {
	{0, 0, 0, 0, 7, 2, 1, 0}, {0, 1, 0, 0, 7, 2, 1, 0}, {1, 2, 1, 1, 15, 2, 1, 1},
	{1, 3, 0, 2, 15, 2, 1, 1}, {2, 4, 0, 2, 15, 2, 1, 1}, {2, 5, 1, 1, 15, 2, 1, 1},
	{0, 6, 2, 0, 15, 2, 1, 0}, {1, 7, 1, 2, 15, 2, 1, 1}, {1, 8, 1, 1, 15, 2, 1, 1},
	{1, 9, 1, 2, 0, 2, 1, 1}, {2, 10, 3, 1, 15, 2, 1, 1}, {1, 11, 1, 1, 15, 2, 1, 1},
	{2, 12, 3, 1, 15, 2, 1, 1}, {3, 13, 0, 2, 15, 2, 1, 1}, {2, 14, 1, 1, 15, 2, 1, 1},
	{0, 15, 3, 0, 15, 2, 1, 0}, {2, 16, 4, 2, 15, 2, 1, 1}, {1, 17, 3, 1, 15, 2, 1, 1},
	{0, 18, 1, 0, 15, 2, 1, 0}, {1, 19, 1, 1, 15, 2, 1, 1}, {0, 20, 0, 0, 7, 2, 1, 0},
	{2, 21, 1, 1, 15, 2, 1, 1}, {4, 22, 4, 0, 15, 2, 1, 1}, {5, 23, 4, 3, 7, 2, 1, 1},
	{5, 24, 3, 3, 7, 2, 1, 1}, {2, 25, 4, 1, 15, 2, 1, 1}, {0, 26, 0, 0, 15, 2, 1, 0},
	{6, 22, 4, 0, 15, 2, 1, 0}, {2, 27, 1, 2, 0, 2, 1, 1}, {1, 28, 1, 2, 0, 2, 1, 1},
	{2, 29, 1, 2, 0, 2, 1, 1}, {2, 30, 1, 2, 0, 2, 1, 1}, {1, 31, 3, 1, 15, 2, 1, 1},
	{5, 32, 0, 2, 7, 2, 1, 1}, {2, 33, 3, 1, 15, 2, 1, 1}, {2, 34, 1, 1, 15, 2, 1, 1},
	{7, 35, 1, 0, 15, 2, 1, 1}, {8, 36, 0, 0, 8, 2, 1, 0}, {2, 37, 1, 2, 15, 2, 1, 1},
	{0, 38, 1, 0, 15, 2, 1, 1}, {2, 39, 1, 2, 15, 2, 1, 1}, {2, 40, 1, 1, 15, 2, 1, 1},
	{2, 41, 1, 1, 15, 2, 1, 1}, {2, 42, 1, 1, 15, 2, 1, 1}, {2, 43, 1, 2, 0, 2, 1, 1},
	{7, 44, 1, 0, 15, 2, 1, 0}, {7, 45, 2, 0, 15, 2, 1, 0}, {9, 46, 1, 0, 15, 2, 1, 0},
	{0, 38, 1, 0, 15, 2, 1, 0}, {2, 47, 1, 2, 0, 2, 1, 1}, {7, 35, 1, 0, 15, 2, 1, 0},
	{0, 48, 3, 0, 15, 2, 1, 0}, {2, 49, 3, 1, 15, 2, 1, 1}, {2, 50, 3, 1, 15, 2, 1, 1},
	{2, 51, 3, 1, 15, 2, 1, 1}, {2, 52, 0, 2, 15, 2, 1, 1}, {7, 53, 3, 0, 15, 2, 1, 1},
	{1, 54, 3, 1, 15, 2, 1, 1}, {2, 55, 3, 1, 15, 2, 1, 1}, {5, 56, 0, 2, 7, 2, 1, 1},
	{7, 57, 1, 0, 15, 2, 1, 1}, {2, 58, 5, 2, 15, 2, 1, 1}, {8, 59, 0, 0, 8, 2, 1, 0},
	{0, 60, 1, 0, 15, 2, 1, 1}, {0, 61, 1, 0, 15, 2, 1, 1}, {1, 62, 3, 0, 15, 2, 1, 0},
	{0, 63, 3, 0, 15, 2, 1, 1}, {7, 64, 1, 0, 15, 2, 1, 1}, {2, 55, 3, 0, 15, 2, 1, 0},
	{0, 65, 0, 0, 15, 2, 1, 0}, {2, 66, 4, 1, 15, 2, 1, 1}, {2, 67, 4, 1, 15, 2, 1, 1},
	{1, 68, 1, 2, 15, 2, 1, 1}, {0, 69, 0, 0, 15, 2, 1, 0}, {1, 70, 1, 1, 15, 2, 1, 1},
	{7, 71, 6, 0, 15, 2, 1, 0}, {7, 64, 1, 0, 15, 2, 1, 0}, {0, 61, 1, 0, 15, 2, 1, 0},
	{0, 60, 1, 0, 15, 2, 1, 0}, {0, 63, 3, 0, 15, 2, 1, 0}, {1, 72, 1, 1, 15, 2, 1, 1},
	{2, 73, 1, 1, 15, 2, 1, 1}, {2, 74, 1, 1, 15, 2, 1, 1}, {2, 75, 1, 1, 15, 2, 1, 1},
	{2, 76, 1, 2, 15, 2, 1, 1}, {2, 77, 1, 2, 0, 2, 1, 1}, {2, 78, 1, 2, 0, 2, 1, 1},
	{1, 79, 1, 2, 0, 2, 1, 1}, {2, 80, 0, 2, 15, 2, 1, 1}, {0, 81, 2, 0, 15, 2, 1, 0},
	{1, 82, 1, 1, 15, 2, 1, 1}, {2, 83, 3, 1, 15, 2, 1, 1}, {2, 84, 0, 2, 15, 2, 1, 1},
	{2, 85, 0, 2, 15, 2, 1, 1}, {1, 86, 1, 2, 0, 2, 1, 1}, {2, 87, 3, 1, 15, 2, 1, 1},
	{3, 88, 3, 0, 15, 2, 1, 1}, {0, 89, 6, 0, 15, 2, 1, 0}, {2, 90, 1, 1, 15, 2, 1, 1},
	{2, 91, 1, 2, 15, 2, 1, 1}, {2, 92, 1, 1, 15, 2, 1, 1}, {2, 93, 1, 2, 15, 2, 1, 1},
	{2, 94, 1, 1, 15, 2, 1, 1}, {2, 95, 1, 2, 0, 2, 1, 1}, {1, 96, 4, 0, 15, 2, 1, 0},
	{7, 97, 6, 1, 15, 2, 1, 1}, {2, 42, 1, 0, 15, 2, 1, 0}, {1, 98, 3, 0, 15, 2, 1, 0},
	{2, 12, 3, 0, 15, 2, 1, 0}, {10, 99, 7, 3, 15, 2, 1, 1}, {2, 100, 1, 2, 15, 2, 1, 1},
	{2, 101, 1, 1, 15, 2, 1, 1}, {2, 102, 1, 1, 15, 2, 1, 1}, {2, 103, 1, 2, 0, 2, 1, 1},
	{0, 104, 0, 0, 15, 2, 1, 1}, {2, 105, 6, 2, 15, 2, 1, 1}, {0, 106, 2, 0, 15, 2, 1, 0},
	{4, 22, 4, 0, 7, 2, 1, 1}, {4, 36, 0, 0, 7, 2, 1, 1}, {2, 107, 6, 2, 15, 2, 1, 1},
	{2, 21, 1, 0, 15, 2, 1, 1}, {0, 108, 0, 0, 7, 2, 1, 0}, {2, 109, 1, 1, 15, 2, 1, 1},
	{0, 65, 0, 0, 7, 2, 1, 0}, {2, 110, 1, 2, 0, 2, 1, 1}, {1, 111, 1, 2, 15, 2, 1, 1},
	{1, 112, 1, 1, 15, 2, 1, 1}, {1, 113, 4, 0, 15, 2, 1, 1}, {1, 113, 4, 0, 15, 2, 1, 0},
	{1, 114, 1, 2, 15, 2, 1, 1}, {1, 115, 1, 1, 15, 2, 1, 1}, {2, 116, 1, 1, 15, 2, 1, 1},
	{2, 117, 1, 2, 15, 2, 1, 1}, {7, 57, 1, 0, 15, 2, 1, 0}, {2, 118, 0, 2, 15, 2, 1, 1},
	{10, 119, 0, 3, 8, 2, 1, 1}, {2, 120, 0, 2, 15, 2, 1, 1}, {0, 121, 1, 0, 15, 2, 1, 0},
	{2, 122, 1, 1, 15, 2, 1, 1}, {2, 123, 1, 2, 0, 2, 1, 1}, {2, 124, 1, 1, 15, 2, 1, 1},
	{2, 125, 1, 2, 0, 2, 1, 1}, {2, 126, 1, 1, 15, 2, 1, 1}, {2, 127, 1, 2, 0, 2, 1, 1},
	{1, 128, 1, 1, 15, 2, 1, 1}, {1, 129, 1, 2, 0, 2, 1, 1}, {2, 130, 1, 1, 15, 2, 1, 1},
	{2, 131, 1, 2, 0, 2, 1, 1}, {4, 36, 0, 0, 8, 2, 1, 0}, {2, 132, 0, 2, 15, 2, 1, 1},
	{1, 133, 1, 1, 15, 2, 1, 1}, {4, 134, 0, 4, 0, 2, 1, 1}, {1, 135, 4, 1, 15, 2, 1, 1},
	{2, 136, 4, 1, 15, 2, 1, 1}, {2, 137, 4, 1, 15, 2, 1, 1}, {7, 53, 3, 0, 15, 2, 1, 0},
	{7, 138, 1, 1, 15, 2, 1, 1}, {2, 139, 0, 4, 15, 2, 1, 1}, {8, 36, 0, 0, 8, 2, 1, 1},
	{2, 140, 6, 2, 15, 2, 1, 1}, {0, 141, 3, 0, 15, 2, 1, 0}, {1, 142, 6, 2, 15, 2, 1, 1},
	{2, 143, 3, 1, 15, 2, 1, 1}, {2, 144, 0, 4, 15, 2, 1, 1}, {2, 145, 6, 0, 15, 2, 1, 0},
	{2, 124, 1, 2, 15, 2, 1, 1}, {2, 90, 1, 2, 15, 2, 1, 1}, {1, 146, 3, 1, 15, 2, 1, 1},
	{1, 147, 0, 2, 15, 2, 1, 1}, {1, 2, 1, 2, 15, 2, 1, 1}, {2, 148, 3, 1, 15, 2, 1, 1},
	{2, 149, 6, 2, 15, 2, 1, 1}, {8, 150, 6, 0, 15, 2, 1, 1}, {2, 151, 0, 1, 8, 2, 1, 1},
	{0, 152, 0, 0, 8, 2, 1, 0}, {2, 136, 4, 0, 15, 2, 1, 1}, {0, 153, 0, 0, 7, 2, 1, 0},
	{2, 120, 0, 0, 15, 2, 1, 0}, {7, 154, 0, 0, 8, 2, 1, 1}, {7, 71, 6, 1, 15, 2, 1, 1},
	{5, 155, 2, 4, 15, 2, 1, 1}, {8, 156, 1, 0, 15, 2, 1, 0}, {4, 36, 0, 0, 8, 2, 1, 1},
	{5, 36, 0, 1, 15, 2, 1, 1}, {5, 36, 0, 4, 15, 2, 1, 1}, {5, 36, 0, 4, 8, 2, 1, 1},
	{2, 157, 3, 1, 15, 2, 1, 1}, {1, 158, 4, 1, 15, 2, 1, 1}, {1, 17, 3, 0, 15, 2, 1, 1},
	{8, 159, 1, 0, 15, 2, 1, 0}, {8, 150, 6, 0, 15, 2, 1, 0}, {7, 160, 0, 0, 8, 2, 1, 0},
	{2, 161, 0, 1, 8, 2, 1, 1}, {1, 62, 3, 1, 15, 2, 1, 1}, {1, 113, 4, 1, 15, 2, 1, 1},
	{8, 162, 0, 0, 15, 2, 1, 0}, {2, 136, 4, 0, 15, 2, 1, 0}, {7, 163, 3, 0, 15, 2, 1, 1},
	{2, 164, 4, 1, 15, 2, 1, 1}, {6, 165, 8, 0, 15, 2, 1, 0}, {5, 166, 9, 2, 7, 2, 1, 1},
	{7, 154, 0, 0, 8, 2, 1, 0}, {8, 167, 0, 0, 15, 2, 1, 0}, {8, 168, 9, 0, 15, 2, 1, 0},
	{7, 44, 1, 0, 15, 2, 1, 1}, {7, 45, 2, 0, 15, 2, 1, 1}, {9, 46, 1, 0, 15, 2, 1, 1},
	{2, 34, 1, 4, 15, 2, 1, 1}, {2, 90, 1, 0, 15, 2, 1, 0}, {2, 12, 3, 0, 15, 2, 1, 1},
	{2, 10, 3, 0, 15, 2, 1, 1}, {2, 145, 6, 0, 15, 2, 1, 1}, {7, 138, 1, 0, 15, 2, 1, 0},
	{2, 120, 0, 0, 15, 2, 1, 1}, {8, 36, 0, 1, 8, 2, 1, 1}, {2, 83, 3, 0, 15, 2, 1, 0},
	{2, 55, 3, 0, 15, 2, 1, 1}, {1, 54, 3, 0, 15, 2, 1, 1}, {1, 54, 3, 0, 15, 2, 1, 0},
	{1, 96, 4, 0, 15, 2, 1, 1}, {0, 26, 0, 0, 7, 2, 1, 0}, {1, 98, 3, 0, 15, 2, 1, 1},
	{5, 22, 4, 3, 7, 2, 1, 1}, {5, 165, 3, 3, 7, 2, 1, 1}, {5, 166, 9, 2, 15, 2, 1, 1},
	{1, 17, 3, 0, 15, 2, 1, 0}, {7, 97, 6, 0, 15, 2, 1, 0}, {0, 152, 0, 0, 8, 2, 1, 1},
	{1, 62, 3, 0, 15, 2, 1, 1}, {7, 163, 3, 0, 15, 2, 1, 0}, {8, 156, 1, 0, 15, 2, 1, 1},
	{2, 42, 1, 0, 15, 2, 1, 1}, {2, 83, 3, 0, 15, 2, 1, 1}, {0, 141, 3, 0, 15, 2, 1, 1},
	{1, 96, 4, 1, 15, 2, 1, 1}, {2, 10, 3, 0, 15, 2, 1, 0}, {2, 90, 1, 0, 15, 2, 1, 1},
	{2, 122, 1, 4, 15, 2, 1, 1}, {1, 98, 3, 1, 15, 2, 1, 1}, {4, 22, 4, 0, 15, 2, 1, 0},
	{0, 0, 0, 0, 15, 2, 1, 0}, {0, 81, 2, 0, 15, 2, 1, 1}, {0, 121, 1, 0, 15, 2, 1, 1},
	{5, 169, 4, 1, 15, 2, 1, 1}, {5, 36, 0, 0, 15, 2, 1, 0}, {1, 170, 6, 1, 15, 2, 1, 1},
	{1, 171, 0, 2, 15, 2, 1, 1}, {1, 172, 1, 2, 0, 2, 1, 1}, {1, 173, 6, 2, 15, 2, 1, 1},
	{0, 174, 0, 0, 7, 2, 1, 1}, {1, 175, 4, 1, 15, 2, 1, 1}, {1, 176, 6, 2, 15, 2, 1, 1},
	{6, 177, 4, 0, 15, 2, 1, 0}, {2, 178, 4, 1, 15, 2, 1, 1}, {1, 147, 0, 2, 8, 2, 1, 1},
	{6, 179, 8, 0, 15, 2, 1, 1}, {5, 32, 0, 2, 15, 2, 1, 1}, {6, 22, 4, 0, 15, 2, 1, 1},
	{6, 165, 8, 0, 15, 2, 1, 1}, {2, 126, 1, 2, 15, 2, 1, 1}, {2, 25, 4, 2, 15, 2, 1, 1},
	{6, 177, 4, 0, 15, 2, 1, 1}, {2, 149, 6, 1, 15, 2, 1, 1}, {11, 180, 1, 3, 7, 2, 1, 1},
	{3, 180, 1, 3, 7, 1, 1, 1}, {6, 165, 3, 0, 15, 2, 1, 0}, {11, 181, 1, 3, 7, 2, 1, 1},
	{3, 181, 1, 3, 7, 1, 1, 1}, {0, 182, 0, 0, 15, 2, 1, 0}, {2, 183, 4, 1, 15, 2, 1, 1},
	{3, 184, 4, 0, 15, 2, 1, 1}, {1, 185, 4, 1, 15, 2, 1, 1}, {1, 186, 0, 2, 15, 2, 1, 1},
	{0, 187, 2, 0, 15, 2, 1, 0}, {1, 188, 1, 2, 15, 2, 1, 1}, {1, 189, 1, 1, 15, 2, 1, 1},
	{2, 190, 4, 2, 15, 2, 1, 1}, {2, 191, 1, 2, 15, 2, 1, 1}, {2, 192, 1, 1, 15, 2, 1, 1},
	{2, 193, 6, 2, 15, 2, 1, 1}, {2, 194, 1, 2, 15, 2, 1, 1}, {2, 195, 1, 1, 15, 2, 1, 1},
	{7, 196, 0, 0, 15, 2, 1, 0}, {2, 197, 1, 1, 15, 2, 1, 1}, {2, 198, 0, 1, 8, 2, 1, 1},
	{2, 199, 1, 2, 0, 2, 1, 1}, {1, 200, 1, 2, 15, 2, 1, 1}, {1, 201, 1, 1, 15, 2, 1, 1},
	{2, 202, 1, 1, 15, 2, 1, 1}, {2, 203, 1, 2, 15, 2, 1, 1}, {2, 14, 1, 0, 15, 2, 1, 1},
	{1, 204, 1, 2, 15, 2, 1, 1}, {1, 205, 1, 1, 15, 2, 1, 1}, {1, 206, 1, 2, 15, 2, 1, 1},
	{1, 207, 1, 1, 15, 2, 1, 1}, {1, 208, 1, 2, 15, 2, 1, 1}, {1, 209, 1, 1, 15, 2, 1, 1},
	{2, 210, 1, 2, 15, 2, 1, 1}, {2, 211, 1, 1, 15, 2, 1, 1}, {2, 212, 1, 2, 15, 2, 1, 1},
	{2, 213, 1, 1, 15, 2, 1, 1}, {1, 214, 1, 2, 15, 2, 1, 1}, {1, 215, 1, 1, 15, 2, 1, 1},
	{2, 216, 1, 2, 15, 2, 1, 1}, {2, 217, 1, 1, 15, 2, 1, 1}, {2, 218, 0, 1, 15, 2, 1, 1},
	{2, 219, 0, 2, 0, 2, 1, 1}, {1, 220, 3, 1, 15, 2, 1, 1}, {5, 221, 9, 2, 7, 2, 1, 1},
	{2, 222, 3, 1, 15, 2, 1, 1}, {1, 223, 1, 1, 15, 2, 1, 1}, {2, 224, 6, 2, 15, 2, 1, 1},
	{1, 225, 1, 1, 15, 2, 1, 1}, {3, 226, 6, 2, 15, 2, 1, 1}, {2, 227, 3, 1, 15, 2, 1, 1},
	{2, 228, 3, 1, 15, 2, 1, 1}, {1, 171, 0, 1, 8, 2, 1, 1}, {0, 229, 3, 0, 15, 2, 1, 0},
	{10, 230, 10, 3, 15, 2, 1, 1}, {7, 231, 2, 0, 15, 2, 1, 1}, {8, 232, 6, 0, 15, 2, 1, 0},
	{0, 233, 0, 0, 7, 2, 1, 0}, {0, 234, 0, 0, 15, 2, 1, 0}, {2, 235, 0, 2, 15, 2, 1, 1},
	{7, 236, 1, 1, 15, 2, 1, 1}, {1, 237, 0, 1, 8, 2, 1, 1}, {3, 238, 1, 0, 15, 2, 1, 0},
	{5, 150, 6, 0, 15, 2, 1, 1}, {3, 239, 2, 0, 15, 2, 1, 0}, {8, 240, 2, 0, 15, 2, 1, 0},
	{7, 160, 0, 0, 8, 2, 1, 1}, {2, 67, 4, 0, 15, 2, 1, 1}, {10, 241, 10, 3, 15, 2, 1, 1},
	{4, 22, 4, 0, 7, 2, 1, 0}, {0, 104, 0, 0, 15, 2, 1, 0}, {4, 36, 0, 0, 7, 2, 1, 0},
	{2, 102, 1, 2, 15, 2, 1, 1}, {2, 21, 1, 2, 15, 2, 1, 1}, {3, 88, 3, 0, 15, 2, 1, 0},
	{3, 184, 4, 0, 15, 2, 1, 0}, {7, 231, 2, 0, 15, 2, 1, 0}, {5, 59, 0, 0, 15, 2, 1, 1},
	{5, 232, 6, 0, 15, 2, 1, 1}, {8, 240, 2, 0, 15, 2, 1, 1}, {2, 151, 0, 2, 15, 2, 1, 1},
	{2, 14, 1, 0, 15, 2, 1, 0}, {7, 71, 6, 0, 15, 2, 1, 1}, {2, 161, 0, 0, 8, 2, 1, 1},
	{2, 80, 0, 1, 8, 2, 1, 1}, {2, 118, 0, 2, 8, 2, 1, 1}, {2, 120, 0, 1, 8, 2, 1, 1},
	{2, 145, 6, 2, 15, 2, 1, 1}, {2, 4, 0, 2, 8, 2, 1, 1}, {5, 168, 9, 0, 15, 2, 1, 1},
	{8, 232, 6, 0, 15, 2, 1, 1}, {8, 59, 0, 0, 8, 2, 1, 1}, {3, 239, 2, 0, 15, 2, 1, 1},
	{5, 36, 0, 0, 8, 2, 1, 1}, {2, 67, 4, 0, 15, 2, 1, 0}, {2, 21, 1, 0, 15, 2, 1, 0},
	{6, 36, 0, 0, 8, 2, 1, 0}, {5, 168, 9, 0, 15, 2, 1, 0}, {5, 36, 0, 0, 15, 2, 1, 1},
};
#endif

#ifdef ENABLE_VULKAN
// VS, PS, blend, depth, mask, topology, RT, DS, wide line, feedback
static constexpr Pipeline VULKAN_DRAWS[] = {
	{0, 0, 0, 0, 7, 2, 1, 0, 0, 0}, {0, 1, 0, 0, 7, 2, 1, 0, 0, 0}, {1, 3, 0, 2, 15, 2, 1, 1, 0, 0},
	{3, 13, 0, 2, 15, 2, 1, 1, 0, 0}, {0, 20, 0, 0, 7, 2, 1, 0, 0, 0}, {2, 5, 1, 1, 15, 2, 1, 1, 0, 0},
	{1, 2, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 4, 0, 2, 15, 2, 1, 1, 0, 0}, {1, 9, 1, 2, 0, 2, 1, 1, 0, 0},
	{5, 23, 4, 3, 7, 2, 1, 1, 0, 0}, {4, 22, 4, 0, 15, 2, 1, 1, 0, 0}, {1, 17, 3, 1, 15, 2, 1, 1, 0, 0},
	{1, 8, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 29, 1, 2, 0, 2, 1, 1, 0, 0}, {1, 19, 1, 1, 15, 2, 1, 1, 0, 1},
	{1, 7, 1, 2, 15, 2, 1, 1, 0, 0}, {0, 15, 3, 0, 15, 2, 1, 0, 0, 0}, {2, 10, 3, 1, 15, 2, 1, 1, 0, 0},
	{0, 6, 2, 0, 15, 2, 1, 0, 0, 0}, {1, 11, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 14, 1, 1, 15, 2, 1, 1, 0, 1},
	{0, 18, 1, 0, 15, 2, 1, 0, 0, 0}, {2, 25, 4, 1, 15, 2, 1, 1, 0, 0}, {2, 16, 4, 2, 15, 2, 1, 1, 0, 0},
	{1, 28, 1, 2, 0, 2, 1, 1, 0, 1}, {2, 12, 3, 1, 15, 2, 1, 1, 0, 0}, {2, 21, 1, 1, 15, 2, 1, 1, 0, 1},
	{0, 26, 0, 0, 15, 2, 1, 0, 0, 0}, {5, 24, 3, 3, 7, 2, 1, 1, 0, 0}, {2, 30, 1, 2, 0, 2, 1, 1, 0, 1},
	{2, 27, 1, 2, 0, 2, 1, 1, 0, 1}, {2, 14, 1, 1, 15, 2, 1, 1, 0, 0}, {6, 22, 4, 0, 15, 2, 1, 0, 0, 0},
	{7, 44, 1, 0, 15, 2, 1, 0, 0, 0}, {0, 38, 1, 0, 15, 2, 1, 0, 0, 0}, {0, 121, 1, 0, 15, 2, 1, 0, 0, 0},
	{2, 27, 1, 2, 0, 2, 1, 1, 0, 0}, {2, 33, 3, 1, 15, 2, 1, 1, 0, 0}, {5, 32, 0, 2, 7, 2, 1, 1, 0, 0},
	{1, 31, 3, 1, 15, 2, 1, 1, 0, 0}, {2, 49, 3, 1, 15, 2, 1, 1, 0, 0}, {2, 50, 3, 1, 15, 2, 1, 1, 0, 0},
	{2, 58, 5, 2, 15, 2, 1, 1, 0, 0}, {0, 65, 0, 0, 15, 2, 1, 0, 0, 0}, {2, 51, 3, 1, 15, 2, 1, 1, 0, 0},
	{0, 48, 3, 0, 15, 2, 1, 0, 0, 0}, {2, 66, 4, 1, 15, 2, 1, 1, 0, 0}, {7, 53, 3, 0, 15, 2, 1, 1, 0, 0},
	{5, 56, 0, 2, 7, 2, 1, 1, 0, 0}, {2, 52, 0, 2, 15, 2, 1, 1, 0, 0}, {1, 54, 3, 1, 15, 2, 1, 1, 0, 0},
	{7, 57, 1, 0, 15, 2, 1, 1, 0, 0}, {7, 64, 1, 0, 15, 2, 1, 1, 0, 0}, {2, 55, 3, 1, 15, 2, 1, 1, 0, 0},
	{0, 60, 1, 0, 15, 2, 1, 1, 0, 0}, {0, 61, 1, 0, 15, 2, 1, 1, 0, 0}, {8, 59, 0, 0, 8, 2, 1, 0, 0, 0},
	{2, 67, 4, 1, 15, 2, 1, 1, 0, 0}, {0, 63, 3, 0, 15, 2, 1, 1, 0, 0}, {2, 109, 1, 1, 15, 2, 1, 1, 0, 0},
	{2, 21, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 110, 1, 2, 0, 2, 1, 1, 0, 0}, {2, 39, 1, 2, 15, 2, 1, 1, 0, 0},
	{0, 38, 1, 0, 15, 2, 1, 1, 0, 0}, {2, 34, 1, 1, 15, 2, 1, 1, 0, 0}, {7, 35, 1, 0, 15, 2, 1, 1, 0, 0},
	{2, 37, 1, 2, 15, 2, 1, 1, 0, 0}, {2, 43, 1, 2, 0, 2, 1, 1, 0, 0}, {7, 45, 2, 0, 15, 2, 1, 1, 0, 0},
	{8, 36, 0, 0, 8, 2, 1, 0, 0, 0}, {9, 46, 1, 0, 15, 2, 1, 1, 0, 0}, {2, 40, 1, 1, 15, 2, 1, 1, 0, 0},
	{7, 44, 1, 0, 15, 2, 1, 1, 0, 0}, {2, 42, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 41, 1, 1, 15, 2, 1, 1, 0, 0},
	{2, 47, 1, 2, 0, 2, 1, 1, 0, 0}, {0, 69, 0, 0, 15, 2, 1, 0, 0, 0}, {1, 68, 1, 2, 15, 2, 1, 1, 0, 0},
	{1, 70, 1, 1, 15, 2, 1, 1, 0, 0}, {7, 71, 6, 0, 15, 2, 1, 0, 0, 0}, {0, 61, 1, 0, 15, 2, 1, 0, 0, 0},
	{7, 64, 1, 0, 15, 2, 1, 0, 0, 0}, {0, 60, 1, 0, 15, 2, 1, 0, 0, 0}, {0, 63, 3, 0, 15, 2, 1, 0, 0, 0},
	{2, 73, 1, 1, 15, 2, 1, 1, 0, 1}, {2, 74, 1, 1, 15, 2, 1, 1, 0, 1}, {2, 76, 1, 2, 15, 2, 1, 1, 0, 1},
	{2, 75, 1, 1, 15, 2, 1, 1, 0, 1}, {1, 72, 1, 1, 15, 2, 1, 1, 0, 1}, {2, 77, 1, 2, 0, 2, 1, 1, 0, 1},
	{2, 78, 1, 2, 0, 2, 1, 1, 0, 1}, {1, 79, 1, 2, 0, 2, 1, 1, 0, 1}, {2, 76, 1, 2, 15, 2, 1, 1, 0, 0},
	{2, 75, 1, 1, 15, 2, 1, 1, 0, 0}, {3, 88, 3, 0, 15, 2, 1, 1, 0, 0}, {2, 87, 3, 1, 15, 2, 1, 1, 0, 0},
	{0, 89, 6, 0, 15, 2, 1, 0, 0, 0}, {2, 80, 0, 2, 15, 2, 1, 1, 0, 0}, {0, 81, 2, 0, 15, 2, 1, 1, 0, 0},
	{2, 83, 3, 1, 15, 2, 1, 1, 0, 0}, {1, 82, 1, 1, 15, 2, 1, 1, 0, 0}, {1, 86, 1, 2, 0, 2, 1, 1, 0, 0},
	{2, 85, 0, 2, 15, 2, 1, 1, 0, 0}, {2, 84, 0, 2, 15, 2, 1, 1, 0, 0}, {10, 99, 7, 3, 15, 2, 1, 1, 0, 0},
	{2, 91, 1, 2, 15, 2, 1, 1, 0, 0}, {2, 90, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 95, 1, 2, 0, 2, 1, 1, 0, 0},
	{2, 94, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 92, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 93, 1, 2, 15, 2, 1, 1, 0, 0},
	{2, 118, 0, 2, 15, 2, 1, 1, 0, 0}, {2, 107, 6, 2, 15, 2, 1, 1, 0, 0}, {2, 21, 1, 0, 15, 2, 1, 1, 0, 0},
	{2, 100, 1, 2, 15, 2, 1, 1, 0, 0}, {2, 102, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 101, 1, 1, 15, 2, 1, 1, 0, 0},
	{2, 103, 1, 2, 0, 2, 1, 1, 0, 0}, {0, 108, 0, 0, 7, 2, 1, 0, 0, 0}, {2, 109, 1, 1, 15, 2, 1, 1, 0, 1},
	{0, 65, 0, 0, 7, 2, 1, 0, 0, 0}, {2, 110, 1, 2, 0, 2, 1, 1, 0, 1}, {0, 104, 0, 0, 15, 2, 1, 1, 0, 1},
	{2, 105, 6, 2, 15, 2, 1, 1, 0, 0}, {0, 106, 2, 0, 15, 2, 1, 0, 0, 0}, {4, 36, 0, 0, 7, 2, 1, 1, 0, 1},
	{4, 22, 4, 0, 7, 2, 1, 1, 0, 0}, {5, 23, 4, 3, 7, 2, 1, 1, 0, 1}, {4, 22, 4, 0, 7, 2, 1, 1, 0, 1},
	{5, 24, 3, 3, 7, 2, 1, 1, 0, 1}, {1, 113, 4, 0, 15, 2, 1, 1, 0, 0}, {7, 97, 6, 1, 15, 2, 1, 1, 0, 0},
	{1, 96, 4, 0, 15, 2, 1, 1, 0, 0}, {1, 98, 3, 0, 15, 2, 1, 1, 0, 0}, {2, 42, 1, 0, 15, 2, 1, 0, 0, 0},
	{2, 12, 3, 0, 15, 2, 1, 1, 0, 0}, {1, 147, 0, 2, 15, 2, 1, 1, 0, 0}, {1, 2, 1, 2, 15, 2, 1, 1, 0, 0},
	{10, 119, 0, 3, 8, 2, 1, 1, 0, 0}, {2, 123, 1, 2, 0, 2, 1, 1, 0, 0}, {2, 122, 1, 1, 15, 2, 1, 1, 0, 0},
	{1, 114, 1, 2, 15, 2, 1, 1, 0, 0}, {1, 115, 1, 1, 15, 2, 1, 1, 0, 0}, {1, 128, 1, 1, 15, 2, 1, 1, 0, 0},
	{1, 129, 1, 2, 0, 2, 1, 1, 0, 0}, {1, 111, 1, 2, 15, 2, 1, 1, 0, 0}, {1, 112, 1, 1, 15, 2, 1, 1, 0, 0},
	{4, 36, 0, 0, 8, 2, 1, 0, 0, 0}, {0, 121, 1, 0, 15, 2, 1, 1, 0, 0}, {2, 30, 1, 2, 0, 2, 1, 1, 0, 0},
	{2, 131, 1, 2, 0, 2, 1, 1, 0, 0}, {2, 130, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 137, 4, 1, 15, 2, 1, 1, 0, 0},
	{2, 132, 0, 2, 15, 2, 1, 1, 0, 0}, {2, 127, 1, 2, 0, 2, 1, 1, 0, 0}, {2, 126, 1, 1, 15, 2, 1, 1, 0, 0},
	{2, 124, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 125, 1, 2, 0, 2, 1, 1, 0, 0}, {7, 57, 1, 0, 15, 2, 1, 0, 0, 0},
	{1, 135, 4, 1, 15, 2, 1, 1, 0, 0}, {2, 136, 4, 1, 15, 2, 1, 1, 0, 0}, {2, 120, 0, 2, 15, 2, 1, 1, 0, 0},
	{1, 133, 1, 1, 15, 2, 1, 1, 0, 0}, {4, 134, 0, 4, 0, 2, 1, 1, 0, 0}, {2, 117, 1, 2, 15, 2, 1, 1, 0, 1},
	{2, 116, 1, 1, 15, 2, 1, 1, 0, 1}, {2, 117, 1, 2, 15, 2, 1, 1, 0, 0}, {2, 116, 1, 1, 15, 2, 1, 1, 0, 0},
	{2, 145, 6, 0, 15, 2, 1, 0, 0, 0}, {2, 124, 1, 2, 15, 2, 1, 1, 0, 0}, {2, 90, 1, 2, 15, 2, 1, 1, 0, 0},
	{2, 120, 0, 0, 15, 2, 1, 0, 0, 0}, {7, 163, 3, 0, 15, 2, 1, 1, 0, 0}, {7, 138, 1, 1, 15, 2, 1, 1, 0, 0},
	{7, 53, 3, 0, 15, 2, 1, 0, 0, 0}, {2, 136, 4, 0, 15, 2, 1, 1, 0, 0}, {1, 142, 6, 2, 15, 2, 1, 1, 0, 0},
	{8, 150, 6, 0, 15, 2, 1, 1, 0, 0}, {2, 148, 3, 1, 15, 2, 1, 1, 0, 0}, {2, 12, 3, 0, 15, 2, 1, 0, 0, 0},
	{2, 149, 6, 2, 15, 2, 1, 1, 0, 0}, {2, 144, 0, 4, 15, 2, 1, 1, 0, 1}, {4, 134, 0, 4, 0, 2, 0, 1, 0, 0},
	{0, 153, 0, 0, 7, 2, 1, 0, 0, 0}, {7, 160, 0, 0, 8, 2, 1, 1, 0, 0}, {2, 143, 3, 1, 15, 2, 1, 1, 0, 0},
	{2, 161, 0, 1, 8, 2, 1, 1, 0, 0}, {2, 151, 0, 1, 8, 2, 1, 1, 0, 0}, {2, 139, 0, 4, 15, 2, 1, 1, 0, 1},
	{8, 36, 0, 0, 8, 2, 1, 1, 0, 0}, {0, 152, 0, 0, 8, 2, 1, 1, 0, 0}, {2, 140, 6, 2, 15, 2, 1, 1, 0, 0},
	{1, 146, 3, 1, 15, 2, 1, 1, 0, 0}, {0, 141, 3, 0, 15, 2, 1, 0, 0, 0}, {7, 154, 0, 0, 8, 2, 1, 1, 0, 0},
	{8, 162, 0, 0, 15, 2, 1, 0, 0, 1}, {1, 17, 3, 0, 15, 2, 1, 1, 0, 0}, {8, 156, 1, 0, 15, 2, 1, 0, 0, 0},
	{2, 164, 4, 1, 15, 2, 1, 1, 0, 0}, {8, 150, 6, 0, 15, 2, 1, 0, 0, 0}, {1, 158, 4, 1, 15, 2, 1, 1, 0, 0},
	{6, 165, 8, 0, 15, 2, 1, 0, 0, 0}, {1, 62, 3, 1, 15, 2, 1, 1, 0, 0}, {5, 155, 2, 4, 15, 2, 1, 1, 0, 0},
	{5, 36, 0, 1, 15, 2, 1, 1, 0, 0}, {5, 36, 0, 4, 8, 2, 1, 1, 0, 0}, {5, 36, 0, 4, 15, 2, 1, 1, 0, 0},
	{4, 36, 0, 0, 8, 2, 1, 1, 0, 0}, {5, 166, 9, 2, 7, 2, 1, 1, 0, 0}, {1, 113, 4, 1, 15, 2, 1, 1, 0, 0},
	{7, 71, 6, 1, 15, 2, 1, 1, 0, 0}, {2, 157, 3, 1, 15, 2, 1, 1, 0, 0}, {8, 159, 1, 0, 15, 2, 1, 0, 0, 0},
	{8, 168, 9, 0, 15, 2, 1, 0, 0, 0}, {8, 167, 0, 0, 15, 2, 1, 0, 0, 0}, {2, 34, 1, 4, 15, 2, 1, 1, 0, 0},
	{2, 122, 1, 4, 15, 2, 1, 1, 0, 0}, {5, 165, 3, 3, 7, 2, 1, 1, 0, 0}, {5, 22, 4, 3, 7, 2, 1, 1, 0, 0},
	{7, 163, 3, 0, 15, 2, 1, 0, 0, 0}, {7, 97, 6, 0, 15, 2, 1, 0, 0, 0}, {4, 22, 4, 0, 15, 2, 1, 0, 0, 0},
	{2, 10, 3, 0, 15, 2, 1, 1, 0, 0}, {2, 120, 0, 0, 15, 2, 1, 1, 0, 0}, {2, 136, 4, 0, 15, 2, 1, 0, 0, 0},
	{0, 0, 0, 0, 15, 2, 1, 0, 0, 0}, {7, 35, 1, 0, 15, 2, 1, 0, 0, 0}, {2, 42, 1, 0, 15, 2, 1, 1, 0, 0},
	{2, 83, 3, 0, 15, 2, 1, 0, 0, 0}, {2, 83, 3, 0, 15, 2, 1, 1, 0, 0}, {7, 138, 1, 0, 15, 2, 1, 0, 0, 0},
	{2, 90, 1, 0, 15, 2, 1, 1, 0, 0}, {1, 62, 3, 0, 15, 2, 1, 1, 0, 0}, {1, 17, 3, 0, 15, 2, 1, 0, 0, 0},
	{0, 141, 3, 0, 15, 2, 1, 1, 0, 0}, {1, 96, 4, 0, 15, 2, 1, 0, 0, 0}, {7, 154, 0, 0, 8, 2, 1, 0, 0, 0},
	{8, 36, 0, 1, 8, 2, 1, 1, 0, 0}, {8, 156, 1, 0, 15, 2, 1, 1, 0, 0}, {1, 96, 4, 1, 15, 2, 1, 1, 0, 0},
	{2, 10, 3, 0, 15, 2, 1, 0, 0, 0}, {1, 98, 3, 0, 15, 2, 1, 0, 0, 0}, {2, 73, 1, 1, 15, 2, 1, 1, 0, 0},
	{2, 145, 6, 0, 15, 2, 1, 1, 0, 0}, {5, 166, 9, 2, 15, 2, 1, 1, 0, 0}, {2, 74, 1, 1, 15, 2, 1, 1, 0, 0},
	{2, 55, 3, 0, 15, 2, 1, 1, 0, 0}, {1, 54, 3, 0, 15, 2, 1, 1, 0, 0}, {2, 77, 1, 2, 0, 2, 1, 1, 0, 0},
	{2, 78, 1, 2, 0, 2, 1, 1, 0, 0}, {1, 98, 3, 1, 15, 2, 1, 1, 0, 0}, {0, 26, 0, 0, 7, 2, 1, 0, 0, 0},
	{2, 90, 1, 0, 15, 2, 1, 0, 0, 0}, {3, 180, 1, 3, 7, 1, 1, 1, 1, 0}, {6, 165, 3, 0, 15, 2, 1, 0, 0, 0},
	{3, 181, 1, 3, 7, 1, 1, 1, 1, 0}, {2, 55, 3, 0, 15, 2, 1, 0, 0, 0}, {1, 62, 3, 0, 15, 2, 1, 0, 0, 0},
	{0, 182, 0, 0, 15, 2, 1, 0, 0, 0}, {2, 183, 4, 1, 15, 2, 1, 1, 0, 0}, {1, 185, 4, 1, 15, 2, 1, 1, 0, 0},
	{3, 184, 4, 0, 15, 2, 1, 1, 0, 0}, {5, 169, 4, 1, 15, 2, 1, 1, 0, 0}, {1, 186, 0, 2, 15, 2, 1, 1, 0, 0},
	{0, 187, 2, 0, 15, 2, 1, 0, 0, 0}, {1, 189, 1, 1, 15, 2, 1, 1, 0, 0}, {1, 188, 1, 2, 15, 2, 1, 1, 0, 0},
	{1, 170, 6, 1, 15, 2, 1, 1, 0, 0}, {2, 190, 4, 2, 15, 2, 1, 1, 0, 0}, {2, 191, 1, 2, 15, 2, 1, 1, 0, 0},
	{2, 192, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 193, 6, 2, 15, 2, 1, 1, 0, 0}, {2, 194, 1, 2, 15, 2, 1, 1, 0, 0},
	{2, 195, 1, 1, 15, 2, 1, 1, 0, 0}, {7, 196, 0, 0, 15, 2, 1, 0, 0, 0}, {5, 36, 0, 0, 15, 2, 1, 0, 0, 0},
	{2, 197, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 198, 0, 1, 8, 2, 1, 1, 0, 0}, {2, 199, 1, 2, 0, 2, 1, 1, 0, 0},
	{1, 175, 4, 1, 15, 2, 1, 1, 0, 0}, {1, 171, 0, 2, 15, 2, 1, 1, 0, 0}, {1, 214, 1, 2, 15, 2, 1, 1, 0, 0},
	{1, 215, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 212, 1, 2, 15, 2, 1, 1, 0, 0}, {2, 213, 1, 1, 15, 2, 1, 1, 0, 0},
	{2, 14, 1, 0, 15, 2, 1, 1, 0, 0}, {1, 200, 1, 2, 15, 2, 1, 1, 0, 0}, {1, 201, 1, 1, 15, 2, 1, 1, 0, 0},
	{1, 204, 1, 2, 15, 2, 1, 1, 0, 0}, {1, 205, 1, 1, 15, 2, 1, 1, 0, 0}, {1, 206, 1, 2, 15, 2, 1, 1, 0, 0},
	{1, 207, 1, 1, 15, 2, 1, 1, 0, 0}, {1, 208, 1, 2, 15, 2, 1, 1, 0, 0}, {1, 209, 1, 1, 15, 2, 1, 1, 0, 0},
	{2, 218, 0, 1, 15, 2, 1, 1, 0, 1}, {2, 219, 0, 2, 0, 2, 1, 1, 0, 1}, {1, 62, 3, 1, 15, 2, 1, 1, 0, 1},
	{1, 113, 4, 0, 15, 2, 1, 1, 0, 1}, {2, 55, 3, 1, 15, 2, 1, 1, 0, 1}, {1, 62, 3, 0, 15, 2, 1, 1, 0, 1},
	{2, 100, 1, 2, 15, 2, 1, 1, 0, 1}, {8, 59, 0, 0, 8, 2, 1, 1, 0, 1}, {2, 67, 4, 1, 15, 2, 1, 1, 0, 1},
	{2, 103, 1, 2, 0, 2, 1, 1, 0, 1}, {2, 101, 1, 1, 15, 2, 1, 1, 0, 1}, {2, 102, 1, 1, 15, 2, 1, 1, 0, 1},
	{2, 55, 3, 0, 15, 2, 1, 1, 0, 1}, {2, 202, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 203, 1, 2, 15, 2, 1, 1, 0, 0},
	{2, 210, 1, 2, 15, 2, 1, 1, 0, 0}, {2, 211, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 216, 1, 2, 15, 2, 1, 1, 0, 0},
	{2, 217, 1, 1, 15, 2, 1, 1, 0, 0}, {1, 172, 1, 2, 0, 2, 1, 1, 0, 0}, {1, 220, 3, 1, 15, 2, 1, 1, 0, 0},
	{5, 221, 9, 2, 7, 2, 1, 1, 0, 0}, {1, 173, 6, 2, 15, 2, 1, 1, 0, 0}, {0, 174, 0, 0, 7, 2, 1, 1, 0, 1},
	{2, 90, 1, 0, 15, 2, 1, 1, 0, 1}, {7, 35, 1, 0, 15, 2, 1, 1, 0, 1}, {7, 44, 1, 0, 15, 2, 1, 1, 0, 1},
	{1, 17, 3, 1, 15, 2, 1, 1, 0, 1}, {2, 12, 3, 0, 15, 2, 1, 1, 0, 1}, {0, 38, 1, 0, 15, 2, 1, 1, 0, 1},
	{0, 121, 1, 0, 15, 2, 1, 1, 0, 1}, {0, 141, 3, 0, 15, 2, 1, 1, 0, 1}, {2, 12, 3, 1, 15, 2, 1, 1, 0, 1},
	{2, 227, 3, 1, 15, 2, 1, 1, 0, 0}, {1, 171, 0, 1, 8, 2, 1, 1, 0, 0}, {2, 222, 3, 1, 15, 2, 1, 1, 0, 0},
	{10, 230, 10, 3, 15, 2, 1, 1, 0, 0}, {2, 178, 4, 1, 15, 2, 1, 1, 0, 0}, {2, 67, 4, 0, 15, 2, 1, 1, 0, 0},
	{1, 176, 6, 2, 15, 2, 1, 1, 0, 0}, {0, 229, 3, 0, 15, 2, 1, 0, 0, 0}, {0, 233, 0, 0, 7, 2, 1, 0, 0, 0},
	{1, 225, 1, 1, 15, 2, 1, 1, 0, 0}, {0, 234, 0, 0, 15, 2, 1, 0, 0, 1}, {0, 61, 1, 0, 15, 2, 1, 0, 0, 1},
	{7, 64, 1, 0, 15, 2, 1, 0, 0, 1}, {8, 232, 6, 0, 15, 2, 1, 0, 0, 0}, {2, 228, 3, 1, 15, 2, 1, 1, 0, 0},
	{1, 223, 1, 1, 15, 2, 1, 1, 0, 0}, {1, 237, 0, 1, 8, 2, 1, 1, 0, 0}, {5, 150, 6, 0, 15, 2, 1, 1, 0, 0},
	{2, 224, 6, 2, 15, 2, 1, 1, 0, 0}, {7, 231, 2, 0, 15, 2, 1, 1, 0, 0}, {6, 177, 4, 0, 15, 2, 1, 0, 0, 0},
	{7, 236, 1, 1, 15, 2, 1, 1, 0, 0}, {2, 235, 0, 2, 15, 2, 1, 1, 0, 0}, {1, 147, 0, 2, 8, 2, 1, 1, 0, 0},
	{8, 240, 2, 0, 15, 2, 1, 0, 0, 0}, {3, 226, 6, 2, 15, 2, 1, 1, 0, 0}, {10, 241, 10, 3, 15, 2, 1, 1, 0, 0},
	{8, 232, 6, 0, 15, 2, 1, 1, 0, 0}, {3, 239, 2, 0, 15, 2, 1, 0, 0, 0}, {3, 238, 1, 0, 15, 2, 1, 0, 0, 0},
	{6, 179, 8, 0, 15, 2, 1, 1, 0, 0}, {2, 102, 1, 2, 15, 2, 1, 1, 0, 0}, {2, 21, 1, 2, 15, 2, 1, 1, 0, 0},
	{5, 59, 0, 0, 15, 2, 1, 1, 0, 0}, {5, 232, 6, 0, 15, 2, 1, 1, 0, 0}, {2, 151, 0, 2, 15, 2, 1, 1, 0, 0},
	{2, 145, 6, 2, 15, 2, 1, 1, 0, 0}, {2, 120, 0, 1, 8, 2, 1, 1, 0, 0}, {5, 32, 0, 2, 15, 2, 1, 1, 0, 0},
	{2, 126, 1, 2, 15, 2, 1, 1, 0, 0}, {2, 149, 6, 1, 15, 2, 1, 1, 0, 0}, {2, 25, 4, 2, 15, 2, 1, 1, 0, 0},
	{2, 80, 0, 1, 8, 2, 1, 1, 0, 0}, {2, 118, 0, 2, 8, 2, 1, 1, 0, 0}, {2, 4, 0, 2, 8, 2, 1, 1, 0, 0},
	{4, 22, 4, 0, 7, 2, 1, 0, 0, 0}, {0, 104, 0, 0, 15, 2, 1, 0, 0, 1}, {4, 36, 0, 0, 7, 2, 1, 0, 0, 1},
	{6, 22, 4, 0, 15, 2, 1, 1, 0, 0}, {7, 163, 3, 0, 15, 2, 1, 1, 0, 1}, {2, 34, 1, 1, 15, 2, 1, 1, 0, 1},
	{6, 165, 8, 0, 15, 2, 1, 1, 0, 0}, {2, 43, 1, 2, 0, 2, 1, 1, 0, 1}, {2, 161, 0, 0, 8, 2, 1, 1, 0, 0},
	{7, 45, 2, 0, 15, 2, 1, 0, 0, 0}, {2, 122, 1, 1, 15, 2, 1, 1, 0, 1}, {5, 168, 9, 0, 15, 2, 1, 0, 0, 0},
	{8, 240, 2, 0, 15, 2, 1, 1, 0, 0}, {3, 88, 3, 0, 15, 2, 1, 0, 0, 0}, {2, 14, 1, 0, 15, 2, 1, 0, 0, 0},
	{1, 96, 4, 0, 15, 2, 1, 1, 0, 1}, {2, 90, 1, 1, 15, 2, 1, 1, 0, 1}, {7, 71, 6, 0, 15, 2, 1, 1, 0, 0},
	{2, 123, 1, 2, 0, 2, 1, 1, 0, 1}, {2, 95, 1, 2, 0, 2, 1, 1, 0, 1}, {2, 91, 1, 2, 15, 2, 1, 1, 0, 1},
	{3, 184, 4, 0, 15, 2, 1, 0, 0, 0}, {1, 98, 3, 0, 15, 2, 1, 1, 0, 1}, {2, 92, 1, 1, 15, 2, 1, 1, 0, 1},
	{7, 154, 0, 0, 8, 2, 1, 1, 0, 1}, {2, 83, 3, 1, 15, 2, 1, 1, 0, 1}, {6, 36, 0, 0, 8, 2, 1, 0, 0, 0},
	{5, 36, 0, 0, 15, 2, 1, 1, 0, 0}, {1, 54, 3, 0, 15, 2, 1, 0, 0, 0}, {6, 177, 4, 0, 15, 2, 1, 1, 0, 0},
	{3, 239, 2, 0, 15, 2, 1, 1, 0, 0}, {5, 36, 0, 0, 8, 2, 1, 1, 0, 0}, {5, 168, 9, 0, 15, 2, 1, 1, 0, 0},
	{2, 124, 1, 1, 15, 2, 1, 1, 0, 1}, {2, 93, 1, 2, 15, 2, 1, 1, 0, 1}, {0, 60, 1, 0, 15, 2, 1, 0, 0, 1},
	{7, 231, 2, 0, 15, 2, 1, 0, 0, 1}, {1, 98, 3, 1, 15, 2, 1, 1, 0, 1}, {7, 57, 1, 0, 15, 2, 1, 0, 0, 1},
	{7, 231, 2, 0, 15, 2, 1, 0, 0, 0}, {2, 10, 3, 1, 15, 2, 1, 1, 0, 1}, {8, 150, 6, 0, 15, 2, 1, 1, 0, 1},
	{2, 125, 1, 2, 0, 2, 1, 1, 0, 1}, {2, 94, 1, 1, 15, 2, 1, 1, 0, 1}, {5, 165, 3, 3, 7, 2, 1, 1, 0, 1},
	{8, 59, 0, 0, 8, 2, 1, 1, 0, 0}, {5, 22, 4, 3, 7, 2, 1, 1, 0, 1},
};
#endif

#ifdef _WIN32
// VS, PS
static constexpr Program D3D11_DRAWS[] = {
	{0, NONE}, {NONE, 0}, {NONE, 36}, {7, NONE}, {NONE, 1}, {5, NONE},
	{NONE, 7}, {NONE, 2}, {NONE, 8}, {NONE, 3}, {NONE, 5}, {NONE, 11},
	{NONE, 6}, {NONE, 19}, {NONE, 4}, {NONE, 18}, {6, NONE}, {NONE, 21},
	{NONE, 12}, {NONE, 16}, {NONE, 25}, {NONE, 14}, {NONE, 15}, {NONE, 23},
	{NONE, 10}, {NONE, 17}, {NONE, 29}, {NONE, 26}, {NONE, 24}, {NONE, 13},
	{NONE, 20}, {NONE, 9}, {NONE, 30}, {NONE, 22}, {NONE, 27}, {NONE, 28},
	{3, NONE}, {NONE, 33}, {NONE, 31}, {NONE, 165}, {NONE, 32}, {NONE, 41},
	{NONE, 39}, {NONE, 40}, {NONE, 37}, {NONE, 34}, {NONE, 46}, {NONE, 35},
	{NONE, 44}, {NONE, 38}, {NONE, 42}, {8, NONE}, {NONE, 43}, {NONE, 45},
	{NONE, 47}, {2, NONE}, {9, NONE}, {NONE, 49}, {NONE, 58}, {NONE, 52},
	{NONE, 62}, {NONE, 67}, {NONE, 50}, {NONE, 66}, {NONE, 64}, {NONE, 55},
	{NONE, 57}, {NONE, 60}, {NONE, 61}, {NONE, 48}, {NONE, 51}, {NONE, 53},
	{NONE, 54}, {NONE, 63}, {NONE, 56}, {NONE, 59}, {NONE, 68}, {NONE, 70},
	{NONE, 71}, {NONE, 69}, {NONE, 73}, {NONE, 75}, {NONE, 72}, {NONE, 76},
	{NONE, 74}, {NONE, 79}, {NONE, 77}, {NONE, 78}, {NONE, 94}, {NONE, 90},
	{NONE, 91}, {NONE, 92}, {NONE, 93}, {NONE, 95}, {NONE, 82}, {NONE, 80},
	{NONE, 85}, {NONE, 83}, {NONE, 81}, {NONE, 86}, {NONE, 84}, {1, NONE},
	{NONE, 89}, {NONE, 87}, {NONE, 88}, {10, NONE}, {NONE, 99}, {NONE, 100},
	{NONE, 102}, {NONE, 101}, {NONE, 103}, {NONE, 107}, {NONE, 113}, {NONE, 109},
	{NONE, 108}, {NONE, 65}, {NONE, 110}, {NONE, 105}, {NONE, 104}, {NONE, 106},
	{NONE, 97}, {NONE, 98}, {NONE, 96}, {NONE, 114}, {NONE, 115}, {NONE, 118},
	{NONE, 111}, {NONE, 112}, {NONE, 130}, {NONE, 131}, {NONE, 124}, {NONE, 125},
	{NONE, 132}, {NONE, 171}, {NONE, 119}, {NONE, 122}, {NONE, 123}, {NONE, 117},
	{NONE, 116}, {NONE, 126}, {NONE, 127}, {NONE, 133}, {NONE, 121}, {NONE, 120},
	{NONE, 136}, {NONE, 135}, {4, NONE}, {NONE, 134}, {NONE, 128}, {NONE, 129},
	{NONE, 137}, {NONE, 242}, {NONE, 243}, {NONE, 142}, {NONE, 141}, {NONE, 144},
	{NONE, 145}, {NONE, 146}, {NONE, 143}, {NONE, 139}, {NONE, 149}, {NONE, 160},
	{NONE, 148}, {NONE, 164}, {NONE, 151}, {NONE, 157}, {NONE, 140}, {NONE, 156},
	{NONE, 159}, {NONE, 138}, {NONE, 158}, {NONE, 166}, {NONE, 161}, {NONE, 150},
	{NONE, 163}, {NONE, 155}, {NONE, 154}, {NONE, 147}, {NONE, 152}, {NONE, 167},
	{NONE, 153}, {NONE, 168}, {11, NONE}, {NONE, 180}, {NONE, 181}, {NONE, 182},
	{NONE, 183}, {NONE, 185}, {NONE, 184}, {NONE, 189}, {NONE, 188}, {NONE, 187},
	{NONE, 186}, {NONE, 169}, {NONE, 190}, {NONE, 194}, {NONE, 193}, {NONE, 195},
	{NONE, 191}, {NONE, 192}, {NONE, 197}, {NONE, 198}, {NONE, 199}, {NONE, 200},
	{NONE, 201}, {NONE, 204}, {NONE, 205}, {NONE, 170}, {NONE, 203}, {NONE, 202},
	{NONE, 206}, {NONE, 207}, {NONE, 214}, {NONE, 215}, {NONE, 208}, {NONE, 209},
	{NONE, 211}, {NONE, 210}, {NONE, 212}, {NONE, 213}, {NONE, 218}, {NONE, 219},
	{NONE, 196}, {NONE, 220}, {NONE, 221}, {NONE, 216}, {NONE, 217}, {NONE, 172},
	{NONE, 173}, {NONE, 224}, {NONE, 174}, {NONE, 175}, {NONE, 237}, {NONE, 176},
	{NONE, 223}, {NONE, 177}, {NONE, 241}, {NONE, 226}, {NONE, 225}, {NONE, 233},
	{NONE, 227}, {NONE, 222}, {NONE, 236}, {NONE, 178}, {NONE, 234}, {NONE, 232},
	{NONE, 179}, {NONE, 228}, {NONE, 229}, {NONE, 231}, {NONE, 240}, {NONE, 230},
	{NONE, 238}, {NONE, 235}, {NONE, 239},
};
#endif

#ifdef ENABLE_OPENGL
// VS, PS
static constexpr Program OPENGL_DRAWS[] = {
	{5, 36}, {0, 0}, {0, 1}, {0, 6}, {4, 22}, {3, 13},
	{5, 24}, {5, 23}, {0, 18}, {0, 26}, {2, 4}, {2, 5},
	{6, 22}, {0, 20}, {1, 8}, {2, 10}, {1, 2}, {2, 29},
	{1, 17}, {0, 15}, {2, 27}, {1, 3}, {1, 9}, {2, 14},
	{1, 28}, {2, 12}, {2, 30}, {2, 21}, {1, 11}, {2, 25},
	{1, 7}, {2, 16}, {1, 19}, {0, 48}, {1, 62}, {2, 58},
	{2, 67}, {0, 61}, {2, 50}, {2, 49}, {2, 52}, {0, 60},
	{5, 56}, {7, 53}, {2, 66}, {2, 51}, {0, 63}, {7, 64},
	{2, 55}, {1, 54}, {8, 59}, {7, 57}, {6, 165}, {2, 33},
	{5, 32}, {1, 31}, {2, 118}, {0, 89}, {10, 99}, {2, 87},
	{2, 43}, {2, 42}, {2, 37}, {8, 36}, {2, 41}, {2, 34},
	{2, 39}, {2, 40}, {0, 38}, {7, 35}, {2, 47}, {9, 46},
	{7, 45}, {7, 44}, {1, 133}, {7, 71}, {0, 69}, {1, 68},
	{1, 70}, {2, 73}, {2, 76}, {2, 74}, {2, 75}, {2, 77},
	{1, 72}, {2, 78}, {1, 79}, {0, 104}, {0, 106}, {4, 36},
	{2, 105}, {2, 80}, {2, 85}, {0, 81}, {1, 82}, {1, 86},
	{2, 84}, {2, 83}, {1, 114}, {1, 115}, {5, 155}, {2, 90},
	{2, 93}, {2, 95}, {2, 94}, {2, 92}, {2, 91}, {0, 108},
	{2, 109}, {0, 65}, {2, 110}, {3, 88}, {1, 113}, {2, 107},
	{2, 100}, {2, 102}, {0, 121}, {2, 103}, {2, 101}, {1, 128},
	{1, 129}, {2, 126}, {2, 127}, {7, 97}, {1, 96}, {1, 98},
	{1, 111}, {1, 112}, {2, 136}, {1, 135}, {7, 138}, {5, 22},
	{5, 165}, {2, 124}, {2, 125}, {2, 117}, {2, 116}, {2, 132},
	{8, 150}, {2, 145}, {1, 146}, {2, 130}, {2, 120}, {2, 131},
	{5, 166}, {2, 122}, {2, 123}, {10, 119}, {8, 168}, {2, 144},
	{2, 149}, {2, 140}, {1, 147}, {2, 151}, {2, 157}, {1, 158},
	{8, 156}, {1, 171}, {4, 134}, {2, 137}, {8, 162}, {0, 153},
	{8, 159}, {2, 161}, {2, 139}, {0, 141}, {8, 167}, {7, 154},
	{7, 163}, {2, 164}, {0, 152}, {2, 148}, {7, 160}, {2, 143},
	{1, 142}, {11, 180}, {7, 196}, {11, 181}, {0, 174}, {6, 177},
	{1, 170}, {1, 173}, {1, 176}, {5, 169}, {6, 179}, {1, 175},
	{1, 172}, {2, 178}, {0, 182}, {0, 187}, {1, 189}, {1, 186},
	{1, 188}, {2, 194}, {2, 193}, {2, 195}, {1, 185}, {2, 183},
	{3, 184}, {2, 191}, {2, 192}, {2, 190}, {2, 197}, {2, 199},
	{2, 198}, {5, 59}, {5, 232}, {1, 200}, {1, 201}, {1, 204},
	{1, 205}, {1, 208}, {1, 209}, {1, 214}, {1, 215}, {2, 212},
	{2, 213}, {2, 216}, {2, 217}, {8, 240}, {2, 210}, {2, 211},
	{2, 203}, {2, 202}, {1, 206}, {1, 207}, {1, 220}, {5, 221},
	{2, 218}, {2, 219}, {1, 225}, {1, 237}, {0, 234}, {10, 241},
	{5, 150}, {2, 235}, {0, 233}, {7, 231}, {2, 224}, {10, 230},
	{3, 239}, {2, 228}, {2, 227}, {0, 229}, {1, 223}, {7, 236},
	{5, 168}, {6, 36}, {3, 238}, {3, 226}, {8, 232}, {2, 222},
};
#endif
// clang-format on
