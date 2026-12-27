#include "vic2.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace k64 {

namespace {
// Border comparators, §3.9: exact match only.
constexpr int kLeft[2] = {31, 24}, kRight[2] = {335, 344};   // CSEL 0 / 1
constexpr int kTop[2] = {55, 51}, kBottom[2] = {247, 251};   // RSEL 0 / 1
} // namespace

Vic2::Vic2(VicHost& host, const Timing& t)
    : host_(host), t_(&t), pixels_(static_cast<size_t>(kMaxRasterWidth) * kMaxRasterHeight, 0) {
    buildSlots();
    reset();
}

void Vic2::setTiming(const Timing& t) {
    t_ = &t;
    buildSlots();
    reset();
}

void Vic2::buildSlots() {
    for (int c = 0; c < 66; ++c) {
        ptrSprite_[c] = dataSprite_[c] = -1;
        baMask_[c] = c >= 1 && c <= t_->cyclesPerLine ? spriteBaMask(c) : 0;
    }
    for (int n = 0; n < 8; ++n) {
        const int p = spritePCycle(n);
        ptrSprite_[p] = static_cast<int8_t>(n);
        dataSprite_[p % t_->cyclesPerLine + 1] = static_cast<int8_t>(n);
    }
}

void Vic2::reset() {
    s_ = State{};
    std::fill(pixels_.begin(), pixels_.end(), uint8_t{0});
}

int Vic2::xAt(int px) const {
    int x = t_->firstX + px;
    if (t_->cyclesPerLine == 63) return x >= 0x1F8 ? x - 0x1F8 : x;  // the 6569 counts to $1F7
    // The 6567R8's 65 cycles are 8 pixels more than the 512 X coordinates: X $184-$18B
    // occurs in two cycles (62 and 63). PROVISIONAL: the article's R8 diagram has
    // inconsistent digits here; see hw/vic2.md.
    if (t_->cyclesPerLine == 65 && px >= 8 * 62) x -= 8;
    return x & 0x1FF;
}

// p-access cycle of sprite n (§3.6.3 diagrams): every two cycles from cycle 58 (6569) or
// 59 (both 6567), running on into the next line. On the 65-cycle 6567R8 that puts sprite 3
// in cycle 65 and sprites 4-7 in cycles 2, 4, 6, 8 (the suite's phi1timing program, which
// matches a real 6567R8).
int Vic2::spritePCycle(int n) const {
    const int first = t_->cyclesPerLine == 63 ? 58 : 59;
    return (first + 2 * n - 1) % t_->cyclesPerLine + 1;
}

// g-access address in display state, §3.7.3, for a given mode register value: BMM picks
// counter or character addressing, ECM forces address bits 9-10 low.
uint16_t Vic2::gAddress(uint8_t r11) const {
    const uint8_t r18 = s_.reg[0x18];
    uint16_t a;
    if (r11 & 0x20) a = static_cast<uint16_t>(((r18 & 0x08) << 10) | (s_.vc << 3) | s_.rc);
    else a = static_cast<uint16_t>(((r18 & 0x0E) << 10) | ((s_.matrix[s_.vmli] & 0xFF) << 3) | s_.rc);
    if (r11 & 0x40) a &= 0x39FF;
    return a;
}

// Sprites whose DMA holds BA low in a cycle: from three cycles before a sprite's p-access
// to the cycle after it (S2).
uint8_t Vic2::spriteBaMask(int cycle) const {
    uint8_t mask = 0;
    const int n = t_->cyclesPerLine;
    for (int s = 0; s < 8; ++s) {
        const int d = ((cycle - spritePCycle(s)) % n + n) % n;   // cycles after the p-access
        if (d <= 1 || d >= n - 3) mask |= static_cast<uint8_t>(1 << s);
    }
    return mask;
}

