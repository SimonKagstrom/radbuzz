#pragma once

#include "king_shark_packet_protocol_state_machine_base.hh"

#include <array>
#include <etl/queue.h>
#include <etl/vector.h>
#include <optional>
#include <span>

class KingSharkPacketProtocol
    : public KingSharkPacketProtocolStateMachineBase<KingSharkPacketProtocol>
{
public:
    std::optional<std::span<const uint8_t>> BuildTxPacket(uint8_t command,
                                                          std::span<const uint8_t> payload);

    void PushData(std::span<const uint8_t> data);

    // Return a payload if a full and valid packet has been received. The payload is valid until
    // the next call to Poll()
    std::optional<std::span<const uint8_t>> Poll();

private:
    friend KingSharkPacketProtocolStateMachineBase;

    // KingSharkPacketProtocolBase, see king_shark_packet_protocol.md
    Header0::Next Evaluate(Header0&);
    Header1::Next Evaluate(Header1&);
    Command::Next Evaluate(Command&);
    Length::Next Evaluate(Length&);
    Data::Next Evaluate(Data&);
    Checksum0::Next Evaluate(Checksum0&);
    Checksum1::Next Evaluate(Checksum1&);
    Footer0::Next Evaluate(Footer0&);
    Footer1::Next Evaluate(Footer1&);
    Complete::Next Evaluate(Complete&);

    void Exit(Header0&);
    void Exit(Header1&);
    void Enter(Command&);
    void Exit(Command&);
    void Exit(Length&);
    void Exit(Data&);
    void Exit(Checksum0&);
    void Exit(Checksum1&);
    void Exit(Footer0&);
    void Exit(Footer1&);
    void Exit(Complete&);

    // The next byte, without consuming it
    std::optional<uint8_t> PeekByte() const;
    uint8_t ConsumeByte();

    std::array<uint8_t, 2> CalculateChecksum(std::span<const uint8_t> data) const;

    etl::vector<uint8_t, 128> m_transmit_buffer;
    etl::queue<uint8_t, 128> m_receive_buffer;
    // 0x16, command, length and up to 255 bytes of data
    etl::vector<uint8_t, 3 + 255> m_data_buffer;
    std::array<uint8_t, 2> m_checksum {};
    uint8_t m_length {0};
    bool m_packet_returned {false};
};
