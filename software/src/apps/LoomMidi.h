// LOOM's MIDI ports: every message LOOM sends goes through here, to the
// ports its kind is set to on the MIDI page's setup screen, so no feature
// forgets one (DREAM's notes went to USB only until 2026-12-08). The ports:
//   USB   the computer (usbMIDI)
//   HOST  a synth or controller on the module's USB host (usbHostMIDI[0..1])
//   DIN   the MIDI jack (MIDI1 on Serial8, when the board has one)
//   BUS   the Buchla 200e preset bus, on the 200e hardware only (Sascha
//         2026-12-15: clock first, then notes too). The bus only takes MIDI
//         from the manager: what LOOM sends there goes out only while this
//         module is the manager (MANAGER ON). Its 4 buses are channels 1-4;
//         other channels go to all 4
// The setup screen is a matrix since 2026-12-15 (Sascha: "the text is kinda
// hard to digest"): each row (CLOCK IN ... THRU) ticks any mix of the ports
// Called from the main loop only (usbMIDI is not safe from an interrupt:
// see DREAM's SendMidi), except MidiDinRealTime, which writes the jack's
// serial port and nothing else.
#pragma once
#include <stdint.h>
#include "../HSMIDI.h"   // usbMIDI, usbHostMIDI, MIDI1
#include "../OC_gpio.h"  // MIDI_Uses_Serial8, Buchla200eHardware
#include "../PresetBus.h" // the bus MIDI rings
#include "../PresetBusUI.h"  // MANAGER ON (status)

