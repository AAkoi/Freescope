"""Encode independent serial frames and modulate them into deterministic Q8.8 captures."""

from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import json
from pathlib import Path
import random


FS = 1_000_000
START, STOP, RESTART, BREAK, SYNC, ADDRESS, DATA, ACK, NACK, WORD, FRAME, ERROR = range(12)
(FRAMING, PARITY, BREAK_ERR, GLITCH, MISSING_STOP, UNEXPECTED_START, INCOMPLETE, ABORT,
 STUFF, CRC, FORM, NACK_ERR, SYNC_ERR, PID, CHECKSUM, AUTO_BAUD, ARBITRATION) = (
    1 << i for i in range(17)
)


def event(kind, value=0, aux=0, address=0, dlc=0, errors=0):
    return [kind, value, aux, address, dlc, errors]


@dataclass
class Vector:
    name: str
    bus: str
    config: tuple
    signals: list
    expected: list
    baud: float = 0


def bits(value, width, msb=False):
    digits = [(value >> i) & 1 for i in range(width)]
    return digits[::-1] if msb else digits


def serial(value, width=8, msb=False, parity=0, stops=1, faults=0):
    data = bits(value, width, msb)
    check = [sum(data) % 2, 1 - sum(data) % 2, 1, 0]
    parity_bits = [check[parity - 1] ^ bool(faults & PARITY)] if parity else []
    return [(0, 1), *((b, 1) for b in data + parity_bits), (int(not faults & FRAMING), stops)]


def analog(segments, seed):
    """Each edge has bounded jitter and a finite linear slew over five samples."""
    timing = random.Random(831)
    noise = random.Random(seed)
    cursor = 0.0
    first = segments[0][0]
    previous = first
    edges = []
    for level, length in segments:
        if level != previous:
            edges.append((cursor + timing.uniform(-0.8, 0.8), level))
        cursor += length
        previous = level
    output = []
    level = previous = first
    edge = 0
    start = -10.0
    for i in range(round(cursor)):
        if edge < len(edges) and i >= edges[edge][0]:
            start, target = edges[edge]
            previous, level = level, target
            edge += 1
        fraction = min(1.0, (i - start) / 5.0)
        signal = previous + (level - previous) * fraction
        output.append(round((2 * signal - 1) * 12000 + noise.uniform(-550, 550)))
    return output


def uart_case(name, value, width=8, parity=0, stop=0, inverted=False, msb=False,
              auto=False, faults=0, point=0.5, period=40):
    if faults == BREAK_ERR:
        body, expected = [(0, 17)], event(BREAK, errors=faults)
    elif faults == GLITCH:
        body, expected = [(0, 0.25)], event(ERROR, errors=faults)
    else:
        body = serial(value, width, msb, parity, 1 + stop / 2, faults)
        expected = event(DATA, value, dlc=width, errors=faults)
    signal = [(int(level) ^ inverted, time * period) for level, time in [(1, 3), *body, (1, 3)]]
    return Vector(name, "uart", (FS / period, point, width, parity, stop, int(inverted),
                                  int(msb), int(auto)), [signal], [expected], FS / period)


def i2c_case(name, ten_bit_address=None, nack=False, stop=True, interrupt=False):
    signals = [[], []]
    expected = []

    def hold(data, clock):
        signals[0].append((data, 16))
        signals[1].append((clock, 16))

    def start(repeated=False, errors=0):
        if repeated:
            hold(1, 0)
        hold(1, 1)
        hold(0, 1)
        expected.append(event(RESTART if repeated else START, errors=errors))
        hold(0, 0)

    def byte(value, acknowledge=True):
        for data in [*bits(value, 8, True), int(not acknowledge)]:
            hold(data, 0)
            hold(data, 1)
            hold(data, 0)

    def ack(address, yes=True):
        expected.append(event(ACK if yes else NACK, int(yes), address=address,
                              errors=0 if yes else NACK_ERR))

    start()
    ten_bit = ten_bit_address is not None
    address = ten_bit_address if ten_bit else 0x00
    if ten_bit:
        header = 0xF0 | ((address >> 7) & 6)
        byte(header)
        ack(address & 0x300)
        byte(address & 255)
        expected.append(event(ADDRESS, address, address=address))
        ack(address)
        start(True)
        byte(header | 1)
        expected.append(event(ADDRESS, address, 1, address))
        ack(address)
    else:
        byte(address << 1)
        expected.append(event(ADDRESS, address, address=address))
        ack(address)
    if interrupt:
        hold(0, 0)
        hold(0, 1)
        hold(0, 0)
        start(True, UNEXPECTED_START)
        byte(0x72)
        address = 0x39
        expected.append(event(ADDRESS, address, address=address))
        ack(address)
    byte(0xC7, not nack)
    expected.append(event(DATA, 0xC7, int(ten_bit), address, 1))
    ack(address, not nack)
    if stop:
        hold(0, 0)
        hold(0, 1)
        hold(1, 1)
        expected.append(event(STOP, address=address))
    else:
        expected.append(event(ERROR, address=address, errors=MISSING_STOP))
    return Vector(name, "i2c", (0,) * 8, signals, expected)


