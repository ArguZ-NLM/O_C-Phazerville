// Copyright (c) 2015, 2016 Max Stadler, Patrick Dowling
//
// Original Author : Max Stadler
// Heavily modified: Patrick Dowling (pld@gurkenkiste.com)
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

// Main startup/loop for O&C firmware

#include <Arduino.h>
#include <EEPROM.h>

#include "OC_core.h"
#include "OC_app_switcher.h"
#include "Mp3ToWav.h"
char g_warp_report[200] = "WARP: nothing loaded yet\n";  // what WARP loaded last (USB 'P')
#include "OC_apps.h"
#include "OC_DAC.h"
#include "OC_debug.h"
#include "OC_gpio.h"
#include "OC_global_settings.h"
#include "OC_ADC.h"
#include "DualBoot.h"
#include "OC_calibration.h"
#include "OC_digital_inputs.h"
#include "OC_menus.h"
#include "OC_strings.h"
#include "OC_ui.h"
#include "OC_options.h"
#include "HSUtils.h"
#include "src/drivers/display.h"
#include "src/drivers/ADC/OC_util_ADC.h"
#include "util/util_debugpins.h"
#include "VBiasManager.h"
#include "HSMIDI.h"

#include "PhzConfig.h"
#include "PresetEngine.h"
#include "PresetBus.h"
#include "PresetBusUI.h"

#if defined(ARDUINO_TEENSY41)
USBHost thisUSB;
USBHub hub1(thisUSB);
MIDIDevice_BigBuffer usbHostMIDI[2] {
  MIDIDevice_BigBuffer(thisUSB),
  MIDIDevice_BigBuffer(thisUSB)
};
MIDI_CREATE_INSTANCE(HardwareSerial, Serial8, MIDI1);
#include "AudioIO.h"
#include "usb_desc.h"
#include "Wire.h"
#ifdef MULTIBOOT
#include "util/cachedisable.h"
#endif
extern "C" uint8_t external_psram_size;  // MB of PSRAM found at start (Teensy core)

FLASHMEM
void ScanI2C() {
  noInterrupts();

  Serial.println("...Scanning i2c addresses...");
  uint8_t error;
  for (uint8_t address = 1; address < 127; address++) {
    // The i2c_scanner uses the return value of
    // the Write.endTransmisstion to see if
    // a device did acknowledge to the address.
    Wire.beginTransmission(address);
    error = Wire.endTransmission();

    if (error == 0) {
      Serial.print("I2C device found at address 0x");
      if (address < 16) Serial.print("0");
      Serial.println(address, HEX);
    } else if (error == 4) {
      Serial.print("Unknown error at address 0x");
      if (address < 16) Serial.print("0");
      Serial.println(address, HEX);
    } //else { Serial.print("Nothing happened at address 0x"); }
  }

  interrupts();
}
#endif // ARDUINO_TEENSY41

uint_fast8_t MENU_REDRAW = true;
volatile uint32_t loop_counter = 0;
volatile bool g_noise_request = false;  // Loom's noise test (USB 'N')
volatile uint8_t g_heavy_request = 0;   // Loom: stress test (USB 'H' everything on and up, 'h' back)
volatile uint8_t g_capture_request = 0;  // Loom's output capture (USB 'W' / 'U')
volatile int8_t g_move_request = 0;    // Loom: move the effect under the cursor (USB 'Y' right, 'Z' left; testing)
volatile uint32_t g_remote_at = 0;      // the last remote-panel key over USB (Loom shows a note)
volatile bool g_demo = false;           // demo mode ('d'): driven by a script for a video, no remote frame
volatile uint8_t g_notes_request = 0;    // Loom: test notes, captured (USB 'M'; 'm' both tracks)
volatile char g_set_request = 0;        // Loom: '=' a value / ':' a mode by its shown text (USB, testing)
char g_set_text[24] = "";
volatile bool g_tape_request = false;    // Loom: TAPE on / off (USB 'T')
volatile bool g_midilog_request = false; // Loom: the MIDI log (USB 'J')
volatile bool g_droplog_request = false; // Loom: the dropout log (USB 'O')
static OC::UiMode ui_mode = OC::UI_MODE_MENU;
static OC::IOFrame io_frame;

/*  ------------------------ UI timer ISR ---------------------------   */

IntervalTimer UI_timer;

void FASTRUN UI_timer_ISR() {
  OC_DEBUG_PROFILE_SCOPE(OC::DEBUG::UI_cycles);
  OC::ui.Poll();
  OC_DEBUG_RESET_CYCLES(OC::ui.ticks(), 2048, OC::DEBUG::UI_cycles);
}

/*  ------------------------ core timer ISR ---------------------------   */
IntervalTimer CORE_timer;
volatile bool OC::CORE::app_isr_enabled = false;
volatile bool OC::CORE::display_update_enabled = false;
volatile bool OC::CORE::app_loop_enabled = false;
volatile uint32_t OC::CORE::ticks = 0;

// Loom's build number is a commit count; the commit itself in the status line
#ifdef OC_BUILD_HASH
#define BUILD_HASH_NOTE ", commit " OC_BUILD_HASH
#else
#define BUILD_HASH_NOTE ""
#endif

void FASTRUN CORE_timer_ISR() {
  DEBUG_PIN_SCOPE(OC_GPIO_DEBUG_PIN2);
  OC_DEBUG_PROFILE_SCOPE(OC::DEBUG::ISR_cycles);

  using namespace OC;

  // DAC and display share SPI. By first updating the DAC values, then starting
  // a DMA transfer to the display things are fairly nicely interleaved. In the
  // next ISR, the display transfer is finalized (CS update).

  display::Flush();
  DAC::Update();
  display::Update();

  // see OC_ADC.h for details; empirically (with current parameters), Scan_DMA() picks up new samples @ 5.55kHz
  OC::ADC::Scan_DMA();

  // Pin changes are tracked in separate ISRs, so depending on prio it might
  // need extra precautions. Note: This call is required to clear flags
  DigitalInputs::Scan();

  ++CORE::ticks;
  if (CORE::app_isr_enabled) {
    OC::app_switcher.Process(&io_frame);
  }

  OC_DEBUG_RESET_CYCLES(OC::CORE::ticks, 16384, OC::DEBUG::ISR_cycles);
}

/*       ---------------------------------------------------------         */

#ifdef MULTIBOOT
extern "C" {
  static void jump_to_alt(uint32_t choice) {
    const uint32_t JUMP_ADDR = 0x60000000 + (choice * 0x100000);
    uint32_t instptr = JUMP_ADDR + 0x1000 + sizeof(uint32_t);
    uint32_t instaddr = *(uint32_t*)instptr;
    ((void (*)(void))instaddr)();
  }
}

