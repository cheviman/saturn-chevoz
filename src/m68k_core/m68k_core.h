/**
 *    Name:         m68k_core.h
 *    Description:  Motorola 68000 CPU core; a line-for-line port of htmlsaturn's vendor/estyjs-processor.js.
 *    Version:      0.1.1
 *    Created:      16-11-2026
 *    Modified:     12-12-2026 (0.1.1: #164, instructionHook)
 *    Author:       Sebastian Toyos
 */

#pragma once

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <array>
#include <vector>
#include <string>
#include <functional>
#include <memory>

namespace saturn {

class StateIo;   // machine/state_io.h: the save state's walk (#91)

// Forward declarations
class Sh2;
class SystemBus;
class Scheduler;
class ScuDspEngine;
class Vdp1;
class Vdp2;
class ScspEngine;
class CdReader;
class Cartridge;
class M68k;

class M68kCore {
public:
	// The alerts' (#92, debug/event_watch.h): each code no instruction has, A-line and F-line among them, as its
	// exception is taken. Null without a watch; it only reads.
	static inline void (*illegalHook)(uint32_t pc, uint16_t op) = nullptr;
	// The save state's walk (#91): every member that changes while the machine runs, saved and loaded in one order.
	void serialize(StateIo& s);
    // Nested structs for records
    struct EffAddr {
        int m; // Mode M_
        int t; // Type T_
        int r; // Register An/Dn
        int64_t a; // Address, as the JS number: signed from the Int32Array registers and add32, unsigned from readLong
        std::array<int, 3> c; // cycles: the three values mkCyc gives, as the JS
    };

    struct ICon {
        int cc; // Condition Code
        int dp; // Displacement
        int dr; // Data Register for DBcc
    };

    struct IPar {
        int z; // size B,W,L
        EffAddr s; // source
        EffAddr d; // destination
        ICon c; // condition
        int ms; // mode set (source)
        int mz; // mode set (destination)
        std::array<int, 3> cyc; // cycles: three values, as the JS
        std::array<int, 3> cycTaken;
        std::array<int, 3> cycTrue;
        std::array<int, 3> cycFalseTaken;
        std::array<int, 3> cycFalse;
    };

    struct IDef {
        int32_t op; // OP-code; -1 = free entry (the JS iTab[op].op === -1)
        bool pr; // Privileged
        std::string mn; // Mnemonic
        std::function<std::array<int, 3>(IPar&)> f; // the handler: returns the cycles, as the JS (runCode uses [0])
        IPar p;
    };

    // File-level constants
    static constexpr int SPCFLAG_TRACE = 0;
    static constexpr int SPCFLAG_DOTRACE = 0;

    static constexpr int M_rdd = 1; /* Register Direct Data */
    static constexpr int M_rda = 2; /* Register Direct Address */
    static constexpr int M_ria = 3; /* Register Indirect Address */
    static constexpr int M_ripo = 4; /* Register Indirect Address with Postincrement */
    static constexpr int M_ripr = 5; /* Register Indirect Address with Predecrement */
    static constexpr int M_rid = 6; /* Register Indirect Address with Displacement */
    static constexpr int M_rii = 7; /* Address Register Indirect, with Index (8-Bit Displacement) */
    static constexpr int M_pcid = 8; /* Program Counter Indirect with Displacement */
    static constexpr int M_pcii = 9; /* Program Counter Indirect with Index (8-Bit Displacement) */
    static constexpr int M_absw = 10; /* Absolute Data Addressing */
    static constexpr int M_absl = 11; /* Absolute Data Addressing */
    static constexpr int M_imm = 12; /* Immediate Data */
    static constexpr int M_list = 16; /* Ax,Dx-list for easy MOVEM debug */

    static constexpr int T_RD = 1; /* Register Data */
    static constexpr int T_RA = 2; /* Register Address */
    static constexpr int T_AD = 3; /* Address */
    static constexpr int T_IM = 4; /* Immediate */

    static constexpr int SAEE_CPU_Internal = 1;

