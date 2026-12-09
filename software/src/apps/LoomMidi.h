// LOOM's MIDI ports: every message LOOM sends goes through here, to the
// ports its kind is set to on the MIDI page's setup screen, so no feature
// forgets one (DREAM's notes went to USB only until 2026-12-08). The ports:
//   USB   the computer (usbMIDI)
//   HOST  a synth or controller on the module's USB host (usbHostMIDI[0..1])
//   DIN   the MIDI jack (MIDI1 on Serial8, when the board has one)
// Called from the main loop only (usbMIDI is not safe from an interrupt:
// see DREAM's SendMidi), except MidiDinRealTime, which writes the jack's
// serial port and nothing else.
#pragma once
#include <stdint.h>
#include "../HSMIDI.h"   // usbMIDI, usbHostMIDI, MIDI1
#include "../OC_gpio.h"  // MIDI_Uses_Serial8

namespace loom {

enum : uint8_t { MP_USB = 1, MP_HOST = 2, MP_DIN = 4, MP_ALL = 7 };

// the setup screen's port choices, as saved (an index) and as bits
// (OFF USB HOST DIN ALL HOST+DIN: the last added later, so shown before ALL,
// see MIDI_PORT_ORDER); CLOCK IN and NOTES IN have no OFF
enum : uint8_t { PI_OFF, PI_USB, PI_HOST, PI_DIN, PI_ALL, PI_HOST_DIN };
constexpr uint8_t MIDI_PORT_BITS[6] = {0, MP_USB, MP_HOST, MP_DIN, MP_ALL, MP_HOST | MP_DIN};
constexpr const char* MIDI_PORT_NAMES[6] = {"OFF", "USB", "HOST", "DIN", "ALL", "HOST+DIN"};
constexpr int MIDI_PORT_CHOICES = 6;
constexpr uint8_t MIDI_PORT_ORDER[6] = {PI_OFF, PI_USB, PI_HOST, PI_DIN, PI_HOST_DIN, PI_ALL};
// a port choice turned a click (in MIDI_PORT_ORDER; no_off: from USB)
inline uint8_t StepPort(uint8_t v, int dir, bool no_off) {
  int i = 0;
  while (i < MIDI_PORT_CHOICES - 1 && MIDI_PORT_ORDER[i] != v) i++;
  int n = i + (dir > 0 ? 1 : dir < 0 ? -1 : 0);
  if (n < (no_off ? 1 : 0)) n = no_off ? 1 : 0;
  if (n > MIDI_PORT_CHOICES - 1) n = MIDI_PORT_CHOICES - 1;
  return MIDI_PORT_ORDER[n];
}

// the MIDI page's setup (saved with the settings, see SAVE_VERSION 42)
struct MidiSetup {
  uint8_t clock_in = 4;     // CLOCK IN: USB HOST DIN ALL (index 1..4; ALL)
  uint8_t clock_out = 0;    // CLOCK OUT: OFF USB HOST DIN ALL (OFF)
  uint8_t notes_in = 4;     // NOTES IN: USB HOST DIN ALL (ALL)
  uint8_t notes_in_ch = 0;  // ... its channel: 0 OMNI, 1-16
  uint8_t notes_out = 0;    // NOTES OUT: OFF USB HOST DIN ALL HOST+DIN (OFF: the PRESET OFF,
                            // nothing sent until a PRESET or this is chosen; was ALL until 2026-12-09)
  uint8_t thru = 0;         // THRU: what comes in there goes out on the other ports (OFF)
  uint8_t dream_ch[2] = {1, 5};  // DREAM's first channel, track A / B (its 4 layers from there)
  uint8_t ClockIn() const { return MIDI_PORT_BITS[clock_in]; }
  uint8_t ClockOut() const { return MIDI_PORT_BITS[clock_out]; }
  uint8_t NotesIn() const { return MIDI_PORT_BITS[notes_in]; }
  uint8_t NotesOut() const { return MIDI_PORT_BITS[notes_out]; }
  uint8_t Thru() const { return MIDI_PORT_BITS[thru]; }
  void Sanitize() {
    if (clock_in < 1 || clock_in > 5) clock_in = 4;
    if (clock_out > 5) clock_out = 0;
    if (notes_in < 1 || notes_in > 5) notes_in = 4;
    if (notes_in_ch > 16) notes_in_ch = 0;
    if (notes_out > 5) notes_out = 0;
    if (thru > 5) thru = 0;
    for (auto& c : dream_ch) if (c < 1 || c > 13) c = 1;
  }
};
inline MidiSetup midi_setup;
constexpr int MIDI_SETUP_ROWS = 9;  // PRESET, CLOCK IN, CLOCK OUT, NOTES IN, NOTE CH, NOTES OUT, THRU, DREAM A, DREAM B

// the setup screen's PRESET: a whole setup at once (what it sets; CLOCK IN,
// NOTES IN and NOTE CH are left as they are). Shown as the one the settings
// match, CUSTOM when none (Sascha 2026-12-09: too much to set up by hand)
//   OFF    nothing sent (the default)
//   DAW    notes and clock to the computer (USB); the MIDI outputs A-H on
//          channels 9-16 (DREAM A has 1-4, B 5-8)
//   SYNTH  notes and clock to the jack and the USB host; MIDI outputs off
//   ALL    notes and clock everywhere; MIDI outputs A-H on 9-16
// A preset other than OFF also turns DREAM's OUT to send MIDI (OFF -> MIDI,
// CV -> CV+MI)
enum : uint8_t { PRESET_OFF, PRESET_DAW, PRESET_SYNTH, PRESET_ALL, PRESETS, PRESET_CUSTOM = PRESETS };
constexpr const char* MIDI_PRESET_NAMES[PRESETS + 1] = {"OFF", "DAW", "SYNTH", "ALL", "CUSTOM"};
struct MidiPreset { uint8_t clock_out, notes_out, out_ch0; };  // out_ch0: output A's channel (0: outputs off)
constexpr MidiPreset MIDI_PRESETS[PRESETS] = {
  {PI_OFF, PI_OFF, 0}, {PI_USB, PI_USB, 9}, {PI_HOST_DIN, PI_HOST_DIN, 0}, {PI_ALL, PI_ALL, 9}};

// a channel message (note on / off, CC, pressure ...) to the ports:
// status 0x80..0xE0 with the channel in its low 4 bits (0-15)
inline void MidiSend(uint8_t ports, uint8_t status, uint8_t d1, uint8_t d2) {
  const uint8_t type = status & 0xF0, ch = uint8_t((status & 15) + 1);
  if (type < 0x80 || type > 0xE0) return;
  if (ports & MP_USB) usbMIDI.send(type, d1, d2, ch, 0);
  if (ports & MP_HOST) for (auto& h : usbHostMIDI) h.send(type, d1, d2, ch, 0);
  if ((ports & MP_DIN) && MIDI_Uses_Serial8) MIDI1.send(midi::MidiType(type), d1, d2, ch);
}
inline void MidiNoteOn(uint8_t ports, int ch, int note, int vel) { MidiSend(ports, uint8_t(0x90 | ((ch - 1) & 15)), uint8_t(note & 127), uint8_t(vel & 127)); }
inline void MidiNoteOff(uint8_t ports, int ch, int note) { MidiSend(ports, uint8_t(0x80 | ((ch - 1) & 15)), uint8_t(note & 127), 0); }
inline void MidiCC(uint8_t ports, int ch, int cc, int val) { MidiSend(ports, uint8_t(0xB0 | ((ch - 1) & 15)), uint8_t(cc & 127), uint8_t(val & 127)); }

// clock, start, continue, stop (0xF8 0xFA 0xFB 0xFC) to the ports
inline void MidiRealTime(uint8_t ports, uint8_t type) {
  if (ports & MP_USB) usbMIDI.sendRealTime(type);
  if (ports & MP_HOST) for (auto& h : usbHostMIDI) h.sendRealTime(type);
  if ((ports & MP_DIN) && MIDI_Uses_Serial8) MIDI1.sendRealTime(midi::MidiType(type));
}
// ... the jack only: safe from the clock's interrupt (a serial write)
inline void MidiDinRealTime(uint8_t type) {
  if (MIDI_Uses_Serial8) MIDI1.sendRealTime(midi::MidiType(type));
}
// song position, in 16ths from the top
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
// other ports, if THRU takes that port; the jack is the exception: DIN in
// goes to DIN out as well (a MIDI thru, as the jack pair always had). The
// clock and the transport are not passed here (CLOCK OUT sends them), nor
// SysEx (LOOM doesn't read it)
inline void MidiThru(uint8_t from, uint8_t type, uint8_t ch, uint8_t d1, uint8_t d2) {
  if (!(midi_setup.Thru() & from) || type < 0x80 || type > 0xE0) return;
  const uint8_t to = from == MP_DIN ? MP_ALL : uint8_t(MP_ALL & ~from);
  MidiSend(to, uint8_t(type | ((ch - 1) & 15)), d1, d2);
}

}  // namespace loom