namespace loom {

enum : uint8_t { MP_USB = 1, MP_HOST = 2, MP_DIN = 4, MP_ALL = 7, MP_BUS = 8, MP_ANY = 15 };  // (ALL: the cables, not the bus)

// the matrix's columns (BUS only on the 200e hardware)
constexpr uint8_t MIDI_COL_BITS[4] = {MP_USB, MP_HOST, MP_DIN, MP_BUS};
constexpr const char* MIDI_COL_NAMES[4] = {"USB", "HST", "DIN", "BUS"};
inline int MidiCols() { return OC::Buchla200eHardware() ? 4 : 3; }
inline uint8_t MidiPortsHere() { return OC::Buchla200eHardware() ? MP_ANY : MP_ALL; }

// the ports as saved: a mask with bit 7 set (since 2026-12-15); before, an
// index into OFF USB HOST DIN ALL HOST+DIN (BUS: 6, build 4730 only), which
// a file from then still holds and is read as its ports
constexpr uint8_t MIDI_OLD_BITS[7] = {0, MP_USB, MP_HOST, MP_DIN, MP_ALL, MP_HOST | MP_DIN, MP_BUS};
inline uint8_t PortsSaved(uint8_t ports) { return uint8_t(0x80 | (ports & MP_ANY)); }
inline uint8_t PortsFromSaved(uint8_t v, uint8_t dflt) {
  if (v & 0x80) return uint8_t(v & MP_ANY);
  return v < 7 ? MIDI_OLD_BITS[v] : dflt;
}

// the MIDI page's setup (saved with the settings), the ports as MP_ bits
struct MidiSetup {
  uint8_t clock_in = MP_ALL;  // CLOCK IN (none ticked: no clock followed)
  uint8_t clock_out = 0;      // CLOCK OUT
  uint8_t notes_in = MP_ALL;  // NOTES IN
  uint8_t notes_in_ch = 0;    // ... its channel: 0 OMNI, 1-16
  uint8_t notes_out = 0;      // NOTES OUT (none: the PRESET OFF, nothing sent until a PRESET
                              // or a port is chosen; was ALL until 2026-12-09)
  uint8_t thru = 0;           // THRU: what comes in on these goes out on the other ports
  uint8_t dream_ch[2] = {1, 5};  // DREAM's first channel, track A / B (its 4 layers from there)
  uint8_t ClockIn() const { return clock_in; }
  uint8_t ClockOut() const { return clock_out; }
  uint8_t NotesIn() const { return notes_in; }
  uint8_t NotesOut() const { return notes_out; }
  uint8_t Thru() const { return thru; }
  // the matrix's row r (0 CLOCK IN, 1 CLOCK OUT, 2 NOTES IN, 3 NOTES OUT, 4 THRU)
  uint8_t& Row(int r) { return r == 0 ? clock_in : r == 1 ? clock_out : r == 2 ? notes_in : r == 3 ? notes_out : thru; }
  uint8_t Row(int r) const { return const_cast<MidiSetup*>(this)->Row(r); }
  void Sanitize() {
    for (int r = 0; r < 5; r++) Row(r) &= MP_ANY;
    if (notes_in_ch > 16) notes_in_ch = 0;
    for (auto& c : dream_ch) if (c < 1 || c > 13) c = 1;
  }
};
inline MidiSetup midi_setup;
// the setup screen's rows: PRESET (in the title), the matrix's 5, then NOTE CH, DREAM A, DREAM B
constexpr int MIDI_SETUP_ROWS = 9;
constexpr int MIDI_MATRIX_FIRST = 1, MIDI_MATRIX_ROWS = 5;
inline bool MidiMatrixRow(int field) { return field >= MIDI_MATRIX_FIRST && field < MIDI_MATRIX_FIRST + MIDI_MATRIX_ROWS; }

// the setup screen's PRESET: a whole setup at once (what it sets; CLOCK IN,
// NOTES IN and NOTE CH are left as they are). Shown as the one the settings
// match, CUSTOM when none (Sascha 2026-12-09: too much to set up by hand)
//   OFF    nothing sent (the default)
//   DAW    notes and clock to the computer (USB); the MIDI outputs A-H on
//          channels 9-16 (DREAM A has 1-4, B 5-8)
//   SYNTH  notes and clock to the jack and the USB host; MIDI outputs off
//   ALL    notes and clock on every cable (USB, HOST, DIN; not the bus); MIDI outputs A-H on 9-16
// A preset other than OFF also turns DREAM's OUT to send MIDI (OFF -> MIDI,
// CV -> CV+MI)
enum : uint8_t { PRESET_OFF, PRESET_DAW, PRESET_SYNTH, PRESET_ALL, PRESETS, PRESET_CUSTOM = PRESETS };
constexpr const char* MIDI_PRESET_NAMES[PRESETS + 1] = {"OFF", "DAW", "SYNTH", "ALL", "CUSTOM"};
struct MidiPreset { uint8_t clock_out, notes_out, out_ch0; };  // out_ch0: output A's channel (0: outputs off)
constexpr MidiPreset MIDI_PRESETS[PRESETS] = {
  {0, 0, 0}, {MP_USB, MP_USB, 9}, {MP_HOST | MP_DIN, MP_HOST | MP_DIN, 0}, {MP_ALL, MP_ALL, 9}};

// a channel message (note on / off, CC, pressure ...) to the ports:
// status 0x80..0xE0 with the channel in its low 4 bits (0-15)
// LOOP GUARD: a port whose output comes straight back in (a cable from the
// jack's out to its in, a USB device or a DAW echoing what LOOM sends) is a
// loop. LOOM keeps the last channel messages it sent on each port; when they
// keep coming back on that port, the port is LOOPED: what comes in there is
// ignored (no notes, no clock, no thru) while LOOM still sends, and a box
// says so for as long as the loop is there, no button takes it away
// (Sascha 2026-12-09, "a clown who connects the midi in to the midi out",
// then "it stays until the cable is out again"). To know when it is gone
// even with nothing else to send, LOOM sends the looped port an Active
// Sensing (0xFE) 5 times a second; a second without any echo and the loop
// is over. The port then stays suspect: one more echo and it is a loop again
struct MidiLoopGuard {
  static constexpr int N = 32;          // messages kept a port
  static constexpr uint32_t ECHO_MS = 300;   // (the jack's send buffer: up to ~160 ms)
  static constexpr uint8_t LOOP_AT = 6;      // echoes (less the others) before it is a loop
  static constexpr uint32_t PROBE_MS = 200;  // Active Sensing sent a looped port this often
  static constexpr uint32_t CLEAR_MS = 1000; // no echo this long: the loop is over
  uint32_t probe_at[3] = {};  struct Sent { uint8_t st, d1, d2; uint32_t at; };
  Sent ring[3][N] = {};
  uint8_t head[3] = {}, score[3] = {};
  bool looped[3] = {};
  uint32_t last_echo[3] = {};
  uint32_t found_at = 0;     // when a loop was last found (shown in a box a moment)
  uint8_t found_ports = 0;
  static int Index(uint8_t bit) { return bit == MP_USB ? 0 : bit == MP_HOST ? 1 : 2; }
  // (a note on at velocity 0 is a note off: the jack's library hands it in as one)
  static uint8_t Norm(uint8_t st, uint8_t d2) { return (st & 0xF0) == 0x90 && !d2 ? uint8_t(0x80 | (st & 15)) : st; }
  void Sent_(uint8_t ports, uint8_t st, uint8_t d1, uint8_t d2) {
    const uint32_t now = millis();
    for (int i = 0; i < 3; i++) {
      if (!(ports & (1 << i))) continue;
      ring[i][head[i]++ % N] = {Norm(st, d2), d1, d2, now ? now : 1};
    }
  }
  // a channel message in on `bit`: true when it is to be ignored (looped)
  bool In(uint8_t bit, uint8_t st, uint8_t d1, uint8_t d2) {
    const int i = Index(bit);
    const uint32_t now = millis();
    st = Norm(st, d2);
    bool echo = false;
    for (auto& e : ring[i])
      if (e.at && e.st == st && e.d1 == d1 && e.d2 == d2 && now - e.at <= ECHO_MS) { e.at = 0; echo = true; break; }  // (each sent one matched once)
    if (echo) {
      last_echo[i] = now;
      if (score[i] < 20) score[i]++;
    } else if (score[i]) {
      score[i]--;
    }
    if (!looped[i] && score[i] >= LOOP_AT) {
      looped[i] = true;
      found_at = now ? now : 1;
      found_ports = uint8_t(1 << i);
    }
    return looped[i];
  }
  bool Looped(uint8_t bit) const { return looped[Index(bit)]; }
  uint8_t LoopedPorts() const { return uint8_t((looped[0] ? MP_USB : 0) | (looped[1] ? MP_HOST : 0) | (looped[2] ? MP_DIN : 0)); }
  // a system message in on `bit`: true when it is to be ignored (looped);
  // an Active Sensing there is the probe come back
  bool InSystem(uint8_t bit, uint8_t type) {
    const int i = Index(bit);
    if (looped[i] && type == 0xFE && millis() - probe_at[i] <= ECHO_MS) last_echo[i] = millis();
    return looped[i];
  }
  // the main loop: each looped port probed; one without an echo for a
  // second is clear again, suspect (one more echo makes it a loop at once,
  // while other messages wear the doubt away)
  void Tick() {
    const uint32_t now = millis();
    for (int i = 0; i < 3; i++) {
      if (!looped[i]) continue;
      if (now - last_echo[i] > CLEAR_MS) { looped[i] = false; score[i] = LOOP_AT - 1; continue; }
      if (now - probe_at[i] >= PROBE_MS) {
        probe_at[i] = now;
        const uint8_t bit = uint8_t(1 << i);
        if (bit & MP_USB) usbMIDI.sendRealTime(0xFE);
        if (bit & MP_HOST) for (auto& h : usbHostMIDI) h.sendRealTime(0xFE);
        if ((bit & MP_DIN) && MIDI_Uses_Serial8) MIDI1.sendRealTime(midi::ActiveSensing);
      }
    }
  }
};
inline MidiLoopGuard midi_loop;

// CLOCK IN takes one port at a time: the first one a clock comes from, until
// it has been quiet half a second (the same clock arriving twice, from the
// computer and back round a loop, counted double: twice the tempo)
inline uint8_t midi_clock_port = 0;
inline uint32_t midi_clock_port_at = 0;
inline bool MidiClockFrom(uint8_t bit) {
  const uint32_t now = millis();
  if (midi_clock_port && midi_clock_port != bit && now - midi_clock_port_at < 500) return false;
  midi_clock_port = bit;
  midi_clock_port_at = now;
  return true;
}

inline void MidiSend(uint8_t ports, uint8_t status, uint8_t d1, uint8_t d2) {
  const uint8_t type = status & 0xF0, ch = uint8_t((status & 15) + 1);
  if (type < 0x80 || type > 0xE0) return;
  midi_loop.Sent_(ports, status, d1, d2);
  if (ports & MP_BUS) OC::PresetBus::QueueMidiTx(type, ch, d1, d2);  // (nothing unless MANAGER ON)
  if (ports & MP_USB) usbMIDI.send(type, d1, d2, ch, 0);
  if (ports & MP_HOST) for (auto& h : usbHostMIDI) h.send(type, d1, d2, ch, 0);
  if ((ports & MP_DIN) && MIDI_Uses_Serial8) MIDI1.send(midi::MidiType(type), d1, d2, ch);
}
inline void MidiNoteOn(uint8_t ports, int ch, int note, int vel) { MidiSend(ports, uint8_t(0x90 | ((ch - 1) & 15)), uint8_t(note & 127), uint8_t(vel & 127)); }
inline void MidiNoteOff(uint8_t ports, int ch, int note) { MidiSend(ports, uint8_t(0x80 | ((ch - 1) & 15)), uint8_t(note & 127), 0); }
inline void MidiCC(uint8_t ports, int ch, int cc, int val) { MidiSend(ports, uint8_t(0xB0 | ((ch - 1) & 15)), uint8_t(cc & 127), uint8_t(val & 127)); }

// clock, start, continue, stop (0xF8 0xFA 0xFB 0xFC) to the ports
inline void MidiRealTime(uint8_t ports, uint8_t type) {
  if (ports & MP_BUS) OC::PresetBus::QueueMidiTx(type, 0, 0, 0);  // (nothing unless MANAGER ON)
  if (ports & MP_USB) usbMIDI.sendRealTime(type);
  if (ports & MP_HOST) for (auto& h : usbHostMIDI) h.sendRealTime(type);
  if ((ports & MP_DIN) && MIDI_Uses_Serial8) MIDI1.sendRealTime(midi::MidiType(type));
}
// ... the jack only: safe from the clock's interrupt (a serial write)
inline void MidiDinRealTime(uint8_t type) {
  if (MIDI_Uses_Serial8) MIDI1.sendRealTime(midi::MidiType(type));
}
// song position, in 16ths from the top (not to the bus: it carries the
// clock and the transport only; there a Continue goes on from where the
// receiver is)
inline void MidiSongPosition(uint8_t ports, uint16_t sixteenths) {
  if (ports & MP_USB) usbMIDI.sendSongPosition(sixteenths);
  if (ports & MP_HOST) for (auto& h : usbHostMIDI) h.sendSongPosition(sixteenths);
  if ((ports & MP_DIN) && MIDI_Uses_Serial8) MIDI1.sendSongPosition(sixteenths);
}

// every note let go (All Notes Off, CC 123, on all 16 channels): when the
// notes go somewhere else, the old place doesn't hold one forever
inline void MidiAllNotesOff(uint8_t ports) {
  if (!ports) return;
  for (int c = 1; c <= 16; c++) MidiCC(ports, c, 123, 0);
}

// THRU: a message that came in on port `from` (one bit) goes out on the
// other ports, if THRU takes that port; never back out of the port it came
// in on (DIN in went to DIN out too until 2026-12-09: with the jacks joined
// by a cable, every message went round for ever). The
// clock and the transport are not passed here (CLOCK OUT sends them), nor
// SysEx (LOOM doesn't read it)
inline void MidiThru(uint8_t from, uint8_t type, uint8_t ch, uint8_t d1, uint8_t d2) {
  if (!(midi_setup.Thru() & from) || type < 0x80 || type > 0xE0) return;
  const uint8_t to = uint8_t(MidiPortsHere() & ~from);
  MidiSend(to, uint8_t(type | ((ch - 1) & 15)), d1, d2);
}

}  // namespace loom