    // The three objects the JS hands the core (EstyJs.Processor({ memory, mfp, bug })).
    // memory: the 68000's address space as m68k.js builds it (sound RAM + SCSP registers).
    struct Memory
    {
        std::function<uint32_t(uint32_t)> readByte;
        std::function<uint32_t(uint32_t)> readWord;
        std::function<uint32_t(uint32_t)> readLong;
        std::function<void(uint32_t, uint32_t)> writeByte;
        std::function<void(uint32_t, uint32_t)> writeWord;
        std::function<void(uint32_t, uint32_t)> writeLong;
    };
    // mfp: the Atari ST MFP hook, which m68k.js uses for the SCSP interrupt level.
    struct Mfp
    {
        std::function<int()> doInterrupts = []() { return 0; };
        std::function<int()> getInterrupt = []() { return 0; };
        std::function<void()> timerCycles = []() {};
    };
    Memory* memory = nullptr;
    Mfp mfp;
    // opts.bug: the debug sink the JS calls as BUG.say(...), BUG.col(), BUG.info().
    struct Bug
    {
        std::function<void(const std::string&)> say = [](const std::string&) {};
        std::function<void(int)> colFn = [](int) {};
        void col(int n = 0) const { colFn(n); }   // the JS calls BUG.col() and BUG.col(n)
        std::function<void(const std::string&)> info = [](const std::string&) {};
    };
    Bug BUG;

    // --- The JS globals the core uses (m68k.js and estyjs-processor.js) ---

    // FatalError / Fatal: the JS throws them; m68k.js catches the double bus fault (HALT) and
    // lets the rest through on purpose. Same here: the emulator is a host program.
    // Exception23: the JS throws it for an address or bus error (exception 2/3) and runCode
    // catches it; a second one while handling it is the double bus fault.
    struct Exception23
    {
        int num;
    };

    struct FatalError
    {
        int error;
        std::string message;
    };
    [[noreturn]] void Fatal(int err, const std::string& msg)
    {
        throw FatalError{err, msg};
    }

    // alert(): a browser dialog in the JS; here it goes to the debug sink.
    void alert(const std::string& msg)
    {
        BUG.say(msg);
    }

    // sprintf() as m68k.js defines it: only %d (v | 0), %x (unsigned hex), %s, %c and %%, with an
    // optional zero padding (%08x). Not C's printf: the arguments are formatted like the JS does.
    struct FmtArg
    {
        bool isText;
        double num;
        std::string text;
        FmtArg(const std::string& s) : isText(true), num(0), text(s) {}
        FmtArg(const char* s) : isText(true), num(0), text(s) {}
        FmtArg(char c) : isText(true), num(0), text(1, c) {}   // szChr gives 'B', 'W', 'L': text in the JS
        template<typename T> FmtArg(T v) : isText(false), num(static_cast<double>(v)) {}
    };
    std::string sprintf(const std::string& fmt, std::initializer_list<FmtArg> args)
    {
        std::string out;
        auto it = args.begin();
        for(size_t i = 0; i < fmt.size(); i++)
        {
            if(fmt[i] != '%') { out += fmt[i]; continue; }
            size_t j = i + 1;
            int pad = 0;
            if(j < fmt.size() && fmt[j] == '0')
                while(j < fmt.size() && fmt[j] >= '0' && fmt[j] <= '9') pad = pad * 10 + (fmt[j++] - '0');
            if(j >= fmt.size() || std::string("dxsc%").find(fmt[j]) == std::string::npos) { out += fmt[i]; continue; }
            const char ty = fmt[j];
            i = j;
            if(ty == '%') { out += '%'; continue; }
            std::string s;
            if(it != args.end())
            {
                const FmtArg& v = *it++;
                char b[32];
                if(ty == 'd') { std::snprintf(b, sizeof b, "%d", static_cast<int32_t>(static_cast<int64_t>(v.num))); s = b; }
                else if(ty == 'x') { std::snprintf(b, sizeof b, "%x", static_cast<uint32_t>(static_cast<int64_t>(v.num))); s = b; }
                else if(ty == 's') s = v.isText ? v.text : std::to_string(static_cast<int64_t>(v.num));
                else s = std::string(1, static_cast<char>(static_cast<int64_t>(v.num)));
            }
            else
                s = "undefined";
            while(static_cast<int>(s.size()) < pad) s = "0" + s;
            out += s;
        }
        return out;
    }
    template<typename... A> std::string sprintf(const std::string& fmt, A... a)
    {
        return sprintf(fmt, {FmtArg(a)...});
    }