// Latches the light pen position once per frame (§3.11): half the X coordinate of this
// cycle's start (6567/6569); a line still held low when the frame starts latches a fixed X
// in line 0. Nothing is latched in the last line after its first cycle, but the frame's one
// latch is used up all the same (reference behavior; suite lightpen programs).
void Vic2::latchLightPen(bool held) {
    if (s_.lpTriggered) return;
    s_.lpTriggered = 1;
    const int last = t_->linesPerFrame - 1;
    const int raster = (s_.line == 0 && s_.cycle == 1) ? last : s_.line;
    if (raster == last && s_.cycle > 1) return;
    // The later chip generation latches one X step earlier (N5).
    const int x = held ? (t_->cyclesPerLine == 65 ? 0xD5 : 0xD1) : xAt(8 * (s_.cycle - 1)) / 2 - (t_->newChip ? 1 : 0);
    s_.lpx = static_cast<uint8_t>(x);
    s_.lpy = static_cast<uint8_t>(raster);
    // First revisions: the interrupt only for a line found low at the start of the frame (N6).
    if (held || !t_->firstRevision) s_.irqLatch |= 0x08;
}

void Vic2::phase1() {
    const int c = s_.cycle, L = s_.line;
    const uint8_t r11 = s_.reg[0x11];

    if (L == 0 && c == 1) {
        s_.ref = 0xFF;      // §3.13
        s_.vcBase = 0;      // §3.7.2 rule 1 (somewhere outside lines $30-$F7)
        s_.denSeen = 0;
    }
    // DEN set in any cycle of line $30 allows bad lines (§3.5). The registers here are as
    // the last cycle's access left them, so the line's last cycle is seen in the next line.
    if ((L == 0x30 || (L == 0x31 && c == 1)) && (r11 & 0x10)) s_.denSeen = 1;
    s_.badLine = L >= 0x30 && L <= 0xF7 && (L & 7) == (r11 & 7) && s_.denSeen;

    // Raster interrupt, §3.12: the compare runs in every cycle and fires on the change from
    // no match to match, so it fires at the start of the line (line 0 one cycle later, when
    // RASTER changes) and also when the compare value is written to the current line
    // (reference emulator; hw/vic2.md rule 12).
    const int raster = (L == 0 && c == 1) ? t_->linesPerFrame - 1 : L;
    const bool match = raster == s_.rasterCompare;
    if (match && !s_.rasterMatched) s_.irqLatch |= 0x01;
    s_.rasterMatched = match;

    // Vertical border flip-flop (§3.9 rules 2-5 as the reference applies them, P1): the top
    // comparator, with DEN, clears it in any cycle of the line; a bottom match in any cycle
    // is held and takes effect in cycle 1 or at the left comparator (render).
    {
        const int rsel = (r11 >> 3) & 1;
        if (L == kTop[rsel] && (r11 & 0x10)) s_.vertBorder = s_.vertPending = 0;
        if (L == kBottom[rsel]) s_.vertPending = 1;
        if (c == 1) s_.vertBorder = s_.vertPending;
    }

    if (c == 14) {          // rule 2
        s_.vc = s_.vcBase;
        s_.vmli = 0;
        if (s_.badLine) s_.rc = 0;
    }

    // The first-phase access, §3.6.3.
    uint8_t byte;
    if (c >= 11 && c <= 15) {
        byte = host_.vicRead(static_cast<uint16_t>(0x3F00 | s_.ref));
        s_.ref = static_cast<uint8_t>(s_.ref - 1);
    } else if (c >= 16 && c <= 55) {
        if (s_.display) {
            // P10: BMM acts if it is set now or was a cycle ago. When it has just changed
            // and the address moves from RAM into the character ROM, the low byte is still
            // the old mode's.
            // The later generation simply uses the mode of a cycle ago (N2).
            const uint8_t prev = s_.reg11Prev;
            uint16_t a = gAddress(t_->newChip ? prev : static_cast<uint8_t>(r11 | (prev & 0x20)));
            if (!t_->newChip && ((r11 ^ prev) & 0x20)) {
                const uint16_t from = gAddress(prev), to = gAddress(r11);
                if (!host_.vicIsCharRom(from) && host_.vicIsCharRom(to))
                    a = static_cast<uint16_t>((from & 0x00FF) | (to & 0x3F00));
            }
            byte = host_.vicRead(a);
            s_.vc = (s_.vc + 1) & 0x3FF;    // rule 4
            s_.vmli = static_cast<uint8_t>((s_.vmli + 1) % 40);
        } else {
            const uint8_t ecm = t_->newChip ? s_.reg11Prev : r11;
            uint16_t a = (ecm & 0x40) ? 0x39FF : 0x3FFF;   // idle state, §3.7.1
            // A Bad Line Condition that starts the display in this very cycle (DMA delay):
            // the access is already half a display access. Address bits 8-10 come from the
            // character pointer, which is 0 here; the later chip generation takes the
            // whole low part that way (row counter 7), the older one had its low byte
            // out before the switch (V1: measured chips, suite vsp-tester).
            if (s_.badLine) a = t_->newChip ? 0x3807 : (a & 0x38FF);
            byte = host_.vicRead(a);
        }
        s_.gbuf = byte;
    } else {
        const int sprite = ptrSprite_[c], second = dataSprite_[c];   // p-access of a sprite / its second data byte
        if (sprite >= 0) {
            const uint16_t vm = static_cast<uint16_t>((s_.reg[0x18] & 0xF0) << 6);
            byte = host_.vicRead(static_cast<uint16_t>(vm | 0x3F8 | sprite));
            s_.spritePtr[sprite] = byte;
        } else if (second >= 0 && (s_.spriteDma & (1 << second))) {
            byte = host_.vicRead(static_cast<uint16_t>((s_.spritePtr[second] << 6) | s_.mc[second]));
            s_.mc[second] = (s_.mc[second] + 1) & 0x3F;
        } else {
            byte = host_.vicRead(0x3FFF);   // idle access (also a sprite's slot without DMA)
        }
        if (second >= 0) s_.spriteData[second] = (s_.spriteData[second] & 0xFF00FFu) | (static_cast<uint32_t>(byte) << 8);
    }
    s_.lastByte = byte;
    s_.busPhi2 = 0xFF;

    // Sprite counters and flags, S1.
    {
        const int cpl = t_->cyclesPerLine;
        const int dmaCheck = cpl == 63 ? 55 : 56, displayCheck = cpl == 65 ? 59 : 58;
        const uint8_t enable = s_.reg[0x15];
        if (c == 16) {
            for (int n = 0; n < 8; ++n) {
                if (!(s_.expFlop & (1 << n))) continue;
                s_.mcBase[n] = s_.mc[n];
                if (s_.mcBase[n] == 63) s_.spriteDma &= static_cast<uint8_t>(~(1 << n));
            }
        }
        if (c == dmaCheck || c == dmaCheck + 1) {
            for (int n = 0; n < 8; ++n) {
                const uint8_t b = static_cast<uint8_t>(1 << n);
                if ((enable & b) && s_.reg[2 * n + 1] == (raster & 0xFF) && !(s_.spriteDma & b)) {
                    s_.spriteDma |= b;
                    s_.mcBase[n] = 0;
                    s_.expFlop |= b;
                }
            }
        }
        if (c == 56) s_.expFlop ^= static_cast<uint8_t>(s_.spriteDma & s_.reg[0x17]);
        if (c == displayCheck) {
            for (int n = 0; n < 8; ++n) {
                const uint8_t b = static_cast<uint8_t>(1 << n);
                s_.mc[n] = s_.mcBase[n];
                if (!(s_.spriteDma & b)) s_.spriteDisplay &= static_cast<uint8_t>(~b);
                else if ((enable & b) && s_.reg[2 * n + 1] == (raster & 0xFF)) s_.spriteDisplay |= b;
            }
        }
    }

    if (c == 58) {          // rule 5
        if (s_.rc == 7) {
            s_.display = 0;
            s_.vcBase = s_.vc;
        }
        if (s_.badLine) s_.display = 1;
        if (s_.display) s_.rc = (s_.rc + 1) & 7;
    }
    if (s_.badLine) s_.display = 1;   // idle -> display on any Bad Line Condition, §3.7.1

    // BA and AEC, §2.4.3 / §3.7.2 rule 3: AEC stays low in the second phase from the fourth
    // cycle of BA low.
    const bool baLow = (c >= 12 && c <= 54 && s_.badLine) || (s_.spriteDma & baMask_[c]);
    s_.baLow = baLow;
    s_.baRun = baLow ? static_cast<uint8_t>(std::min(s_.baRun + 1, 4)) : 0;
    s_.aecLow = baLow && s_.baRun >= 4;
    s_.reg11Prev = r11;

    // Light pen: a new frame allows a new latch (taken at once if the line is still low);
    // a latch asked for by the last cycle's access happens now.
    if (L == 0 && c == 2) {
        s_.lpTriggered = 0;
        if (s_.lpLow) latchLightPen(true);
    }
    if (s_.lpPending) {
        s_.lpPending = 0;
        latchLightPen(false);
    }
}

