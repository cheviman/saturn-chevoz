/**
 *    Name:         scu.h
 *    Description:  Sega Saturn SCU DSP (32-bit VLIW processor); a line-for-line port of htmlsaturn's scu.js.
 *    Version:      0.5.1
 *    Created:      16-11-2026
 *    Modified:     27-12-2026 (#353: the data RAM address counts across its pages), 26-12-2026 (#224: the program and its DMA take their time on the system clock), 21-12-2026 (#241: the DMA command decoded by its fields, and its load of program RAM)
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <array>
#include <functional>
#include <memory>

namespace saturn {

class StateIo;   // machine/state_io.h: the save state's walk (#91)

// File-level JS constants (BigInt masks for 48-bit registers)
static constexpr std::uint64_t SCU_MASK32 = 0xFFFFFFFFULL;
static constexpr std::uint64_t SCU_UPPER16 = 0xffff00000000ULL;       // bits 32..47 (high part of 48)
static constexpr std::uint64_t SCU_MASK_MH = 0x0000ffffffff0000ULL;   // bits 16..47 (to read ALH)
static constexpr std::uint64_t SCU_BIT47 = 0x800000000000ULL;         // sign of a 48-bit value
static constexpr std::uint64_t SCU_BIT48 = 0x1000000000000ULL;        // carry of a 48-bit addition
static constexpr std::uint64_t SCU_MASK48 = 0xFFFFFFFFFFFFULL;

// Bit positions of the Program Control Port
static constexpr int PCP_LE = 15; // Program counter load enable
static constexpr int PCP_EX = 16; // Program execute control (starts the DSP)
static constexpr int PCP_ES = 17; // Program step execute control
static constexpr int PCP_E  = 18; // Program end interrupt flag
static constexpr int PCP_V  = 19; // Overflow
static constexpr int PCP_C  = 20; // Carry
static constexpr int PCP_Z  = 21; // Zero
static constexpr int PCP_S  = 22; // Sign
static constexpr int PCP_T0 = 23; // D0 bus use / DMA execute flag
static constexpr int PCP_EP = 25; // Temporary stop (pause)
static constexpr int PCP_PR = 26; // Pause cancel

// One step, in SH-2 cycles: "DSP operates at half the frequency of the main CPU. As a result, one step takes about 70
// nsec" (SCU User's Manual, ST-097-R5, the hardware overview's chapter 1).
static constexpr std::int64_t DSP_STEP_CYCLES = 2;

class ScuDspEngine {
public:
	// The save state's walk (#91): every member that changes while the machine runs, saved and loaded in one order.
	void serialize(StateIo& s);
    // Program RAM: 256 32-bit words (the game's microprogram).
    std::array<std::uint32_t, 256> programRam;

    // Data RAM: 4 banks (CT0..CT3) of 64 32-bit words.
    std::array<std::array<std::uint32_t, 64>, 4> md;

    // SCU bus callbacks (bus.js injects them). No-op by default.
    std::function<std::uint32_t(std::uint32_t)> readLong;         //? with no bus connected, it reads 0
    std::function<void(std::uint32_t, std::uint32_t)> writeLong;
    // The B-bus's 16-bit write (#197): a DMA to the B-bus writes each long word as two halves (pp. 133, 135).
    std::function<void(std::uint32_t, std::uint16_t)> writeWord;

    // Optional callback for the end-of-program IRQ (ENDI).
    std::function<void()> onFinish;

    // Whether the SCU's DMA engine has transfers of its levels in operation or on standby (#250), asked by a DMA
    // command before it moves anything. The DSP's DMA is a channel of the same controller as levels 2-0 ("total 4
    // channel DMA transfer", SCU User's Manual 1.1, pp. 2-3) and has its own standby flag in DSTA (Figure 3.13, pp.
    // 48-49): a command that finds the engine busy waits, the DSP with it, and the bus runs it again when the engine
    // is free (system_bus.cpp, _scuDmaAdvance). Wiring, not state; with none connected the engine is always free.
    std::function<bool()> dmaBusy;

    // Optional: called before each command is executed, with this engine, the command's address and its word (cheviman/saturn-fullset#49:
    // the debugging contract's trace and breakpoints, headless/scu_dsp_out.h). It observes: with or without it the DSP
    // does the same (tests/scu/step_hook.cpp). It is given the engine and doesn't keep one: a SYSRES builds the bus
    // and its engine anew, and carries the hook over (#251).
    std::function<void(const ScuDspEngine& engine, std::uint32_t pc, std::uint32_t word)> stepHook;

    // Program Control Port state (flags and control bits).
    std::uint32_t pcp;

    // Program counter (0-255).
    std::uint32_t pc;

    // Loop top address for BTM (Branch To Memory) instructions.
    std::uint32_t top;

    // Loop counter.
    std::uint32_t lop;

    // Pending jump address (-1 if none).
    std::int32_t jmpaddr;

    // Flag for handling jump delay slots.
    bool delayed;

    // Current page selection for Data RAM access (0-3).
    std::uint32_t dataRamPage;

    // Current offset within the Data RAM page (0-63).
    std::uint32_t dataRamReadAddress;

    // Array of 4 integers holding the current pointers for Data RAM banks CT0-CT3.
    std::array<std::uint32_t, 4> ct;

    // The multiplier's X and Y registers, 32-bit two's complement (#196): every path into RX loads a signed value
    // (MOV SImm,[d] sign-extends bit 7 to D31, p. 117; MVI's Imm is signed 25-bit data, p. 120) and the product
    // goes to PH:PL, a 48-bit register PH extends by sign (Figure 4.1, p. 75; MOV [s],P, p. 107). Declared
    // unsigned, the product of -1 and 1 was 0xFFFFFFFF, not -1: Jo Engine's benchmark found it (cheviman/saturn-fullset#81).
    //? No page of our copy of the SCU manual says "signed" of the multiplier itself (its even pages are missing);
    //? the console's answer is Jo's benchmark disc ending "dsp errors 0" (cheviman/saturn-fullset#439).
    std::int32_t rx;
    std::int32_t ry;

    // 48-bit Accumulator register.
    std::uint64_t ac;

    // 48-bit P register (Product/ALU operand).
    std::uint64_t p;

    // 48-bit ALU output.
    std::uint64_t alu;

    // 48-bit Multiplier output.
    std::uint64_t mul;

    // Array of 4 flags indicating auto-increment status for MC0-MC3 sources.
    std::array<bool, 4> incFlg;

    // 32-bit integer holding the RA0 register (written by _writeD1/_writeLoadImm).
    std::uint32_t ra0;

    // 32-bit integer holding the WA0 register (written by _writeD1/_writeLoadImm).
    std::uint32_t wa0;

    // The program's time on the system clock (#224), in SH-2 cycles. `at`: where the next command starts. `dmaEnd`:
    // where the DSP's DMA in flight ends and T0 falls (0: none). `dmaCycles`: what the DMA command just executed takes,
    // read by the clocked run at once (not state).
    std::int64_t at = 0;
    std::int64_t dmaEnd = 0;
    std::int64_t dmaCycles = 0;

    // The program up to `now`, a command every DSP_STEP_CYCLES (#224): the commands that have ended by then, the DMA's
    // T0 falling at its end. It stops at a DMA command that waits for the SCU's DMA engine (#250).
    void advance(std::int64_t now);
    // The next cycle at which the program does something seen outside it, having run nothing: a DMA command or an END
    // ends, or a DMA in flight ends. At most `maxSteps` commands ahead. INT64_MAX: nothing to come.
    std::int64_t nextEffect(int maxSteps) const;

    ScuDspEngine();

    void connectBus(std::function<std::uint32_t(std::uint32_t)> readLong, std::function<void(std::uint32_t, std::uint32_t)> writeLong,
        std::function<void(std::uint32_t, std::uint16_t)> writeWord);
    void reset();

    // Internal bit manipulation helpers
    bool _bit(int b);
    void _setBit(int b, bool v);

    // Public API
    bool executing() const;
    bool flagZ() const;
    bool flagS() const;
    bool flagC() const;
    bool flagT0() const;
    // The program waits at a DMA command for the SCU's DMA engine (#250): it runs and T0 is set (scu.cpp, step).
    bool dmaWaiting() const;

    void writeRegister(std::uint32_t offset, std::uint32_t value);
    std::uint32_t readRegister(std::uint32_t offset);
    // What a read of the port would give, with V and the data address left as they are (#166, the debugging core).
    std::uint32_t peekRegister(std::uint32_t offset) const;

    // Register write handlers
    void _writeControl(std::uint32_t val);
    void _writeProgram(std::uint32_t val);
    void _writeDataDataRam(std::uint32_t val);
    void _countDataRamAddress();
    std::uint32_t _readDataDataRam();

    // Operand read/write handlers
    std::uint32_t _readSource(std::uint32_t num);
    void _writeD1(std::uint32_t num, std::uint32_t val);
    void _writeLoadImm(std::uint32_t num, std::uint32_t val);

    // Execution. execute() runs with no time, as on a bus with no system clock (a test's rig).
    bool _clockedStep(std::int64_t now);
    void execute(int maxSteps);
    void step();

    // Instruction execution handlers
    void _executeAlu(std::uint32_t inst);
    void _fixZS32(std::uint32_t low);
    void _executeOperation(std::uint32_t inst);
    void _applyIncrements();
    void _executeLoadImm(std::uint32_t inst);
    void _executeOthers(std::uint32_t inst);
    void _executeDma(std::uint32_t inst);
    std::uint32_t _addDma(std::uint32_t inst);

    // DMA helpers
    bool _isABus(std::uint32_t addr);
    std::uint32_t _readCounterMd(std::uint32_t inst);
    void _dmaToBus(std::uint32_t inst, std::uint32_t count);
    void _dmaFromBus(std::uint32_t inst, std::uint32_t count);
    void _dmaToProgram(std::uint32_t inst, std::uint32_t count);
    std::uint32_t _dmaReadStep(std::uint32_t inst, std::uint32_t start);
};

} // namespace saturn