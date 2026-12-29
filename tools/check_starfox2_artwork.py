#!/usr/bin/env python3
"""Decode locally supplied SF2 UI artwork and verify its compressed/ROM identity.

Requires Pillow. Writes only small previews and a JSON receipt; never copies ROMs.
Examples: python tools/check_starfox2_artwork.py
          python tools/check_starfox2_artwork.py --language japanese
"""
from __future__ import annotations

import argparse
from collections import Counter
import hashlib
import json
import re
import shutil
import struct
import zlib
from pathlib import Path

from PIL import Image, ImageDraw
from generate_localization_font import parse_bdf

ROOT = Path(__file__).resolve().parents[1]


def decrunch(data: bytes) -> bytes:
    """SF2 backward bitstream, matching src/assets/decrunch.cpp."""
    cursor = len(data) - 4
    size = int.from_bytes(data[-4:], "big")
    if not 0 < size < 65536:
        raise ValueError("invalid decompressed length")
    buffer = int.from_bytes(data[cursor - 4:cursor], "big")
    cursor -= 4
    remaining = buffer.bit_length() - 1
    if remaining < 0:
        raise ValueError("missing suffix marker")
    buffer &= (1 << remaining) - 1

    def take(count: int) -> int:
        nonlocal cursor, buffer, remaining
        result = 0
        for _ in range(count):
            if not remaining:
                if cursor < 4:
                    raise ValueError("compressed stream underflow")
                buffer = int.from_bytes(data[cursor - 4:cursor], "big")
                cursor -= 4
                remaining = 32
            result = (result << 1) | (buffer & 1)
            buffer >>= 1
            remaining -= 1
        return result

    output = bytearray(size)
    destination = size
    while destination:
        raw = take(3)
        if raw == 7:
            if not take(1):
                raw = take(4) + 7
            else:
                raw = take(10) or take(18)
        if raw > destination:
            raise ValueError("raw run exceeds output")
        for _ in range(raw):
            destination -= 1
            output[destination] = take(8)
        if not destination:
            break
        control = take(2)
        offset = 0
        if control == 0:
            count, offset = 2, take(8)
        elif control == 1:
            count, offset = 3, take(8 if take(1) else 14)
        elif control == 2:
            count = 4
        else:
            control = take(2)
            count = control + 5 if control < 2 else take(2) + 7 if control == 2 else take(8)
        if count > 3:
            offset = take(16) if not take(1) else take(8) if take(1) else take(12)
        if count > destination or not offset or destination + offset > size:
            raise ValueError("invalid back reference")
        for _ in range(count):
            destination -= 1
            output[destination] = output[destination + offset]
    return bytes(output)


