/* GUID storage for the Core Audio API.
 *
 * The modern Windows SDK only *declares* the Core Audio interface/class GUIDs
 * for C (EXTERN_C const IID ...) and provides the value via a C++-only
 * DECLSPEC_UUID attribute, so <initguid.h> cannot define them. We define them
 * here by value. The property keys (PKEY_*) DO use DEFINE_PROPERTYKEY, which
 * honors INITGUID, so including the devpkey header here defines those. */
#include <windows.h>
#include <initguid.h>
#include <propkeydef.h>   /* DEFINE_PROPERTYKEY (honors INITGUID) */
#include <functiondiscoverykeys_devpkey.h>

/* Values taken from the DECLSPEC_UUID attributes in mmdeviceapi.h/audioclient.h. */
DEFINE_GUID(CLSID_MMDeviceEnumerator, 0xBCDE0395,0xE52F,0x467C,0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E);
DEFINE_GUID(IID_IMMDeviceEnumerator,  0xA95664D2,0x9614,0x4F35,0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6);
DEFINE_GUID(IID_IAudioClient,         0x1CB9AD4C,0xDBFA,0x4C32,0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2);
DEFINE_GUID(IID_IAudioCaptureClient,  0xC8ADBD64,0xE71E,0x48A0,0xA4,0xDE,0x18,0x5C,0x39,0x5C,0xD3,0x17);

/* KSDATAFORMAT_SUBTYPE_IEEE_FLOAT is a macro in ksmedia.h; use our own name. */
DEFINE_GUID(XH_SUBTYPE_IEEE_FLOAT,    0x00000003,0x0000,0x0010,0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71);