void BootMenu() {
  bool save = false;
  int choice = -1;

  while (true) {
    const bool z_held = OC::ui.read_immediate(OC::CONTROL_BUTTON_Z);
    const bool a_held = OC::ui.read_immediate(OC::CONTROL_BUTTON_A);
    const bool b_held = OC::ui.read_immediate(OC::CONTROL_BUTTON_B);
    const bool x_held = OC::ui.read_immediate(OC::CONTROL_BUTTON_X);
    const bool y_held = OC::ui.read_immediate(OC::CONTROL_BUTTON_Y);
    const bool any_held = (a_held || b_held || z_held || x_held || y_held);

    if (a_held) choice = 0;
    if (b_held) choice = 1;
    if (x_held) choice = 2;
    if (y_held) choice = 3;
    if (choice > -1) {
      if (OC::calibration_data.bootchoice() != choice) {
        OC::calibration_data.set_bootchoice(choice);
        if (z_held) {
          save = true;
        }
      }
      if (!any_held)
        break;
    }

    GRAPHICS_BEGIN_FRAME(true);
    graphics.setPrintPos(1, 5);
    graphics.print("USB Device Mode:");

    graphics.setPrintPos(1, 15);
    graphics.print("A: MIDI + Audio");
    if (any_held && 0 == OC::calibration_data.bootchoice()) {
      graphics.invertRect(1, 15, 127, 9);
    }
    graphics.setPrintPos(1, 25);
    graphics.print("B: MIDI");
    if (any_held && 1 == OC::calibration_data.bootchoice()) {
      graphics.invertRect(1, 25, 127, 9);
    }
    graphics.setPrintPos(1, 35);
    graphics.print("X: MTP + O_C Stock");
    if (any_held && 2 == OC::calibration_data.bootchoice()) {
      graphics.invertRect(1, 35, 127, 9);
    }
    graphics.setPrintPos(1, 45);
    graphics.print("Y: (HW Debug)");
    if (any_held && 3 == OC::calibration_data.bootchoice()) {
      graphics.invertRect(1, 45, 127, 9);
    }

    graphics.setPrintPos(1, 55);
    graphics.print("(hold Z to set)");
    GRAPHICS_END_FRAME();

    delay(10);
  }

  if (save) {
    OC::calibration_save();
  }
}
#endif

#if defined(__IMXRT1062__)
extern unsigned long _heap_start;
extern "C" FLASHMEM void startup_middle_hook(void) {
  memset((void *)0x20200000, 0, (uint32_t)&_heap_start - 0x20200000u);
}

static DMAMEM char crash_buf[1024];
class BufferPrint : public Print {
public:
  char *buf = crash_buf;
  size_t len = 0;
  size_t write(uint8_t c) override {
    if (len < sizeof(crash_buf) - 1) { buf[len++] = c; buf[len] = 0; return 1; }
    return 0;
  }
};
static BufferPrint crash_capture;

static uint32_t boot_srsr = 0, boot_gpr5 = 0;
// how far the last run got: kept in RAM2, which a restart doesn't clear;
// logged to BOOT.LOG on the next start with the reset reason
// (RAM2 is behind the write-back cache: each mark is flushed out to it, or
// a restart loses it in the cache and the log always read stage 0)
struct TraceMark { uint32_t magic, stage, ms; };
DMAMEM static volatile TraceMark trace __attribute__((aligned(32)));
static uint32_t prev_stage = 0, prev_ms = 0;
static void Trace(uint32_t stage) {
  trace.magic = 0xB007CAFE; trace.stage = stage; trace.ms = millis();
  arm_dcache_flush((void*)&trace, sizeof(trace));
}

static bool watchdog_armed = false;
FLASHMEM static void watchdog_arm() {
  CCM_CCGR3 |= CCM_CCGR3_WDOG1(CCM_CCGR_ON);
  asm volatile("dsb");
  WDOG1_WMCR = 0;
  WDOG1_WCR = (uint16_t)(255u << 8)
            | WDOG_WCR_WDE | WDOG_WCR_SRS | WDOG_WCR_WDA
            | WDOG_WCR_WDBG | WDOG_WCR_WDZST;
  watchdog_armed = true;
}
void watchdog_feed() {
  WDOG1_WSR = 0x5555;
  WDOG1_WSR = 0xAAAA;
}

static IntervalTimer wdog_format_feeder;
static void watchdog_feed_isr() { watchdog_feed(); }
FLASHMEM static void watchdog_feed_during(void (*op)()) {
  wdog_format_feeder.begin(watchdog_feed_isr, 1000000);
  op();
  wdog_format_feeder.end();
}
#endif