void Vic2::phase2(uint8_t cpuData) {
    const int c = s_.cycle;
    // A sprite's first and third data bytes (S2): from memory when its DMA is on and the
    // VIC-II holds the bus, else whatever is on the chip's data bus.
    if (const int n = ptrSprite_[c] >= 0 ? ptrSprite_[c] : dataSprite_[c]; n >= 0) {
        const bool first = ptrSprite_[c] >= 0;
        uint8_t byte = s_.busPhi2;
        if (s_.spriteDma & (1 << n)) {
            if (s_.aecLow) byte = host_.vicRead(static_cast<uint16_t>((s_.spritePtr[n] << 6) | s_.mc[n]), true);
            s_.mc[n] = (s_.mc[n] + 1) & 0x3F;
        }
        if (first) s_.spriteData[n] = (s_.spriteData[n] & 0x00FFFFu) | (static_cast<uint32_t>(byte) << 16);
        else s_.spriteData[n] = (s_.spriteData[n] & 0xFFFF00u) | byte;
    }
    if (c < 15 || c > 54 || !s_.badLine) return;
    // c-access. With AEC still high the VIC-II's data drivers are closed: it reads $FF, and
    // as color the low nybble of the CPU's data bus (§3.14.6).
    uint16_t v;
    if (s_.aecLow) {
        const uint16_t a = static_cast<uint16_t>(((s_.reg[0x18] & 0xF0) << 6) | s_.vc);
        v = static_cast<uint16_t>(((host_.colorRead(s_.vc) & 0x0F) << 8) | host_.vicRead(a, true));
    } else {
        v = static_cast<uint16_t>(((cpuData & 0x0F) << 8) | 0xFF);
    }
    s_.matrix[s_.vmli] = v;
}