    int64_t tot_cycles = 0;
    std::array<uint8_t, 8> pendingInterrupts = {};

    // Tables (JS arrays of functions/null)
    // In C++, we can use std::function or raw function pointers. 
    // Given the complexity, std::function is safer for porting logic that might involve closures, 
    // but these are pure functions in JS.
    // However, the prompt asks for the header. The tables are initialized in the constructor in JS.
    // We will declare them as members.
    std::array<std::function<uint32_t(EffAddr&, int)>, 5> ldeaTable; // loads the value at ea 
    std::array<std::function<void(EffAddr&, int, uint32_t)>, 4> steaTable;
    std::array<std::function<EffAddr&(EffAddr&, int)>, 17> exeaTable; // resolves ea in place and returns it, as the JS

    int frameRowCycles = 512;

    bool SPCFLAG_TRACE_val = false; // Renamed to avoid collision with static constexpr if we want to keep it mutable? 
    // JS: var SPCFLAG_TRACE = false;
    // It is a local variable.
    bool SPCFLAG_DOTRACE_val = false;

    uint32_t prefetch1 = 0;
    uint32_t prefetch2 = 0;

    // Registers
    struct Registers {
        std::array<int32_t, 8> d; // Dn
        std::array<int32_t, 8> a; // An
        bool t = false;
        bool s = false;
        int intmask = 0;
        bool x = false;
        bool n = false;
        bool z = false;
        bool v = false;
        bool c = false;
        uint32_t usp = 0;
        uint32_t isp = 0;
        uint32_t pc = 0;
        bool stopped = true;
    } regs;

    struct Fault {
        uint16_t op = 0;
        uint32_t pc = 0;
        uint32_t ad = 0;
        bool ia = false;
    } fault;

    // iTab is the instruction table. In JS it's an array of objects or nulls.
    // Size is 65536 (16-bit opcode space).
    // The elements are IDef objects.
    // Since IDef contains a std::function and std::string, it's not trivially copyable.
    // We use a vector of IDef or a fixed array.
    // JS: var iTab = null; then filled.
    // We'll use std::vector<IDef> or std::array<IDef, 65536>.
    // Given the size, std::vector is more flexible for initialization, but std::array is faster.
    // The JS likely creates an array of 65536 elements.
    std::vector<IDef> iTab;

    int cpu_cycles = 4;

    // Methods
    // Helper functions
    void effAddr_init(EffAddr& ea, int m, int r);

    // Exception classes are usually handled via exceptions in C++, 
    // but the JS uses custom error objects. 
    // We will declare methods that throw or return codes as appropriate for the port.
    // The prompt asks for methods declared.
    
    // Utility
    char szChr(int z);
    std::string regsStr(uint32_t v, bool inv);
    uint8_t castByte(uint32_t v);
    int16_t castWord(uint32_t v);
    uint16_t castUWord(uint32_t v);
    int32_t castLong(uint32_t v);
    uint32_t castULong(uint32_t v);
    uint16_t extByteToWord(uint32_t v);
    int32_t extByte(uint32_t v);
    int32_t extWord(uint32_t v);
    int32_t add32(int32_t a, int32_t b);
    int32_t addAuto(int32_t a, int32_t b, int z);
    int32_t sub32(int32_t a, int32_t b);
    int32_t subAuto(int32_t a, int32_t b, int z);