// A crash: for ~8 s (as the core's own handler) the module keeps sending
// where it happened over USB ("FAULT pc ... lr ..."; ocsend reads it), then
// restarts. The core's CrashReport doesn't make it through the restart on
// this firmware, so this is the way to find out.
extern "C" void usb_isr(void);
extern "C" int usb_seremu_write_buffer_free(void);
extern "C" int usb_seremu_write(const void* buffer, uint32_t size);
extern "C" void (* volatile _VectorsRam[])(void);
static void xf_hex(char*& o, const char* tag, uint32_t v) {
  while (*tag) *o++ = *tag++;
  for (int k = 7; k >= 0; k--) { const uint32_t d = (v >> (4 * k)) & 15; *o++ = char(d < 10 ? '0' + d : 'a' + d - 10); }
  *o++ = ' ';
}
extern "C" __attribute__((used)) void xeno_fault_c(uint32_t* st) {
  __disable_irq();
  uint32_t ipsr;
  asm volatile("mrs %0, ipsr\n" : "=r"(ipsr));
  char b[128];
  for (auto& c : b) c = ' ';
  char* o = b;
  xf_hex(o, "FAULT pc ", st[6]); xf_hex(o, "lr ", st[5]); xf_hex(o, "cfsr ", SCB_CFSR);
  xf_hex(o, "bfar ", SCB_BFAR); xf_hex(o, "mmfar ", SCB_MMFAR); xf_hex(o, "ipsr ", ipsr);
  xf_hex(o, "sp ", uint32_t(st));
  b[126] = '\n'; b[127] = '\n';
  // and what lies on the stack behind it: among it, where the calls came from
  // (the code addresses; addr2line them)
  char st_b[128];
  for (auto& c : st_b) c = ' ';
  char* so = st_b;
  for (const char* t = "STACK "; *t; ) *so++ = *t++;
  char st_c[128], st_d[128];
  for (auto& c : st_c) c = ' ';
  for (auto& c : st_d) c = ' ';
  int found = 0;
  uint32_t seen[39];
  for (int k = 8; k < 2000 && found < 39 && uint32_t(st + k) < 0x20080000u; k++) {
    const uint32_t v = st[k];
    bool again = false;
    for (int q = 0; q < found; q++) again |= seen[q] == v;
    if (!again && (v & 1) && ((v < 0x00080000u) || (v >= 0x60000000u && v < 0x60800000u))) {  // Thumb code: ITCM or flash
      if (found == 13) { so = st_c; for (const char* t = "STAK2 "; *t; ) *so++ = *t++; }
      if (found == 26) { so = st_d; for (const char* t = "STAK3 "; *t; ) *so++ = *t++; }
      xf_hex(so, "", v);
      seen[found++] = v;
    }
  }
  st_b[127] = '\n';
  st_c[127] = '\n';
  st_d[127] = '\n';
  for (uint32_t n = 0; n < 60000000u; n++) {
    usb_isr();
    if ((n & 0x3FFFF) == 0 && usb_seremu_write_buffer_free() >= 128) usb_seremu_write(b, 128);
    if ((n & 0x3FFFF) == 0x10000 && usb_seremu_write_buffer_free() >= 128) usb_seremu_write(st_b, 128);
    if ((n & 0x3FFFF) == 0x20000 && usb_seremu_write_buffer_free() >= 128) usb_seremu_write(st_c, 128);
    if ((n & 0x3FFFF) == 0x30000 && usb_seremu_write_buffer_free() >= 128) usb_seremu_write(st_d, 128);
  }
  SRC_GPR5 = 0x0BAD00F1;
  SCB_AIRCR = 0x05FA0004;
  while (1) {}
}
// the main loop stuck (no watchdog feed for 6 s; the sound may play on, the
// panel is dead): WDOG1's early warning interrupt, above everything else (a
// hang inside the USB code too), reports it as a fault: "FAULT pc" is this
// handler, the STACK lines show what was running
FLASHMEM static void StallIsr() {
  WDOG1_WICR |= 1u << 14;  // (WTIS: seen)
  uint32_t* sp;
  asm volatile("mov %0, sp\n" : "=r"(sp));
  xeno_fault_c(sp);
}
extern "C" __attribute__((naked)) void xeno_fault(void) {
  asm volatile("tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n b xeno_fault_c\n");
}