namespace {
// A pixel on its way to the output: a color 0-15, or a reference to a color register.
constexpr uint8_t kRefBorder = 0x20, kRefBg0 = 0x21;
} // namespace

// One pixel of the sprites (hw/vic2.md S3): starts sprites at their X coordinate, moves the
// running ones on, and puts the pixel of the lowest-numbered sprite into px[i] unless the
// graphics pixel there is foreground and the sprite is behind it.
void Vic2::spritePixel(int i, int x, uint8_t* px) {
    if (s_.sPending & ~s_.sActive & ~s_.sHalt) {
        for (int n = 0; n < 8; ++n) {
            const uint8_t b = static_cast<uint8_t>(1 << n);
            if ((s_.sPending & b) && !(s_.sActive & b) && !(s_.sHalt & b) && s_.sXPipe[n] == x) {
                s_.sExpFlops |= b;
                s_.sMcFlops |= b;
                s_.sActive |= b;
            }
        }
    }
    if (!s_.sActive) return;
    int shown = -1;
    uint8_t hit = 0;
    for (int n = 7; n >= 0; --n) {
        const uint8_t b = static_cast<uint8_t>(1 << n);
        if (!(s_.sActive & b)) continue;
        if (!s_.sShift[n] && !s_.sPixel[n]) {   // run empty
            s_.sActive &= static_cast<uint8_t>(~b);
            continue;
        }
        if (!(s_.sHalt & b)) {
            if (s_.sExpFlops & b) {
                if (s_.sMcBits & b) {
                    if (s_.sMcFlops & b) s_.sPixel[n] = static_cast<uint8_t>((s_.sShift[n] >> 22) & 3);
                    s_.sMcFlops ^= b;
                } else {
                    s_.sPixel[n] = static_cast<uint8_t>(((s_.sShift[n] >> 23) & 1) << 1);
                }
                s_.sShift[n] <<= 1;
            }
            if (s_.sExpXBits & b) s_.sExpFlops ^= b;
            else s_.sExpFlops |= b;
        }
        if (s_.sPixel[n]) {
            shown = n;
            hit |= b;
        }
    }
    if (hit) {
        if (!(pri_[i] && (s_.sPriBits & (1 << shown)))) {
            const uint8_t v = s_.sPixel[shown];
            px[i] = v == 1 ? 0x25 : v == 3 ? 0x26 : static_cast<uint8_t>(0x27 + shown);   // register references
        }
        if (pri_[i]) s_.collData |= hit;
        if (hit & (hit - 1)) s_.collSprite |= hit;
    }
}