def palette(data: bytes) -> list[tuple[int, int, int]]:
    return [tuple(((word >> shift) & 31) * 255 // 31 for shift in (0, 5, 10))
            for (word,) in struct.iter_unpack("<H", data[:512])]


def tiles(data: bytes, bpp: int) -> list[list[int]]:
    result = []
    length = 8 * bpp
    for start in range(0, len(data) - length + 1, length):
        result.append([sum(((data[start + (plane // 2) * 16 + y * 2 + plane % 2]
                             >> (7 - x)) & 1) << plane for plane in range(bpp))
                       for y in range(8) for x in range(8)])
    return result


def render_map(characters: bytes, screen: bytes, colours: bytes, bpp: int,
               page_columns: int, tile_size: int = 8) -> tuple[Image.Image, dict]:
    chars, pal = tiles(characters, bpp), palette(colours)
    entries = [word for (word,) in struct.iter_unpack("<H", screen)]
    page_count = (len(entries) + 1023) // 1024
    page_size = 32 * tile_size
    image = Image.new("RGB", (page_size * page_columns, page_size * ((page_count + page_columns - 1) // page_columns)))
    px = image.load()
    used: dict[int, list[tuple[int, int, int]]] = {}
    missing = set()
    for index, entry in enumerate(entries):
        page, cell = divmod(index, 1024)
        x = ((page % page_columns) * 32 + cell % 32) * tile_size
        y = ((page // page_columns) * 32 + cell // 32) * tile_size
        tile, colour = entry & 1023, (entry >> 10) & 7
        used.setdefault(tile, []).append((x, y, colour))
        if tile >= len(chars):
            missing.add(tile)
            continue
        for yy in range(tile_size):
            for xx in range(tile_size):
                tx = tile_size - 1 - xx if entry & 0x4000 else xx
                ty = tile_size - 1 - yy if entry & 0x8000 else yy
                actual_tile = tile + (tx // 8) + (ty // 8) * 16
                if actual_tile >= len(chars):
                    missing.add(actual_tile)
                    continue
                ink = chars[actual_tile][(ty % 8) * 8 + tx % 8]
                px[x + xx, y + yy] = pal[colour * (1 << bpp) + ink] if ink else pal[0]
    return image, {"tiles": {f"{key:03x}": value for key, value in sorted(used.items())},
                   "missing_tiles": sorted(missing), "pages": page_count}


# The names are source labels, not translated guesses. Full multi-page maps are
# emitted; the live screen can select only part of a map or alter it at runtime.
SCREENS = [
    ("results", "B0", "B0", "B0", 4, 2),
    ("pilot-selection", "B1", "B1", "B1", 4, 1),
    ("records", "B0", "B2", "B0", 4, 1),
    ("pilot-selection-layer2", "B1", "B3", "B3", 4, 1),
    ("new-high-score", "B0", "B5", "B0", 4, 2),
    ("results-layer1", "B0", "B6", "B0", 4, 2),
    ("mission-map-panel", "B8", "B8", "B7", 4, 1),
    ("mission-map-overlay", "B4", "B10", "B7", 2, 1),
    ("controller-warning", "B12", "B12", "B0", 2, 1),
    ("region-warning", "B12", "B13", "B0", 2, 1),
    ("mission-background", "B14", "B14", "B0", 4, 1),
    ("title-logo", "B16", "B16", "B16", 4, 2),
]
LOCALIZED_CHARS = {"B0", "B1", "B4", "B7", "B8", "B9", "B12", "B14", "B15", "B16"}
LOCALIZED_MAPS = {"B0", "B1", "B2", "B3", "B4", "B5", "B6", "B7", "B8", "B10", "B11", "B12", "B13", "B14", "B15", "B16"}


def translation(ja: str, de: str, fr: str, es: str) -> dict[str, str]:
    return dict(zip(("ja", "de", "fr", "es"), (ja, de, fr, es)))


def artwork_catalog() -> list[dict]:
    """Rects use native pixels, with a 16-tile-wide source atlas unless a
    tilemap is specified. Newlines are explicit artwork line breaks."""
    catalog = []
    def add(asset, key, source, rect, texts, tilemap=None, ink=None, background=None):
        catalog.append(dict(asset=asset, id=key, source=source, rect=rect,
                            translations=texts, tilemap=tilemap, ink=ink, background=background))
    def b0(key, source, rect, texts, tilemap="B0_A"):
        add("B0_A", key, source, rect, texts, tilemap)
    b0("result", "RESULT", [24,16,64,16], translation("リザルト","ERGEBNIS","RÉSULTAT","RESULTADO"))
    b0("rank-result", "RANK", [112,24,32,8], translation("ランク","RANG","RANG","RANGO"))
    b0("basic-score", "BASIC SCORE", [24,104,88,8], translation("基本スコア","BASISPUNKTE","SCORE DE BASE","PUNTOS BASE"))
    b0("carriers", "CARRIERS DESTROYED", [24,120,88,8], translation("空母撃破数","TRÄGER ZERSTÖRT","PORTE-NEFS DÉTRUITS","PORTANAVES DESTRUIDOS"))
    b0("planets", "PLANETS RESCUED", [24,136,88,8], translation("惑星救出数","PLANETEN GERETTET","PLANÈTES SAUVÉES","PLANETAS SALVADOS"))
    b0("time-limit", "TIME (LIMIT", [24,152,56,8], translation("時間(制限","ZEIT (LIMIT","TEMPS (MAX.","TIEMPO (LÍM."))
    b0("corneria-damage", "CORNERIA DAMAGED", [24,168,80,8], translation("コーネリア被害","CORNERIA-SCHADEN","DÉGÂTS CORNERIA","DAÑO EN CORNERIA"))
    b0("partner-continue", "PARTNER CONTINUE", [24,184,88,8], translation("パートナー継続","MIT PARTNER WEITER","REPRISE AVEC AILIER","CONT. CON ALIADO"))
    b0("not-used", "NOT USED", [128,184,48,8], translation("未使用","UNGENUTZT","NON UTILISÉ","SIN USAR"))
    add("B0_A","used","USED",[80,120,48,8],translation("使用","BENUTZT","UTILISÉ","USADO"))
    b0("total-score", "TOTAL SCORE", [24,200,56,16], translation("合計スコア","GESAMT","TOTAL","TOTAL"))
    b0("top-five", "TOP 5 SCORES", [16,16,80,16], translation("ベスト５","TOP 5 PUNKTE","5 MEILLEURS SCORES","5 MEJORES MARCAS"), "B2_A")
    for key, source, x, width, text in [
        ("initials","INITIALS",32,40,translation("イニシャル","INITIALEN","INITIALES","INICIALES")),
        ("pilots","PILOTS",72,32,translation("機体","PILOTEN","PILOTES","PILOTOS")),
        ("total-column","TOTAL SCORE",104,72,translation("合計スコア","GESAMTPUNKTE","SCORE TOTAL","PUNTOS TOTALES")),
        ("time-column","TIME",176,32,translation("時間","ZEIT","TEMPS","TIEMPO")),
        ("rank-column","RANK",208,32,translation("ランク","RANG","RANG","RANGO")),
    ]:
        b0(key, source, [x,40,width,8], text, "B2_A")
    b0("title", "TITLE", [44,162,36,12], translation("タイトル","TITEL","TITRE","TÍTULO"), "B2_A")
    b0("detail", "DETAIL", [44,178,40,12], translation("詳細","DETAILS","DÉTAIL","DETALLE"), "B2_A")
    b0("erase", "ERASE", [44,194,40,12], translation("消去","LÖSCHEN","EFFACER","BORRAR"), "B2_A")
    add("B0_A","retry","RETRY",[0,240,40,16],translation("再挑戦","NOCHMAL","REJOUER","REINTENTAR"))
    add("B1_A","select-pilots","SELECT PILOTS",[80,8,48,16],translation("パイロット\n選択","PILOTEN\nWÄHLEN","CHOIX\nPILOTES","ELEGIR\nPILOTOS"))
    spec_rows = [list(range(0xb6,0xc0))+[0xd0,0xd1],list(range(0xc6,0xd0))+[0xe0,0xe1]]
    for key,source,x,texts in [
        ("charge","E-CHARGE",0,translation("チャージ","LADUNG","CHARGE","CARGA")),
        ("shield","SHIELD",32,translation("シールド","SCHILD","BOUCLIER","ESCUDO")),
        ("speed","SPEED",64,translation("速度","TEMPO","VITESSE","VELOC.")),
    ]:
        add("B1_A",f"spec-{key}",source,[x,0,32,16],texts)
        catalog[-1]["tile_rows"] = spec_rows
    for key,source,rect,text in [
        ("map-pilots","PILOTS",[0,32,40,8],translation("パイロット","PILOTEN","PILOTES","PILOTOS")),
        ("map-shield","SHIELD",[40,32,40,8],translation("シールド","SCHILD","BOUCLIER","ESCUDO")),
        ("map-item","ITEM",[80,32,40,8],translation("アイテム","EXTRAS","OBJET","OBJETO")),
        ("map-time","TIME",[0,40,32,8],translation("時間","ZEIT","TEMPS","TIEMPO")),
        ("map-score","SCORE",[32,40,48,8],translation("スコア","PUNKTE","SCORE","PUNTOS")),
        ("map-corneria","CORNERIA DAMAGED",[80,64,48,16],translation("コーネリア\n被害","CORNERIA\nSCHADEN","CORNERIA\nDÉGÂTS","CORNERIA\nDAÑADA")),
    ]:
        add("B7_A",key,source,rect,text)
    controls = {
        "down": translation("下","RUNTER","BAS","ABAJO"),
        "up": translation("上","HOCH","HAUT","ARRIBA"),
        "boost": translation("加速","SCHUB","TURBO","TURBO"),
        "special": translation("特殊","SPEZIAL","SPÉCIAL","ESPECIAL"),
        "brake": translation("減速","BREMSE","FREIN","FRENO"),
        "blaster": translation("射撃","FEUER","TIR","DISPARO"),
    }
    for index, (key,rect) in enumerate([
        ("down",[8,7,32,7]),("up",[8,34,32,7]),
        ("boost",[56,7,40,7]),("special",[56,16,40,7]),
        ("brake",[56,25,40,7]),("blaster",[56,34,40,7]),
        ("up",[0,55,32,7]),("down",[0,65,32,7]),
        ("blaster",[32,55,40,7]),("boost",[32,64,40,7]),
        ("special",[72,49,40,7]),("brake",[72,57,40,7]),
    ]):
        add("B9_A",f"control-{key}-{index}",key.upper(),rect,controls[key],ink=1,background=3)
    add("B12_A","controller-warning-1","THIS GAME IS DESIGNED ONLY TO PLAY",[48,88,168,16],
        translation("このゲームは通常の","Dieses Spiel unterstützt","Ce jeu est conçu pour","Este juego está diseñado"),"B12_A")
    add("B12_A","controller-warning-2","WITH A NORMAL CONTROLLER.",[48,104,128,16],
        translation("コントローラー専用です。","nur normale Controller.","une manette standard.","para un mando estándar."),"B12_A")
    add("B12_A","region-warning","This game pack is not designed for your SUPER Famicom or Super NES.",[24,96,176,32],
        translation("このゲームは、お使いの\n本体に対応していません。","Dieses Spiel ist nicht für\ndeine Konsole vorgesehen.","Ce jeu est incompatible\navec votre console.","Este juego no es compatible\ncon esta consola."),"B13_A")
    for key,source,rect,text in [
        ("corneria-fell","CORNERIA FELL",[48,64,48,16],translation("コーネリア\n陥落","CORNERIA\nGEFALLEN","CORNERIA\nTOMBÉE","CORNERIA\nCAÍDA")),
        ("arwing-crashed","ARWING CRASHED",[48,80,48,16],translation("ARWING\n墜落","ARWING\nABGESTÜRZT","ARWING\nÉCRASÉ","ARWING\nESTRELLADO")),
        ("andross-destroyed","ANDROSS DESTROYED",[48,96,48,16],translation("ANDROSS\n撃破","ANDROSS\nBESIEGT","ANDROSS\nDÉTRUIT","ANDROSS\nDESTRUIDO")),
        ("record","RECORD",[6,196,68,10],translation("記録","REKORD","RECORD","RÉCORD")),
        ("expert-unlocked","Now you can try the expert level.",[4,213,88,24],translation("エキスパートに\n挑戦できます。","Jetzt ist der\nExpertenmodus frei.","Vous pouvez jouer\nau niveau expert.","Ya puedes jugar\nel nivel experto.")),
    ]:
        add("E0_A",key,source,rect,text)
    for key,source,rect,text in [
        ("enter-initials","Enter your initials.",[0,48,96,8],translation("イニシャルを入力","Initialen eingeben.","Entrez vos initiales.","Escribe tus iniciales.")),
        ("which-one","For which one?",[0,56,88,8],translation("どの記録ですか？","Welcher Eintrag?","Quel score ?","¿Qué récord?")),
        ("erase-data","Erase data?",[0,64,68,8],translation("記録を消去？","Daten löschen?","Effacer ?","¿Borrar datos?")),
        ("really","Really?",[0,72,40,8],translation("本当に？","Wirklich?","Confirmer?","¿Seguro?")),
        ("erased","OK, It's erased.",[0,80,80,8],translation("消去しました。","Daten gelöscht.","Données effacées.","Datos borrados.")),
        ("no-data","No data exists.",[0,88,80,8],translation("記録がありません。","Keine Daten.","Aucune donnée.","No hay datos.")),
        ("yes","YES",[76,64,20,8],translation("はい","JA","OUI","SÍ")),
        ("no","NO",[112,64,16,8],translation("ｲｲｴ","NEIN","NON","NO")),
        ("yes-confirm","YES",[76,72,12,8],translation("ﾊｲ","JA","OUI","SÍ")),
        ("perfect","PERFECT",[88,72,40,8],translation("完璧","PERFEKT","PARFAIT","PERFECTO")),
        ("total-small","TOTAL",[0,104,32,8],translation("合計","GESAMT","TOTAL","TOTAL")),
    ]:
        add("E1_A",key,source,rect,text)
    enemies = {
        "fighter": translation("戦闘機","JÄGER","CHASSEUR","CAZA"),
        "missile": translation("ミサイル","RAKETE","MISSILE","MISIL"),
        "hunter": translation("ハンター","HETZER","TRAQUEUR","CAZADOR"),
        "virus": translation("ウイルス","VIRUS","VIRUS","VIRUS"),
    }
    for i,(key,rect) in enumerate([
        ("fighter",[0,128,32,8]),("missile",[32,128,32,8]),
        ("hunter",[0,136,32,8]),("virus",[32,136,32,8]),
        ("fighter",[16,240,32,8]),("hunter",[16,248,32,8]),
        ("missile",[64,248,32,8]),("virus",[96,248,32,8]),
    ]):
        add("E3_A",f"enemy-{key}-{i}",key.upper(),rect,enemies[key])
    add("E3_A","pause","PAUSE",[32,144,48,16],translation("一時停止","PAUSE","PAUSE","PAUSA"))
    add("E3_A","carrier","CARRIER",[80,232,40,8],translation("空母","TRÄGER","PORTE-NEFS","PORTANAVES"))
    add("E3_A","mothership","MOTHERSHIP",[80,240,48,8],translation("母艦","MUTTERSCHIFF","VAIS. MÈRE","NAVE NODRIZA"))
    add("E4_A","control-select","CONTROL SELECT",[0,16,64,24],translation("操作\n選択","STEUERUNG\nWÄHLEN","CHOIX\nCOMMANDES","ELEGIR\nCONTROLES"))
    add("E4_A","control","CONTROL",[64,24,32,8],translation("操作","STEUER.","COMMANDE","CONTROL"))
    add("E4_A","view","VIEW",[8,56,32,8],translation("視点","SICHT","VUE","VISTA"))
    add("E4_A","wingman","WING MAN",[18,148,108,8],translation("ウイングマン","FLÜGELMANN","AILIER","COMPAÑERO"))
    add("E9_A_96","push-start","PUSH START",[0,16,80,8],translation("STARTをおして","START drücken","Appuyez sur START","Pulsa START"))
    for key,source,rect,texts in [
        ("hud-item","ITEM",[0,32,24,8],translation("道具","EXTRAS","OBJET","OBJETO")),
        ("hud-blaster","BLASTER",[32,32,32,8],translation("射撃","FEUER","TIR","DISPARO")),
        ("hud-target","TARGET",[0,48,32,8],translation("目標","ZIEL","CIBLE","BLANCO")),
        ("hud-shield","SHIELD",[36,48,28,8],translation("ｼｰﾙﾄﾞ","SCHILD","BOUCL.","ESCUDO")),
    ]:
        add("W0_A",key,source,rect,texts)
    for key,source,rect,texts in [
        ("pause-continue","CONTINUE BATTLE.",[0,32,80,8],translation("戦闘を続ける","KAMPF FORTSETZEN","REPRENDRE LE COMBAT","REANUDAR COMBATE")),
        ("pause-return","RETURN TO MAP.",[0,40,80,8],translation("マップに戻る","ZUR KARTE","RETOUR À LA CARTE","VOLVER AL MAPA")),
        ("pause-view","VIEW",[104,32,24,8],translation("視点","SICHT","VUE","VISTA")),
    ]:
        add("W1_A",key,source,rect,texts)
    # Preserve the intended source palette roles rather than selecting common
    # shadow pixels as foreground in outlined headings and small buttons.
    styles = {"result":(5,4),"rank-result":(5,14),"total-score":(5,14),
              "top-five":(12,13),"title":(8,1),"detail":(13,15),
              "erase":(10,1),"retry":(8,1),"map-pilots":(6,14),
              "map-shield":(6,14),"map-item":(6,14),"map-time":(6,14),
              "map-score":(6,14),"corneria-fell":(0,15),
              "arwing-crashed":(0,15),"andross-destroyed":(0,15)}
    for item in catalog:
        if item["id"] in styles:
            item["background"],item["ink"] = styles[item["id"]]
    return catalog


def encode_tiles(characters: list[list[int]], bpp: int) -> bytes:
    result = bytearray(len(characters) * bpp * 8)
    for index, pixels in enumerate(characters):
        for y in range(8):
            for plane in range(bpp):
                result[index*bpp*8 + plane//2*16 + y*2 + plane%2] = sum(
                    ((pixels[y*8+x] >> plane) & 1) << (7-x) for x in range(8))
    return bytes(result)


W0_PRIVATE_POOL = (0x6b,0x6c,0x6d,*range(0x70,0x7c),0x7d)
OAM_WORDS = {
    "ready": translation("じゅんび","BEREIT","PRET","LISTO"),
    "target": translation("目標","ZIEL","CIBLE","BLANCO"),
    "enemy-gone": translation("全滅","ALLE BESIEGT","ENNEMI VAINCU","ENEMIGO VENCIDO"),
    "clear-time": translation("クリア時間","ZEIT","TEMPS","TIEMPO"),
    "total-time": translation("合計時間","GESAMT","TOTAL","TOTAL"),
}
OAM_READY = ("OBJ_READY_R","OBJ_READY_E","OBJ_READY_A","OBJ_READY_D","OBJ_READY_Y")
OAM_OTHER = {"OBJ_TARGET":"target","OBJ_ENEMYGONE":"enemy-gone",
             "OBJ_CLEARTIME":"clear-time","OBJ_TOTALTIME":"total-time"}


def read_oam(rom: bytes, symbols: dict, label: str) -> bytes:
    address=symbols[label]
    offset=((address>>16)&127)*32768+(address&32767)
    count=rom[offset]&63
    return rom[offset:offset+1+count*4]


def prove_private_pool(source: Path, symbols: dict, rom: bytes) -> dict:
    """Pinned-build consumer audit. Objects in other explicitly loaded graphic
    families may use equal OAM numbers without sharing the W0 source archive."""
    pool=set(W0_PRIVATE_POOL)
    if symbols.get("KBATTLE")!=0:
        raise ValueError("W0 private-pool audit requires the pinned KBATTLE=0 configuration")
    for absent in ("TOTALDATA","TIMEUPDATA","ROUNDDATA","ROUNDOVERDATA"):
        if absent in symbols:
            raise ValueError(f"Unaudited battle sprite consumer is active: {absent}")
    numeric={}
    for label,size,step in (("NDATA_0",40,2),("XDATA_0",40,2),
                            ("WNUMBER_DATAH",20,2),("WNUMBER_DATAL",20,2),
                            ("NUMBER_DATA",10,1)):
        a=symbols[label]
        offset=((a>>16)&127)*32768+(a&32767)
        raw=rom[offset:offset+size]
        indices={raw[i]+(((raw[i+1]&1)<<8) if step==2 else 0)-64 for i in range(0,size,step)}
        if pool&indices: raise ValueError(f"Private W0 tile overlaps numeric consumer {label}")
        numeric[label]=sorted(indices)
    text=(source/"SF2/ASM/OAMDATA.ASM").read_text(encoding="cp1252")
    allowed=set(OAM_READY)|set(OAM_OTHER)
    other_families={"OBJ_BS_MESSAGE5":"E1 record sprites",
                    "OBJ_BS_MESSAGE6":"E1 record sprites",
                    "OBJ_TITLEFACE1":"E6/E8 title sprites"}
    consumers={}
    for name,kind,count in re.findall(r"^([A-Za-z_]\w*)[ \t]*(?:\r?\n[ \t]*)?MSoam_(small|big)[ \t]+(\d+)",text,re.M|re.I):
        label=name.upper()
        if label not in symbols: continue
        raw=read_oam(rom,symbols,label)
        if (raw[0]&63)!=int(count): raise ValueError(f"Unexpected OAM object count: {label}")
        hits=set()
        for i in range(int(count)):
            _,_,char,attr=raw[1+i*4:5+i*4]
            tile=(char|((attr&1)<<8))-64
            footprint={tile} if kind.lower()=="small" else {tile,tile+1,tile+16,tile+17}
            hits.update(pool&footprint)
        if hits:
            if label not in allowed|set(other_families):
                raise ValueError(f"Unaudited W0 pool consumer: {label}, {sorted(hits)}")
            consumers[label]=dict(tiles=sorted(hits),archive="W0" if label in allowed else other_families[label])
    # All original W0 fixed HUD labels end at67; dynamic 8x8 numbers use30..39,
    # 8x16 numbers use the tables above, and W1 swaps only80..bf. Their source
    # call sites are listed in the generated report for review.
    return dict(tiles=list(W0_PRIVATE_POOL),static_consumers=consumers,numeric_consumers=numeric,
                dynamic_review=["SPRITES SetEnemyNumber/SetSpecialWeapon/SprGameTimer_l -> NDATA_0",
                                "GAMEOBJ WOBJ_byte/WOBJ_digit -> WNUMBER_DATAH/L",
                                "GAMEOBJ OBJ_three -> NUMBER_DATA",
                                "SPRDATA SpritesMissionData/SprBoostData -> W0 HUD40..67",
                                "W1 swap buffers -> W0 VRAM tile region80..bf"],
                excluded_numeric_union_tiles=[0x12,0x14,0x15,0x18,0x21,0x24,0x30,0x7c])


def remap_oam_words(locale: str, glyphs: dict, rom: bytes, symbols: dict,
                    w0: list[list[int]], original: list[list[int]], output: Path) -> tuple[list[dict],dict]:
    letters=sorted({c for texts in OAM_WORDS.values() for c in texts[locale] if c!=" "})
    if len(letters)+1>len(W0_PRIVATE_POOL):
        raise ValueError(f"{locale}: OAM alphabet exceeds private16tile pool")
    if any(w0[i]!=original[i] for i in W0_PRIVATE_POOL):
        raise ValueError("A rectangle edit unexpectedly touches the shared OAM pool")
    lookup={" ":W0_PRIVATE_POOL[0]}
    w0[W0_PRIVATE_POOL[0]]=[0]*64
    for c,index in zip(letters,W0_PRIVATE_POOL[1:]):
        if ord(c) not in glyphs: raise ValueError(f"Missing OAM font glyph: {c!a}")
        advance,rows=glyphs[ord(c)]
        padding=(8-advance)//2
        w0[index]=[1 if 0<=x-padding<advance and rows[y]&(128>>(x-padding)) else 0
                   for y in range(8) for x in range(8)]
        lookup[c]=index
    patches=[]
    previews=[]
    def blank_table(label):
        expected=read_oam(rom,symbols,label)
        if not expected[0]&64: raise ValueError(f"Expected small sprites in {label}")
        changed=bytearray(expected)
        for i in range(expected[0]&63):
            start=1+i*4
            changed[start+2]=lookup[' ']+64
            changed[start+3]&=0x3e # retain palette/priority; remove flips/ninth bit
        return expected,changed
    def set_char(table,index,c,x,y):
        if not -128<=x<128 or not -128<=y<128: raise ValueError("OAM word escapes signed source coordinates")
        at=1+index*4
        table[at],table[at+1],table[at+2]=x&255,y&255,lookup[c]+64
    def receipt(label,expected,changed):
        assert len(expected)==len(changed) and expected[0]==changed[0]
        for i in range(expected[0]&63):
            assert (expected[4+i*4]&0x3e)==(changed[4+i*4]&0x3e)
            assert changed[3+i*4]-64 in W0_PRIVATE_POOL
        patches.append(dict(label=label,address=symbols[label],expected=expected,bytes=bytes(changed)))
    ready=OAM_WORDS['ready'][locale]
    quotient,remainder=divmod(len(ready),5)
    groups=[]
    pos=0
    for i in range(5):
        length=quotient+(i<remainder)
        groups.append(ready[pos:pos+length]);pos+=length
    if max(map(len,groups))>4: raise ValueError("READY cell exceeds source object count")
    spacing=symbols['READY_SPEED']*symbols['READY_TIME']
    ready_tables=[]
    letter=0
    for i,(label,group) in enumerate(zip(OAM_READY,groups)):
        expected,changed=blank_table(label)
        # Keep all five source animation objects and their sequences. Local
        # offsets compensate the settled source centers, so the translated
        # word uses ordinary 8px spacing after the opposing animations meet.
        for j,c in enumerate(group):
            set_char(changed,j,c,-len(ready)*4+letter*8-(i-2)*spacing,-4)
            letter+=1
        receipt(label,expected,changed)
        ready_tables.append((changed,(i-2)*spacing,0))
    previews.append(('READY: '+ready,ready_tables))
    word_bounds={}
    for label,key in OAM_OTHER.items():
        text=OAM_WORDS[key][locale]
        expected,changed=blank_table(label)
        count=expected[0]&63
        coords=[(int.from_bytes(expected[1+i*4:2+i*4],'little',signed=True),
                 int.from_bytes(expected[2+i*4:3+i*4],'little',signed=True))for i in range(count)]
        left,top=min(x for x,y in coords),min(y for x,y in coords)
        width,height=max(x+8 for x,y in coords)-left,max(y+8 for x,y in coords)-top
        if len(text)*8>width or len(text.replace(' ',''))>count:
            raise ValueError(f"{locale}/{key}: translated OAM text exceeds original footprint/count")
        x,y=left+(width-len(text)*8)//2,top+(height-8)//2
        j=0
        for c in text:
            if c!=' ': set_char(changed,j,c,x,y);j+=1
            x+=8
        receipt(label,expected,changed)
        word_bounds[key]=dict(source_rect=[left,top,width,height],text=text)
        previews.append((key.upper()+': '+text,[(changed,0,0)]))
    proof=Image.new('RGB',(640,len(previews)*112),(24,27,33))
    draw=ImageDraw.Draw(proof)
    for row,(caption,tables) in enumerate(previews):
        # ASCII captions; the actual Japanese words are rendered from the font.
        draw.text((4,row*112+2),caption.split(':')[0]+' / '+locale,fill='white')
        pixels=[]
        for table,addx,addy in tables:
            for i in range(table[0]&63):
                x,y,c,a=table[1+i*4:5+i*4]
                x=(x if x<128 else x-256)+addx;y=(y if y<128 else y-256)+addy
                char=w0[c-64]
                pixels.extend((x+xx,y+yy)for yy in range(8)for xx in range(8)if char[yy*8+xx])
        if not pixels: raise ValueError('Empty OAM proof')
        left,top=min(x for x,y in pixels),min(y for x,y in pixels)
        for x,y in pixels:
            for dy in range(4):
                for dx in range(4): proof.putpixel((8+(x-left)*4+dx,row*112+28+(y-top)*4+dy),(245,245,245))
    proof.save(output/f'localized-{locale}-oam-words.png')
    return patches,dict(glyph_tiles={f'U+{ord(c):04X}':index for c,index in lookup.items()},
                        letters=len(letters),tiles_used=len(letters)+1,ready_groups=groups,
                        words={key:texts[locale]for key,texts in OAM_WORDS.items()},word_bounds=word_bounds)


def generate_artwork(source: Path, output: Path, symbols: dict, rom: bytes) -> dict:
    data = source / "SF2/DATA"
    if zlib.crc32(rom) != 0x0d039bc0:
        raise ValueError("artwork generation requires the pinned active source ROM")
    glyphs = parse_bdf((ROOT / "assets/fonts/misaki_gothic.bdf").read_text())
    catalog = artwork_catalog()
    assets = sorted({item["asset"] for item in catalog})
    originals = {asset: (data / f"{asset}.cgx").read_bytes() for asset in assets}
    for asset,raw in originals.items():
        packed=(data/f"{asset}.CCR").read_bytes()
        label=asset.split("_")[0]+"_CCR"
        end=symbols[label]
        offset=((end>>16)&127)*0x8000+(end&0x7fff)
        if decrunch(packed)!=raw or rom[offset-len(packed):offset]!=packed:
            raise ValueError(f"{asset}: source graphics do not match the pinned ROM")
    bpps = {asset: 2 if asset in {"B9_A","B12_A"} else 4 for asset in assets}
    pool_audit=prove_private_pool(source,symbols,rom)
    previews = []
    patches = {}
    rom_patches={}
    word_receipts={}
    label_receipts = []
    for locale in ("ja","de","fr","es"):
        modified = {asset: tiles(raw, bpps[asset]) for asset,raw in originals.items()}
        original_tiles = {asset: tiles(raw, bpps[asset]) for asset,raw in originals.items()}
        touched = {}
        for item in catalog:
            asset, bpp = item["asset"], bpps[item["asset"]]
            x,y,width,height = item["rect"]
            source_tiles = original_tiles[asset]
            if item.get("tile_rows"):
                def address(xx,yy):
                    return item["tile_rows"][yy//8][xx//8],(yy%8)*8+xx%8
            elif item["tilemap"]:
                screen = (data / f"{item['tilemap']}.scr").read_bytes()
                words = struct.unpack("<"+"H"*(len(screen)//2),screen)
                def address(xx,yy):
                    word = words[(yy//8)*32 + xx//8]
                    tx,ty = xx%8,yy%8
                    if word & 0x4000: tx = 7-tx
                    if word & 0x8000: ty = 7-ty
                    return word&1023,ty*8+tx
            else:
                def address(xx,yy):
                    return (yy//8)*16 + xx//8,(yy%8)*8+xx%8
            pairs = [[address(x+xx,y+yy) for xx in range(width)] for yy in range(height)]
            counts = Counter(source_tiles[tile][pixel] for row in pairs for tile,pixel in row)
            background = item["background"] if item["background"] is not None else counts.most_common()[0][0]
            foreground = item["ink"] if item["ink"] is not None else next(
                (ink for ink,_ in counts.most_common() if ink != background), (1 << bpp)-1)
            bitmap = [[background]*width for _ in range(height)]
            lines = item["translations"][locale].split("\n")
            rows = []
            for text in lines:
                missing = [char for char in text if ord(char) not in glyphs]
                if missing: raise ValueError(f"Missing font glyphs in {item['id']}: {missing!a}")
                advance = sum(glyphs[ord(char)][0] for char in text)
                if advance > width:
                    raise ValueError(f"{locale}/{item['id']} needs {advance}px > {width}px")
                rows.append((text,advance))
            # Misaki has seven visible scanlines. Seven-high controller labels
            # intentionally omit its final blank row, retaining the panel art.
            line_height = min(8,height//len(lines))
            scale = max(1,min(2,width//max(1,max(a for _,a in rows)),height//(line_height*len(lines))))
            if item["id"].startswith("controller-warning"):
                scale = 1
            top = (height-line_height*len(lines)*scale)//2
            for line,(text,advance) in enumerate(rows):
                left = (width-advance*scale)//2
                for char in text:
                    step,bits = glyphs[ord(char)]
                    for yy in range(line_height):
                        for xx in range(step):
                            if bits[yy] & (128 >> xx):
                                for sy in range(scale):
                                    for sx in range(scale):
                                        bitmap[top+(line*line_height+yy)*scale+sy][left+xx*scale+sx] = foreground
                    left += step*scale
            for yy,row in enumerate(pairs):
                for xx,(tile,pixel) in enumerate(row):
                    if tile >= len(modified[asset]):
                        raise ValueError(f"{item['id']} is outside loaded source tiles")
                    key = asset,tile,pixel
                    if key in touched and touched[key][0] != bitmap[yy][xx]:
                        raise ValueError(f"Conflicting tile pixels: {item['id']} / {touched[key][1]}")
                    touched[key] = bitmap[yy][xx],item["id"]
                    modified[asset][tile][pixel] = bitmap[yy][xx]
            if locale == "ja":
                label_receipts.append(dict(**item, background_selected=background,ink_selected=foreground,
                                           source_tile_indices=sorted({tile for row in pairs for tile,_ in row})))
        rom_patches[locale],word_receipts[locale]=remap_oam_words(
            locale,glyphs,rom,symbols,modified['W0_A'],original_tiles['W0_A'],output)
        localized = {asset: encode_tiles(chars,bpps[asset]) for asset,chars in modified.items()}
        locale_patches = []
        for asset,raw in localized.items():
            assert len(raw) == len(originals[asset])
            delta = []
            position = 0
            while position < len(raw):
                if raw[position] == originals[asset][position]:
                    position += 1
                    continue
                start = position
                # Merge changes across at most three unchanged bytes to reduce
                # per-run C++ metadata without inflating small sparse patches.
                last_changed = position
                while position < len(raw) and position-last_changed <= 4:
                    if raw[position] != originals[asset][position]: last_changed=position
                    position += 1
                position=last_changed+1
                delta.append((start,raw[start:position]))
            end_label = asset.split("_")[0] + "_CCR"
            reconstructed=bytearray(originals[asset])
            previous_end=0
            for start,blob in delta:
                assert previous_end<=start and start+len(blob)<=len(raw)
                reconstructed[start:start+len(blob)]=blob
                previous_end=start+len(blob)
            assert reconstructed==raw
            locale_patches.append(dict(asset=asset,label=end_label,address=symbols[end_label],
                                       original_crc=zlib.crc32(originals[asset]),size=len(raw),
                                       decoded_size=len(originals[asset]),output_size=len(raw),
                                       output_crc=zlib.crc32(raw),deltas=delta))
        patches[locale] = locale_patches
        for asset in ("B0_A","B1_A","B7_A","E0_A","E1_A","E3_A","E4_A","E9_A_96","W0_A","W1_A"):
            chars=modified[asset]
            atlas=Image.new("RGB",(128,((len(chars)+15)//16)*8))
            for index,char in enumerate(chars):
                for yy in range(8):
                    for xx in range(8):
                        ink=char[yy*8+xx]
                        value=0 if not ink else 64+ink*191//((1<<bpps[asset])-1)
                        atlas.putpixel(((index%16)*8+xx,(index//16)*8+yy),(value,)*3)
            atlas.resize((512,atlas.height*4),Image.Resampling.NEAREST).save(output/f"localized-{locale}-{asset}-atlas.png")
        for panel in ("CONFIG_A","CONFIG_B","CONFIG_C","CONFIG_D"):
            def rom_offset(address): return ((address>>16)&127)*0x8000+(address&0x7fff)
            cursor=rom_offset(symbols[panel])
            words=[0x300e]*1024
            for row in range(6):
                count,pointer,_=struct.unpack_from("<HHH",rom,cursor)
                assert count==13
                start=rom_offset((symbols[panel]&0xff0000)|pointer)
                words[row*32:row*32+13]=struct.unpack_from("<13H",rom,start)
                cursor+=6
            image,_=render_map(localized["B9_A"],struct.pack("<1024H",*words),(data/"COL/B1.COL").read_bytes(),2,1)
            image.crop((0,0,104,48)).resize((416,192),Image.Resampling.NEAREST).save(output/f"localized-{locale}-{panel}.png")
        combined=localized["B7_A"].ljust(16384,b"\0")+(data/"B8_A.cgx").read_bytes()
        image,_=render_map(combined,(data/"B8_A.scr").read_bytes(),(data/"COL/B7.COL").read_bytes(),4,1)
        image.save(output/f"localized-{locale}-mission-map-panel.png")
        # Check the actual screen tilemaps against modified shared atlases.
        for title,asset,map_name,col,bpp,columns in SCREENS:
            active_asset = asset+"_A" if asset in LOCALIZED_CHARS else asset
            active_map = map_name+"_A" if map_name in LOCALIZED_MAPS else map_name
            if active_asset not in localized or title in {"mission-map-panel","mission-map-overlay"}: continue
            image,_ = render_map(localized[active_asset],(data/f"{active_map}.scr").read_bytes(),
                                 (data/f"COL/{col}.COL").read_bytes(),bpp,columns)
            if title in {"results","new-high-score"}: image=image.crop((0,0,256,256))
            image.save(output/f"localized-{locale}-{title}.png")
            if title in {"results","records","controller-warning"}:
                previews.append((f"{locale}: {title}",image.resize((512,512),Image.Resampling.NEAREST)))
        # Per-label source atlas crops expose every translated glyph in a small
        # readable proof sheet even when its sprite is conditional at runtime.
        swatch = Image.new("RGB",(640, len(catalog)*28),(24,27,33))
        draw = ImageDraw.Draw(swatch)
        for n,item in enumerate(catalog):
            text=item["translations"][locale]
            draw.text((2,n*28+1),item["id"],fill="white")
            x,y,w,h=item["rect"]
            if item.get("tile_rows"):
                pixel_rows=[[modified[item['asset']][item['tile_rows'][(y+yy)//8][(x+xx)//8]][((y+yy)%8)*8+(x+xx)%8]
                             for xx in range(w)] for yy in range(h)]
            elif item["tilemap"]:
                words=struct.unpack("<"+"H"*((data/f"{item['tilemap']}.scr").stat().st_size//2),(data/f"{item['tilemap']}.scr").read_bytes())
                pixel_rows=[]
                for yy in range(h):
                    line=[]
                    for xx in range(w):
                        word=words[((y+yy)//8)*32+(x+xx)//8]
                        tx,ty=(x+xx)%8,(y+yy)%8
                        if word&0x4000: tx=7-tx
                        if word&0x8000: ty=7-ty
                        line.append(modified[item['asset']][word&1023][ty*8+tx])
                    pixel_rows.append(line)
            else:
                pixel_rows=[[modified[item['asset']][((y+yy)//8)*16+(x+xx)//8][((y+yy)%8)*8+(x+xx)%8]
                             for xx in range(w)] for yy in range(h)]
            dominant=Counter(v for row in pixel_rows for v in row).most_common()[0][0]
            proof=Image.new("RGB",(w,h))
            for yy,row in enumerate(pixel_rows):
                for xx,v in enumerate(row): proof.putpixel((xx,yy),(25,25,25) if v==dominant else (245,245,245))
            factor=min(2, 320//w,24//h) or 1
            swatch.paste(proof.resize((w*factor,h*factor),Image.Resampling.NEAREST),(230,n*28))
        swatch.save(output/f"localized-{locale}-labels.png")
    header=["// Generated by tools/check_starfox2_artwork.py --generate-localization.",
            "// Glyphs: Misaki Gothic, Copyright (C) 2002-2021 Num Kadoma.",
            "// License and source: assets/fonts/README.md. Localized byte deltas only.",
            "#pragma once","#include <cstdint>","#include <span>","#include <string_view>",
            "namespace starfox::localization::sf2 {",
            f"inline constexpr std::uint32_t artwork_source_rom_crc = 0x{zlib.crc32(rom):08x}U;",
            "struct ArtworkDelta { std::uint16_t offset; std::string_view bytes; };",
            "struct ArtworkPatch { std::string_view source_label; std::uint32_t end_address; std::uint32_t original_crc; std::uint16_t decoded_size; std::uint16_t output_size; std::span<const ArtworkDelta> deltas; };"]
    def literal(value): return '"'+''.join(f"\\x{v:02x}" for v in value)+'"'
    for locale,entries in patches.items():
        for index,item in enumerate(entries):
            header.append(f"inline constexpr ArtworkDelta artwork_{locale}_{index}[] = {{")
            header.extend(f"    {{{start}, std::string_view{{{literal(blob)}, {len(blob)}}}}}," for start,blob in item['deltas'])
            header.append("};")
        header.append(f"inline constexpr ArtworkPatch artwork_{locale}[] = {{")
        header.extend(f'    {{"{item["label"]}",0x{item["address"]:06x}U,0x{item["original_crc"]:08x}U,{item["decoded_size"]},{item["output_size"]},artwork_{locale}_{index}}},'
                      for index,item in enumerate(entries))
        header.append("};")
    header.extend(["inline std::span<const ArtworkPatch> artwork_patches(std::string_view locale) {",
                   '    if (locale == "ja") return artwork_ja;', '    if (locale == "de") return artwork_de;',
                   '    if (locale == "fr") return artwork_fr;', '    if (locale == "es") return artwork_es;',
                   "    return {};", "}",
                   "struct ArtworkRomPatch { std::uint32_t address; std::string_view expected; std::string_view bytes; };"])
    for locale,entries in rom_patches.items():
        header.append(f'inline constexpr ArtworkRomPatch artwork_rom_{locale}[] = {{')
        header.extend(f'    {{0x{item["address"]:06x}U,std::string_view{{{literal(item["expected"])},{len(item["expected"])} }},std::string_view{{{literal(item["bytes"])},{len(item["bytes"])} }} }},'
                      for item in entries)
        header.append('};')
    header.extend(['inline std::span<const ArtworkRomPatch> artwork_rom_patches(std::string_view locale) {',
                   '    if (locale == "ja") return artwork_rom_ja;',
                   '    if (locale == "de") return artwork_rom_de;',
                   '    if (locale == "fr") return artwork_rom_fr;',
                   '    if (locale == "es") return artwork_rom_es;',
                   '    return {};','}','} // namespace starfox::localization::sf2',''])
    (ROOT/"include/starfox/localization/starfox2_artwork.hpp").write_text("\n".join(header),encoding="ascii")
    oam_audit=[]
    for label,description in [
        ("OBJ_READY_R","READY letter R; GAMEOBJ init_stageready"),
        ("OBJ_READY_E","READY letter E; GAMEOBJ init_stageready"),
        ("OBJ_READY_A","READY letter A; GAMEOBJ init_stageready"),
        ("OBJ_READY_D","READY letter D; GAMEOBJ init_stageready"),
        ("OBJ_READY_Y","READY letter Y; GAMEOBJ init_stageready"),
        ("OBJ_TARGET","Large TARGET; MISSOBJ Set_enemytargetOBJ"),
        ("OBJ_ENEMYGONE","ENEMY GONE; GAMEOBJ demo_enemygone"),
        ("OBJ_CLEARTIME","CLEAR TIME; GAMEOBJ disp_cleartotalobj"),
        ("OBJ_TOTALTIME","TOTAL TIME; GAMEOBJ disp_cleartotalobj"),
    ]:
        address=symbols[label]
        offset=((address>>16)&127)*0x8000+(address&0x7fff)
        count=rom[offset]&63
        expected=rom[offset:offset+1+count*4]
        entries=[]
        for i in range(count):
            x,y,character,attributes=expected[1+i*4:5+i*4]
            entries.append(dict(x=x if x<128 else x-256,y=y if y<128 else y-256,
                                character=character,attributes=attributes,
                                character_operand_address=address+3+i*4,
                                attribute_operand_address=address+4+i*4))
        oam_audit.append(dict(symbol=label,address=address,description=description,
                              expected_hex=expected.hex(),entries=entries,
                              status="localized_using_audited_private_W0_tiles_and_guarded_table_remap"))
    manifest={"schema":1,"source_rom_crc":f"{zlib.crc32(rom):08x}",
              "font":"assets/fonts/misaki_gothic.bdf","coordinate_system":"native_pixels_16_tiles_per_atlas_row",
              "method":"replace_existing_text_pixels; audited_private_W0_alphabet_and_guarded_OAM_data_remap; original_palettes_tilemaps_DMA_VRAM_retained",
              "proper_names_preserved":["Fox","Falco","Peppy","Slippy","Miyu","Fay","Corneria","Arwing","Andross","Nintendo","Star Fox 2","Venom","Titania","Macbeth","Eladard","Meteor","Fortuna"],
              "labels":label_receipts,"shared_oam_audit":oam_audit,
              "private_oam_pool_audit":pool_audit,"oam_word_labels":OAM_WORDS,
              "oam_allocations":word_receipts,
              "oam_rom_patches":{locale:[dict(symbol=item['label'],address=item['address'],size=len(item['expected']),
                                               expected_crc32=f"{zlib.crc32(item['expected']):08x}",
                                               output_crc32=f"{zlib.crc32(item['bytes']):08x}",output_hex=item['bytes'].hex())
                                          for item in entries]for locale,entries in rom_patches.items()},
              "patches":{locale:[{k:v for k,v in item.items() if k!="deltas"} |
                  {"delta_runs":len(item['deltas']),"delta_bytes":sum(len(blob) for _,blob in item['deltas'])}
                  for item in entries] for locale,entries in patches.items()}}
    (ROOT/"assets/localization/starfox2-artwork.json").write_text(json.dumps(manifest,ensure_ascii=False,indent=2)+"\n",encoding="utf-8")
    sheet=Image.new("RGB",(1536,((len(previews)+2)//3)*540),(24,27,33))
    draw=ImageDraw.Draw(sheet)
    for i,(caption,preview) in enumerate(previews):
        draw.text(((i%3)*512+4,(i//3)*540+3),caption,fill="white")
        sheet.paste(preview,((i%3)*512,(i//3)*540+24))
    sheet.save(output/"localized-contact.png")
    return {"labels":len(catalog)+len(OAM_WORDS),"rectangles":len(catalog),"oam_word_families":len(OAM_WORDS),
            "oam_tables":len(rom_patches['ja']),"locales":4,"assets":len(assets),
            "oam_tiles":{locale:value['tiles_used']for locale,value in word_receipts.items()},
            "delta_bytes":{locale:sum(len(blob) for item in entries for _,blob in item['deltas']) for locale,entries in patches.items()}}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT / "upstream-ultrastarfox2")
    parser.add_argument("--output", type=Path, default=ROOT / "build/validation/active/sf2-artwork")
    parser.add_argument("--language", choices=("english", "japanese", "pal"), default="english")
    parser.add_argument("--generate-localization", action="store_true")
    args = parser.parse_args()
    source, output = args.source.resolve(), args.output.resolve()
    scratch = (ROOT / "build/validation").resolve()
    if not output.is_relative_to(scratch):
        parser.error("preview output must stay under build/validation")
    scratch_size = sum(p.stat().st_size for p in scratch.rglob("*") if p.is_file()) if scratch.exists() else 0
    free = shutil.disk_usage(ROOT).free
    if scratch_size + 16 * 1024 * 1024 > 1024 ** 3 or free < 20 * 1024 ** 3 + 16 * 1024 * 1024:
        parser.error("scratch/free-space limit would be exceeded")
    output.mkdir(parents=True, exist_ok=True)
    data = source / "SF2/DATA"
    symbols = {name.upper(): int(value, 16) for name, value in
               re.findall(r"^(\w+)\s+\$([0-9a-fA-F]+)", (source / "SYMBOLS.TXT").read_text(), re.M)}
    rom = (source / "SF2.SFC").read_bytes()
    if args.generate_localization:
        print(json.dumps(generate_artwork(source,output,symbols,rom)))
    records, previews, checked = [], [], {}

    def name(base: str, character: bool) -> str:
        if args.language == "japanese":
            return base
        if args.language == "pal" and base == "B16":
            return "B16_P"
        return base + "_A" if base in (LOCALIZED_CHARS if character else LOCALIZED_MAPS) else base

    def load(base: str, extension: str) -> bytes:
        path = data / f"{base}.{extension}"
        raw = path.read_bytes()
        packed_ext = {"cgx": "CCR", "scr": "PCR"}.get(extension)
        if packed_ext and path.name not in checked:
            packed = path.with_suffix("." + packed_ext).read_bytes()
            assert decrunch(packed) == raw, path
            label = base.split("_")[0] + "_" + packed_ext
            end = symbols.get(label)
            match = False
            if end:
                rom_end = ((end >> 16) & 127) * 0x8000 + (end & 0x7fff)
                match = rom[rom_end - len(packed):rom_end] == packed
            checked[path.name] = {"bytes": len(raw), "compressed_bytes": len(packed),
                                  "sha256": hashlib.sha256(raw).hexdigest(),
                                  "end_label": label, "snes_end_address": f"{end:06x}" if end else None,
                                  "matches_active_rom": match}
        return raw

    for title, character, screen, colour, bpp, columns in SCREENS:
        char_name, map_name = name(character, True), name(screen, False)
        characters = load(char_name, "cgx")
        if title == "mission-map-panel":
            characters = load(name("B7", True), "cgx").ljust(16384, b"\0") + characters
        if title == "mission-map-overlay":
            characters = characters.ljust(16384, b"\0")
        image, receipt = render_map(characters, load(map_name, "scr"),
                                    (data / "COL" / f"{colour}.COL").read_bytes(), bpp, columns,
                                    16 if title == "title-logo" else 8)
        filename = f"{args.language}-{title}.png"
        image.save(output / filename)
        records.append(dict(name=title, character=char_name, tilemap=map_name, palette=colour,
                            bpp=bpp, image=filename, **receipt))
        thumb = image.copy()
        thumb.thumbnail((512, 256), Image.Resampling.NEAREST)
        previews.append((f"{title}: {char_name}/{map_name} {bpp}bpp", thumb))
    # Neutral character sheets make text in atlases visible independent of map
    # arrangements and dynamic selection. The palette is deliberately grayscale.
    atlas_names = [name(base, True) for base in ("B0", "B1", "B4", "B7", "B8", "B9", "B12", "B16")]
    atlas_names += [f"E{n}" + ("" if args.language == "japanese" else "_A") for n in range(9)]
    atlas_names += ["E9_96" if args.language == "japanese" else "E9_A_96"]
    atlas_names += ["W0" if args.language == "japanese" else "W0_A", "W1" if args.language == "japanese" else "W1_A"]
    for char_name in atlas_names:
        bpp = 2 if char_name.split("_")[0] in {"B4", "B9", "B12"} else 4
        chars = tiles(load(char_name, "cgx"), bpp)
        atlas = Image.new("RGB", (128, ((len(chars) + 15) // 16) * 8), "black")
        apx = atlas.load()
        for index, char in enumerate(chars):
            for y in range(8):
                for x in range(8):
                    ink = char[y * 8 + x]
                    value = 0 if not ink else 64 + ink * 191 // ((1 << bpp) - 1)
                    apx[(index % 16) * 8 + x, (index // 16) * 8 + y] = (value,) * 3
        filename = f"{args.language}-{char_name}-atlas.png"
        atlas.resize((512, atlas.height * 4), Image.Resampling.NEAREST).save(output / filename)
        previews.append((f"ATLAS {char_name} {bpp}bpp (16 tiles/row)", atlas.resize((512, atlas.height * 4))))
    def rom_offset(address: int) -> int:
        return ((address >> 16) & 127) * 0x8000 + (address & 0x7fff)
    for panel in ("CONFIG_A", "CONFIG_B", "CONFIG_C", "CONFIG_D"):
        cursor = rom_offset(symbols[panel])
        entries = []
        for row in range(6):
            count, pointer, destination = struct.unpack_from("<HHH", rom, cursor)
            if count != 13:
                raise ValueError(f"unexpected {panel} row size")
            start = rom_offset((symbols[panel] & 0xff0000) | pointer)
            entries.append(list(struct.unpack_from("<13H", rom, start)))
            cursor += 6
        words = [0x300e] * 1024
        for y, row in enumerate(entries):
            words[y * 32:y * 32 + 13] = row
        image, receipt = render_map(load(name("B9", True), "cgx"), struct.pack("<1024H", *words),
                                    (data / "COL/B1.COL").read_bytes(), 2, 1)
        image = image.crop((0, 0, 104, 48)).resize((416, 192), Image.Resampling.NEAREST)
        filename = f"{args.language}-{panel}.png"
        image.save(output / filename)
        previews.append((f"{panel}: B9 2bpp, PSELECT source draw table", image))
        records.append(dict(name=panel, character=name("B9", True), bpp=2, image=filename,
                            source_table=f"{symbols[panel]:06x}", words=entries))
    width, height = 1040, sum(max(previews[i][1].height, previews[i + 1][1].height if i + 1 < len(previews) else 0) + 30
                              for i in range(0, len(previews), 2))
    sheet = Image.new("RGB", (width, height), (28, 31, 40))
    draw = ImageDraw.Draw(sheet)
    y = 0
    for i in range(0, len(previews), 2):
        row = previews[i:i + 2]
        for col, (caption, preview) in enumerate(row):
            draw.text((col * 520 + 4, y + 3), caption, fill="white")
            sheet.paste(preview, (col * 520, y + 23))
        y += max(item[1].height for item in row) + 30
    sheet.save(output / f"{args.language}-contact.png")
    receipt = {"language": args.language, "rom_sha256": hashlib.sha256(rom).hexdigest(),
               "scratch_before_bytes": scratch_size, "disk_free_before_bytes": free,
               "verified_files": checked, "screens": records}
    (output / f"{args.language}-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps({"output": str(output), "screens": len(records), "streams_verified": len(checked),
                      "active_rom_matches": sum(v["matches_active_rom"] for v in checked.values()),
                      "missing_tile_screens": [r["name"] for r in records if r.get("missing_tiles")]}))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
