/**
 *    Name:         vdp2_reads.cpp
 *    Description:  chevoz_headless --vdp2-reads <file> (#25): every frame, each screen the VDP2's cycle patterns
 *                  or ZMCTL leave without the VRAM reads it needs, one text line each.
 *    Version:      0.1.2
 *    Created:      22-11-2026
 *    Modified:     27-12-2026 (0.1.2: arguments and paths as UTF-8, #356), 29-11-2026
 *    Author:       Sebastian Toyos
 */
#include "headless/vdp2_reads.h"
#include "machine/host_text.h"

#include <memory>

namespace saturn
{

bool Vdp2ReadsWriter::open(const std::string& path)
{
	_file.open(pathFromUtf8(path), std::ios::binary | std::ios::trunc);   // binary: "\n" on every platform, so files compare byte for byte
	return _file.is_open();
}

void Vdp2ReadsWriter::endFrame(int frame, Vdp2& vdp2)
{
	std::unique_ptr<Vdp2::Vdp2Config> cfg(vdp2.configFromRegisters());
	if(cfg->displayOff) return;   // display off: the VDP2 reads nothing (#86)
	for(const Vdp2::CycleFault& f : cfg->cycleFaults)
		_file << frame << ' ' << f.screen << ' ' << f.read << ' ' << (f.drawn ? "drawn" : "left-out") << ' ' << f.detail << '\n';
}

bool Vdp2ReadsWriter::close()
{
	if(!_file.is_open()) return true;
	_file.close();
	return !_file.fail();
}

}
