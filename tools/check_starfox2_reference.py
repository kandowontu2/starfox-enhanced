#!/usr/bin/env python3
"""Capture a headless libretro reference from a local cartridge.

No emulator, ROM or audio is downloaded by this helper. The caller supplies a
reference core and cartridge. Audio is discarded and saves stay in scratch.
"""
from __future__ import annotations
import argparse
import ctypes as c
from pathlib import Path
import re
import struct
import zlib


def png(path: Path, width: int, height: int, rgb: bytes) -> None:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I",len(data))+kind+data+struct.pack(">I",zlib.crc32(kind+data))
    rows = b"".join(b"\0"+rgb[y*width*3:(y+1)*width*3] for y in range(height))
    path.write_bytes(b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR",struct.pack(">IIBBBBB",width,height,8,2,0,0,0))
        +chunk(b"IDAT",zlib.compress(rows))+chunk(b"IEND",b""))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("core",type=Path)
    parser.add_argument("rom",type=Path)
    parser.add_argument("output",type=Path)
    parser.add_argument("--frames",type=int,default=600)
    parser.add_argument("--map-briefing",action="store_true",help="use ordinary Start presses until a source map message is active")
    parser.add_argument("--symbols",type=Path,help="source SYMBOLS.TXT for the state-based map capture")
    args = parser.parse_args()
    scratch = args.output.resolve().parent
    scratch.mkdir(parents=True,exist_ok=True)
    core = c.CDLL(str(args.core.resolve()))
    directory = str(scratch).encode()
    options: dict[bytes,bytes] = {}
    frame: tuple[int,int,int,int,bytes] | None = None
    pixel_format = 0
    press_start = False
    class Variable(c.Structure):
        _fields_ = [("key",c.c_char_p),("value",c.c_char_p)]
    @c.CFUNCTYPE(c.c_bool,c.c_uint,c.c_void_p)
    def environment(command: int, data: int) -> bool:
        nonlocal pixel_format
        if command in (9,31):
            c.cast(data,c.POINTER(c.c_char_p))[0] = directory
            return True
        if command == 3:
            c.cast(data,c.POINTER(c.c_bool))[0] = True
            return True
        if command == 10:
            pixel_format = c.cast(data,c.POINTER(c.c_int))[0]
            return pixel_format in (0,1,2)
        if command == 16:
            variables = c.cast(data,c.POINTER(Variable))
            index = 0
            while variables[index].key:
                item = variables[index]
                options[item.key] = item.value.split(b"; ",1)[-1].split(b"|",1)[0]
                index += 1
            return True
        if command == 15:
            variable = c.cast(data,c.POINTER(Variable)).contents
            variable.value = options.get(variable.key)
            return variable.value is not None
        if command == 17:
            c.cast(data,c.POINTER(c.c_bool))[0] = False
            return True
        if command == 52:
            c.cast(data,c.POINTER(c.c_uint))[0] = 0
            return True
        return command in (11,18,32,35,36,37)
    @c.CFUNCTYPE(None,c.c_void_p,c.c_uint,c.c_uint,c.c_size_t)
    def video(data: int, width: int, height: int, pitch: int) -> None:
        nonlocal frame
        if not data or data == c.c_void_p(-1).value: return
        frame = width,height,pitch,pixel_format,c.string_at(data,pitch*height)
    @c.CFUNCTYPE(None,c.c_int16,c.c_int16)
    def audio(left: int,right: int) -> None: pass
    @c.CFUNCTYPE(c.c_size_t,c.POINTER(c.c_int16),c.c_size_t)
    def audio_batch(data: int,frames: int) -> int: return frames
    @c.CFUNCTYPE(None)
    def poll() -> None: pass
    @c.CFUNCTYPE(c.c_int16,c.c_uint,c.c_uint,c.c_uint,c.c_uint)
    def input_state(port: int,device: int,index: int,button: int) -> int:
        return int(port == 0 and button == 3 and press_start)
    callbacks = {
        "environment":environment,"video_refresh":video,"audio_sample":audio,
        "audio_sample_batch":audio_batch,"input_poll":poll,"input_state":input_state,
    }
    for name,callback in callbacks.items():
        function = getattr(core,"retro_set_"+name)
        function.argtypes = [type(callback)]
        function(callback)
    class GameInfo(c.Structure):
        _fields_ = [("path",c.c_char_p),("data",c.c_void_p),("size",c.c_size_t),("meta",c.c_char_p)]
    rom = args.rom.read_bytes()
    buffer = c.create_string_buffer(rom)
    info = GameInfo(str(args.rom.resolve()).encode(),c.cast(buffer,c.c_void_p),len(rom),None)
    core.retro_init()
    core.retro_load_game.argtypes = [c.POINTER(GameInfo)]
    core.retro_load_game.restype = c.c_bool
    if not core.retro_load_game(c.byref(info)): raise RuntimeError("Reference core rejected cartridge")
    try:
        core.retro_get_memory_data.argtypes = [c.c_uint]
        core.retro_get_memory_data.restype = c.c_void_p
        core.retro_get_memory_size.argtypes = [c.c_uint]
        core.retro_get_memory_size.restype = c.c_size_t
        captured_frame = args.frames
        if args.map_briefing:
            if not args.symbols: raise ValueError("--map-briefing needs --symbols")
            symbols = {name.upper():int(value,16) for name,value in re.findall(
                r"^(\S+)\s+\$([0-9a-f]+)$",args.symbols.read_text(),re.M|re.I)}
            wram = core.retro_get_memory_data(2)
            gsuram = core.retro_get_memory_data(0)
            if not wram or not gsuram: raise RuntimeError("Reference core did not expose native memory")
            def word(name: str) -> int:
                address = symbols[name]
                pointer = gsuram+(address&65535) if address>>16 == 0x70 else wram+(address&131071)
                return c.c_uint16.from_address(pointer).value
            previous = None
            next_press = 0
            release = 0
            stable = 0
            for current in range(args.frames):
                state = word("KW_GAMEMODE"),word("TIW_SPRMODE")&255
                if state != previous:
                    previous = state
                    press_start = False
                    next_press,stable = current+132,current+108
                title = state[0] == 0 and word("KW_DEMONUMBER")&255 == 4
                if state[0] in (4,7) and 0 < word("M_MAPMESSAGENO") < 216 and word("M_MAPMESSAGE_COUNTER") >= 24 and current >= stable+30:
                    captured_frame = current
                    print(f"Map message {word('M_MAPMESSAGENO')}, counter {word('M_MAPMESSAGE_COUNTER')}")
                    break
                if press_start and current >= release:
                    press_start = False
                    next_press = current+30
                if title and not press_start and current >= next_press and not word("KW_KEYENABLETIMER")&255:
                    press_start = True
                    release = current+12
                core.retro_run()
            else: raise RuntimeError("Reference source did not reach a map briefing")
        else:
            for _ in range(args.frames): core.retro_run()
        if frame is None: raise RuntimeError("Reference core produced no video")
        width,height,pitch,format,raw = frame
        rgb = bytearray(width*height*3)
        for y in range(height):
            for x in range(width):
                if format == 1:
                    b,g,r,_ = raw[y*pitch+x*4:y*pitch+x*4+4]
                else:
                    value = struct.unpack_from("<H",raw,y*pitch+x*2)[0]
                    if format == 2:
                        r,g,b = ((value>>11)&31)*255//31,((value>>5)&63)*255//63,(value&31)*255//31
                    else:
                        r,g,b = ((value>>10)&31)*255//31,((value>>5)&31)*255//31,(value&31)*255//31
                destination = (y*width+x)*3
                rgb[destination:destination+3] = bytes((r,g,b))
        png(args.output,width,height,bytes(rgb))
        for identifier,suffix in [(0,".gsuram"),(2,".wram"),(3,".vram")]:
            pointer = core.retro_get_memory_data(identifier)
            size = core.retro_get_memory_size(identifier)
            if pointer and 0 < size <= 131072:
                args.output.with_suffix(suffix).write_bytes(c.string_at(pointer,size))
        print(f"Captured reference frame {captured_frame}, {width}x{height}")
    finally:
        core.retro_unload_game()
        core.retro_deinit()
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
