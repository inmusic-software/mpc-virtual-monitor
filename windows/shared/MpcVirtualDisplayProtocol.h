//==============================================================================
// MpcVirtualDisplayProtocol.h
// Copyright 2026 inMusic Brands
// SPDX-License-Identifier: GPL-3.0-or-later
//==============================================================================
//
// The contract between the MPC Virtual Display app and its display driver:
//
//   * The driver (an IddCx indirect display driver) registers a device
//     interface, MPCVD_INTERFACE_GUID. The app opens it with CreateFile.
//   * IOCTL_MPCVD_ADD_MONITOR plugs in one virtual monitor of the given size.
//     IOCTL_MPCVD_REMOVE_MONITOR unplugs it.
//   * The app sends IOCTL_MPCVD_PING at least every MPCVD_PING_INTERVAL_MS.
//     If pings stop for MPCVD_PING_TIMEOUT_MS (the app crashed, or was killed),
//     the driver unplugs the monitor by itself.
//
// The monitor's EDID carries the manufacturer "MPC" and product code
// MPCVD_EDID_PRODUCT_CODE, so its PnP hardware id is "MPC5644". That is how
// the app finds the monitor among the system's displays.
//
// Header-only and dependency-free apart from <windows.h> and <winioctl.h>, so
// that both the driver and the app can include it.

#pragma once

#include <windows.h>
#include <winioctl.h>

#include <stdint.h>
#include <string.h>

// {3A8DA358-EC27-4493-9763-E79B2D970B5B}
static const GUID MPCVD_INTERFACE_GUID =
    {0x3a8da358, 0xec27, 0x4493, {0x97, 0x63, 0xe7, 0x9b, 0x2d, 0x97, 0x0b, 0x5b}};

/// Bump when the IOCTLs or their structures change incompatibly.
#define MPCVD_PROTOCOL_VERSION 1u

#define MPCVD_PING_INTERVAL_MS 1000u
#define MPCVD_PING_TIMEOUT_MS 5000u

/// Hardware id of the root-enumerated device the driver binds to.
#define MPCVD_HARDWARE_ID L"Root\\MpcVirtualDisplay"

/// EDID identity of the virtual monitor (PnP id "MPC5644").
#define MPCVD_EDID_MANUFACTURER "MPC"
#define MPCVD_EDID_PRODUCT_CODE 0x5644u
#define MPCVD_MONITOR_PNP_ID L"MPC5644"

/// Out: MpcvdVersion.
#define IOCTL_MPCVD_GET_VERSION                                                                    \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900, METHOD_BUFFERED, FILE_ANY_ACCESS)
/// In: MpcvdAddMonitor. Replaces the monitor if one is already plugged in.
#define IOCTL_MPCVD_ADD_MONITOR                                                                    \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x901, METHOD_BUFFERED, FILE_ANY_ACCESS)
/// No buffers.
#define IOCTL_MPCVD_REMOVE_MONITOR                                                                 \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x902, METHOD_BUFFERED, FILE_ANY_ACCESS)
/// No buffers.
#define IOCTL_MPCVD_PING CTL_CODE(FILE_DEVICE_UNKNOWN, 0x903, METHOD_BUFFERED, FILE_ANY_ACCESS)

#pragma pack(push, 4)

typedef struct MpcvdVersion
{
    uint32_t protocol_version; ///< MPCVD_PROTOCOL_VERSION of the driver
} MpcvdVersion;

typedef struct MpcvdAddMonitor
{
    uint32_t struct_size; ///< sizeof(MpcvdAddMonitor)
    uint32_t width;       ///< Pixels (e.g. 1280)
    uint32_t height;      ///< Pixels (e.g. 800)
    uint32_t serial;      ///< Goes into the EDID; lets Windows remember the arrangement
    char name[14];        ///< Monitor name for the EDID (13 characters at most), NUL terminated
} MpcvdAddMonitor;

#pragma pack(pop)

/// The size of a base EDID block.
#define MPCVD_EDID_SIZE 128