void Vic2::render() {
    const int c = s_.cycle;
    const uint8_t r11 = s_.reg[0x11], r16 = s_.reg[0x16];
    const int csel = (r16 >> 3) & 1, rsel = (r11 >> 3) & 1;

    // Side border comparators of the coming cycle (P2).
    const bool borderBefore = s_.mainBorder;
    const int next = c == t_->cyclesPerLine ? 1 : c + 1;
    if (next == (csel ? 17 : 18)) {
        if (s_.line == kBottom[rsel]) s_.vertPending = 1;
        s_.vertBorder = s_.vertPending;
        if (!s_.vertBorder) s_.mainBorder = 0;
    }
    if (next == (csel ? 57 : 56)) s_.mainBorder = 1;

    // Eight pixels of the graphics data path (hw/vic2.md P4, P6, P7); the mode bits arrive
    // part-way through (P5). The path's registers are held in locals for the eight steps:
    // with them in the state, every store of a pixel would make the compiler read all of
    // them again.
    uint8_t px[8];
    const uint8_t mode11 = r11 & 0x60, mcm = r16 & 0x10;
    const bool newChip = t_->newChip;
    if (!drawn_ && !(s_.sPending | s_.sActive | s_.spriteDisplay)) {
        // Where the eight steps below leave the data path (all but the last pixel's value).
        const int load = s_.xscrollPipe;
        s_.shData = static_cast<uint8_t>(s_.gPipe << (8 - load));
        s_.shC = s_.cPipe1;
        s_.mcFlop = (mcm && !s_.mode16b && load != 7) ? 1 : static_cast<uint8_t>(1 ^ (load & 1));
        s_.pixelReg = 0;
        s_.mode11 = mode11;
        s_.mode16 = s_.mode16b = mcm;
        std::memset(px, 0, sizeof px);
        std::memset(pri_, 0, sizeof pri_);
    } else {
        uint8_t shData = s_.shData, mcFlop = s_.mcFlop, pixelReg = s_.pixelReg;
        uint8_t m11 = s_.mode11, m16 = s_.mode16, m16b = s_.mode16b;
        uint16_t shC = s_.shC;
        const int load = s_.xscrollPipe;
        const uint8_t gPipe = s_.gPipe;
        const uint16_t cPipe1 = s_.cPipe1;
        uint8_t pri[8];
        for (int i = 0; i < 8; ++i) {
            if (i == 4) {
                m16 = mcm;
                if (!newChip) m11 |= mode11;
            } else if (i == 6) {
                if (!newChip) m11 &= mode11;
            } else if (i == 7) {
                if (m16 && !m16b) mcFlop = 0;
                m16b = m16;
            }
            if (i == load) {
                shData = gPipe;
                shC = cPipe1;
                mcFlop = 1;
            }
            // Pixel forming.
            const bool wide = (m11 & 0x20) || (shC & 0x0800);   // BMM, or color bit 3
            if (m16b) {
                if (!wide) pixelReg = (shData & 0x80) ? 3 : 0;
                else if (mcFlop) pixelReg = static_cast<uint8_t>(shData >> 6);
            } else {
                pixelReg = (shData & 0x80) ? (wide ? 2 : 3) : 0;
            }
            const unsigned v = pixelReg;
            pri[i] = v & 2;
            shData = static_cast<uint8_t>(shData << 1);
            mcFlop ^= 1;
            // Color decode.
            const uint8_t color = (shC >> 8) & 0x0F, hi = (shC >> 4) & 0x0F, lo = shC & 0x0F;
            uint8_t out;
            switch (((m11 & 0x60) >> 4) | (m16 >> 4)) {   // ECM, BMM, MCM
            case 0: out = v >= 2 ? color : kRefBg0; break;                                              // text
            case 1: out = v == 3 ? static_cast<uint8_t>(color & 7) : static_cast<uint8_t>(kRefBg0 + v); break;   // multicolor text
            case 2: out = v >= 2 ? hi : lo; break;                                                      // bitmap
            case 3: out = v == 0 ? kRefBg0 : v == 1 ? hi : v == 2 ? lo : color; break;                  // multicolor bitmap
            case 4: out = v >= 2 ? color : static_cast<uint8_t>(kRefBg0 + ((shC >> 6) & 3)); break;     // ECM text
            default: out = 0; break;                                                                    // invalid modes
            }
            px[i] = out;
        }
        if (newChip) m11 = mode11;   // N1: ECM and BMM together, at the step's end
        s_.shData = shData;
        s_.mcFlop = mcFlop;
        s_.pixelReg = pixelReg;
        s_.mode11 = m11;
        s_.mode16 = m16;
        s_.mode16b = m16b;
        s_.shC = shC;
        std::memcpy(pri_, pri, sizeof pri);
    }

    // Sprites over the graphics (S3). The pixels' X coordinates are this cycle's first X,
    // low three bits dropped, counting up.
    {
        // the sprite fetching bytes 1-2 / pointer and byte 0 now
        const uint8_t dataCycle = dataSprite_[c] >= 0 ? static_cast<uint8_t>(1 << dataSprite_[c]) : 0;
        const uint8_t pointerCycle = ptrSprite_[c] >= 0 ? static_cast<uint8_t>(1 << ptrSprite_[c]) : 0;
        const int x0 = xAt(8 * (c - 1)) & ~7;
        const bool latchDisplay = c == (t_->cyclesPerLine == 65 ? 59 : 58);
        const bool canSS = s_.collSprite == 0, canSB = s_.collData == 0;
        for (int i = 0; i < 8; ++i) {
            if (i == 2) {
                s_.sActive &= static_cast<uint8_t>(~dataCycle);
            } else if (i == 3) {
                s_.sHalt |= pointerCycle;
            } else if (i == 4) {
                if (latchDisplay) s_.sPending = s_.spriteDisplay;
                if (dataCycle)
                    for (int n = 0; n < 8; ++n)
                        if (dataCycle & (1 << n)) s_.sShift[n] = s_.spriteData[n];
            } else if (i == 6) {
                if (newChip) {   // N4: a pixel earlier, and the flip-flop is toggled instead
                    const uint8_t toggled = s_.reg[0x1C] ^ s_.sMcBits;
                    s_.sMcFlops ^= static_cast<uint8_t>(toggled & ~s_.sExpFlops);
                    s_.sMcBits = s_.reg[0x1C];
                }
                s_.sPriBits = s_.reg[0x1B];
                s_.sExpXBits = s_.reg[0x1D];
            } else if (i == 7) {
                if (!newChip) {
                    const uint8_t toggled = s_.reg[0x1C] ^ s_.sMcBits;
                    s_.sMcFlops &= static_cast<uint8_t>(~toggled);
                    s_.sMcBits = s_.reg[0x1C];
                }
                s_.sHalt &= static_cast<uint8_t>(~dataCycle);
            }
            if (s_.sPending | s_.sActive) spritePixel(i, x0 + i, px);   // (nothing to do without either)
        }
        for (int n = 0; n < 8; ++n)
            s_.sXPipe[n] = static_cast<uint16_t>(s_.reg[2 * n] | ((s_.reg[0x10] & (1 << n)) ? 0x100 : 0));
        // A collision register that was read is cleared after this step; a register going
        // from empty to set raises its interrupt (S4).
        if (s_.clearColl == 0x1E) s_.collSprite = 0;
        if (s_.clearColl == 0x1F) s_.collData = 0;
        s_.clearColl = 0;
        if (canSS && s_.collSprite) s_.irqLatch |= 0x04;
        if (canSB && s_.collData) s_.irqLatch |= 0x02;
    }

    // Border (P3).
    if (borderBefore || s_.mainBorder) {
        const int last = csel ? 8 : 7;
        if (borderBefore)
            for (int i = 0; i < last; ++i) px[i] = kRefBorder;
        if (!csel && s_.mainBorder) px[7] = kRefBorder;
    }

    // Output stage (P8): 8 pixels behind, register references resolved one pixel ahead.
    if (s_.colorLatchReg != 0xFF) s_.creg[s_.colorLatchReg & 0x0F] = s_.colorLatchVal;
    // Position: 12 pixels before the start of this cycle (P9). The first 12 pixels of a
    // line fall before cycle 1, in horizontal blanking; they are kept at the end of this
    // line's row, where the reference's whole-raster pictures have them.
    if (drawn_) {
    const int width = 8 * t_->cyclesPerLine;
    uint8_t* row = &pixels_[static_cast<size_t>(s_.line) * kMaxRasterWidth];
    int at = 8 * (c - 1) - 12;
    uint8_t ring[8], creg[16];   // (locals, for the reason given above)
    std::memcpy(ring, s_.ring, sizeof ring);
    std::memcpy(creg, s_.creg, sizeof creg);
    const uint8_t latched = s_.colorLatchReg;
    for (int i = 0; i < 8; ++i, ++at) {
        if (newChip) {
            // N3: resolved at the pixel itself; the first pixel after a write to the
            // register it shows is light gray instead (the "gray dot").
            uint8_t& now = ring[i];
            if (now >= 0x20) now = (i == 0 && (now & 0x0F) == latched) ? 0x0F : creg[now & 0x0F];
        } else {
            uint8_t& ahead = ring[(i + 1) & 7];
            if (ahead >= 0x20) ahead = creg[ahead & 0x0F];
        }
        row[at < 0 ? at + width : at] = ring[i] & 0x0F;
        ring[i] = px[i];
    }
    std::memcpy(s_.ring, ring, sizeof ring);
    }
    s_.colorLatchReg = s_.colorPendReg;
    s_.colorLatchVal = s_.colorPendVal;
    s_.colorPendReg = 0xFF;

    // What enters the data path for the next steps (P4).
    s_.gPipe = s_.gPipeValid ? s_.gbuf : 0;
    s_.cPipe1 = s_.cPipe0;
    if (c >= 15 && c <= 54 && !s_.vertBorder) {
        s_.gPipeValid = 1;
        s_.xscrollPipe = r16 & 7;
        s_.cPipe0 = s_.display ? s_.matrix[s_.dmli < 40 ? s_.dmli++ : 39] : 0;
    } else {
        s_.gPipeValid = 0;
        s_.dmli = 0;
    }
}

