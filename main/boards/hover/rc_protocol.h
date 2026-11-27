#ifndef _HOVER_RC_PROTOCOL_H_
#define _HOVER_RC_PROTOCOL_H_

// ============================================================================
// Wire-compatible port of forgevolt/Transmitter (RCProtocol.h v1) and
// forgevolt/ESPNowUtilities (ESPNowUtilities.h v1) for native ESP-IDF.
//
// Repository: https://github.com/forgevolt/Transmitter
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <esp_now.h>

namespace forgevolt {

// ---- Transport Layer (ESPNowUtilities.h) -----------------------------------

static constexpr uint8_t cLinkProtocolVersion = 1;
static constexpr uint8_t cAppMsgTypeFirst     = 0xA3;
static constexpr size_t  cNameLen             = 16;
static constexpr uint8_t cDefaultWifiChannel  = 1;
static constexpr uint32_t cPeerTimeoutMs      = 1000;

static constexpr uint8_t cBroadcastAddress[6] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
};

enum EMsgType : uint8_t {
    ePairingRequest  = 0xA1,
    ePairingResponse = 0xA2,
};

struct __attribute__((packed)) PairingRequestData {
    uint8_t msgType         = ePairingRequest;
    uint8_t protocolVersion = cLinkProtocolVersion;
    uint8_t device          = 0;
    char    name[cNameLen]  = {};
};

struct __attribute__((packed)) PairingResponseData {
    uint8_t msgType         = ePairingResponse;
    uint8_t protocolVersion = cLinkProtocolVersion;
    uint8_t device          = 0;
    char    name[cNameLen]  = {};
};

static_assert(sizeof(PairingRequestData)  == 19, "PairingRequestData wire format mismatch");
static_assert(sizeof(PairingResponseData) == 19, "PairingResponseData wire format mismatch");

// ---- Application Layer (RCProtocol.h) --------------------------------------

static constexpr uint8_t cAppProtocolVersion = 1;

enum EAppMsgType : uint8_t {
    eTransmitter = cAppMsgTypeFirst,  // 0xA3
    eTelemetry,                       // 0xA4
};

enum EDeviceType : uint8_t {
    eUndefined       = 0,
    eTransmitter1Joy = 1,
    eTransmitter2Joy = 2,
    eHexapod         = 3,
    eBalancingCube   = 4,
};

static constexpr int   cJoystickMin = -1000;
static constexpr int   cJoystickMax =  1000;
static constexpr float cIMUAngleMin = -180.0f;
static constexpr float cIMUAngleMax =  180.0f;

static constexpr size_t cNumSwitches = 4;
static constexpr size_t cNumButtons  = 2;
static constexpr size_t cNumMessages = 4;
static constexpr size_t cLabelLen    = 16;

struct __attribute__((packed)) TransmitterData {
    uint8_t msgType         = eTransmitter;
    uint8_t protocolVersion = cAppProtocolVersion;

    // Left and right 3-axis joysticks in [-1000, +1000]
    int16_t joyLX = 0, joyLY = 0, joyLZ = 0;
    int16_t joyRX = 0, joyRY = 0, joyRZ = 0;

    // Non-zero = pressed
    uint8_t joyLBtn = 0, joyRBtn = 0;

    // Physical switches S1..S4 (S1 opens transmitter menu)
    uint8_t switch1 = 0, switch2 = 0, switch3 = 0, switch4 = 0;

    // Transmitter MPU-6050 tilt angles in degrees [-180, +180]
    float angleX = 0.0f, angleY = 0.0f;
};

struct __attribute__((packed)) TelemetryData {
    uint8_t msgType         = eTelemetry;
    uint8_t protocolVersion = cAppProtocolVersion;

    char switchLabels[cNumSwitches][cLabelLen] = {};
    char btnLabels[cNumButtons][cLabelLen]     = {};
    char messages[cNumMessages][2][cLabelLen]  = {};
};

static_assert(sizeof(TransmitterData) ==  28, "TransmitterData wire format mismatch");
static_assert(sizeof(TelemetryData)   == 226, "TelemetryData wire format mismatch");

#ifdef ESP_NOW_MAX_DATA_LEN_V2
static_assert(sizeof(TelemetryData) <= ESP_NOW_MAX_DATA_LEN_V2, "TelemetryData exceeds ESP-NOW v2 max");
#else
static_assert(sizeof(TelemetryData) <= ESP_NOW_MAX_DATA_LEN, "TelemetryData exceeds ESP-NOW max");
#endif

}  // namespace forgevolt

#endif  // _HOVER_RC_PROTOCOL_H_
