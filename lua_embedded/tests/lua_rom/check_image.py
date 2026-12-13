#!/usr/bin/env python3
"""Check the exported ROM image independently of host/native C layouts."""
import pathlib
import struct
import subprocess
import sys
import tempfile


def fletcher(data):
    assert len(data) % 2 == 0
    a = b = 0xffff
    for (word,) in struct.iter_unpack('<H', data):
        a += word
        b += a
        a = (a & 0xffff) + (a >> 16)
        b = (b & 0xffff) + (b >> 16)
    a = (a & 0xffff) + (a >> 16)
    b = (b & 0xffff) + (b >> 16)
    return (b << 16) | a


def check(data, image_base):
    payload_base = image_base + 1024
    magic, version, size, seed, abi, root, buckets, nb = struct.unpack_from('<8I', data)
    assert magic == 0x544f4952 and len(data) == 1024 + size
    assert seed == fletcher(data[:12])
    assert (abi, root) == (0x50304, payload_base)
    assert data[32:1024] == bytes(1024-32)
    payload = data[1024:]

    def offset(address, length):
        assert address % 4 == 0 and payload_base <= address <= payload_base + size - length
        return address - payload_base

    def u32(at):
        return struct.unpack_from('<I', payload, at)[0]

    def array(address, count, width):
        assert count < 0x80000000
        if count:
            return offset(address, count * width)
        assert address == 0
        return 0

    def addresses(address, count):
        return struct.unpack_from(f'<{count}I', payload, array(address,count,4)) if count else ()

    # Traverse exported references independently; no validation directories exist.
    pool, hashes, short, protos, constants = {}, {}, set(), set(), []

    def string(address):
        if not address or address in pool:
            return
        at = offset(address,16)
        nxt, tag, marked, extra, shrlen, h, tail = struct.unpack_from('<IBBBBII', payload,at)
        assert nxt == 0 and marked == 20 and tag in (4,20)
        length = shrlen if tag == 4 else tail
        assert (tag == 4) == (length <= 40)
        offset(address,16+length+1)
        value = payload[at+16:at+16+length]
        assert payload[at+16+length] == 0 and value not in pool.values()
        computed = seed ^ length
        step = (length >> 5) + 1
        for left in range(length,step-1,-step):
            computed ^= (computed << 5) + (computed >> 2) + value[left-1]
            computed &= 0xffffffff
        assert h == computed
        if tag == 20:
            assert extra == 1
        else:
            short.add(address)
        pool[address], hashes[address] = value, h

    def proto(address, parent=None):
        assert address not in protos
        protos.add(address)
        at = offset(address,80)
        nxt, tag, marked, params, vararg, stack = struct.unpack_from('<IBBBBB',payload,at)
        assert nxt == 0 and tag == 9 and marked == 20 and params <= stack and vararg <= 1
        nu, nk, nc, nl, np, nv, first, last, k, code, children, lines, locals_, up, cache, source, gc = struct.unpack_from('<17I',payload,at+12)
        assert cache == gc == 0 and nu <= 255 and nc > 0 and stack >= 2 and nl in (0,nc)
        for pointer, count, width in ((k,nk,8),(code,nc,4),(children,np,4),(lines,nl,4),(locals_,nv,12),(up,nu,8)):
            array(pointer,count,width)
        string(source)
        for i in range(nk):
            bits, t = struct.unpack_from('<2I',payload,k-payload_base+i*8)
            assert t in (0,1,3,19,68,84)
            if t in (68,84):
                string(bits)
                assert payload[bits-payload_base+4] == t-64
                constants.append(pool[bits])
        for i in range(nu):
            name, instack, idx = struct.unpack_from('<IBB',payload,up-payload_base+i*8)
            string(name)
            if parent:
                assert instack in (0,1) and idx < (parent[0] if instack else parent[1])
        for i in range(nv):
            name, start, end = struct.unpack_from('<3I',payload,locals_-payload_base+i*12)
            string(name)
            assert start <= end <= nc
        for child in addresses(children,np):
            assert child > address
            proto(child,(stack,nu))

    proto(root)
    assert nb and nb & (nb-1) == 0
    chained = set()
    for index, address in enumerate(addresses(buckets,nb)):
        prev = 0x100000000
        while address:
            assert address in short and address not in chained and address < prev
            assert hashes[address] & (nb-1) == index
            chained.add(address)
            prev = address
            address = u32(address-payload_base+12)
    assert chained == short
    return pool, constants, len(protos), size


def main():
    exporter = str(pathlib.Path(sys.argv[1]).resolve())
    root = pathlib.Path(__file__).resolve().parents[3]
    with tempfile.TemporaryDirectory() as temp:
        source = pathlib.Path(temp) / 'fixture.lua'
        source.write_text("local shared='shared'; local long='" + 'a'*300 + "'; "
                          "return function() return shared, long, 'a\\0b', 123, 1.25, true, nil end")
        args = [exporter, str(source)]
        data = subprocess.check_output(args)
        pool, constants, count, size = check(data,0x20000)
        assert b'shared' in constants and b'a\0b' in constants and b'a'*300 in constants
        assert list(pool.values()).count(b'shared') == 1 and count == 2
        assert data == subprocess.check_output(args)
        assert data == subprocess.check_output([exporter, '--image-base', '0x20000', str(source)])
        combined = subprocess.check_output([exporter, *([str(source)] * 64)])
        assert check(combined, 0x20000)[2] == 129  # wrapper and 64 pairs of prototypes
        for missing in ([], ['--image-base'], ['--image-base', '0x20000']):
            res = subprocess.run([exporter, *missing], capture_output=True)
            assert res.returncode and not res.stdout
            assert b'[--image-base <address>]' in res.stderr and b'0x20000' in res.stderr
        relocated = subprocess.check_output([exporter,'--image-base','0x80000',str(source)])
        assert check(relocated,0x80000)[3] == size
        for low_base in (0, 4, 0x100):
            low = subprocess.check_output([exporter,'--image-base',hex(low_base),str(source)])
            assert check(low,low_base)[3] == size
        for bad in ('-4', '0x20001', '0xfffffc00', '0xfffffffc', '4294967296', 'junk'):
            res=subprocess.run([exporter,'--image-base',bad,str(source)],capture_output=True)
            assert res.returncode and not res.stdout
        for keymap in ('keymap.lua','keymap.advanced.lua'):
            scripts=[root/'user_logic'/f for f in ('class.lua','effect.lua','lamp.lua',keymap,'export.lua')]
            data=subprocess.check_output([exporter,*map(str,scripts)])
            pool, constants, count, size=check(data,0x20000)
            assert size <= 0x1bc00
            print(f'{keymap}: {count} prototypes, {len(pool)} unique strings, {size} payload bytes')
    print('ROM image: target layouts, absolute pointers, deduplication, hashes, RIOT hash seed, determinism, default/override bases and CLI checks passed')


if __name__ == '__main__':
    main()
