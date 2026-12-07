// To give your project a unique name, this code must be
// placed into a .c file (its own tab).  It can not be in
// a .cpp file or your main sketch (the .ino file).

#include "usb_names.h"

// Edit these lines to create your own name.  The length must
// match the number of characters in your custom name.

#ifdef LOOM_ONLY
// LOOM builds: the module shows up as LOOM (USB, MIDI port, card mode)
#define MIDI_NAME {'L','O','O','M'}
#define MIDI_NAME_LEN 4
#else
#define MIDI_NAME {'P','h','a','z','e','r','v','i','l','l','e'}
#define MIDI_NAME_LEN 11
#endif

// Do not change this part.  This exact format is required by USB.

struct usb_string_descriptor_struct usb_string_product_name = {
        2 + MIDI_NAME_LEN * 2,
        3,
        MIDI_NAME
};

#ifdef LOOM_ONLY
// LOOM builds: the maker the computer shows is NLM, not Teensyduino
struct usb_string_descriptor_struct usb_string_manufacturer_name = {
        2 + 3 * 2,
        3,
        {'N','L','M'}
};
#endif