void Vic2::endCycle() {
    if (++s_.cycle > t_->cyclesPerLine) {
        s_.cycle = 1;
        if (++s_.line == t_->linesPerFrame) s_.line = 0;
    }
}

// ---- registers, §3.2 -------------------------------------------------------------

uint8_t Vic2::peek(unsigned r) const {
    r &= 0x3F;
    // RASTER: in line 0 the counter is reset one cycle late (§3.6.3).
    const int raster = (s_.line == 0 && s_.cycle == 1) ? t_->linesPerFrame - 1 : s_.line;
    switch (r) {
    case 0x11: return static_cast<uint8_t>((s_.reg[0x11] & 0x7F) | ((raster & 0x100) ? 0x80 : 0));
    case 0x12: return static_cast<uint8_t>(raster & 0xFF);
    case 0x13: return s_.lpx;
    case 0x14: return s_.lpy;
    case 0x16: return static_cast<uint8_t>(s_.reg[0x16] | 0xC0);
    case 0x18: return static_cast<uint8_t>(s_.reg[0x18] | 0x01);
    case 0x19: return static_cast<uint8_t>(0x70 | (s_.irqLatch & 0x0F) | (irq() ? 0x80 : 0));
    case 0x1A: return static_cast<uint8_t>(0xF0 | s_.irqEnable);
    case 0x1E: return s_.collSprite;
    case 0x1F: return s_.collData;
    default:
        if (r >= 0x2F) return 0xFF;
        if (r >= 0x20) return static_cast<uint8_t>(0xF0 | s_.reg[r]);
        return s_.reg[r];
    }
}