FLASHMEM void setup() {
  delay(50);
#if defined(__IMXRT1062__)
  boot_srsr = SRC_SRSR;
  boot_gpr5 = SRC_GPR5;  // 0x0BAD00F1: the fault handler ran (else lockup / software reset)
  SRC_SRSR = boot_srsr;
  arm_dcache_delete((void*)&trace, sizeof(trace));  // what is really in RAM2
  if (trace.magic == 0xB007CAFE) { prev_stage = trace.stage; prev_ms = trace.ms; }
  Trace(1);
#endif
  Serial.begin(9600);
  for (int v = 3; v <= 6; v++) _VectorsRam[v] = xeno_fault;  // hard, memory, bus, usage faults

  if (CrashReport) {
    while (!Serial && millis() < 3000) ; // wait
    Serial.println(CrashReport);
#if defined(__IMXRT1062__)
    crash_capture.print(CrashReport);
#endif
    delay(1500);
  }

  #if defined(ARDUINO_TEENSY41)
  OC::Pinout_Detect();
  #endif
#if defined(__MK20DX256__)
  NVIC_SET_PRIORITY(IRQ_PORTB, 0); // TR1 = 0 = PTB16
#endif
  SPI_init();
  SERIAL_PRINTLN("* O&C BOOTING...");
  SERIAL_PRINTLN("* %s", OC::Strings::VERSION);

  OC::DEBUG::Init();
  OC::DigitalInputs::Init();

#if defined(__IMXRT1062__) && defined(ARDUINO_TEENSY41)
  if (DAC8568_Uses_SPI) {
    // DAC8568 Vref does not turn on by default like DAC8565
    // best to turn on Vref as early as possible for analog
    // circuitry to settle
    OC::DAC::DAC8568_Vref_enable();
  }
  if (ADC33131D_Uses_FlexIO) {
    // ADC33131D wants calibration for Vref, takes ~1150 ms
    OC::ADC::ADC33131D_Vref_calibrate();
  } else {
#endif
    delay(400);
#if defined(__IMXRT1062__) && defined(ARDUINO_TEENSY41)
  }
#endif

  OC::calibration_load();
  OC::SetFlipMode(OC::calibration_data.flipcontrols());

#if defined(ARDUINO_TEENSY41)
  Wire.begin();
  Wire.setClock(100000);
#endif

  OC::ADC::Init(&OC::calibration_data.adc, OC::calibration_data.flipcontrols());
  OC::ADC::Init_DMA();
  OC::DAC::Init(&OC::calibration_data.dac, &OC::global_settings.autotune_calibration_data, OC::calibration_data.flipcontrols());

  display::AdjustOffset(OC::calibration_data.display_offset);
  display::SetFlipMode( OC::calibration_data.flipscreen() );
  display::Init();

  GRAPHICS_BEGIN_FRAME(true);
  GRAPHICS_END_FRAME();

  OC::ui.Init();
  OC::ui.configure_encoders(OC::calibration_data.encoder_config());

  SERIAL_PRINTLN("* CORE ISR @%luus", OC_CORE_TIMER_RATE);
  io_frame.Reset();
  CORE_timer.begin(CORE_timer_ISR, OC_CORE_TIMER_RATE);
  CORE_timer.priority(OC_CORE_TIMER_PRIO);

  // Wait until there's at least some ADC values read
  delay(4);
  uint32_t random_seed =
      OC::ADC::raw_value(ADC_CHANNEL_1) * OC::ADC::raw_value(ADC_CHANNEL_2) +
      OC::ADC::raw_value(ADC_CHANNEL_3) + OC::ADC::raw_value(ADC_CHANNEL_4);
  randomSeed(random_seed);

  SERIAL_PRINTLN("* UI ISR @%luus", OC_UI_TIMER_RATE);
  UI_timer.begin(UI_timer_ISR, OC_UI_TIMER_RATE);
  UI_timer.priority(OC_UI_TIMER_PRIO);

  // first sign of life
  GRAPHICS_BEGIN_FRAME(true);
#ifdef LOOM_ONLY
  loom::DrawWave();
  loom::DrawTitle();
#else
  graphics.setPrintPos(52, 28);
  graphics.print("LOOM");
#endif
  GRAPHICS_END_FRAME();

#if defined(ARDUINO_TEENSY41)
  // Standard MIDI I/O on Serial8, only for Teensy 4.1
  if (MIDI_Uses_Serial8) {
    Serial8.begin(31250);
    // a longer send queue: a burst (DREAM's notes, TEST's eight CCs) waits
    // here instead of holding up the main loop until the jack catches up
    static uint8_t midi1_tx[512];
    Serial8.addMemoryForWrite(midi1_tx, sizeof(midi1_tx));
    MIDI1.begin(MIDI_CHANNEL_OMNI);
  }
  // USB Host support for 4.1 only
  thisUSB.begin();
#endif

#ifdef MULTIBOOT
  delay(100);
  if (OC::ui.read_immediate(OC::CONTROL_BUTTON_Z)) {
    BootMenu();
  }

  if (OC::calibration_data.bootchoice() == 3) {
    for (int i = 0; i < DAC_CHANNEL_COUNT; ++i) {
      // -3V to +4V
      OC::DAC::set_octave(DAC_CHANNEL(i), i-3);
    }
    OC::ui.DebugStats();
  } else if (OC::calibration_data.bootchoice()) {
    GRAPHICS_BEGIN_FRAME(true);
    graphics.setPrintPos(1, 28);
    graphics.print("Switching to alt mode!");
    GRAPHICS_END_FRAME();
    AudioNoInterrupts();
    delay(10);
    disableCache();
    jump_to_alt(OC::calibration_data.bootchoice());
  }
#endif

  // --- more hardware init
#if defined(ARDUINO_TEENSY41)
  // this takes a couple seconds to timeout if no card
  SdTry();  // (no card: no 2 s wait)

  if (I2S2_Audio_ADC && I2S2_Audio_DAC) {
    OC::AudioIO::Init();
  }
#endif

  // initialize LittleFS for config files
  Trace(2);
  PhzConfig::Init();
  Trace(3);
  {  // the last run and why this one started
    File bl = PhzConfig::myfs.open("BOOT.LOG", FILE_READ);
    const bool big = bl && bl.size() > 4096;
    if (bl) bl.close();
    if (big) PhzConfig::myfs.remove("BOOT.LOG");
    bl = PhzConfig::myfs.open("BOOT.LOG", FILE_WRITE);
    if (bl) {
      bl.printf("boot: SRSR %08lx GPR5 %08lx; last run reached stage %lu at %lu ms\n",
                boot_srsr, boot_gpr5, prev_stage, prev_ms);
      bl.close();
    }
  }

#if defined(__IMXRT1062__)
  if (crash_capture.len) {
    File cl = PhzConfig::myfs.open("CRASH.LOG", FILE_READ);
    const bool rotate = cl && cl.size() > 8192;
    if (cl) cl.close();
    if (rotate) {
      PhzConfig::myfs.remove("CRASH.OLD");
      PhzConfig::myfs.rename("CRASH.LOG", "CRASH.OLD");
    }
    cl = PhzConfig::myfs.open("CRASH.LOG", FILE_WRITE);
    if (cl) {
      cl.printf("--- boot @ %lu ms ---\n", millis());
      cl.write((const uint8_t *)crash_capture.buf, crash_capture.len);
      cl.close();
      Serial.println("CrashReport appended to CRASH.LOG");
    }
  }
#endif

  // Display loading splash screen and optional calibration
  bool reset_settings = false;
  ui_mode = OC::ui.Splashscreen(reset_settings, 0);

  bool start_cal = false;
  if (ui_mode == OC::UI_MODE_CALIBRATE) {
#ifndef LOOM_ONLY
    start_cal = true;
#endif
    ui_mode = OC::UI_MODE_MENU;
  }
  OC::ui.set_screensaver_timeout(OC::calibration_data.screensaver_timeout);

#ifdef VOR
  VBiasManager *vbias_m = vbias_m->get();
  vbias_m->SetState(VBiasManager::BI);
#endif

  bool firstrun = false;
#ifdef __IMXRT1062__
  // use default global config file in LFS
  firstrun = !PhzConfig::load_config();
  if (firstrun) {
    if (PhzConfig::load_config(PhzConfig::BACKUP_FILENAME)) {
      Serial.println("CONFIG: GLOBALS.CFG bad; restored from GLOBALS.BAK");
      PhzConfig::save_config();
      firstrun = false;
    }
  } else {
    PhzConfig::backup_config();
  }
#endif

  Trace(4);
  firstrun |= !OC::app_switcher.Init(reset_settings || firstrun);
  Trace(5);
#if defined(ARDUINO_TEENSY41) && defined(AUDIO_INTERFACE)
  OC::AudioIO::OutputStream();
#endif

  OC::PresetEngine::Init();
  OC::PresetBus::Init();
  OC::PresetBusUI::Init();
  OC::PresetEngine::BootRecall();

#ifdef LOOM_ONLY
  // boot picture: the moving wave with LOOM over it, for as long as CLOCK's
  // BOOT says (off, 1-9 s, until move) or until a button is pressed or a
  // knob turned (or a USB command other than a screen request arrives); that
  // touch only ends the picture. NO PSRAM! always shows and stays up until
  // touched, so it can't be missed
  if (!start_cal && (loom::boot_screen || !external_psram_size)) {
    uint32_t idle = OC::ui.idle_time();
    elapsedMillis shown = 0;
    size_t cap_idx = 0;
    elapsedMicros cap_time = 0;
    const DAC_CHANNEL outs[DAC_CHANNEL_COUNT] = {
      DAC_CHANNEL_A, DAC_CHANNEL_B, DAC_CHANNEL_C, DAC_CHANNEL_D,
      DAC_CHANNEL_E, DAC_CHANNEL_F, DAC_CHANNEL_G, DAC_CHANNEL_H,
    };
    while (true) {
      GRAPHICS_BEGIN_FRAME(true);
      loom::DrawWave();
      loom::DrawTitle();
      {
        // the version, "RC1" from "LOOM RC1 " (the build number is on
        // the clock and CARD pages); a module without PSRAM is told here, as
        // Loom's loops, samples, grains and delays live in it
        char t[24];
        if (external_psram_size) {
          const char* v = OC::Strings::VERSION;
          if (!strncasecmp(v, "Loom ", 5)) v += 5;  // "LOOM RC1 " -> RC1
          int n = 0;
          for (; v[n] && n < int(sizeof(t)) - 1; n++) t[n] = char(toupper(v[n]));
          while (n > 0 && t[n - 1] == ' ') n--;
          t[n] = 0;
        } else {
          snprintf(t, sizeof(t), "NO PSRAM!");
        }
        const int w = 6 * int(strlen(t));
        graphics.clearRect(64 - w / 2 - 3, 54, w + 6, 10);
        graphics.setPrintPos(64 - w / 2, 55);
        graphics.print(t);
        if (!external_psram_size && (millis() / 400) % 2) graphics.invertRect(64 - w / 2 - 3, 54, w + 6, 10);
      }
      GRAPHICS_END_FRAME();
      // the CV outputs: a wave running from A to H, 0..5 V (half the range;
      // 8.5 "volts" in the code are 10 V at the jacks, see Loom)
      const float t = millis() * 0.001f;
      for (int o = 0; o < DAC_CHANNEL_COUNT; o++) {
        const float v = 0.5f - 0.5f * cosf(2.0f * float(M_PI) * (t * 0.5f - o / 8.0f));
        const int32_t pitch = int32_t(v * 0.5f * 8.5f * (12 << 7));
        OC::DAC::set(outs[o], OC::DAC::PitchToScaledDAC(outs[o], pitch, OC::VOLTAGE_SCALING_1V_PER_OCT, false));
      }
      // screen requests (the screen-capture tool asks all the time) and
      // version requests are answered and don't end it; other USB commands
      // (saving before a flash) do (a request comes as a packet: the letter
      // and empty / control bytes)
      while (Serial.available() && (Serial.peek() == 'S' || Serial.peek() == 'V' || Serial.peek() < 0x20)) {
        const int c = Serial.read();
        if (c == 'S') {
          display::frame_buffer.capture_request();
          cap_idx = 0;
        } else if (c == 'V') {
          Serial.printf("Version (build %s%s%s) clock %lu\n", OC::Strings::VERSION, OC::Strings::BUILD_TAG, BUILD_HASH_NOTE, (unsigned long)rtc_get());
        }
      }
      const uint8_t* cap = display::frame_buffer.captured();
      if (cap && cap_time > 950) {
        cap_time = 0;
        cap += cap_idx;
        for (size_t i = 0; i < 32; i++) {
          const uint8_t b = *cap++;
          if (b < 16) Serial.print("0");
          Serial.print(b, HEX);
          if (++cap_idx >= display::frame_buffer.kFrameSize) {
            Serial.println();
            Serial.flush();
            cap_idx = 0;
            display::frame_buffer.capture_retire();
            break;
          }
        }
      }
      const uint32_t now_idle = OC::ui.idle_time();
      if (now_idle < idle || Serial.available()) break;  // something happened
      if (external_psram_size && loom::boot_screen < loom::BOOT_UNTIL_MOVE && shown > loom::boot_screen * 1000u) break;
      idle = now_idle;
    }
    for (int o = 0; o < DAC_CHANNEL_COUNT; o++) OC::DAC::set(outs[o], OC::DAC::get_zero_offset(outs[o]));
    OC::ui.SetButtonIgnoreMask();
    OC::ui.FlushEvents();
  }
#endif

#ifdef LOOM_ONLY
  // (the CV calibration is on Loom's clock page: CALIBRATE, hold L; not L held at power-up)
#else
  if (start_cal)
    OC::start_calibration();
#endif

  OC::app_switcher.current_app()->DispatchAppEvent(OC::APP_EVENT_RESUME);
  Trace(6);

#if defined(__IMXRT1062__)
  watchdog_arm();
  SERIAL_PRINTLN("* WDOG1 armed (128s, fed from loop)");
  // the early warning 6 s after the last feed (122 s before the 128 s reset)
  attachInterruptVector(IRQ_WDOG1, StallIsr);
  NVIC_SET_PRIORITY(IRQ_WDOG1, 0);
  WDOG1_WICR = uint16_t((1u << 15) | 244);  // WIE, WICT 244 x 0.5 s
  NVIC_ENABLE_IRQ(IRQ_WDOG1);
#endif

  SERIAL_PRINTLN("[End of setup()]");
}

