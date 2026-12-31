/**
 *    Name:         seen.cpp
 *    Description:  The vdp2_* tests' scenes on the GPU (#383): linked into one of them with vdp2.cpp built with
 *                  VDP2_RENDER_SEEN, each render() of the test is drawn again by every GPU and compared dot by dot. The
 *                  process fails if a dot differs or a scene couldn't be drawn, whatever the test itself says.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#include "compare.h"

#include "system_bus/system_bus.h"
#include "vdp1/vdp1.h"

#include <cstdio>
#include <cstdlib>

namespace seen
{
	static saturn::Vdp1* spritesOf = nullptr;
	void sprites(saturn::Vdp1* vdp1) { spritesOf = vdp1; }

	// Opened at the first render and ended with the process.
	struct Tally
	{
		std::vector<std::unique_ptr<gpu_test::Gpu>> gpus = gpu_test::openGpus();
		size_t renders = 0, differ = 0, refused = 0;
		~Tally()
		{
			std::printf("VDP2 on the GPU: %zu renders on %zu GPUs, %zu differ, %zu not drawn\n", renders, gpus.size(), differ, refused);
			std::fflush(stdout);
			gpus.clear();
			// The test's own result is main's; only a failure of the GPU's goes over it.
			if(differ || refused) std::_Exit(gpu_test::EXIT_DIFFERS);
		}
	};
}

namespace saturn
{
	void vdp2RenderSeen(Vdp2& vdp2, Vdp2::Vdp2Config& cfg)
	{
		static seen::Tally tally;
		if(tally.gpus.empty())
		{
			std::printf("VDP2 on the GPU: no GPU here\n");
			std::fflush(stdout);
			std::_Exit(gpu_test::EXIT_NO_GPU);
		}
		const std::string name = "render " + std::to_string(tally.renders++);
		// A pointer left by a scene before isn't this one's
		Vdp1* vdp1 = seen::spritesOf && seen::spritesOf->bus == vdp2.bus ? seen::spritesOf : nullptr;
		// The scene has the sprite window alone where it published no dots (Vdp2::_spriteImages asks the same)
		const bool dots = vdp2.spriteDots.size() == static_cast<size_t>(vdp2.width) * vdp2.height;
		const bool hidden = vdp1 && !dots && !vdp2.layersOff.count("sprite");
		if(hidden) vdp2.layersOff.insert("sprite");
		vdp2_gpu::FramePlan plan;
		std::string why;
		const bool planned = plan.planRender(vdp2, vdp1, cfg, why);
		if(hidden) vdp2.layersOff.erase("sprite");
		if(!planned)
		{
			std::printf("%s: %s\n", name.c_str(), why.c_str());
			tally.refused++;
			return;
		}
		bool differs = false;
		for(const std::unique_ptr<gpu_test::Gpu>& gpu : tally.gpus)
		{
			std::vector<uint8_t> rgba;
			const std::shared_ptr<vdp2_gpu::Picture> picture = gpu->composer.draw(plan, vdp2, vdp1, why);
			if(!picture || !gpu->composer.read(*picture, rgba, why))
			{
				std::printf("%s, %s: %s\n", name.c_str(), gpu->name.c_str(), why.c_str());
				tally.refused++;
				continue;
			}
			differs = gpu_test::differences(vdp2, rgba, vdp2._fieldStart, vdp2._drawEnd(), vdp2._fieldStep, name + ", " + gpu->name) || differs;
		}
		if(differs) tally.differ++;
	}
}