def spi_case(name, mode, width, lsb=False, active_high=False, incomplete=0, cs=True):
    signals = [[], [], [], []]
    idle = mode >> 1
    tx = 0xD4AD3E92 & ((1 << width) - 1)
    rx = 0x2B82F5C3 & ((1 << width) - 1)

    def hold(clk, mo, mi, select, length=18):
        for signal, level in zip(signals, [clk, mo, mi, select]):
            signal.append((level, length))

    hold(idle, 0, 0, not active_high)
    hold(idle, 0, 0, active_high)
    tx_bits = bits(tx, width, not lsb)[:incomplete or width]
    rx_bits = bits(rx, width, not lsb)[:incomplete or width]
    previous_mo = previous_mi = 0
    for mo, mi in zip(tx_bits, rx_bits):
        if mode & 1:
            hold(1 - idle, previous_mo, previous_mi, active_high, 8)
            hold(1 - idle, mo, mi, active_high)
            hold(idle, mo, mi, active_high)
        else:
            hold(idle, mo, mi, active_high)
            hold(1 - idle, mo, mi, active_high)
            hold(idle, mo, mi, active_high, 8)
        previous_mo, previous_mi = mo, mi
    hold(idle, previous_mo, previous_mi, not active_high, 100)
    errors = (INCOMPLETE | (ABORT if cs else 0)) if incomplete else 0
    order = (lambda digits: digits[::-1]) if lsb else (lambda digits: digits)
    decoded = [int("".join(map(str, order(digits))), 2) for digits in (tx_bits, rx_bits)]
    return Vector(name, "spi", (0, 0, mode, width, int(active_high), int(not lsb), 70, 0),
                  signals if cs else signals[:3],
                  [event(ERROR if incomplete else WORD, *decoded, dlc=incomplete or width, errors=errors)])


def can_crc(message):
    # Polynomial long division over GF(2) with 15 appended zero bits.
    dividend = int("".join(map(str, message)), 2) << 15
    polynomial = (1 << 15) | 0x4599
    while dividend.bit_length() > 15:
        dividend ^= polynomial << (dividend.bit_length() - 16)
    return bits(dividend, 15, True)


def can_case(name, address, payload=(), extended=False, remote=False, dlc=None,
             errors=0, inverted=False, drift=0, bad_eof=False):
    dlc = len(payload) if dlc is None else dlc
    header = [0]
    if extended:
        header += bits(address >> 18, 11, True) + [1, 1] + bits(address, 18, True)
        header += [int(remote), 0, 0]
    else:
        header += bits(address, 11, True) + [int(remote), 0, 0]
    body = header + bits(dlc, 4, True)
    for byte in payload:
        body += bits(byte, 8, True)
    crc = can_crc(body)
    if errors & CRC:
        crc[-1] ^= 1
    stuffed = []
    for bit in body + crc:
        stuffed.append(bit)
        if stuffed[-5:] == [bit] * 5:
            stuffed.append(bit if errors & STUFF else 1 - bit)
            if errors & STUFF:
                break
    attr = int(extended) | (int(remote) << 1)
    if errors & STUFF:
        # This vector places the first stuffing violation within the base ID.
        expected = [event(ERROR, errors=STUFF)]
    else:
        stuffed += [int(not (errors & FORM and not bad_eof)), int(bool(errors & NACK_ERR)), 1]
        stuffed += [1] * 6 + [int(not bad_eof)]
        expected = [event(DATA, byte, i, address, 1) for i, byte in enumerate(payload)]
        expected.append(event(FRAME, int.from_bytes(bytes(payload[:4]), "big"), attr, address, dlc, errors))
    period = 48
    signal = [(1 ^ inverted, period * 4)]
    signal += [(bit ^ inverted, period + drift) for bit in stuffed]
    signal.append((1 ^ inverted, period * 15))
    signals = [signal]
    if errors & ARBITRATION:
        # The local transmitter and winner send SOF together. A local ID
        # with the first ID bit set loses to the dominant first ID bit.
        assert not stuffed[1]
        signals.append([*signal[:2], *((1 ^ inverted, duration) for _, duration in signal[2:])])
    return Vector(name, "can", (FS / period, 0.75, int(inverted), 0, 0, 0, 0, 0),
                  signals, expected, FS / period)