/*  ---------    main loop  --------  */

// USB 'g': save before flashing. Quadrants keeps its setup in the loaded
// preset, so store that too when auto-save is on.
FLASHMEM static void SaveFromUSB() {
  if (HS::auto_save_enabled) {
    OC::app_switcher.current_app()->DispatchAppEvent(OC::APP_EVENT_FLUSH);
    Serial.println("Auto-save on: preset stored");
  }
  Serial.printf("Saving global settings + app data... (build %s%s)\n",
                OC::Strings::VERSION, OC::Strings::BUILD_TAG);
  OC::SaveAppData();
  Serial.println("Save done");  // flash.sh waits for this before flashing
}

void FASTRUN loop() {
  using namespace OC;
  CORE::app_isr_enabled = true;
  CORE::display_update_enabled = true;
  CORE::app_loop_enabled = true;
  uint32_t menu_draw_count = 0;
  uint32_t last_redraw_time = 0;

  while (true) {
    ++loop_counter;
#if defined(__IMXRT1062__)
    watchdog_feed();
#endif
#if defined(ARDUINO_TEENSY41)
    thisUSB.Task();
#endif

    // Refresh display
    if (MENU_REDRAW && CORE::display_update_enabled) {
      GRAPHICS_BEGIN_FRAME(false); // Don't busy wait

      if (UI_MODE_APP_SETTINGS == ui_mode) {
        // Only draw the App menu here...
        // Handle events and process state changes elsewhere.
        ui.AppSettings(true);

      } else if (OC::PresetBusUI::Active()) {
        OC::PresetBusUI::Draw();
      } else { // if (UI_MODE_MENU == ui_mode) {
        OC_DEBUG_RESET_CYCLES(menu_draw_count, 512, DEBUG::MENU_draw_cycles);
        OC_DEBUG_PROFILE_SCOPE(DEBUG::MENU_draw_cycles);
        app_switcher.current_app()->Draw(ui_mode);
        ++menu_draw_count;
#ifdef VOR
        // TODO: move this into AppBase
        // only if not screensaver
        VBiasManager *vbias_m = vbias_m->get();
        vbias_m->DrawPopupPerhaps();
#endif
      }

      MENU_REDRAW = 0;
      last_redraw_time = ui.ticks();
      GRAPHICS_END_FRAME();
    }

    // Run current app
    if (CORE::app_loop_enabled)
      app_switcher.current_app()->DispatchLoop();

    // Take care of queued tasks
    OC::CORE::FlushTasks();
    OC::PresetEngine::Process();
    OC::PresetBus::Task();
    OC::PresetBusUI::Task();

    // UI events
    if (UI_MODE_APP_SETTINGS == ui_mode) {
      if (!ui.AppSettings(false)) {
        // exit menu, resume app
        ui_mode = UI_MODE_MENU;
      }
    } else {
      UiMode mode = ui.DispatchEvents(app_switcher.current_slot());

      // State transition for app
      if (mode != ui_mode) {
        if (UI_MODE_SCREENSAVER == mode)
          app_switcher.current_app()->DispatchAppEvent(APP_EVENT_SCREENSAVER_ON);
        else if (UI_MODE_SCREENSAVER == ui_mode)
          app_switcher.current_app()->DispatchAppEvent(APP_EVENT_SCREENSAVER_OFF);
        else if (UI_MODE_APP_SETTINGS == mode)
          app_switcher.current_app()->DispatchAppEvent(APP_EVENT_SUSPEND);

        ui_mode = mode;
      }
    }

    if (ui.ticks() - last_redraw_time > REDRAW_TIMEOUT_MS)
      MENU_REDRAW = 1;

#if defined(MTP_INTERFACE) && !defined(CARD_APP)  // (the CARD app does it itself)
    // handle MTP Disk requests
    Trace(20);  // in MTP
    MTP.loop();
    Trace(10);  // main loop
#endif

    static size_t cap_idx = 0;
    static elapsedMicros cap_send_time = 0;
    // check for request from PC to capture the screen
    if (Serial && Serial.available() > 0) {
      bool capreq = false;
      do {
        int cmd = Serial.read();
        // the remote panel (keys sent from the computer): Loom shows a
        // sticky note meanwhile, so nobody turns a knob at the same time
        if (cmd > 0 && strchr("+-uy*[],.<>&!%~=:jw?", cmd)) g_remote_at = millis() | 1;
        switch (cmd) {
#if defined(__IMXRT1062__)
#ifdef CARD_APP
          case 'R':  // the card's speed
            CardSpeedTest();
            break;
          case 'P':  // the MP3 converter: how far, where the time goes
            Serial.print(g_mp3_report);
            Serial.println();
            Serial.print(g_warp_report);
            break;
#endif
          case 'V':  // the version only (answered by the boot picture too, without ending it)
            Serial.printf("Version (build %s%s%s) clock %lu\n", OC::Strings::VERSION, OC::Strings::BUILD_TAG, BUILD_HASH_NOTE, (unsigned long)rtc_get());
            break;
#ifdef LOOM_ONLY
          case 'C':  // Loom <-> CARD, as Z held + R push
            OC::SwitchToNextApp();
            break;
          case 'N':  // Loom's noise test (the report follows in ~25 s)
            g_noise_request = true;
            break;
          case 'H':  // Loom stress test: every effect on and all the way up (again: the next devices)
            g_heavy_request = 1;
            break;
          case 'G':  // ... the same, but each effect only with room for it (as on the panel)
            g_heavy_request = 3;
            break;
          case 'h':  // ... and back to the saved settings (not saving these)
            g_heavy_request = 2;
            break;
          case 'a':  // Loom: these settings saved (not 'S': that asks for the screen) (a snapshot before a flash: they load at power-up)
            g_heavy_request = 5;
            break;
          case 'E':  // Loom: every device back to its defaults (testing)
            g_heavy_request = 4;
            break;
          case 'W':  // Loom: the next 2 s of the output and the jacks, sent over USB in hex
            g_capture_request = 1;
            break;
          case 'U':  // ... the output and track B before the mixer
            g_capture_request = 2;
            break;
          case 'X':  // ... the output, track A L and track B L before the mixer (the patch as it is)
            g_capture_request = 3;
            break;
          case 'A': {  // what holds the PSRAM (with PSRAM_TRACE)
            extern void PsramTraceReport();
            PsramTraceReport();
            break;
          }
          case 'J':  // Loom: the last MIDI messages in
            g_midilog_request = true;
            break;
          case 'd':  // Loom demo mode on / off: a script drives it for a video, so no blinking frame
            g_demo = !g_demo;
            Serial.printf("DEMO %s\n", g_demo ? "on" : "off");
            break;
          case 'T':  // Loom: start / stop a TAPE take (as holding A on OUTPUT)
            g_tape_request = true;
            break;
          case 'Y': case 'Z':  // Loom: the effect under the chain cursor one place right / left (as R held + turned)
            g_move_request = cmd == 'Y' ? 1 : -1;
            g_remote_at = millis() | 1;
            break;
          case ';':  // the main loop hangs on purpose (tests the hang report: it should come in ~6 s)
            Serial.println("HANG TEST");
            Serial.send_now();
            delay(100);
            while (true) {}
          case 'O':  // Loom: the dropout log (what interrupted the sound, and when)
            g_droplog_request = true;
            break;
          case 'M':  // a few MIDI notes played in, with 'U's capture (WARP, from the Mac)
            g_notes_request = 1;
            break;
          case 'm':  // ... both tracks on WARP: the output, track A and track B captured
            g_notes_request = 2;
            break;
          case 'n':  // ... the same with the plain saw (THRUMS/BASIC/BASIC_01) in both WARPs
            g_notes_request = 3;
            break;
          case 'o':  // ... track B on INPUT with a steady test tone, track A as it is (notes into its WARP)
            g_notes_request = 4;
            break;
          case 'q':  // ... the same with white noise (for filters, phasers)
            g_notes_request = 5;
            break;
#endif
#if defined(ARDUINO_TEENSY41) && defined(PRESET_BUS)
          case '?':  // the preset page open / closed (for the manual's pictures)
            if (OC::PresetBusUI::Active()) OC::PresetBusUI::Exit();
            else OC::PresetBusUI::Enter();
            Serial.printf("presets %s\n", OC::PresetBusUI::Active() ? "open" : "closed");
            break;
#endif
          case 'K':  // the crash log the firmware keeps after a crash
            for (const char* fn : {"BOOT.LOG", "CRASH.LOG"}) {
              File cl = PhzConfig::myfs.open(fn, FILE_READ);
              Serial.printf("--- %s %s ---\n", fn, cl ? "" : "(none)");
              if (!cl) continue;
              char b[64];
              int n;
              while ((n = cl.read(b, sizeof(b))) > 0) { Serial.write(b, n); delay(2); }
              cl.close();
            }
            break;
#ifdef DUAL_BOOT
          case 'v':  // restart into Phazerville
            Serial.println("Restarting into Phazerville");
            Serial.send_now();
            delay(50);
            DualBoot::SetChoice(DualBoot::kPhazerville);
            DualBoot::Restart(0);
          case 't':  // restart into the dual boot menu
            DualBoot::Restart(DualBoot::kGoMenu);
#endif
          case 'Q': {  // Loom's settings file, in hex
            File sf = PhzConfig::myfs.open("LOOM.BIN", FILE_READ);
            Serial.printf("--- LOOM.BIN %d bytes ---\n", sf ? int(sf.size()) : -1);
            if (!sf) break;
            uint8_t b[32];
            int n;
            while ((n = sf.read(b, sizeof(b))) > 0) {
              for (int i = 0; i < n; i++) Serial.printf("%02X", b[i]);
              Serial.println();
              delay(2);
            }
            sf.close();
            Serial.println("--- end ---");
            break;
          }
#endif
#ifdef PRINT_DEBUG
          case 'z':
            Serial.println("-=[ PEW PEW NERDS! ]=-");
            Serial.println("Secret Menu Options:");
            Serial.printf("'I' = Toggle App ISR [%s]\n", OC::CORE::app_isr_enabled ? "ON" : "OFF");
            Serial.printf("'D' = Toggle Display Redraw [%s]\n", OC::CORE::display_update_enabled ? "ON" : "OFF");
            Serial.printf("'L' = Toggle App Loop [%s]\n", OC::CORE::app_loop_enabled ? "ON" : "OFF");
#if defined(__IMXRT1062__)
#if defined(ARDUINO_TEENSY41)
            Serial.println("'i' = scan all i2c addresses");
#endif
            Serial.println("'l' = list all files in flash (LittleFS)");
            Serial.println("'s' = list all files on SD card");
            Serial.println("'C' = clear/reset default Config file");
            Serial.println("'F' = format/erase all LittleFS files");
#endif
            break;

          case 'I':
            OC::CORE::app_isr_enabled = !OC::CORE::app_isr_enabled;
            Serial.printf("App ISR = %s\n", OC::CORE::app_isr_enabled ? "ON" : "OFF");
            break;
          case 'D':
            OC::CORE::display_update_enabled = !OC::CORE::display_update_enabled;
            Serial.printf("Display Redraw = %s\n", OC::CORE::display_update_enabled ? "ON" : "OFF");
            break;
          case 'L':
            OC::CORE::app_loop_enabled = !OC::CORE::app_loop_enabled;
            Serial.printf("App Loop = %s\n", OC::CORE::app_loop_enabled ? "ON" : "OFF");
            break;

#if defined(__IMXRT1062__)
#if defined(ARDUINO_TEENSY41)
          case 'i':
            ScanI2C();
            break;
#endif
          case 'C':
            Serial.println("Resetting Config File!!");
            PhzConfig::clear_config();
            PhzConfig::save_config();
          case 'l':
            Serial.println(" -=- LittleFS -=- ");
            PhzConfig::listFiles();
            break;
          case 's':
            Serial.println(" -=- SD Card -=- ");
            PhzConfig::listFiles(SD);
            break;
          case 'F':
            Serial.println("!! ERASING ALL FILES on LittleFS !!");
            watchdog_feed_during([] { PhzConfig::eraseFiles(); });
            break;
#endif

            // TODO:
          case '(': OC::PresetEngine::RequestSave(0); break;
          case ')': OC::PresetEngine::RequestRecall(0); break;
          case '{': OC::PresetEngine::RequestSave(1); break;
          case '}': OC::PresetEngine::RequestRecall(1); break;
          case 'p':
            if (OC::PresetBusUI::Active()) OC::PresetBusUI::Exit();
            else OC::PresetBusUI::Enter();
            Serial.printf("PresetBusUI %s\n",
                          OC::PresetBusUI::Active() ? "open" : "closed");
            break;
          case 'b': OC::PresetBus::DebugDump(); break;
          case 'k':
            OC::PresetBus::CardServeEnable(!OC::PresetBus::CardServing());
            break;
          case 'B':
            OC::PresetBus::SetVerbose(!OC::PresetBus::Verbose());
            Serial.printf("PresetBus verbose = %d\n", OC::PresetBus::Verbose());
            break;
#endif
          // also in release builds: lets the flash script save state first
          // remote panel (testing): a short press of A / B / X / Y ('+' '-'
          // 'u' 'y'), Z ('*'), L / R push ('[' ']'), L / R encoder ('," "." / '<' '>')
          case '+': case '-': case 'u': case 'y': case '*': case '[': case ']': {
            const uint16_t c = cmd == '+' ? OC::CONTROL_BUTTON_A : cmd == '-' ? OC::CONTROL_BUTTON_B
                             : cmd == 'u' ? OC::CONTROL_BUTTON_X : cmd == 'y' ? OC::CONTROL_BUTTON_Y
                             : cmd == '*' ? OC::CONTROL_BUTTON_Z
                             : cmd == '[' ? OC::CONTROL_BUTTON_L : OC::CONTROL_BUTTON_R;
            OC::ui.Inject(UI::EVENT_BUTTON_DOWN, c, 0, 0);
            OC::ui.Inject(UI::EVENT_BUTTON_PRESS, c, 0, 0);
            break;
          }
          case ',': case '.':
            OC::ui.Inject(UI::EVENT_ENCODER, OC::CONTROL_ENCODER_L, cmd == '.' ? 1 : -1, 0);
            break;
          // two at once: '&' = A+B (link modes), '!' = Z held + L push
          // (screensaver), '%' = Z held long and let go (clock page and back)
          case '&':
            OC::ui.Inject(UI::EVENT_BUTTON_DOWN, OC::CONTROL_BUTTON_A, 0, OC::CONTROL_BUTTON_B);
            OC::ui.Inject(UI::EVENT_BUTTON_PRESS, OC::CONTROL_BUTTON_A, 0, 0);
            OC::ui.Inject(UI::EVENT_BUTTON_PRESS, OC::CONTROL_BUTTON_B, 0, 0);
            break;
          case '!':
            OC::ui.Inject(UI::EVENT_BUTTON_DOWN, OC::CONTROL_BUTTON_L, 0, OC::CONTROL_BUTTON_Z);
            break;
          case '#':  // A held down (let go with the next A press); SPOOL: saves the loop after 2 s
            OC::ui.Inject(UI::EVENT_BUTTON_DOWN, OC::CONTROL_BUTTON_A, 0, OC::CONTROL_BUTTON_A);
            break;
          case '{':  // Y held down (let go with the next Y press); Loom: saves after 2 s
            OC::ui.Inject(UI::EVENT_BUTTON_DOWN, OC::CONTROL_BUTTON_DOWN2, 0, OC::CONTROL_BUTTON_DOWN2);
            break;
          case '|':  // B held down (let go with the next B press); SPOOL: clears the loop after 3 s
            OC::ui.Inject(UI::EVENT_BUTTON_DOWN, OC::CONTROL_BUTTON_B, 0, OC::CONTROL_BUTTON_B);
            break;
          case '@':  // X held down (let go with the next X press); CARD: deletes the file after 2 s
            OC::ui.Inject(UI::EVENT_BUTTON_DOWN, OC::CONTROL_BUTTON_X, 0, OC::CONTROL_BUTTON_X);
            break;
          case '`':  // A held long and let go (TWILL: keys note only / note and strike)
            OC::ui.Inject(UI::EVENT_BUTTON_DOWN, OC::CONTROL_BUTTON_A, 0, 0);
            OC::ui.Inject(UI::EVENT_BUTTON_LONG_PRESS, OC::CONTROL_BUTTON_A, 0, 0);
            OC::ui.Inject(UI::EVENT_BUTTON_LONG_RELEASE, OC::CONTROL_BUTTON_A, 0, 0);
            break;
          case '_':  // L held long and let go (Loom: a device's trigger page)
            OC::ui.Inject(UI::EVENT_BUTTON_DOWN, OC::CONTROL_BUTTON_L, 0, 0);
            OC::ui.Inject(UI::EVENT_BUTTON_LONG_RELEASE, OC::CONTROL_BUTTON_L, 0, 0);
            break;
          case '^':  // Z held + R push (Loom <-> CARD)
            OC::ui.Inject(UI::EVENT_BUTTON_DOWN, OC::CONTROL_BUTTON_R, 0, OC::CONTROL_BUTTON_Z);
            break;
          case '%':  // Z held long (the clock page and back)
            OC::ui.Inject(UI::EVENT_BUTTON_LONG_PRESS, OC::CONTROL_BUTTON_Z, 0, 0);
            OC::ui.Inject(UI::EVENT_BUTTON_LONG_RELEASE, OC::CONTROL_BUTTON_Z, 0, 0);
            break;
          case '$':  // both encoders pushed together (the preset slots)
            OC::ui.Inject(UI::EVENT_BUTTON_DOWN, OC::CONTROL_BUTTON_R, 0, OC::CONTROL_BUTTON_L);
            OC::ui.Inject(UI::EVENT_BUTTON_PRESS, OC::CONTROL_BUTTON_R, 0, 0);
            OC::ui.Inject(UI::EVENT_BUTTON_PRESS, OC::CONTROL_BUTTON_L, 0, 0);
            break;
#ifdef ENABLE_APP_LOOM
          case 'r': {  // Loom (scripted videos): recall a preset slot, "r30" = the panel's 30
            char num[4] = {}; int n = 0;
            while (Serial.available() > 0 && isdigit(Serial.peek()) && n < 3) num[n++] = char(Serial.read());
            const int slot = atoi(num);
            if (slot >= 1 && slot <= OC::PresetEngine::kNumSlots && OC::PresetEngine::SlotUsed(uint8_t(slot - 1))) {
              OC::PresetEngine::RequestRecall(uint8_t(slot - 1));
              Serial.printf("RECALL %d\n", slot);
            } else {
              Serial.printf("RECALL %d: no such preset\n", slot);
            }
          } break;
          case '=': case ':': case 'j': case 'x': case 'f': case 'w': {
            // 'f': behind the screen (for videos), "fB/TWILL" presses its A, "fB/TWILL/KEY=B2+2" sets a value
            // 'j': jump to a device page, "jA/REPEAT/ROOM"; 'x': hold notes, captured, "x60.64.67"
            // the setting under the cursor straight to a value ('=') or mode
            // (':') given as the screen shows it: "=P20", "=3s", ":SHIFT"
            int n = 0;
            while (Serial.available() > 0 && Serial.peek() > ' ' && n < int(sizeof(g_set_text)) - 1)
              g_set_text[n++] = char(Serial.read());
            g_set_text[n] = 0;
            g_set_request = char(cmd);
          } break;
          case '~': {  // link mode straight to FREE (no TIGHT copy on the way)
            extern void (*g_loom_unlink)();
            if (g_loom_unlink) g_loom_unlink();
          } break;
#endif
          case '<': case '>':
            OC::ui.Inject(UI::EVENT_ENCODER, OC::CONTROL_ENCODER_R, cmd == '>' ? 1 : -1, 0);
            break;
          case 'g':
            SaveFromUSB();
            break;
          case 0:  // the padding after a command in the same USB report
            break;
          case 'e':  // the panel's own events, time-stamped, on / off (videos)
            OC::ui.panel_log = !OC::ui.panel_log;
            Serial.printf("EVENTS %s\n", OC::ui.panel_log ? "on" : "off");
            break;
          default:
            capreq = true;
            break;
        }
      } while (Serial.available() > 0);
      if (capreq) {
        display::frame_buffer.capture_request();
        cap_idx = 0;
      }
    }
    // the panel's events (USB 'e'): "EV <ms> <type> <control> <value>", type
    // 1 down 2 press 3 long press 4 long release 5 encoder (UI::EventType);
    // control: the UiControl bits (encoder: its turn in value)
    if (OC::ui.panel_log) {
      OC::Ui::PanelEv ev;
      while (OC::ui.PanelNext(ev))
        Serial.printf("EV %lu %u %04x %d\n", (unsigned long)ev.ms, ev.type, ev.control, ev.value);
    }

    // check for frame buffer to have capture data ready
    // as much of it as the USB send buffer takes right now (32 bytes = one
    // 64-byte packet of hex at a time), so a busy main loop doesn't make the
    // picture stutter; never waits for USB
    const uint8_t *capture_data = display::frame_buffer.captured();
    (void)cap_send_time;
    while (capture_data && Serial.availableForWrite() >= 64) {
      static const char hexd[] = "0123456789ABCDEF";
      char hx[64];
      size_t k = 0;
      bool done = false;
      for (size_t i = 0; i < 32; i++) {
        const uint8_t n = capture_data[cap_idx];
        hx[k++] = hexd[n >> 4];
        hx[k++] = hexd[n & 15];
        if (++cap_idx >= display::frame_buffer.kFrameSize) { done = true; break; }
      }
      Serial.write(hx, k);
      if (done) {
        Serial.println();
        Serial.flush();
        cap_idx = 0;
        display::frame_buffer.capture_retire();
        break;
      }
    }

  }
}