    // Fetching
    uint16_t nextOPCode();
    uint8_t nextIByte();
    uint16_t nextIWord();
    uint32_t nextILong();

    // Effective Address Calculation
    uint32_t exII(uint32_t base);
    EffAddr& exEA_M_rdd(EffAddr& ea, int z);
    EffAddr& exEA_M_rda(EffAddr& ea, int z);
    EffAddr& exEA_M_ria(EffAddr& ea, int z);
    EffAddr& exEA_M_ripo(EffAddr& ea, int z);
    EffAddr& exEA_M_ripr(EffAddr& ea, int z);
    EffAddr& exEA_M_rid(EffAddr& ea, int z);
    EffAddr& exEA_M_rii(EffAddr& ea, int z);
    EffAddr& exEA_M_pcid(EffAddr& ea, int z);
    EffAddr& exEA_M_pcii(EffAddr& ea, int z);
    EffAddr& exEA_M_absw(EffAddr& ea, int z);
    EffAddr& exEA_M_absl(EffAddr& ea, int z);
    EffAddr& exEA_M_imm(EffAddr& ea, int z);
    EffAddr& exEA(EffAddr& ea, int z); // resolves ea in place and returns it, as the JS
    int exEAM(EffAddr& ea);

    // Load/Store EA
    uint32_t ldEA_T_RD(EffAddr& ea, int z);
    uint32_t ldEA_T_RA(EffAddr& ea, int z);
    uint32_t ldEA_T_AD(EffAddr& ea, int z);
    uint32_t ldEA_T_IM(EffAddr& ea, int z);
    uint32_t ldEA(EffAddr& ea, int z);
    void stEA_T_RD(EffAddr& ea, int z, uint32_t v);
    void stEA_T_RA(EffAddr& ea, int z, uint32_t v);
    void stEA_T_AD(EffAddr& ea, int z, uint32_t v);
    void stEA(EffAddr& ea, int z, uint32_t v);

    // Condition Codes
    bool ccTrue(int cc);

    // Flags
    void flgAdd(uint32_t S, uint32_t D, uint32_t R, int z, bool isADDX);
    void flgSub(uint32_t S, uint32_t D, uint32_t R, int z, bool isSUBX);
    void flgCmp(uint32_t S, uint32_t D, uint32_t R, int z);
    void flgNeg(uint32_t D, uint32_t R, int z, bool isNEGX);
    void flgLogical(uint32_t R, int z);