uint8_t Vic2::read(unsigned r) {
    r &= 0x3F;
    const uint8_t v = peek(r);
    if (r == 0x1E || r == 0x1F) s_.clearColl = static_cast<uint8_t>(r);   // cleared after the next step (S4)
    s_.busPhi2 = v;
    return v;
}

void Vic2::write(unsigned r, uint8_t v) {
    r &= 0x3F;
    s_.busPhi2 = v;
    switch (r) {
    case 0x17:
        // Clearing a sprite's Y expansion while its flip-flop is clear sets the flip-flop;
        // in cycle 15 the data counter is also mixed with its base ("sprite crunch").
        for (int n = 0; n < 8; ++n) {
            const uint8_t b = static_cast<uint8_t>(1 << n);
            if ((v & b) || (s_.expFlop & b) || v == s_.reg[r]) continue;
            if (s_.cycle == 15)
                s_.mc[n] = static_cast<uint8_t>((0x2A & (s_.mcBase[n] & s_.mc[n])) | (0x15 & (s_.mcBase[n] | s_.mc[n])));
            s_.expFlop |= b;
        }
        s_.reg[r] = v;
        return;
    case 0x11:
        s_.reg[r] = v;
        s_.rasterCompare = static_cast<uint16_t>((s_.rasterCompare & 0xFF) | ((v & 0x80) << 1));
        return;
    case 0x12: s_.rasterCompare = static_cast<uint16_t>((s_.rasterCompare & 0x100) | v); return;
    case 0x13: case 0x14: return;               // light pen latches are read-only
    case 0x19: s_.irqLatch = static_cast<uint8_t>(s_.irqLatch & ~v & 0x0F); return;
    case 0x1A: s_.irqEnable = v & 0x0F; return;
    case 0x1E: case 0x1F: return;               // collision registers cannot be written
    default:
        if (r < 0x2F) s_.reg[r] = v;
        if (r >= 0x20 && r < 0x2F) {   // color registers reach the output stage later (P8)
            // (One write per cycle on the machine; a test rig writing several at once must
            // not lose one.)
            if (s_.colorPendReg != 0xFF) s_.creg[s_.colorPendReg & 0x0F] = s_.colorPendVal;
            s_.colorPendReg = static_cast<uint8_t>(r - 0x20);
            s_.colorPendVal = v & 0x0F;
        }
        return;
    }
}