/// Builds a 128-byte EDID 1.3 block for a width x height, 60 Hz monitor named
/// `name` (at most 13 characters are used). The physical size is that of a 7"
/// 16:10 panel, like the MPC screens.
static inline void mpcvd_build_edid(uint8_t edid[MPCVD_EDID_SIZE],
                                    uint32_t width,
                                    uint32_t height,
                                    uint32_t serial,
                                    const char *name)
{
    memset(edid, 0, MPCVD_EDID_SIZE);

    static const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
    memcpy(edid, header, sizeof(header));

    // Manufacturer: three 5-bit letters, big-endian.
    const char *m = MPCVD_EDID_MANUFACTURER;
    const uint16_t mfg = (uint16_t) (((m[0] - '@') << 10) | ((m[1] - '@') << 5) | (m[2] - '@'));
    edid[8] = (uint8_t) (mfg >> 8);
    edid[9] = (uint8_t) (mfg & 0xff);
    edid[10] = (uint8_t) (MPCVD_EDID_PRODUCT_CODE & 0xff);
    edid[11] = (uint8_t) (MPCVD_EDID_PRODUCT_CODE >> 8);
    edid[12] = (uint8_t) (serial & 0xff);
    edid[13] = (uint8_t) ((serial >> 8) & 0xff);
    edid[14] = (uint8_t) ((serial >> 16) & 0xff);
    edid[15] = (uint8_t) ((serial >> 24) & 0xff);
    edid[16] = 1;           // Week of manufacture
    edid[17] = 2026 - 1990; // Year of manufacture
    edid[18] = 1;           // EDID 1.3
    edid[19] = 3;
    edid[20] = 0x80; // Digital input
    edid[21] = 15;   // 15 x 10 cm
    edid[22] = 10;
    edid[23] = 120;  // Gamma 2.2
    edid[24] = 0x0a; // RGB colour; preferred timing is the first detailed timing

    // sRGB chromaticity.
    static const uint8_t chroma[10] = {0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54};
    memcpy(edid + 25, chroma, sizeof(chroma));

    // No established timings (35-37); standard timings unused (38-53).
    for (int i = 38; i < 54; ++i)
        edid[i] = 0x01;

    // Detailed timing 1 (54-71): reduced blanking, 60 Hz.
    {
        const uint32_t hblank = 160, hfront = 48, hsync = 32;
        const uint32_t vblank = height / 30 > 23 ? height / 30 : 23, vfront = 3, vsync = 6;
        const uint32_t htotal = width + hblank, vtotal = height + vblank;
        const uint32_t clock10khz = (htotal * vtotal * 60 + 5000) / 10000;
        const uint32_t hmm = 154, vmm = 96;
        uint8_t *d = edid + 54;
        d[0] = (uint8_t) (clock10khz & 0xff);
        d[1] = (uint8_t) (clock10khz >> 8);
        d[2] = (uint8_t) (width & 0xff);
        d[3] = (uint8_t) (hblank & 0xff);
        d[4] = (uint8_t) (((width >> 8) & 0x0f) << 4 | ((hblank >> 8) & 0x0f));
        d[5] = (uint8_t) (height & 0xff);
        d[6] = (uint8_t) (vblank & 0xff);
        d[7] = (uint8_t) (((height >> 8) & 0x0f) << 4 | ((vblank >> 8) & 0x0f));
        d[8] = (uint8_t) (hfront & 0xff);
        d[9] = (uint8_t) (hsync & 0xff);
        d[10] = (uint8_t) ((vfront & 0x0f) << 4 | (vsync & 0x0f));
        d[11] = (uint8_t) (((hfront >> 8) & 3) << 6 | ((hsync >> 8) & 3) << 4 | ((vfront >> 4) & 3) << 2
                           | ((vsync >> 4) & 3));
        d[12] = (uint8_t) (hmm & 0xff);
        d[13] = (uint8_t) (vmm & 0xff);
        d[14] = (uint8_t) (((hmm >> 8) & 0x0f) << 4 | ((vmm >> 8) & 0x0f));
        d[17] = 0x1e; // Digital separate sync, +hsync, +vsync
    }

    // Descriptor 2 (72-89): monitor name.
    {
        uint8_t *d = edid + 72;
        d[3] = 0xfc;
        int i = 0;
        for (; i < 13 && name && name[i]; ++i)
            d[5 + i] = (uint8_t) name[i];
        if (i < 13)
            d[5 + i++] = 0x0a;
        for (; i < 13; ++i)
            d[5 + i] = 0x20;
    }

    // Descriptor 3 (90-107): range limits, 50-75 Hz, 30-80 kHz, 150 MHz.
    {
        static const uint8_t range[18] = {0x00, 0x00, 0x00, 0xfd, 0x00, 50,   75,   30,   80,
                                          15,   0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20};
        memcpy(edid + 90, range, sizeof(range));
    }

    // Descriptor 4 (108-125): dummy.
    edid[111] = 0x10;

    edid[126] = 0; // No extension blocks

    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i)
        sum = (uint8_t) (sum + edid[i]);
    edid[127] = (uint8_t) (0x100 - sum);
}

/// Reads the active size from an EDID's first detailed timing. Returns 0 if the
/// block is not a valid EDID.
static inline int mpcvd_parse_edid_size(const uint8_t *edid,
                                        size_t size,
                                        uint32_t *width,
                                        uint32_t *height)
{
    static const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
    if (!edid || size < MPCVD_EDID_SIZE || memcmp(edid, header, sizeof(header)) != 0)
        return 0;

    uint8_t sum = 0;
    for (int i = 0; i < MPCVD_EDID_SIZE; ++i)
        sum = (uint8_t) (sum + edid[i]);
    if (sum != 0)
        return 0;

    const uint8_t *d = edid + 54;
    if (d[0] == 0 && d[1] == 0)
        return 0; // Not a detailed timing
    *width = (uint32_t) d[2] | ((uint32_t) (d[4] >> 4) << 8);
    *height = (uint32_t) d[5] | ((uint32_t) (d[7] >> 4) << 8);
    return *width > 0 && *height > 0;
}