    // Instructions
    std::array<int, 3> I_EXG(IPar& p);
    std::array<int, 3> I_LEA(IPar& p);
    std::array<int, 3> I_PEA(IPar& p);
    std::array<int, 3> I_LINK(IPar& p);
    std::array<int, 3> I_UNLK(IPar& p);
    std::array<int, 3> I_MOVE(IPar& p);
    std::array<int, 3> I_MOVEA(IPar& p);
    std::array<int, 3> I_MOVEQ(IPar& p);
    std::array<int, 3> I_MOVEM_R2M(IPar& p);
    std::array<int, 3> I_MOVEM_M2R(IPar& p);
    std::array<int, 3> I_MOVEP(IPar& p);
    std::array<int, 3> I_ADD(IPar& p);
    std::array<int, 3> I_ADDA(IPar& p);
    std::array<int, 3> I_ADDI(IPar& p);
    std::array<int, 3> I_ADDQ(IPar& p);
    std::array<int, 3> I_ADDQA(IPar& p);
    std::array<int, 3> I_ADDX(IPar& p);
    std::array<int, 3> I_CLR(IPar& p);
    std::array<int, 3> I_CMP(IPar& p);
    std::array<int, 3> I_CMPA(IPar& p);
    std::array<int, 3> I_CMPI(IPar& p);
    std::array<int, 3> I_CMPM(IPar& p);
    std::array<int, 3> I_DIVS(IPar& p);
    std::array<int, 3> I_DIVU(IPar& p);
    std::array<int, 3> I_EXT(IPar& p);
    std::array<int, 3> I_MULS(IPar& p);
    std::array<int, 3> I_MULU(IPar& p);
    std::array<int, 3> I_NEG(IPar& p);
    std::array<int, 3> I_NEGX(IPar& p);
    std::array<int, 3> I_SUB(IPar& p);
    std::array<int, 3> I_SUBA(IPar& p);
    std::array<int, 3> I_SUBI(IPar& p);
    std::array<int, 3> I_SUBQ(IPar& p);
    std::array<int, 3> I_SUBQA(IPar& p);
    std::array<int, 3> I_SUBX(IPar& p);
    std::array<int, 3> I_AND(IPar& p);
    std::array<int, 3> I_ANDI(IPar& p);
    std::array<int, 3> I_EOR(IPar& p);
    std::array<int, 3> I_EORI(IPar& p);
    std::array<int, 3> I_NOT(IPar& p);
    std::array<int, 3> I_OR(IPar& p);
    std::array<int, 3> I_ORI(IPar& p);
    std::array<int, 3> I_ASL(IPar& p);
    std::array<int, 3> I_ASR(IPar& p);
    std::array<int, 3> I_LSL(IPar& p);
    std::array<int, 3> I_LSR(IPar& p);
    std::array<int, 3> I_ROL(IPar& p);
    std::array<int, 3> I_ROR(IPar& p);
    std::array<int, 3> I_ROXL(IPar& p);
    std::array<int, 3> I_ROXR(IPar& p);
    std::array<int, 3> I_SWAP(IPar& p);
    std::array<int, 3> I_BCHG(IPar& p);
    std::array<int, 3> I_BCLR(IPar& p);
    std::array<int, 3> I_BSET(IPar& p);
    std::array<int, 3> I_BTST(IPar& p);
    std::array<int, 3> I_ABCD(IPar& p);
    std::array<int, 3> I_NBCD(IPar& p);
    std::array<int, 3> I_SBCD(IPar& p);
    std::array<int, 3> I_Bcc(IPar& p);
    std::array<int, 3> I_DBcc(IPar& p);
    std::array<int, 3> I_Scc(IPar& p);
    std::array<int, 3> I_BRA(IPar& p);
    std::array<int, 3> I_BSR(IPar& p);
    std::array<int, 3> I_JMP(IPar& p);
    std::array<int, 3> I_JSR(IPar& p);
    std::array<int, 3> I_RTR(IPar& p);
    std::array<int, 3> I_RTS(IPar& p);
    std::array<int, 3> I_TST(IPar& p);
    std::array<int, 3> I_NOP(IPar& p);
    std::array<int, 3> I_ANDI_CCR(IPar& p);
    std::array<int, 3> I_EORI_CCR(IPar& p);
    std::array<int, 3> I_ORI_CCR(IPar& p);
    std::array<int, 3> I_MOVE_2CCR(IPar& p);
    std::array<int, 3> I_ANDI_SR(IPar& p);
    std::array<int, 3> I_EORI_SR(IPar& p);
    std::array<int, 3> I_ORI_SR(IPar& p);
    std::array<int, 3> I_MOVE_2SR(IPar& p);
    std::array<int, 3> I_MOVE_SR2(IPar& p);
    std::array<int, 3> I_MOVE_USP2A(IPar& p);
    std::array<int, 3> I_MOVE_A2USP(IPar& p);
    std::array<int, 3> I_CHK(IPar& p);
    std::array<int, 3> I_ILLEGAL(IPar& p);
    std::array<int, 3> I_RESET(IPar& p);
    std::array<int, 3> I_RTE(IPar& p);
    std::array<int, 3> I_STOP(IPar& p);
    std::array<int, 3> I_TRAP(IPar& p);
    std::array<int, 3> I_TRAPV(IPar& p);
    std::array<int, 3> I_TAS(IPar& p);

