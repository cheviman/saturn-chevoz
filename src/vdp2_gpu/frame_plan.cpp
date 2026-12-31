/**
 *    Name:         frame_plan.cpp
 *    Description:  A frame written down for the GPU's composer (#383). Every register and table is read by the
 *                  Vdp2's own functions, the ones render() draws with; what is here is where each value goes. The
 *                  processor works the rotation and the zoom in doubles and the shader in integers: a value goes only
 *                  when it is whole in the shader's unit, which every one the registers and tables can hold is.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#include "vdp2_gpu/frame_plan.h"

#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"
#include "vdp2_gpu/compose_layout.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <utility>

namespace saturn
{
namespace vdp2_gpu
{
	static const size_t VRAM_BYTES = 0x80000;
	static const size_t CRAM_BYTES = 0x1000;
	// What a frame may take before the processor draws it: 8 MB of parameters and 4 MB of changed VRAM. A frame with
	// its own registers, colour RAM and a changed block of VRAM on each of 256 lines takes about 1.2 MB and 1 MB.
	static const size_t PARAMS_MOST = 0x200000;
	static const size_t BLOCKS_MOST = 1024;

	// The windows of a screen (ST-058-R2 pp.190-193): W0's and W1's enable bits, for both windows' coordinates
	static const int WINDOWS_BOTH = 0x0A;
	static const uint32_t REG_WCTLC = 0xD4;
	static const uint32_t REG_WCTLD = 0xD6;
	static const int WCTL_HIGH_SHIFT = 8;
	// FBCR's DIE and DIL (ST-013-R3 p.35)
	static const uint16_t FBCR_DIE = 0x0008;
	static const uint16_t FBCR_DIL = 0x0004;

	// The shader's units, in bits after the point (compose_layout.h)
	static const int SCROLL_BITS = 8;
	static const int TURN_BITS = 20;
	static const int SCALE_BITS = 16;
	static const int COEF_BITS = 10;
	static const double FIXED_LIMIT = 4611686018427387904.0;   // 2^62

	static bool toFixed(double value, int bits, int64_t& out)
	{
		const double scaled = std::ldexp(value, bits);
		if(!(std::fabs(scaled) < FIXED_LIMIT) || scaled != std::floor(scaled)) return false;
		out = static_cast<int64_t>(scaled);
		return true;
	}
	static bool toFixed32(double value, int bits, uint32_t& out)
	{
		int64_t wide = 0;
		if(!toFixed(value, bits, wide) || wide < INT32_MIN || wide > INT32_MAX) return false;
		out = static_cast<uint32_t>(static_cast<int32_t>(wide));
		return true;
	}
	static uint32_t packed(const std::array<int, 3>& c)
	{
		return static_cast<uint32_t>(c[0] | (c[1] << 8) | (c[2] << 16));
	}
	// Vdp2::_testWindow's reading of a window on a line
	static uint32_t windowWord(const Vdp2::WindowClip& clip, int line, int height)
	{
		const int y = line >> clip.yShift;
		uint32_t word = static_cast<uint32_t>(clip.xstart & WIN_X_MASK) | (static_cast<uint32_t>(clip.xend & WIN_X_MASK) << WIN_XEND_SHIFT);
		if(y >= clip.ystart && y <= clip.yend) word |= WIN_Y_IN;
		if(clip.yend > (height >> clip.yShift)) word |= WIN_Y_OVER;
		return word;
	}

	bool FramePlan::refuse(const char* text)
	{
		if(reason.empty()) reason = text;
		return false;
	}

	uint32_t FramePlan::take(size_t words)
	{
		const size_t at = params.size();
		params.resize(at + words, 0);
		return static_cast<uint32_t>(at);
	}

	void FramePlan::putOffset(uint32_t at, const std::array<int, 3>& offset)
	{
		for(size_t k = 0; k < offset.size(); k++) params[at + k] = static_cast<uint32_t>(offset[k]);
	}

	void FramePlan::start(Vdp2& vdp2)
	{
		reason.clear();
		params.assign(1, 0);   // word 0 is no record's: a line's run at 0 is none
		draws.clear();
		blocks.clear();
		blockBytes.clear();
		lines.clear();
		lineWords.clear();
		screens.clear();
		dirty.fill(false);
		bothBanks = false;
		cramAt = runAt = 0;
		width = height = 0;
		logTaken = vdp2.bus->beamLog.size();
	}

	bool FramePlan::plan(Vdp2& vdp2, Vdp1& vdp1, bool& displayOff, std::string& why)
	{
		start(vdp2);
		if(vdp2.bandStep != 1) refuse("the frame is split in bands");
		else if(!vdp2_worker::walkFrame(vdp2, vdp1, *this, displayOff, why)) refuse(why.c_str());
		else if(draws.empty()) refuse("no line to draw");
		if(reason.empty()) finish();
		why = reason;
		return reason.empty();
	}

	bool FramePlan::planRender(Vdp2& vdp2, Vdp1* vdp1, const Vdp2::Vdp2Config& cfg, std::string& why)
	{
		start(vdp2);
		nextDraw(vdp2.bus->vdp2Vram);
		if(openRun(vdp2, vdp1, cfg) && addLines(vdp2, cfg)) finish();
		why = reason;
		return reason.empty();
	}

	// A walk over the lines begins: VRAM is the display's end's again, so what a walk before took back is put in again.
	void FramePlan::begin(Vdp2& vdp2, Vdp1& vdp1)
	{
		vdp1.configureOutput();
		const std::vector<SystemBus::BeamWrite>& log = vdp2.bus->beamLog;
		for(; logTaken < log.size(); logTaken++)
			if(!(log[logTaken].at & SystemBus::BEAM_CRAM)) dirty[(log[logTaken].at % VRAM_BYTES) / BLOCK_BYTES] = true;
	}

	// One run, as vdp2_worker's composeRange draws it.
	bool FramePlan::run(Vdp2& vdp2, Vdp1& vdp1, bool doubleDensity, int field, bool& displayOff, std::string& error)
	{
		std::unique_ptr<Vdp2::Vdp2Config> cfg(vdp2.configFromRegisters());
		displayOff = cfg->displayOff;
		if(vdp2.lineFirst > 0 && vdp2.lineFirst >= vdp2.height) return true;

		// The writes the walk took back for this run, those of the lines below it (composeByLines)
		const std::vector<SystemBus::BeamWrite>& log = vdp2.bus->beamLog;
		const int line = vdp2.lineFirst / (doubleDensity ? 2 : 1);
		while(logTaken > 0 && log[logTaken - 1].line > line)
		{
			logTaken--;
			if(!(log[logTaken].at & SystemBus::BEAM_CRAM)) dirty[(log[logTaken].at % VRAM_BYTES) / BLOCK_BYTES] = true;
		}
		if(draws.empty() || std::find(dirty.begin(), dirty.end(), true) != dirty.end()) nextDraw(vdp2.bus->vdp2Vram);

		bool ok = openRun(vdp2, &vdp1, *cfg);
		const int forced = vdp2.fieldForced;
		for(int f = 0; ok && f < (doubleDensity ? 2 : 1); f++)
		{
			if(doubleDensity)
			{
				if(field >= 0 && f != field) continue;
				vdp2.fieldForced = f;
			}
			vdp2._chooseLines();
			ok = addLines(vdp2, *cfg);
		}
		vdp2.fieldForced = forced;
		if(ok && (params.size() + lineWords.size() > PARAMS_MOST || blocks.size() > BLOCKS_MOST))
			ok = refuse("too much changes between its lines");
		if(!ok) error = reason;
		return ok;
	}

	// The lines from here on are a dispatch of their own, with VRAM's changed blocks as they are now.
	void FramePlan::nextDraw(const std::vector<uint8_t>& vram)
	{
		for(size_t b = 0; b < dirty.size(); b++)
		{
			if(!dirty[b]) continue;
			dirty[b] = false;
			const size_t at = b * BLOCK_BYTES;
			blocks.push_back(static_cast<uint32_t>(at));
			blockBytes.insert(blockBytes.end(), vram.begin() + static_cast<std::ptrdiff_t>(at),
				vram.begin() + static_cast<std::ptrdiff_t>(at + BLOCK_BYTES));
		}
		Draw draw;
		draw.firstRow = VDP2_MAX_HEIGHT;
		draw.blocksEnd = blocks.size();
		draws.push_back(draw);
	}

	bool FramePlan::openRun(Vdp2& vdp2, Vdp1* vdp1, const Vdp2::Vdp2Config& cfg)
	{
		SystemBus& bus = *vdp2.bus;
		if(bus.vdp2Vram.size() != VRAM_BYTES || bus.cram.size() != CRAM_BYTES) return refuse("not the console's memories");
		width = vdp2.width;
		height = vdp2.height;

		// Runs with the same colour RAM share it
		if(cramAt == 0 || std::memcmp(&params[cramAt], bus.cram.data(), CRAM_BYTES) != 0)
		{
			cramAt = take(CRAM_BYTES / sizeof(uint32_t));
			std::memcpy(&params[cramAt], bus.cram.data(), CRAM_BYTES);
		}

		runAt = take(RUN_WORDS);
		const uint32_t at = runAt;
		const Vdp2::ImageRules rules = vdp2._imageRules();
		const Vdp2::LayerConfig sprite = vdp2._configSpriteLayer();
		const uint16_t spctl = vdp2._r(VDP2_REG_SPCTL);
		uint32_t flags = 0;
		if(cfg.displayOff) flags |= RUNF_DISPLAY_OFF;
		if(rules.extended) flags |= RUNF_EXTENDED;
		if(rules.gradation) flags |= RUNF_GRADATION;
		if(rules.lineColorCc) flags |= RUNF_LNC_CC;
		if(rules.backShadow) flags |= RUNF_BACK_SHADOW;
		if(!vdp1 || vdp2.layersOff.count("sprite")) flags |= RUNF_NO_SPRITE;
		if(vdp2.ignorePriority) flags |= RUNF_ANY_PRIORITY;
		if(sprite.ccEnable) flags |= RUNF_SPRITE_CC;
		if(sprite.lncEnable) flags |= RUNF_SPRITE_LNC;
		if(vdp2._r(VDP2_REG_SDCTL) & VDP2_SDCTL_TPSDSL) flags |= RUNF_TPSDSL;
		if(vdp1 && vdp2._spriteWindowObtained()) flags |= RUNF_SPRITE_WINDOW;
		if(vdp2._rotationCounters().hcntShift) flags |= RUNF_HCNT_HALF;

		params[at + RUN_CRAM] = cramAt;
		params[at + RUN_CRAM_MODE] = static_cast<uint32_t>(rules.cramMode);
		params[at + RUN_CC_MODE] = static_cast<uint32_t>(cfg.ccMode);
		params[at + RUN_BACK_RATIO] = cfg.bs.alpha;
		params[at + RUN_LNC_RATIO] = cfg.lncl.alpha;
		putOffset(at + RUN_BACK_OFFSET, cfg.bs.offset);
		params[at + RUN_SFCODE] = vdp2._r(VDP2_REG_SFCODE);
		params[at + RUN_SPCTL] = spctl;
		params[at + RUN_SPRITE_COLOR] = (vdp2._r(VDP2_REG_CRAOFB) & VDP2_CRAOFB_SPCAOS_MASK) << VDP2_CRAOFB_SPCAOS_TO_INDEX;
		putOffset(at + RUN_SPRITE_OFFSET, sprite.offsetColor);
		// The windows by _prepareWindows, which leaves out one the chip invalidates (#27)
		params[at + RUN_WCTL_SPRITE] = static_cast<uint32_t>(vdp2._prepareWindows(vdp2._r(REG_WCTLC) >> WCTL_HIGH_SHIFT).wctl);
		params[at + RUN_WCTL_CC] = static_cast<uint32_t>(vdp2._prepareWindows(vdp2._r(REG_WCTLD) >> WCTL_HIGH_SHIFT).wctl);
		params[at + RUN_LNC_MASK] = static_cast<uint32_t>(cfg.lncl.cramMask);

		if(vdp1)
		{
			// Vdp1::publishSpriteLayer's reading of the frame buffer
			if(vdp1->width != static_cast<uint32_t>(width) || vdp1->height != static_cast<uint32_t>(height))
				return refuse("the VDP1's picture and the VDP2's have two sizes");
			const std::array<uint8_t, 8>& priorities = vdp1->_readPrioritiesSprite(&bus.vdp2Regs);
			const std::array<uint8_t, 8>& ratios = vdp1->_readRatiosSprite(&bus.vdp2Regs);
			for(size_t k = 0; k < priorities.size(); k++)
			{
				params[at + RUN_PRIORITIES] |= static_cast<uint32_t>(priorities[k]) << (k * 4);
				params[at + RUN_RATIOS + k / 4] |= static_cast<uint32_t>(ratios[k]) << ((k % 4) * 8);
			}
			const bool dupX = vdp1->width > vdp1->_fbWidth;
			const bool dupY = vdp1->height > vdp1->_fbHeight;
			const bool doubleDensity = ((vdp2._r(0x00) >> 6) & 0x3) == 0x3;
			const bool weave = doubleDensity && dupY && !vdp1->workerMode && (vdp1->_fbcrDisplay & FBCR_DIE) &&
				(vdp1->_fbcrSwitch & FBCR_DIE) && bus.vdp1Fb.size() == vdp1->_fbDisplay.size();
			if(vdp1->_fbBpp == 2) flags |= RUNF_BANK16;
			if(dupX) flags |= RUNF_BANK_DUP_X;
			if(dupY) flags |= RUNF_BANK_DUP_Y;
			if(weave) flags |= RUNF_WEAVE;
			if(vdp1->_fbcrDisplay & FBCR_DIL) flags |= RUNF_BANK_FIELD;
			params[at + RUN_BANK_WIDTH] = vdp1->_fbWidth;
			bothBanks = bothBanks || weave;
		}
		params[at + RUN_FLAGS] = flags;

		screens.clear();
		for(const Vdp2::LayerConfig& layer : vdp2._shownLayers(cfg))
			if(!openScreen(vdp2, layer)) return false;
		params[at + RUN_SCREENS] = static_cast<uint32_t>(screens.size());
		for(size_t n = 0; n < screens.size(); n++) params[at + RUN_SCREEN_AT + n] = screens[n].at;
		return true;
	}

	static void putSize(uint32_t* to, const Vdp2::PlaneSize& size)
	{
		to[SIZE_BITS] = static_cast<uint32_t>(size.planew_bits | (size.planepixelwidth_bits << SIZE_PLANE_SHIFT_X) |
			(size.planepixelheight_bits << SIZE_PLANE_SHIFT_Y));
		to[SIZE_XMASK] = static_cast<uint32_t>(size.xmask);
		to[SIZE_YMASK] = static_cast<uint32_t>(size.ymask);
	}

	bool FramePlan::openScreen(Vdp2& vdp2, const Vdp2::LayerConfig& layer)
	{
		if(screens.size() == SCREENS_MAX) return refuse("more screens than the VDP2 has");
		if(layer.planetbl.size() > PLANES_MAX || layer.planetbl2.size() > PLANES_MAX) return refuse("a map of more planes than the VDP2's");
		const bool rotation = layer.type == "rbg";
		Screen screen;
		screen.layer = layer;
		screen.at = take(SCR_WORDS);

		uint32_t flags = 0;
		if(rotation) flags |= SCRF_ROTATION;
		if(layer.bitmap) flags |= SCRF_BITMAP;
		if(layer.transparency) flags |= SCRF_CODE0_CLEAR;
		if(layer.ccEnable) flags |= SCRF_CC;
		if(layer.sdEnable) flags |= SCRF_SHADOW;
		if(layer.lncEnable) flags |= SCRF_LNC;
		if(layer.sfCodeB) flags |= SCRF_CODE_B;
		if(layer.bmSpecPr) flags |= SCRF_BITMAP_PR;
		if(layer.bmSpecCc) flags |= SCRF_BITMAP_CC;
		if(layer.gradation) flags |= SCRF_GRADATION;
		if(layer.vramBig) flags |= SCRF_VRAM_BIG;
		if(layer.patterndatasize == 2) flags |= SCRF_NAME2;
		if(layer.patternwh == 2) flags |= SCRF_CHAR16;
		if(layer.auxmode) flags |= SCRF_AUX;

		uint32_t* s = &params[screen.at];
		s[SCR_FLAGS] = flags;
		s[SCR_PRIORITY] = static_cast<uint32_t>(layer.priority);
		s[SCR_ORDER] = static_cast<uint32_t>(layer.order);
		s[SCR_COLORS] = static_cast<uint32_t>(layer.colornumber);
		s[SCR_SPECIAL_PRIORITY] = static_cast<uint32_t>(layer.sprMode);
		s[SCR_SPECIAL_CC] = static_cast<uint32_t>(layer.sccMode);
		s[SCR_CRAM_OFFSET] = static_cast<uint32_t>(layer.offsetCram);
		s[SCR_RATIO] = layer.alpha;
		s[SCR_WCTL] = static_cast<uint32_t>(vdp2._prepareWindows(layer.wctl).wctl);
		s[SCR_MOSAIC] = static_cast<uint32_t>(layer.mosaicX);
		s[SCR_SUPPLEMENT] = static_cast<uint32_t>(layer.supplementdata);
		s[SCR_PALETTE] = layer.paladdr;
		s[SCR_CELL_WIDTH] = static_cast<uint32_t>(layer.cellw);
		s[SCR_CHARACTERS] = layer.charBase;
		s[SCR_CHARACTERS + 1] = layer.charBaseB;
		s[SCR_MAP_WIDTH] = static_cast<uint32_t>(layer.mapwh);
		putSize(s + SCR_SIZE, layer);
		putSize(s + SCR_SIZE + SIZE_WORDS, layer.sizeB);
		std::copy(layer.planetbl.begin(), layer.planetbl.end(), s + SCR_PLANES);
		const std::vector<uint32_t>& planesB = layer.planetbl2.empty() ? layer.planetbl : layer.planetbl2;
		std::copy(planesB.begin(), planesB.end(), s + SCR_PLANES + PLANES_MAX);
		s[SCR_ROTATION_MODE] = static_cast<uint32_t>(layer.rotMode);
		s[SCR_WCTL_ROTATION] = static_cast<uint32_t>(vdp2._prepareWindows(vdp2._r(REG_WCTLD) & 0xFF).wctl);
		putOffset(screen.at + SCR_OFFSET, layer.offsetColor);

		if(!rotation)
		{
			if(layer.lineScroll) screen.tables = vdp2._tablesLineScroll(layer);
			const std::vector<int> cells = vdp2._tableVerticalCellScroll(layer);
			if(!cells.empty())
			{
				const uint32_t cellsAt = take(cells.size());   // `s` may point nowhere from here on
				std::copy(cells.begin(), cells.end(), params.begin() + static_cast<std::ptrdiff_t>(cellsAt));
				params[screen.at + SCR_VCELL] = cellsAt;
			}
		}
		screens.push_back(std::move(screen));
		return true;
	}

	// The lines _chooseLines() left, of the run opened.
	bool FramePlan::addLines(Vdp2& vdp2, const Vdp2::Vdp2Config& cfg)
	{
		std::vector<Vdp2::LayerConfig::RotationParams> rows[2];
		bool perLine = false;
		for(const Screen& screen : screens)
			if(screen.layer.type == "rbg") { perLine = vdp2._rotationRows(rows); break; }
		const int vcntShift = vdp2._rotationCounters().vcntShift;
		Vdp2::WindowState windows = vdp2._prepareWindows(WINDOWS_BOTH);
		Draw& draw = draws.back();

		for(int j = vdp2._fieldStart; j < vdp2._drawEnd(); j += vdp2._fieldStep)
		{
			uint32_t line[LINE_WORDS] = {};
			line[LINE_RUN] = runAt;
			line[LINE_BACK] = packed(cfg.bs.lines.empty() ? cfg.bs.color : cfg.bs.lines[static_cast<size_t>(j)]);
			line[LINE_LNC] = packed(cfg.lncl.lines.empty() ? cfg.lncl.color : cfg.lncl.lines[static_cast<size_t>(j)]);
			if(!cfg.lncl.cram.empty())
				line[LINE_LNC_CRAM] = static_cast<uint32_t>(cfg.lncl.cram.size() > 1 ? cfg.lncl.cram[static_cast<size_t>(j)] : cfg.lncl.cram[0]);
			if(windows.lineFlags) vdp2._clipOfLine(windows, j);
			for(int w = 0; w < 2; w++) line[LINE_WINDOW + w] = windowWord(windows.clips[w], j, height);

			for(size_t n = 0; n < screens.size(); n++)
			{
				const Vdp2::LayerConfig& layer = screens[n].layer;
				uint32_t* to = line + LINE_SCREEN + n * LSCR_WORDS;
				if(layer.type != "rbg")
				{
					const Vdp2::ScrollLine at = vdp2._scrollLine(layer, screens[n].tables, j);
					if(!toFixed32(layer.scrollX, SCROLL_BITS, to[LSCR_X]) || !toFixed32(at.incx, SCROLL_BITS, to[LSCR_STEP]))
						return refuse("a scroll finer than 1/256 of a dot");
					to[LSCR_X_TABLE] = static_cast<uint32_t>(at.offsetX);
					to[LSCR_Y] = static_cast<uint32_t>(at.y);
					continue;
				}
				// _renderRBG's parameters of the line: as the line read them, or the frame's end's
				const int vcnt = j >> vcntShift;
				for(int k = 0; k < (layer.rotMode ? 2 : 1); k++)
				{
					Vdp2::LayerConfig::RotationParams p = k ? layer.rot2 : layer.rot;
					if(perLine) p = rows[p.which][static_cast<size_t>(vcnt)];
					else p.KAacc = p.deltaKAst * vcnt;
					to[k ? LSCR_ROT_B : LSCR_ROT_A] = addRotation(vdp2, p, vcnt);
				}
			}
			if(!reason.empty()) return false;

			draw.firstRow = std::min(draw.firstRow, j);
			draw.endRow = std::max(draw.endRow, j + 1);
			lines.push_back({ draws.size() - 1, j, lineWords.size() });
			lineWords.insert(lineWords.end(), line, line + LINE_WORDS);
		}
		return true;
	}

	uint32_t FramePlan::addRotation(Vdp2& vdp2, Vdp2::LayerConfig::RotationParams p, int vcnt)
	{
		const Vdp2::RotationPre pre = vdp2._preRotation(p);
		const Vdp2::RotationLine from = vdp2._lineRotation(p, vcnt);
		const uint32_t at = take(ROT_WORDS);
		uint32_t* r = &params[at];
		bool exact = true;
		const auto wide = [&exact, r](int word, double value)
		{
			int64_t v = 0;
			exact = toFixed(value, TURN_BITS, v) && exact;
			r[word] = static_cast<uint32_t>(v);
			r[word + 1] = static_cast<uint32_t>(v >> 32);
		};
		wide(ROT_XSP, from.Xsp);
		wide(ROT_YSP, from.Ysp);
		wide(ROT_XP, p.Xp);
		wide(ROT_YP, p.Yp);
		exact = toFixed32(pre.dX, TURN_BITS, r[ROT_DX]) && exact;
		exact = toFixed32(pre.dY, TURN_BITS, r[ROT_DY]) && exact;
		exact = toFixed32(p.kx, SCALE_BITS, r[ROT_KX]) && exact;
		exact = toFixed32(p.ky, SCALE_BITS, r[ROT_KY]) && exact;
		if(p.coefenab)
		{
			exact = toFixed32(p.KAacc, COEF_BITS, r[ROT_KA]) && exact;
			exact = toFixed32(p.deltaKAx, COEF_BITS, r[ROT_DKA]) && exact;
			r[ROT_COEF] = p.coeftbladdr;
		}
		r[ROT_FLAGS] = (p.coefenab ? ROTF_COEF : 0) | (p.coefdatasize == 2 ? ROTF_COEF_WORD : 0) | (p.coefInCram ? ROTF_COEF_CRAM : 0) |
			(p.klce ? ROTF_LNC : 0) | (static_cast<uint32_t>(p.coefmode) << ROTF_MODE_SHIFT) | (static_cast<uint32_t>(p.screenover) << ROTF_OVER_SHIFT);
		r[ROT_OVER] = p.overPattern;
		if(!exact) refuse("a rotation parameter finer than the shader's unit");
		return at;
	}

	// Each dispatch's lines in a table of its own, from its first to its last: a line the dispatch has no part in (the
	// other field's) stays at 0, and the shader leaves it as it is.
	void FramePlan::finish()
	{
		for(Draw& draw : draws)
		{
			if(draw.endRow <= draw.firstRow) { draw.firstRow = draw.endRow = 0; continue; }
			const uint32_t at = take(static_cast<size_t>(draw.endRow - draw.firstRow) * LINE_WORDS);
			draw.linesAt = at - static_cast<uint32_t>(draw.firstRow) * LINE_WORDS;
		}
		for(const Line& line : lines)
			std::copy_n(lineWords.begin() + static_cast<std::ptrdiff_t>(line.words), LINE_WORDS,
				params.begin() + static_cast<std::ptrdiff_t>(static_cast<uint32_t>(draws[line.draw].linesAt + static_cast<uint32_t>(line.row) * LINE_WORDS)));
	}
}
}