def lin_case(name, address, payload, version, faults=0, period=48, auto=True):
    i = bits(address, 6)
    protected = address | ((i[0] ^ i[1] ^ i[2] ^ i[4]) << 6)
    protected |= ((1 ^ i[1] ^ i[3] ^ i[4] ^ i[5]) << 7)
    if faults & PID:
        protected ^= 0x80
    addends = list(payload)
    if version and address not in (0x3C, 0x3D):
        addends.append(protected)
    total = sum(addends)
    check = 255 - ((total - 1) % 255 + 1 if total else 0)
    if faults & CHECKSUM:
        check ^= 1
    sync = 0xD5 if faults & SYNC_ERR else 0x55
    symbols = [(1, 3), (0, 14), (1, 1.5), *serial(sync)]
    expected = [event(BREAK), event(SYNC, sync, errors=faults & SYNC_ERR)]
    if not faults & SYNC_ERR:
        symbols += [(1, 0.35), *serial(protected)]
        expected.append(event(ADDRESS, protected, address=address, errors=faults & PID))
        for index, byte in enumerate(payload):
            symbols += [(1, 0.35), *serial(byte)]
            expected.append(event(DATA, byte, index, address, 1))
        symbols += [(1, 0.35), *serial(check, faults=faults & FRAMING)]
        expected.append(event(FRAME, int.from_bytes(bytes(payload[:4]), "big"), protected,
                              address, len(payload), faults))
    symbols.append((1, 2))
    return Vector(name, "lin", (FS / 48, 0, int(auto), version, len(payload), 0, 0, 0),
                  [[(level, length * period) for level, length in symbols]], expected,
                  0 if faults & SYNC_ERR and auto else FS / (period if auto else 48))


def vectors():
    return [
        uart_case("uart_auto_8n1", 0x55, auto=True),
        uart_case("uart_inverted_9o2_msb", 0x175, 9, 2, 2, True, True, point=0.68, period=35.5),
        uart_case("uart_5m15", 0x15, 5, 3, 1),
        uart_case("uart_7s1", 0x4B, 7, 4),
        uart_case("uart_even", 0xCB, parity=1),
        uart_case("uart_parity", 0x4B, parity=1, faults=PARITY),
        uart_case("uart_framing", 0xB3, faults=FRAMING),
        uart_case("uart_break", 0, faults=BREAK_ERR),
        uart_case("uart_glitch", 0, faults=GLITCH),
        i2c_case("i2c_address_zero"),
        i2c_case("i2c_10bit_restart_nack", ten_bit_address=0x2A5, nack=True),
        i2c_case("i2c_10bit_low_address", ten_bit_address=0x35),
        i2c_case("i2c_missing_stop", stop=False),
        i2c_case("i2c_unexpected_start", interrupt=True),
        spi_case("spi_mode0", 0, 4),
        spi_case("spi_mode1_active_high", 1, 8, active_high=True),
        spi_case("spi_mode2_lsb", 2, 32, lsb=True),
        spi_case("spi_mode3", 3, 12),
        spi_case("spi_cs_abort", 1, 8, incomplete=5),
        spi_case("spi_idle_timeout", 0, 8, incomplete=3, cs=False),
        can_case("can_standard_dlc0", 0x123),
        can_case("can_standard_data", 0x261, [0x10, 0x00, 0x11]),
        can_case("can_extended_8bytes_drift", 0x1CE83E35, range(8), True, inverted=True, drift=0.3),
        can_case("can_extended_remote", 0x1551234, extended=True, remote=True, dlc=8),
        can_case("can_standard_remote", 0x20, remote=True, dlc=5),
        can_case("can_stuff_error", 0, errors=STUFF),
        can_case("can_crc_error", 0x714, [0xB9], errors=CRC),
        can_case("can_nack", 0x321, [0x03], errors=NACK_ERR),
        can_case("can_arbitration_lost", 0x111, [0x23], errors=ARBITRATION),
        can_case("can_bad_delimiter", 0x32, [0xE9], errors=FORM),
        can_case("can_bad_eof", 0x42, [0x9E], errors=FORM, bad_eof=True),
        lin_case("lin_classic", 0x12, [0xB3, 0xB8], 0, auto=False),
        lin_case("lin_enhanced_drift", 0x35, [0, 3, 128, 245, 11, 33, 7, 5], 1, period=53),
        lin_case("lin_diagnostic_classic", 0x3D, [0xAA], 1),
        lin_case("lin_pid_parity", 0x11, [0x8A], 1, PID, period=43),
        lin_case("lin_checksum", 0x2B, [0xFF, 0xFF, 0x39], 1, CHECKSUM),
        lin_case("lin_framing", 0x04, [0x71], 1, FRAMING),
        lin_case("lin_bad_sync", 0x04, [0x71], 1, SYNC_ERR, auto=False),
    ]


def generate():
    result = []
    for index, vector in enumerate(vectors()):
        record = asdict(vector)
        record["signals"] = [analog(signal, 598 + index * 4 + channel)
                             for channel, signal in enumerate(vector.signals)]
        result.append(record)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.write_text(json.dumps(generate()) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