    // Table Construction
    std::array<int, 3> mkCyc(int z, int m);
    IDef mkN(uint16_t op, const std::string& mn, std::array<int, 3> cyc);
    IDef mkS(uint16_t op, const std::string& mn, int z, int s, int r, std::array<int, 3> cyc, bool add);
    IDef mkD(uint16_t op, const std::string& mn, int z, int d, int r, std::array<int, 3> cyc, bool add);
    IDef mkSD(uint16_t op, const std::string& mn, int z, int sm, int sr, int dm, int dr, std::array<int, 3> cyc, bool sa = false, bool da = false); // the JS calls may leave sa and da out (undefined = false)
    IDef mkC(uint16_t op, const std::string& mn, int sz, int cc, int dp, int dr, std::array<int, 3> cycTaken, std::array<int, 3> cyc);
    IDef mkDBcc(uint16_t op, const std::string& mn, int sz, int cc, int dp, int dr, std::array<int, 3> cycTrue, std::array<int, 3> cycFalseTaken, std::array<int, 3> cycFalse);
    IDef mkCD(uint16_t op, const std::string& mn, int z, int cc, int dp, int dr, int m, int r, std::array<int, 3> cycTrue, std::array<int, 3> cycFalse, bool add = false); // the JS calls may leave add out
    std::array<int, 3> mkEA(int mr, const std::vector<int>& en, bool inv);
    bool mkiTab(); // true when the table was built (the JS returns false on a clash)

    // Debug/Trace
    // The disassembler: like the JS, each print returns the text and the pc after the operands ([o, pc]).
    struct Dis { std::string o; uint32_t pc; };
    Dis printEA(const EffAddr& ea, int z, int m, uint32_t pc);
    Dis printC(const ICon& c, uint32_t pc);
    Dis printI(const IDef& i, uint32_t pc);
    uint32_t nextILongData(const uint8_t* data, uint32_t pc);
    std::string printIdxData(const uint8_t* data, uint32_t base, int ar, uint32_t pc);
    Dis printEAData(const uint8_t* data, const EffAddr& ea, int z, uint32_t pc);
    Dis printCData(const uint8_t* data, const ICon& c, uint32_t pc);
    Dis printIData(const uint8_t* data, const IDef& i, uint32_t pc);

    // State/Getters
    std::string getTaskName(int task);
    void userState(bool s);
    uint32_t getCCR();
    void setCCR(uint32_t ccr);
    uint32_t getSR();
    void setSR(uint32_t sr);
    void setPC(uint32_t pc);

    // Exceptions/Interrupts
    void exception_trace(int n);
    std::array<int, 3> exception_cycles(int n);
    std::array<int, 3> exception(int n); // returns exception_cycles(n), as the JS
    void exception2(uint32_t ad);
    void exception3(uint32_t ad, bool ia);
    void interrupt_req(int intr);
    void interrupt(int nr);

    // The public face of the JS core (self.setup, self.reset, ...): what m68k.js calls.
    struct SnapshotRegs
    {
        uint32_t pc = 0;
        uint32_t sr = 0;
        std::array<int32_t, 16> regs{}; // d0-d7, then a0-a7
        uint32_t othersp = 0;
    };
    void setup();
    void reset(uint32_t addr);
    void runCode();
    // The debugging core's stop before each instruction (#164): runCode calls it with regs.pc at the instruction it is
    // about to run, once the interrupts of that boundary are taken, and not while STOP waits. Null when nobody debugs;
    // static, so it outlives the M68k a SNDON builds anew. It observes: it mustn't touch the CPU.
    static void (*instructionHook)(M68kCore& core);
    int64_t getRowCycleCount();
    void setRowCycles(int n);
    void memoryError(uint32_t addr);
    void vblInterrupt();
    void hblInterrupt();
    void mfpInterrupt();
    Registers& getRegs();
    void setSnapshotRegs(const SnapshotRegs& regvalues);
    void trace();

    // Constructor
    M68kCore(Memory* memory, const Mfp& mfp, const Bug& bug);
    void _fillEaTables();   // the JS ldeaTable / steaTable / exeaTable declarations
};

} // namespace saturn