// ---- palette ----------------------------------------------------------------------
//
// Timmermann, "Colors" (pepto.de/projects/colorvic, v1 2017): the nine luma levels of the
// common chip revisions or the five of the first ones (8 x level on a 0-256 scale), chroma
// on a 16-step wheel offset by half a step, one saturation for all colored entries; YUV to
// RGB; PAL gamma 2.8 re-encoded for sRGB 2.2. Defaults of the article: brightness 50,
// contrast 100, saturation 50, screen 1/5.

namespace {
std::array<uint32_t, 16> makePalette(bool firstRevision) {
    constexpr int kLevels[2][16] = {{0, 32, 10, 20, 12, 16, 8, 24, 12, 8, 16, 10, 15, 24, 15, 20},
                                    {0, 32, 8, 24, 16, 16, 8, 24, 16, 8, 16, 8, 16, 24, 16, 24}};
    const int* level = kLevels[firstRevision ? 1 : 0];
    constexpr int angle[16] = {-1, -1, 4, 12, 2, 10, 15, 7, 5, 6, 4, -1, -1, 10, 15, -1};
    constexpr double pi = 3.14159265358979323846;
    constexpr double screen = 1.0 / 5.0;
    const double brightness = 50 - 50, contrast = 100 / 100.0, saturation = 50 * (1 - screen);
    std::array<uint32_t, 16> out{};
    for (int i = 0; i < 16; ++i) {
        double u = 0, v = 0;
        if (angle[i] >= 0) {
            const double a = (360.0 / 32 + angle[i] * 360.0 / 16) * pi / 180;
            u = std::cos(a) * saturation;
            v = std::sin(a) * saturation;
        }
        double y = 8.0 * level[i] + brightness;
        y *= contrast + screen;
        u *= contrast + screen;
        v *= contrast + screen;
        const double rgb[3] = {y + 1.140 * v, y - 0.396 * u - 0.581 * v, y + 2.029 * u};
        uint32_t px = 0;
        for (double ch : rgb) {
            ch = std::clamp(ch, 0.0, 255.0);
            ch = std::pow(255.0, 1 - 2.8) * std::pow(ch, 2.8);
            ch = std::pow(255.0, 1 - 1 / 2.2) * std::pow(ch, 1 / 2.2);
            px = (px << 8) | static_cast<uint32_t>(std::lround(ch));
        }
        out[static_cast<size_t>(i)] = px;
    }
    return out;
}
} // namespace

const std::array<uint32_t, 16>& vicPalette(bool firstRevision) {
    static const std::array<uint32_t, 16> pal[2] = {makePalette(false), makePalette(true)};
    return pal[firstRevision ? 1 : 0];
}

} // namespace k64
