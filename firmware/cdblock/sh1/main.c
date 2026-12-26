/*
 * Name:         main.c
 * Description:  The SH-1's main loop (#180).
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
 * Author:       Sebastian Toyos
 */
#include "../cdfw.h"

void cdfw_main(void)
{
	cdfw_boot();
	for (;;)
		cdfw_step();
}
